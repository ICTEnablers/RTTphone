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

#pragma once
// Ljud över RTP med egen UDP-socket (PJLIB) och egen paketering.
//  - G.711 (PCMU/PCMA) kodas med egen kod; övriga codecs via PJMEDIA:s codec-hanterare.
//  - Valfri SRTP (nycklar från SDES i SDP), STUN för publik adress, DTMF enligt RFC 4733.
//  - Ljudenheten hanteras av PJMEDIA:s ljud-API (pjmedia_aud_stream). Saknas ljudenhet
//    körs strömmen mot tystnad så att samtal, text och DTMF fungerar ändå.
// Header-only så att CMakeLists.txt inte behöver ändras när filen läggs till.
#include <pjlib.h>
#include <pjmedia.h>
#include <pjmedia-codec.h>

#include <QString>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "Codecs.h"
#include "PjUtil.h"
#include "Srtp.h"

class AudioStream {
public:
    struct Params {
        QString remoteHost;
        int remotePort = 0;
        CodecDef codec;              // förhandlad codec
        int txPt = 0;                // payload-typ vi skickar med (motpartens numrering)
        int rxPt = 0;                // payload-typ vi tar emot (vår numrering)
        int dtmfTxPt = -1;           // telephone-event, -1 = inte förhandlat
        int dtmfRxPt = -1;
        int inDev = -1, outDev = -1; // -1 = standardenhet
        Srtp::Keys srtp;
    };

    std::function<void(const QString &)> log;       // kan anropas från vilken tråd som helst
    std::function<void(const QString &)> dtmfIn;    // mottagen DTMF-siffra

    AudioStream()
    {
        ssrc_ = std::uint32_t(QRandomGenerator::global()->generate());
        seq_ = std::uint16_t(QRandomGenerator::global()->generate());
        ts_ = std::uint32_t(QRandomGenerator::global()->generate());
    }
    ~AudioStream() { close(); }

    void setEndpoint(pjmedia_endpt *ep) { endpt_ = ep; }

    // Binder en UDP-port (jämn, från basePort och uppåt) och frågar ev. STUN-servern.
    bool open(int basePort, const QString &stunServer = QString())
    {
        pjEnsureThread();
        close();
        for (int port = basePort; port < basePort + 400; port += 2) {
            pj_sock_t s = PJ_INVALID_SOCKET;
            if (pj_sock_socket(pj_AF_INET(), pj_SOCK_DGRAM(), 0, &s) != PJ_SUCCESS) continue;
            pj_sockaddr_in a;
            pj_sockaddr_in_init(&a, nullptr, pj_uint16_t(port));
            if (pj_sock_bind(s, &a, sizeof(a)) == PJ_SUCCESS) { sock_ = s; port_ = port; break; }
            pj_sock_close(s);
        }
        if (sock_ == PJ_INVALID_SOCKET) return false;

        char buf[64] = "127.0.0.1";
        pj_sockaddr ip;
        if (pj_gethostip(pj_AF_INET(), &ip) == PJ_SUCCESS) pj_sockaddr_print(&ip, buf, sizeof(buf), 0);
        host_ = QString::fromLatin1(buf);

        stunIp_.clear();
        stunPort_ = 0;
        if (!stunServer.trimmed().isEmpty() && !g_stunBroken) {
            const StunResult r = stunMap(sock_, stunServer);
            if (r.ok) {
                stunIp_ = r.ip;
                stunPort_ = r.port;
                say(QStringLiteral("STUN (ljud): %1:%2").arg(r.ip).arg(r.port));
            } else {
                g_stunBroken = true;
                say(QStringLiteral("STUN misslyckades (%1) - använder lokal adress").arg(r.error));
            }
        }
        return true;
    }

    void close()
    {
        stop();
        if (sock_ != PJ_INVALID_SOCKET) {
            pjEnsureThread();
            pj_sock_close(sock_);
            sock_ = PJ_INVALID_SOCKET;
        }
    }

    QString localHost() const { return host_; }
    void setHost(const QString &h) { host_ = h; }       // adress som annonseras i SDP
    int localPort() const { return port_; }
    QString stunIp() const { return stunIp_; }          // tom om STUN inte användes
    int stunPort() const { return stunPort_; }
    bool isRunning() const { return running_; }
    bool hasAudioDevice() const { return aud_ != nullptr; }

