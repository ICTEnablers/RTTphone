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
// SRTP (RFC 3711) med nyckelutbyte via SDP (SDES, RFC 4568), ovanpå libsrtp som
// följer med pjproject (third_party/srtp). Kompileras bara om PJMEDIA_HAS_SRTP=1.
#include <pjmedia.h>
#include <QByteArray>
#include <QList>
#include <QRandomGenerator>
#include <QString>
#include <cstring>

#ifndef RTTPHONE_HAS_SRTP
#  if defined(PJMEDIA_HAS_SRTP) && PJMEDIA_HAS_SRTP
#    define RTTPHONE_HAS_SRTP 1
#  else
#    define RTTPHONE_HAS_SRTP 0
#  endif
#endif

#if RTTPHONE_HAS_SRTP
#  include <srtp.h>
#endif

namespace Srtp {

enum Suite { None = 0, AesCm128Sha1_80 = 1, AesCm128Sha1_32 = 2 };

inline const char *suiteName(int s)
{
    return s == AesCm128Sha1_80 ? "AES_CM_128_HMAC_SHA1_80"
         : s == AesCm128Sha1_32 ? "AES_CM_128_HMAC_SHA1_32" : "";
}
inline int suiteFromName(const QString &n)
{
    if (n.compare(QLatin1String("AES_CM_128_HMAC_SHA1_80"), Qt::CaseInsensitive) == 0) return AesCm128Sha1_80;
    if (n.compare(QLatin1String("AES_CM_128_HMAC_SHA1_32"), Qt::CaseInsensitive) == 0) return AesCm128Sha1_32;
    return None;
}

constexpr int kKeySaltLen = 30;     // 16 byte nyckel + 14 byte salt
constexpr int kMaxTrailer = 64;     // utrymme för autentiseringstagg (MKI används inte)

// Slumpmässig nyckel+salt från operativsystemets slumpgenerator.
inline QByteArray randomKey()
{
    QByteArray k(kKeySaltLen, 0);
    QRandomGenerator *g = QRandomGenerator::system();
    for (int i = 0; i < kKeySaltLen; ++i) k[i] = char(g->bounded(256));
    return k;
}

// En SDES-rad ur SDP: "a=crypto:<tag> <suite> inline:<base64>"
struct Crypto {
    int tag = 0;
    int suite = None;
    QByteArray key;           // avkodad nyckel+salt
    bool valid() const { return suite != None && key.size() == kKeySaltLen; }
};

inline QString cryptoValue(int tag, int suite, const QByteArray &key)
{
    return QStringLiteral("%1 %2 inline:%3").arg(tag).arg(QString::fromLatin1(suiteName(suite)),
                                                         QString::fromLatin1(key.toBase64()));
}

inline Crypto parseCrypto(const QString &value)
{
    Crypto c;
    const QStringList p = value.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (p.size() < 3) return c;
    c.tag = p[0].toInt();
    c.suite = suiteFromName(p[1]);
    QString k = p[2];
    if (!k.startsWith(QLatin1String("inline:"), Qt::CaseInsensitive)) return Crypto();
    k = k.mid(7);
    const int bar = k.indexOf(QLatin1Char('|'));          // livslängd / MKI ignoreras
    if (bar >= 0) k = k.left(bar);
    c.key = QByteArray::fromBase64(k.toLatin1());
    if (c.key.size() != kKeySaltLen) return Crypto();
    return c;
}

// En enkelriktad SRTP-session.
class Session {
public:
    Session() = default;
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;
    ~Session() { reset(); }

    bool active() const { return active_; }

#if RTTPHONE_HAS_SRTP
    bool init(const QByteArray &keySalt, int suite, bool outbound)
    {
        reset();
        static const bool libOk = (srtp_init() == srtp_err_status_ok);
        if (!libOk || keySalt.size() != kKeySaltLen) return false;
        key_ = keySalt;
        srtp_policy_t p;
        std::memset(&p, 0, sizeof(p));
        if (suite == AesCm128Sha1_32) srtp_crypto_policy_set_aes_cm_128_hmac_sha1_32(&p.rtp);
        else                          srtp_crypto_policy_set_aes_cm_128_hmac_sha1_80(&p.rtp);
        srtp_crypto_policy_set_aes_cm_128_hmac_sha1_80(&p.rtcp);      // RTCP: alltid 80 bitar
        p.ssrc.type = outbound ? ssrc_any_outbound : ssrc_any_inbound;
        p.key = reinterpret_cast<unsigned char *>(key_.data());
        p.window_size = 128;
        p.allow_repeat_tx = 0;
        p.next = nullptr;
        if (srtp_create(&s_, &p) != srtp_err_status_ok) { s_ = nullptr; return false; }
        active_ = true;
        return true;
    }
    void reset()
    {
        if (s_) { srtp_dealloc(s_); s_ = nullptr; }
        active_ = false;
        key_.fill(0);
        key_.clear();
    }
    // Krypterar RTP-paketet på plats. 'len' är längden inklusive RTP-huvud; bufferten
    // måste ha minst kMaxTrailer byte extra utrymme.
    bool protect(unsigned char *buf, int &len)
    {
        if (!s_) return false;
        int l = len;
        if (srtp_protect(s_, buf, &l) != srtp_err_status_ok) return false;
        len = l;
        return true;
    }
    bool unprotect(unsigned char *buf, int &len)
    {
        if (!s_) return false;
        int l = len;
        if (srtp_unprotect(s_, buf, &l) != srtp_err_status_ok) return false;
        len = l;
        return true;
    }
private:
    srtp_t s_ = nullptr;
#else
    bool init(const QByteArray &, int, bool) { return false; }
    void reset() { active_ = false; }
    bool protect(unsigned char *, int &) { return false; }
    bool unprotect(unsigned char *, int &) { return false; }
private:
#endif
    bool active_ = false;
    QByteArray key_;
};

// Nycklar för ett mediaflöde, utlästa ur förhandlad SDP.
struct Keys {
    bool on = false;
    QByteArray txKey, rxKey;
    int txSuite = None, rxSuite = None;
};

}  // namespace Srtp
