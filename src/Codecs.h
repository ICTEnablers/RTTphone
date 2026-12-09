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
// Ljudcodecs: uppräkning ur PJMEDIA:s codec-hanterare och beskrivning av hur de
// annonseras i SDP. G.711 (PCMU/PCMA) hanteras med egen kod i AudioStream; övriga
// codecs (G.722, GSM, iLBC, Speex, L16 ...) kodas/avkodas via PJMEDIA-codecen.
#include <pjmedia.h>
#include <pjmedia-codec.h>
#include <QList>
#include <QString>
#include <QStringList>

struct CodecDef {
    QString id;              // "NAMN/klockfrekvens/kanaler", t.ex. "PCMU/8000/1"
    QString name;            // "PCMU"
    QString label;           // visningsnamn i inställningarna
    int pt = 0;              // payload-typ (statisk eller dynamisk) enligt PJMEDIA
    int rtpClock = 8000;     // klockfrekvens i RTP/SDP
    int pcmClock = 8000;     // samplingsfrekvens för PCM-sidan (ljudenheten)
    int frameMs = 20;        // codecens ramlängd (ms)
    int framesPerPkt = 1;    // ramar per RTP-paket (≈ 20 ms)
    bool native = false;     // egen G.711-implementation
    QStringList fmtp;        // "namn=värde" till a=fmtp
    pjmedia_codec_info info{};

    int packetMs() const { return frameMs * framesPerPkt; }
};

inline QString codecLabel(const QString &name, int clock)
{
    const QString n = name.toUpper();
    if (n == QLatin1String("PCMU"))  return QStringLiteral("G.711 µ-law (PCMU)");
    if (n == QLatin1String("PCMA"))  return QStringLiteral("G.711 A-law (PCMA)");
    if (n == QLatin1String("G722"))  return QStringLiteral("G.722 (bredband, 16 kHz)");
    if (n == QLatin1String("GSM"))   return QStringLiteral("GSM 06.10");
    if (n == QLatin1String("ILBC"))  return QStringLiteral("iLBC");
    if (n == QLatin1String("SPEEX")) return QStringLiteral("Speex %1 kHz").arg(clock / 1000);
    if (n == QLatin1String("L16"))   return QStringLiteral("L16 okomprimerad (%1 kHz)").arg(clock / 1000);
    if (n == QLatin1String("G7221")) return QStringLiteral("G.722.1 (%1 kHz)").arg(clock / 1000);
    return QStringLiteral("%1/%2").arg(name).arg(clock);
}

// Listar alla ljudcodecs som är registrerade i mediamotorn (mono, högst 48 kHz).
inline QList<CodecDef> enumerateCodecs(pjmedia_endpt *ep)
{
    QList<CodecDef> out;
    if (!ep) return out;
    pjmedia_codec_mgr *mgr = pjmedia_endpt_get_codec_mgr(ep);
    unsigned cnt = 64;
    pjmedia_codec_info infos[64];
    unsigned prio[64];
    if (pjmedia_codec_mgr_enum_codecs(mgr, &cnt, infos, prio) != PJ_SUCCESS) return out;

    for (unsigned i = 0; i < cnt; ++i) {
        const pjmedia_codec_info &ci = infos[i];
        if (ci.type != PJMEDIA_TYPE_AUDIO || ci.channel_cnt != 1 || ci.clock_rate > 48000) continue;
        const QString name = QString::fromLatin1(ci.encoding_name.ptr, int(ci.encoding_name.slen));
        if (name.compare(QLatin1String("telephone-event"), Qt::CaseInsensitive) == 0 ||
            name.compare(QLatin1String("CN"), Qt::CaseInsensitive) == 0) continue;

        CodecDef d;
        char idbuf[64];
        pjmedia_codec_info_to_id(&ci, idbuf, sizeof(idbuf));
        d.id = QString::fromLatin1(idbuf);
        d.name = name;
        d.info = ci;
        d.pt = int(ci.pt);
        d.pcmClock = int(ci.clock_rate);
        // G.722 räknar RTP-klockan med 8000 Hz trots 16 kHz ljud (RFC 3551)
        d.rtpClock = (ci.pt == PJMEDIA_RTP_PT_G722 || name.compare(QLatin1String("G722"), Qt::CaseInsensitive) == 0)
                     ? 8000 : int(ci.clock_rate);
        d.native = (d.id == QLatin1String("PCMU/8000/1") || d.id == QLatin1String("PCMA/8000/1"));
        d.label = codecLabel(name, int(ci.clock_rate));

        pjmedia_codec_param prm;
        pj_bzero(&prm, sizeof(prm));
        if (pjmedia_codec_mgr_get_default_param(mgr, &ci, &prm) == PJ_SUCCESS) {
            if (prm.info.clock_rate) d.pcmClock = int(prm.info.clock_rate);
            d.frameMs = prm.info.frm_ptime ? int(prm.info.frm_ptime) : 20;
            for (unsigned k = 0; k < prm.setting.dec_fmtp.cnt; ++k) {
                const auto &f = prm.setting.dec_fmtp.param[k];
                const QString n = QString::fromLatin1(f.name.ptr, int(f.name.slen));
                const QString v = QString::fromLatin1(f.val.ptr, int(f.val.slen));
                d.fmtp << (v.isEmpty() ? n : n + QLatin1Char('=') + v);
            }
        }
        if (d.native) d.frameMs = 20;                  // egen implementation: 20 ms
        d.framesPerPkt = d.frameMs >= 20 ? 1 : (20 + d.frameMs / 2) / d.frameMs;
        if (d.framesPerPkt < 1) d.framesPerPkt = 1;
        out << d;
    }
    return out;
}

// Väljer ut och ordnar de codecs som ska användas: i den ordning användaren valt.
inline QList<CodecDef> selectCodecs(const QList<CodecDef> &all, const QStringList &enabled)
{
    QList<CodecDef> sel;
    for (const QString &id : enabled)
        for (const CodecDef &d : all)
            if (d.id.compare(id, Qt::CaseInsensitive) == 0) { sel << d; break; }
    if (sel.isEmpty()) {                               // reserv: G.711
        for (const char *id : {"PCMU/8000/1", "PCMA/8000/1"})
            for (const CodecDef &d : all)
                if (d.id == QLatin1String(id)) { sel << d; break; }
    }
    return sel;
}