    bool start(const Params &p)
    {
        pjEnsureThread();
        stop();
        if (sock_ == PJ_INVALID_SOCKET || p.remotePort <= 0) return false;

        PjStr h(p.remoteHost);
        if (pj_sockaddr_init(pj_AF_INET(), &remote_, &h.s, pj_uint16_t(p.remotePort)) != PJ_SUCCESS)
            return false;

        par_ = p;
        const CodecDef &c = par_.codec;
        pcmClock_ = c.pcmClock;
        frameSamples_ = pcmClock_ * c.frameMs / 1000;
        pktSamples_ = frameSamples_ * c.framesPerPkt;
        tsStep_ = std::uint32_t(c.rtpClock * c.packetMs() / 1000);
        if (frameSamples_ <= 0 || pktSamples_ <= 0 || tsStep_ == 0) return false;

        if (!c.native && !openCodec(c)) return false;

        txSrtp_.reset();
        rxSrtp_.reset();
        if (p.srtp.on) {
            if (!txSrtp_.init(p.srtp.txKey, p.srtp.txSuite, true) ||
                !rxSrtp_.init(p.srtp.rxKey, p.srtp.rxSuite, false)) {
                say(QStringLiteral("SRTP: kunde inte initiera krypteringen för ljud"));
                closeCodec();
                return false;
            }
        }

        txFirst_ = true;
        txAcc_.clear();
        { std::lock_guard<std::mutex> lk(jbMtx_); jb_.clear(); primed_ = false; }
        { std::lock_guard<std::mutex> lk(dtmfMtx_); dtmfQ_.clear(); ev_ = DtmfEvent(); }
        txLogged_ = rxLogged_ = errLogged_ = authLogged_ = 0;
        say(QStringLiteral("Ljud: lokalt %1:%2, skickar till %3:%4 (%5, pt=%6%7%8)")
                .arg(host_).arg(port_).arg(p.remoteHost).arg(p.remotePort)
                .arg(c.name).arg(p.txPt)
                .arg(p.srtp.on ? QStringLiteral(", SRTP") : QString(),
                     p.dtmfTxPt >= 0 ? QStringLiteral(", DTMF") : QString()));

        running_ = true;
        rx_ = std::thread([this] { rxLoop(); });

        // Ljudenhet; saknas den fortsätter samtalet med tystnad.
        pjmedia_aud_param prm;
        pj_status_t st = pjmedia_aud_dev_default_param(PJMEDIA_AUD_DEFAULT_CAPTURE_DEV, &prm);
        if (st == PJ_SUCCESS) {
            prm.dir = PJMEDIA_DIR_CAPTURE_PLAYBACK;
            prm.rec_id = p.inDev;
            prm.play_id = p.outDev;
            prm.clock_rate = unsigned(pcmClock_);
            prm.channel_count = 1;
            prm.samples_per_frame = unsigned(pcmClock_ / 50);      // 20 ms
            prm.bits_per_sample = 16;
            st = pjmedia_aud_stream_create(&prm, &recCb, &playCb, this, &aud_);
        }
        if (st == PJ_SUCCESS) st = pjmedia_aud_stream_start(aud_);
        if (st != PJ_SUCCESS) {
            say(QStringLiteral("Ljud: ingen användbar ljudenhet (%1) - samtalet körs utan ljud").arg(pjErrStr(st)));
            if (aud_) { pjmedia_aud_stream_destroy(aud_); aud_ = nullptr; }
            silence_ = std::thread([this] { silenceLoop(); });
        } else {
            say(QStringLiteral("Ljud: ljudenhet startad"));
        }
        return true;
    }

    void stop()
    {
        if (aud_) {
            pjEnsureThread();
            pjmedia_aud_stream_stop(aud_);
            pjmedia_aud_stream_destroy(aud_);
            aud_ = nullptr;
        }
        running_ = false;
        if (rx_.joinable()) rx_.join();
        if (silence_.joinable()) silence_.join();
        closeCodec();
        txSrtp_.reset();
        rxSrtp_.reset();
    }

