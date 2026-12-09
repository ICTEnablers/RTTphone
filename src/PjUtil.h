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
#include <pjlib.h>
#include <pjlib-util.h>
#include <cstdio>
#include <QByteArray>
#include <QString>

// Pool-fabriken (sätts av SipEngine vid start); behövs av STUN-anrop m.m.
inline pj_pool_factory *g_pjFactory = nullptr;

// Sätts om STUN-servern inte svarar, så att inte varje samtal fördröjs av nya försök.
// Nollställs när motorn startas om.
inline bool g_stunBroken = false;

// Registrerar anropande tråd (Qt-tråd, std::thread) hos PJLIB. Måste anropas
// innan någon PJSIP/PJMEDIA-funktion används från en tråd som PJ inte skapat.
inline void pjEnsureThread()
{
    if (!pj_thread_is_registered()) {
        static thread_local pj_thread_desc desc;
        static thread_local pj_thread_t *th = nullptr;
        pj_thread_register("qt", desc, &th);
    }
}

// Liten hjälpare: QString -> pj_str_t med ägd lagring.
struct PjStr {
    QByteArray b;
    pj_str_t s;
    explicit PjStr(const QString &q) : b(q.toUtf8()) { s.ptr = b.data(); s.slen = b.size(); }
    PjStr(const PjStr &) = delete;
    PjStr &operator=(const PjStr &) = delete;
};

inline QString pjErrStr(pj_status_t st)
{
    char b[160];
    pj_strerror(st, b, sizeof(b));
    return QString::fromLocal8Bit(b);
}

// ---------------------------------------------------------------------------
// Adresshjälpare
// ---------------------------------------------------------------------------

// Är värden (IPv4-adress eller värdnamn) en lokal adress (loopback / privat nät)?
// Används för att avgöra om en STUN-adress alls ska annonseras.
inline bool isLanAddress(const QString &host)
{
    QString ip = host.trimmed();
    const QString low = ip.toLower();
    if (low == QLatin1String("localhost")) return true;
    unsigned a = 0, b = 0, c = 0, d = 0;
    bool literal = (sscanf(low.toLatin1().constData(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4)
                   && low.count(QLatin1Char('.')) == 3;
    if (!literal) {                       // värdnamn: slå upp
        pjEnsureThread();
        PjStr h(ip);
        pj_sockaddr_in sa;
        if (pj_sockaddr_in_init(&sa, &h.s, 0) != PJ_SUCCESS) return false;
        const unsigned long v = pj_ntohl(sa.sin_addr.s_addr);
        a = (v >> 24) & 255; b = (v >> 16) & 255;
    }
    if (a == 10 || a == 127) return true;
    if (a == 172 && b >= 16 && b <= 31) return true;
    if (a == 192 && b == 168) return true;
    if (a == 169 && b == 254) return true;
    return false;
}

// ---------------------------------------------------------------------------
// STUN: tar reda på socketens publika adress (RFC 5389 bindningsförfrågan).
// Anropas innan någon annan tråd läser från socketen.
// ---------------------------------------------------------------------------
struct StunResult {
    bool ok = false;
    QString ip;
    int port = 0;
    QString error;
};

inline StunResult stunMap(pj_sock_t sock, const QString &server)
{
    StunResult r;
    QString host = server.trimmed();
    int port = 3478;
    const int colon = host.lastIndexOf(QLatin1Char(':'));
    if (colon > 0) {
        port = host.mid(colon + 1).toInt();
        host = host.left(colon);
        if (port <= 0) port = 3478;
    }
    if (host.isEmpty() || !g_pjFactory) { r.error = QStringLiteral("ingen STUN-server angiven"); return r; }

    pjEnsureThread();
    PjStr h(host);
    pjstun_setting opt;
    pj_bzero(&opt, sizeof(opt));
    opt.use_stun2 = PJ_TRUE;
    opt.af = pj_AF_INET();
    opt.srv1 = h.s;  opt.port1 = port;
    opt.srv2 = h.s;  opt.port2 = port;

    pj_sockaddr_in mapped;
    pj_bzero(&mapped, sizeof(mapped));
    const pj_status_t st = pjstun_get_mapped_addr2(g_pjFactory, &opt, 1, &sock, &mapped);
    if (st != PJ_SUCCESS) { r.error = pjErrStr(st); return r; }

    char buf[64];
    pj_sockaddr_print(&mapped, buf, sizeof(buf), 0);
    r.ip = QString::fromLatin1(buf);
    r.port = pj_ntohs(mapped.sin_port);
    r.ok = r.port > 0 && !r.ip.isEmpty();
    return r;
}
