// SPDX-License-Identifier: GPL-3.0-or-later
// RTTphone - SIP telephone with audio and real-time text (T.140, RFC 4103)
// Copyright (C) 2026 Erik Zetterström
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "T140Stream.h"
#include "PjUtil.h"

#include <QDateTime>
#include <QRandomGenerator>
#include <algorithm>
#include <chrono>
#include <vector>

static const int kTickMs = 300;       // RFC 4103: max buffringstid
static const int kMaxPrimary = 1000;  // RED-blocklängd är 10 bit (<=1023)
static const char kBom[] = "\xEF\xBB\xBF";

static qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

T140Stream::T140Stream(QObject *parent) : QObject(parent)
{
    ssrc_ = QRandomGenerator::global()->generate();
    seq_  = quint16(QRandomGenerator::global()->generate());
    ts0_  = QRandomGenerator::global()->generate();
}

T140Stream::~T140Stream() { close(); }

bool T140Stream::open(pjmedia_endpt *, int basePort, const QString &stunServer)
{
    pjEnsureThread();
    close();
    for (int port = basePort; port < basePort + 400; port += 2) {
        pj_sock_t s = PJ_INVALID_SOCKET;
        if (pj_sock_socket(pj_AF_INET(), pj_SOCK_DGRAM(), 0, &s) != PJ_SUCCESS) continue;
        pj_sockaddr_in a;
        pj_sockaddr_in_init(&a, nullptr, pj_uint16_t(port));      // 0.0.0.0:port
        if (pj_sock_bind(s, &a, sizeof(a)) == PJ_SUCCESS) {
            sock_ = s;
            port_ = port;
            break;
        }
        pj_sock_close(s);
    }
    if (sock_ == PJ_INVALID_SOCKET) return false;

    char buf[64] = "127.0.0.1";
    pj_sockaddr ip;
    if (pj_gethostip(pj_AF_INET(), &ip) == PJ_SUCCESS) pj_sockaddr_print(&ip, buf, sizeof(buf), 0);
    host_ = QString::fromLatin1(buf);

    stunIp_.clear(); stunPort_ = 0;
    if (!stunServer.trimmed().isEmpty() && !g_stunBroken) {
        const StunResult r = stunMap(sock_, stunServer);
        if (r.ok) { stunIp_ = r.ip; stunPort_ = r.port; }
        else { g_stunBroken = true; emit log(QStringLiteral("STUN (text): %1").arg(r.error)); }
    }
    return true;
}

void T140Stream::close()
{
    stop();
    if (sock_ != PJ_INVALID_SOCKET) {
        pjEnsureThread();
        pj_sock_close(sock_);
        sock_ = PJ_INVALID_SOCKET;
    }
}