    // DTMF enligt RFC 4733. Tecken: 0-9, *, #, A-D.
    bool sendDtmf(char c)
    {
        int ev = -1;
        if (c >= '0' && c <= '9') ev = c - '0';
        else if (c == '*') ev = 10;
        else if (c == '#') ev = 11;
        else if (c >= 'A' && c <= 'D') ev = 12 + (c - 'A');
        else if (c >= 'a' && c <= 'd') ev = 12 + (c - 'a');
        if (ev < 0 || par_.dtmfTxPt < 0 || !running_) return false;
        std::lock_guard<std::mutex> lk(dtmfMtx_);
        if (dtmfQ_.size() < 32) dtmfQ_.push_back(ev);
        return true;
    }

private:
    // ---- G.711 (egen implementation) ---------------------------------------
    static std::uint8_t lin2ulaw(std::int16_t pcm)
    {
        const int BIAS = 0x84, CLIP = 32635;
        int s = pcm;
        const int sign = (s >> 8) & 0x80;
        if (sign) s = -s;
        if (s > CLIP) s = CLIP;
        s += BIAS;
        int exp = 7;
        for (int mask = 0x4000; (s & mask) == 0 && exp > 0; mask >>= 1) --exp;
        const int mant = (s >> (exp + 3)) & 0x0F;
        return std::uint8_t(~(sign | (exp << 4) | mant));
    }
    static std::int16_t ulaw2lin(std::uint8_t u)
    {
        u = std::uint8_t(~u);
        int t = ((u & 0x0F) << 3) + 0x84;
        t <<= (u & 0x70) >> 4;
        return std::int16_t((u & 0x80) ? (0x84 - t) : (t - 0x84));
    }
    static std::uint8_t lin2alaw(std::int16_t pcm)
    {
        static const int segEnd[8] = {0x1F, 0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF};
        int v = pcm >> 3;
        int mask;
        if (v >= 0) mask = 0xD5;
        else { mask = 0x55; v = -v - 1; }
        int seg = 0;
        while (seg < 8 && v > segEnd[seg]) ++seg;
        if (seg >= 8) return std::uint8_t(0x7F ^ mask);
        int a = seg << 4;
        a |= (seg < 2) ? ((v >> 1) & 0x0F) : ((v >> seg) & 0x0F);
        return std::uint8_t(a ^ mask);
    }
    static std::int16_t alaw2lin(std::uint8_t a)
    {
        a ^= 0x55;
        int t = (a & 0x0F) << 4;
        const int seg = (a & 0x70) >> 4;
        if (seg == 0) t += 8;
        else { t += 0x108; if (seg > 1) t <<= (seg - 1); }
        return std::int16_t((a & 0x80) ? t : -t);
    }

    void say(const QString &s) { if (log) log(s); }

    // ---- codec via PJMEDIA ----------------------------------------------------
    bool openCodec(const CodecDef &c)
    {
        if (!endpt_ || !g_pjFactory) { say(QStringLiteral("Ljud: mediamotorn saknas")); return false; }
        mgr_ = pjmedia_endpt_get_codec_mgr(endpt_);
        pj_status_t st = pjmedia_codec_mgr_alloc_codec(mgr_, &c.info, &codec_);
        if (st != PJ_SUCCESS || !codec_) { say(QStringLiteral("Ljud: codec %1: %2").arg(c.name, pjErrStr(st))); codec_ = nullptr; return false; }
        cpool_ = pj_pool_create(g_pjFactory, "acodec", 4000, 4000, nullptr);
        pjmedia_codec_param prm;
        pj_bzero(&prm, sizeof(prm));
        st = pjmedia_codec_mgr_get_default_param(mgr_, &c.info, &prm);
        if (st == PJ_SUCCESS) {
            prm.setting.frm_per_pkt = pj_uint8_t(c.framesPerPkt);
            prm.setting.vad = 0;
            prm.setting.plc = 1;
            st = codec_->op->init(codec_, cpool_);
            if (st == PJ_SUCCESS) st = codec_->op->open(codec_, &prm);
        }
        if (st != PJ_SUCCESS) {
            say(QStringLiteral("Ljud: kunde inte öppna codec %1: %2").arg(c.name, pjErrStr(st)));
            closeCodec();
            return false;
        }
        return true;
    }
    void closeCodec()
    {
        if (codec_) {
            codec_->op->close(codec_);
            pjmedia_codec_mgr_dealloc_codec(mgr_, codec_);
            codec_ = nullptr;
        }
        if (cpool_) { pj_pool_release(cpool_); cpool_ = nullptr; }
    }

    // ---- sändning ------------------------------------------------------------------
    static pj_status_t recCb(void *ud, pjmedia_frame *f)
    {
        auto *self = static_cast<AudioStream *>(ud);
        if (self->running_ && f->buf && f->size >= 2)
            self->onCapture(static_cast<const std::int16_t *>(f->buf), int(f->size / 2));
        return PJ_SUCCESS;
    }

    // Anropas med PCM från mikrofonen (eller tystnad); skickar ett paket per 'pktSamples_'.
    void onCapture(const std::int16_t *pcm, int n)
    {
        txAcc_.insert(txAcc_.end(), pcm, pcm + n);
        while (int(txAcc_.size()) >= pktSamples_) {
            sendAudioPacket(txAcc_.data());
            txAcc_.erase(txAcc_.begin(), txAcc_.begin() + pktSamples_);
        }
    }

    void sendAudioPacket(const std::int16_t *pcm)
    {
        if (serviceDtmf()) { ts_ += tsStep_; return; }

        std::uint8_t buf[12 + 1500 + Srtp::kMaxTrailer];
        std::uint8_t *pay = buf + 12;
        int payLen = 0;

        if (par_.codec.native) {
            const bool ulaw = (par_.txPt == 0);
            for (int i = 0; i < pktSamples_; ++i) pay[i] = ulaw ? lin2ulaw(pcm[i]) : lin2alaw(pcm[i]);
            payLen = pktSamples_;
        } else if (codec_) {
            for (int f = 0; f < par_.codec.framesPerPkt; ++f) {
                pjmedia_frame in, out;
                pj_bzero(&in, sizeof(in));
                pj_bzero(&out, sizeof(out));
                in.type = PJMEDIA_FRAME_TYPE_AUDIO;
                in.buf = const_cast<std::int16_t *>(pcm + f * frameSamples_);
                in.size = pj_size_t(frameSamples_) * 2;
                out.buf = pay + payLen;
                out.size = pj_size_t(1500 - payLen);
                const pj_status_t st = codec_->op->encode(codec_, &in, unsigned(1500 - payLen), &out);
                if (st != PJ_SUCCESS || out.type != PJMEDIA_FRAME_TYPE_AUDIO) { payLen = 0; break; }
                payLen += int(out.size);
            }
        }
        if (payLen > 0) {
            sendRtp(buf, payLen, par_.txPt, txFirst_, ts_);
            txFirst_ = false;
        }
        ts_ += tsStep_;
    }

    // Fyller i RTP-huvudet framför nyttolasten (buf+12), skyddar och skickar.
    void sendRtp(std::uint8_t *buf, int payLen, int pt, bool marker, std::uint32_t ts)
    {
        buf[0] = 0x80;
        buf[1] = std::uint8_t((marker ? 0x80 : 0) | (pt & 0x7F));
        buf[2] = std::uint8_t(seq_ >> 8);   buf[3] = std::uint8_t(seq_);
        buf[4] = std::uint8_t(ts >> 24);    buf[5] = std::uint8_t(ts >> 16);
        buf[6] = std::uint8_t(ts >> 8);     buf[7] = std::uint8_t(ts);
        buf[8] = std::uint8_t(ssrc_ >> 24); buf[9] = std::uint8_t(ssrc_ >> 16);
        buf[10] = std::uint8_t(ssrc_ >> 8); buf[11] = std::uint8_t(ssrc_);
        ++seq_;
        int len = 12 + payLen;
        if (txSrtp_.active() && !txSrtp_.protect(buf, len)) {
            if (errLogged_ < 5) { ++errLogged_; say(QStringLiteral("SRTP: kunde inte kryptera ljudpaket")); }
            return;
        }
        pj_ssize_t sent = len;
        const pj_status_t st = pj_sock_sendto(sock_, buf, &sent, 0, &remote_, sizeof(pj_sockaddr_in));
        if (txLogged_ < 1) { ++txLogged_; say(QStringLiteral("Ljud: skickade första RTP-paketet")); }
        if (st != PJ_SUCCESS && errLogged_ < 5) {
            ++errLogged_;
            say(QStringLiteral("Ljud: sändningsfel: %1").arg(pjErrStr(st)));
        }
    }