void T140Stream::rxLoop()
{
    pjEnsureThread();
    quint8 buf[2048];
    while (active_) {
        pj_fd_set_t fds;
        PJ_FD_ZERO(&fds);
        PJ_FD_SET(sock_, &fds);
        pj_time_val tv = {0, 100};
        if (pj_sock_select(int(sock_) + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;

        pj_ssize_t len = sizeof(buf);
        pj_sockaddr from;
        int fromLen = sizeof(from);
        if (pj_sock_recvfrom(sock_, buf, &len, 0, &from, &fromLen) != PJ_SUCCESS) continue;
        if (rawLogged_ < 3) {
            ++rawLogged_;
            char fb[64];
            pj_sockaddr_print(&from, fb, sizeof(fb), 3);
            emit log(QStringLiteral("T.140: UDP-paket mottaget (%1 byte) från %2").arg(int(len)).arg(QString::fromLatin1(fb)));
        }
        if (len > 12) {
            int l = int(len);
            if (srtpOn_ && !srtpRx_.unprotect(buf, l)) { dropLog("SRTP-autentisering misslyckades"); continue; }
            if (l > 12) handleRtp(buf, l);
        }
    }
}

bool T140Stream::start(const QString &remoteHost, int remotePort,
                       int txT140, int txRed, int rxT140, int rxRed)
{
    pjEnsureThread();
    stop();
    if (sock_ == PJ_INVALID_SOCKET || txT140 < 0 || remotePort <= 0) return false;

    PjStr h(remoteHost);
    if (pj_sockaddr_init(pj_AF_INET(), &remote_, &h.s, pj_uint16_t(remotePort)) != PJ_SUCCESS)
        return false;

    srtpOn_ = false;
    srtpTx_.reset(); srtpRx_.reset();
    if (srtpKeys_.on) {
        if (!srtpTx_.init(srtpKeys_.txKey, srtpKeys_.txSuite, true) ||
            !srtpRx_.init(srtpKeys_.rxKey, srtpKeys_.rxSuite, false)) {
            emit log(QStringLiteral("T.140: kunde inte starta SRTP"));
            return false;
        }
        srtpOn_ = true;
    }
    txT140_ = txT140; txRed_ = txRed; rxT140_ = rxT140; rxRed_ = rxRed;
    useRed_ = (txRed >= 0);
    txLogged_ = rxLogged_ = 0;
    emit log(QStringLiteral("T.140: lokalt %1:%2, skickar till %3:%4 (tx t140=%5 red=%6, rx t140=%7 red=%8)")
             .arg(host_).arg(port_).arg(remoteHost).arg(remotePort)
             .arg(txT140).arg(txRed).arg(rxT140).arg(rxRed));

    {
        std::lock_guard<std::mutex> lk(mtx_);
        // T.140 (och bra praxis): strömmen inleds med BOM (U+FEFF) så fort den etablerats.
        // Det ger också mottagande sida/Asterisk några paket att lära sig källadressen från
        // innan någon hunnit skriva. Första paketet skickas direkt, därefter repeteras
        // det med RED-redundans.
        pending_.clear();
        pending_.append(kBom, 3);
        history_.clear();
        bomSent_ = true;
        burstStart_ = true;
        idleSends_ = 2;
        idleLimit_ = 4;
        haveLast_ = false;
        kick_ = true;
        t0Ms_ = nowMs();
        lastSendMs_ = 0;
    }

    rawLogged_ = dropLogged_ = 0;
    running_ = true;
    active_ = true;
    rx_ = std::thread([this] { rxLoop(); });
    flusher_ = std::thread([this] { flusherLoop(); });
    return true;
}

void T140Stream::stop()
{
    if (!active_ && !flusher_.joinable() && !rx_.joinable()) { srtpTx_.reset(); srtpRx_.reset(); srtpOn_ = false; return; }
    active_ = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        running_ = false;
    }
    cv_.notify_all();
    if (flusher_.joinable()) flusher_.join();
    if (rx_.joinable()) rx_.join();
    srtpOn_ = false;
    srtpTx_.reset(); srtpRx_.reset();
}

void T140Stream::sendText(const QString &text)
{
    if (!active_ || text.isEmpty()) return;
    std::lock_guard<std::mutex> lk(mtx_);
    if (!bomSent_) {          // T.140: BOM i början av överföringen
        pending_.append(kBom, 3);
        bomSent_ = true;
    }
    pending_.append(text.toUtf8());
    // Är vi inaktiva sedan >300 ms skickas första tecknet direkt.
    if (nowMs() - lastSendMs_ >= kTickMs) {
        kick_ = true;
        cv_.notify_one();
    }
}

// ----------------------------------------------------------------------------
// Sändning
// ----------------------------------------------------------------------------
void T140Stream::flusherLoop()
{
    pjEnsureThread();
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait_for(lk, std::chrono::milliseconds(kTickMs),
                         [this] { return !running_ || kick_; });
            if (!running_) return;
            kick_ = false;
        }
        flushOnce();
    }
}

void T140Stream::flushOnce()
{
    QByteArray pkt;
    {
        std::lock_guard<std::mutex> lk(mtx_);

        QByteArray primary;
        bool marker = false;

        if (!pending_.isEmpty()) {
            int n = std::min<int>(pending_.size(), kMaxPrimary);
            // klipp inte mitt i ett UTF-8-tecken
            while (n > 0 && n < pending_.size() && (quint8(pending_[n]) & 0xC0) == 0x80) --n;
            if (n == 0) n = std::min<int>(pending_.size(), kMaxPrimary);
            primary = pending_.left(n);
            pending_.remove(0, n);
            idleSends_ = 0;
            marker = burstStart_;
            burstStart_ = false;
        } else if (idleSends_ < idleLimit_) {
            // Ren redundans-sändning så att sista texten överlever paketförlust
            // (vid strömstart fler repetitioner av BOM, se start()).
            ++idleSends_;
            if (idleSends_ >= idleLimit_) { burstStart_ = true; idleLimit_ = 2; }
            if (!useRed_) return;    // utan RED finns inget att skicka om
        } else {
            return;
        }

        const quint32 ts = ts0_ + quint32(nowMs() - t0Ms_);
        const int pt = useRed_ ? txRed_ : txT140_;

        quint8 hdr[12];
        hdr[0] = 0x80;
        hdr[1] = quint8((marker ? 0x80 : 0) | (pt & 0x7F));
        hdr[2] = quint8(seq_ >> 8);  hdr[3] = quint8(seq_);
        hdr[4] = quint8(ts >> 24);   hdr[5] = quint8(ts >> 16);
        hdr[6] = quint8(ts >> 8);    hdr[7] = quint8(ts);
        hdr[8] = quint8(ssrc_ >> 24); hdr[9] = quint8(ssrc_ >> 16);
        hdr[10] = quint8(ssrc_ >> 8); hdr[11] = quint8(ssrc_);
        pkt.append(reinterpret_cast<const char *>(hdr), 12);

        if (useRed_) {
            // Äldsta först; block med för stor tidsoffset (14 bit) utelämnas.
            std::vector<const Block *> red;
            for (const Block &b : history_)
                if (quint32(ts - b.ts) <= 0x3FFF) red.push_back(&b);
            for (const Block *b : red) {
                const quint32 off = quint32(ts - b->ts) & 0x3FFF;
                const quint32 len = quint32(b->data.size()) & 0x3FF;
                const quint32 v = (off << 10) | len;
                pkt.append(char(0x80 | (txT140_ & 0x7F)));
                pkt.append(char(v >> 16));
                pkt.append(char(v >> 8));
                pkt.append(char(v));
            }
            pkt.append(char(txT140_ & 0x7F));      // slutlig header (F=0)
            for (const Block *b : red) pkt.append(b->data);
        }
        pkt.append(primary);

        history_.push_back({ts, primary});
        while (history_.size() > 2) history_.pop_front();
        ++seq_;
        lastSendMs_ = nowMs();
    }

    if (sock_ != PJ_INVALID_SOCKET) {
        if (srtpOn_) {
            pkt.resize(pkt.size() + Srtp::kMaxTrailer);
            int l = pkt.size() - Srtp::kMaxTrailer;
            if (!srtpTx_.protect(reinterpret_cast<unsigned char *>(pkt.data()), l)) return;
            pkt.resize(l);
        }
        pj_ssize_t sent = pkt.size();
        const pj_status_t st = pj_sock_sendto(sock_, pkt.constData(), &sent, 0, &remote_, sizeof(pj_sockaddr_in));
        if (txLogged_ < 3 || (st != PJ_SUCCESS && txLogged_ < 10)) {
            ++txLogged_;
            char eb[120] = "";
            if (st != PJ_SUCCESS) pj_strerror(st, eb, sizeof(eb));
            emit log(QStringLiteral("T.140: skickade paket (%1 byte) %2").arg(pkt.size()).arg(QString::fromLocal8Bit(eb)));
        }
    }
}