    // DTMF-händelser (RFC 4733). Returnerar true om detta tick användes för DTMF.
    struct DtmfEvent {
        bool active = false;
        int event = 0;
        std::uint32_t startTs = 0;
        std::uint32_t dur = 0;
        bool first = true;
        int endCount = 0;
    };
    bool serviceDtmf()
    {
        if (par_.dtmfTxPt < 0) return false;
        std::lock_guard<std::mutex> lk(dtmfMtx_);
        if (!ev_.active) {
            if (dtmfQ_.empty()) return false;
            ev_ = DtmfEvent();
            ev_.active = true;
            ev_.event = dtmfQ_.front();
            dtmfQ_.pop_front();
            ev_.startTs = ts_;
        }
        const std::uint32_t maxDur = std::uint32_t(par_.codec.rtpClock / 10);   // ca 100 ms
        bool end = false;
        if (ev_.dur < maxDur) ev_.dur += tsStep_;
        else end = true;

        std::uint8_t buf[12 + 4 + Srtp::kMaxTrailer];
        std::uint8_t *p = buf + 12;
        const std::uint32_t d = ev_.dur > 0xFFFF ? 0xFFFF : ev_.dur;
        p[0] = std::uint8_t(ev_.event);
        p[1] = std::uint8_t((end ? 0x80 : 0) | 10);          // E-bit, volym 10 (-10 dBm0)
        p[2] = std::uint8_t(d >> 8);
        p[3] = std::uint8_t(d);
        sendRtp(buf, 4, par_.dtmfTxPt, ev_.first, ev_.startTs);
        ev_.first = false;
        if (end && ++ev_.endCount >= 3) ev_.active = false;
        return true;
    }

    void silenceLoop()
    {
        pjEnsureThread();
        std::vector<std::int16_t> zeros(size_t(pcmClock_ / 50), 0);
        auto next = std::chrono::steady_clock::now();
        while (running_) {
            next += std::chrono::milliseconds(20);
            onCapture(zeros.data(), int(zeros.size()));
            std::this_thread::sleep_until(next);
        }
    }

    // ---- uppspelning -------------------------------------------------------------------
    static pj_status_t playCb(void *ud, pjmedia_frame *f)
    {
        auto *self = static_cast<AudioStream *>(ud);
        if (f->buf) self->fillPlayback(static_cast<std::int16_t *>(f->buf), int(f->size / 2));
        f->type = PJMEDIA_FRAME_TYPE_AUDIO;
        return PJ_SUCCESS;
    }

    void fillPlayback(std::int16_t *out, int n)
    {
        std::lock_guard<std::mutex> lk(jbMtx_);
        if (!primed_) {
            if (int(jb_.size()) >= pcmClock_ / 25) primed_ = true;       // 40 ms förbuffring
            else { std::memset(out, 0, size_t(n) * 2); return; }
        }
        const int avail = int(jb_.size());
        const int take = avail < n ? avail : n;
        for (int i = 0; i < take; ++i) { out[i] = jb_.front(); jb_.pop_front(); }
        if (take < n) {
            std::memset(out + take, 0, size_t(n - take) * 2);
            primed_ = false;                                               // underflöde: buffra om
        }
    }

    void pushPcm(const std::int16_t *s, int n)
    {
        std::lock_guard<std::mutex> lk(jbMtx_);
        for (int i = 0; i < n; ++i) jb_.push_back(s[i]);
        const size_t cap = size_t(pcmClock_) * 2 / 5;                      // max 400 ms
        while (jb_.size() > cap) jb_.pop_front();
    }

    // ---- mottagning ------------------------------------------------------------------------
    void rxLoop()
    {
        pjEnsureThread();
        std::uint8_t buf[2048 + Srtp::kMaxTrailer];
        while (running_) {
            pj_fd_set_t fds;
            PJ_FD_ZERO(&fds);
            PJ_FD_SET(sock_, &fds);
            pj_time_val tv = {0, 100};
            if (pj_sock_select(int(sock_) + 1, &fds, nullptr, nullptr, &tv) <= 0) continue;

            pj_ssize_t rl = 2048;
            pj_sockaddr from;
            int fromLen = sizeof(from);
            if (pj_sock_recvfrom(sock_, buf, &rl, 0, &from, &fromLen) != PJ_SUCCESS) continue;
            int len = int(rl);
            if (len <= 12 || (buf[0] >> 6) != 2) continue;

            if (rxSrtp_.active() && !rxSrtp_.unprotect(buf, len)) {
                if (authLogged_ < 3) { ++authLogged_; say(QStringLiteral("SRTP: ogiltigt ljudpaket kastades (fel nyckel eller replay)")); }
                continue;
            }

            int off = 12 + 4 * (buf[0] & 0x0F);
            if (buf[0] & 0x10) {
                if (off + 4 > len) continue;
                off += 4 + 4 * ((buf[off + 2] << 8) | buf[off + 3]);
            }
            int end = len;
            if (buf[0] & 0x20) end -= buf[len - 1];
            if (off >= end) continue;
            const int pt = buf[1] & 0x7F;

            if (par_.dtmfRxPt >= 0 && pt == par_.dtmfRxPt) { handleDtmf(buf + off, end - off); continue; }

            const bool nat = par_.codec.native;
            if (!(nat ? (pt == 0 || pt == 8) : pt == par_.rxPt)) continue;   // okänd payload (t.ex. komfortbrus)

            if (rxLogged_ < 1) {
                ++rxLogged_;
                char fb[64];
                pj_sockaddr_print(&from, fb, sizeof(fb), 3);
                say(QStringLiteral("Ljud: första RTP-paketet mottaget (pt=%1) från %2").arg(pt).arg(QString::fromLatin1(fb)));
            }

            if (nat) {
                std::int16_t pcm[1500];
                const int n = std::min(end - off, 1500);
                for (int i = 0; i < n; ++i) pcm[i] = (pt == 0) ? ulaw2lin(buf[off + i]) : alaw2lin(buf[off + i]);
                pushPcm(pcm, n);
            } else if (codec_) {
                decodePayload(buf + off, end - off);
            }
        }
    }

    void decodePayload(std::uint8_t *data, int size)
    {
        pjmedia_frame frames[16];
        unsigned cnt = 16;
        pj_timestamp ts;
        ts.u64 = 0;
        if (codec_->op->parse(codec_, data, pj_size_t(size), &ts, &cnt, frames) != PJ_SUCCESS) return;
        std::int16_t pcm[8192];
        for (unsigned i = 0; i < cnt; ++i) {
            pjmedia_frame out;
            pj_bzero(&out, sizeof(out));
            out.buf = pcm;
            out.size = sizeof(pcm);
            if (codec_->op->decode(codec_, &frames[i], sizeof(pcm), &out) == PJ_SUCCESS &&
                out.type == PJMEDIA_FRAME_TYPE_AUDIO && out.size >= 2)
                pushPcm(pcm, int(out.size / 2));
        }
    }

    // RFC 4733: varje siffra rapporteras en gång, vid slutpaketet (sänds tre gånger).
    void handleDtmf(const std::uint8_t *p, int n)
    {
        if (n < 4 || !(p[1] & 0x80)) return;
        const int ev = p[0];
        if (ev < 0 || ev > 15 || !dtmfIn) return;
        const auto now = std::chrono::steady_clock::now();
        const bool repeat = (ev == lastDtmfEv_) && (now - lastDtmfAt_ < std::chrono::milliseconds(250));
        lastDtmfEv_ = ev;
        lastDtmfAt_ = now;
        if (repeat) return;
        static const char *map = "0123456789*#ABCD";
        dtmfIn(QString(QChar(map[ev])));
    }

    pjmedia_endpt *endpt_ = nullptr;
    pjmedia_codec_mgr *mgr_ = nullptr;
    pjmedia_codec *codec_ = nullptr;
    pj_pool_t *cpool_ = nullptr;

    pj_sock_t sock_ = PJ_INVALID_SOCKET;
    QString host_;
    int port_ = 0;
    QString stunIp_;
    int stunPort_ = 0;
    pj_sockaddr remote_{};
    std::thread rx_, silence_;
    std::atomic<bool> running_{false};
    pjmedia_aud_stream *aud_ = nullptr;

    Params par_;
    int pcmClock_ = 8000;
    int frameSamples_ = 160;
    int pktSamples_ = 160;
    std::uint32_t tsStep_ = 160;

    bool txFirst_ = true;
    std::uint16_t seq_ = 0;
    std::uint32_t ts_ = 0;
    std::uint32_t ssrc_ = 0;
    std::vector<std::int16_t> txAcc_;
    Srtp::Session txSrtp_, rxSrtp_;

    std::mutex dtmfMtx_;
    std::deque<int> dtmfQ_;
    DtmfEvent ev_;
    int lastDtmfEv_ = -1;
    std::chrono::steady_clock::time_point lastDtmfAt_{};

    std::mutex jbMtx_;
    std::deque<std::int16_t> jb_;
    bool primed_ = false;

    int txLogged_ = 0, rxLogged_ = 0, errLogged_ = 0, authLogged_ = 0;
};