// ----------------------------------------------------------------------------
// Mottagning
// ----------------------------------------------------------------------------
void T140Stream::dropLog(const char *why)
{
    if (dropLogged_ < 5) {
        ++dropLogged_;
        emit log(QStringLiteral("T.140: paket kastades (%1)").arg(QString::fromLatin1(why)));
    }
}

void T140Stream::handleRtp(const quint8 *p, int size)
{
    if ((p[0] >> 6) != 2) { dropLog("fel RTP-version"); return; }
    const int cc = p[0] & 0x0F;
    int off = 12 + 4 * cc;
    if (p[0] & 0x10) {                     // header extension
        if (off + 4 > size) return;
        off += 4 + 4 * ((p[off + 2] << 8) | p[off + 3]);
    }
    int end = size;
    if (p[0] & 0x20) end -= p[size - 1];   // padding
    if (off > end) { dropLog("ogiltig RTP-header"); return; }

    const int pt = p[1] & 0x7F;
    const quint16 seq = quint16((p[2] << 8) | p[3]);

    std::vector<QByteArray> red;
    QByteArray primary;

    if (rxRed_ >= 0 && pt == rxRed_) {
        std::vector<int> lens;
        int pos = off;
        while (pos < end) {
            const quint8 b = p[pos];
            if (b & 0x80) {
                if (pos + 4 > end) { dropLog("trasig RED-header"); return; }
                const quint32 v = (quint32(p[pos + 1]) << 16) | (quint32(p[pos + 2]) << 8) | p[pos + 3];
                lens.push_back(int(v & 0x3FF));
                pos += 4;
            } else {
                pos += 1;
                break;
            }
        }
        for (int len : lens) {
            if (pos + len > end) { dropLog("trasigt RED-block"); return; }
            red.emplace_back(reinterpret_cast<const char *>(p + pos), len);
            pos += len;
        }
        primary = QByteArray(reinterpret_cast<const char *>(p + pos), end - pos);
    } else if (rxT140_ >= 0 && pt == rxT140_) {
        primary = QByteArray(reinterpret_cast<const char *>(p + off), end - off);
    } else {
        if (rxLogged_ < 5) { ++rxLogged_; emit log(QStringLiteral("T.140: tog emot paket med okänd payload-typ %1").arg(pt)); }
        return;
    }
    if (rxLogged_ < 3) { ++rxLogged_; emit log(QStringLiteral("T.140: tog emot paket (pt=%1, %2 byte)").arg(pt).arg(size)); }

    if (!haveLast_) {
        haveLast_ = true;
        lastSeq_ = seq;
        deliver(primary);
        return;
    }
    const qint16 diff = qint16(seq - lastSeq_);
    if (diff <= 0) return;                 // dubblett/gammalt paket

    if (diff > 1) {
        const int R = int(red.size());
        for (int i = diff - 1; i >= 1; --i) {      // saknade seq = seq - i, äldst först
            const int idx = R - i;
            if (idx >= 0 && idx < R) deliver(red[idx]);
            else deliver(QByteArray("\xEF\xBF\xBD", 3));   // U+FFFD = förlorad text
        }
    }
    deliver(primary);
    lastSeq_ = seq;
}

void T140Stream::deliver(const QByteArray &utf8)
{
    if (utf8.isEmpty()) return;
    QString s = QString::fromUtf8(utf8);
    s.remove(QChar(0xFEFF));
    if (!s.isEmpty()) emit textReceived(s);
}
