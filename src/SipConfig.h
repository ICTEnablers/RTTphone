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
#include <QSettings>
#include <QString>
#include <QStringList>

struct SipConfig {
    enum Transport { Udp = 0, Tcp = 1, Tls = 2 };
    enum SrtpMode  { SrtpOff = 0, SrtpOptional = 1, SrtpRequired = 2 };

    QString displayName;
    QString user;
    QString password;   // OBS: lagras i klartext i QSettings (registret)
    QString domain;     // registrar/domän
    QString proxy;      // valfri utgående proxy
    QString advertiseIp; // valfri: lokal IP som annonseras i SIP/SDP (tom = automatiskt)
    int  sipPort   = 5060;
    int  rtpPort   = 4000;
    int  audioIn   = -1;
    int  audioOut  = -1;
    bool text      = true;
    bool autoRegister = true;

    // Nätverk och säkerhet
    int  transport = Udp;          // SIP-transport
    bool tlsVerify = true;         // verifiera serverns certifikat
    QString tlsCaFile;             // CA-fil (PEM); tom = systemets certifikatlager
    QString tlsCertFile;           // valfritt klientcertifikat / servercertifikat för inkommande TLS
    QString tlsKeyFile;
    int  srtp = SrtpOff;           // SRTP för ljud och text (SDES)
    QString stunServer;            // värdnamn[:port]; tom = ingen STUN

    // Ljudcodecs i prioritetsordning (id enligt PJMEDIA, t.ex. "PCMU/8000/1")
    QStringList codecs = { QStringLiteral("PCMU/8000/1"), QStringLiteral("PCMA/8000/1") };

    bool valid() const { return !user.isEmpty() && !domain.isEmpty(); }

    static SipConfig load()
    {
        QSettings s;
        SipConfig c;
        c.displayName  = s.value("displayName").toString();
        c.user         = s.value("user").toString();
        c.password     = s.value("password").toString();
        c.domain       = s.value("domain").toString();
        c.proxy        = s.value("proxy").toString();
        c.advertiseIp  = s.value("advertiseIp").toString();
        c.sipPort      = s.value("sipPort", 5060).toInt();
        c.rtpPort      = s.value("rtpPort", 4000).toInt();
        c.audioIn      = s.value("audioIn", -1).toInt();
        c.audioOut     = s.value("audioOut", -1).toInt();
        c.text         = s.value("text", true).toBool();
        c.autoRegister = s.value("autoRegister", true).toBool();
        c.transport    = s.value("transport", Udp).toInt();
        c.tlsVerify    = s.value("tlsVerify", true).toBool();
        c.tlsCaFile    = s.value("tlsCaFile").toString();
        c.tlsCertFile  = s.value("tlsCertFile").toString();
        c.tlsKeyFile   = s.value("tlsKeyFile").toString();
        c.srtp         = s.value("srtp", SrtpOff).toInt();
        c.stunServer   = s.value("stunServer").toString();
        if (s.contains("codecs")) c.codecs = s.value("codecs").toStringList();
        return c;
    }

    void save() const
    {
        QSettings s;
        s.setValue("displayName", displayName);
        s.setValue("user", user);
        s.setValue("password", password);
        s.setValue("domain", domain);
        s.setValue("proxy", proxy);
        s.setValue("advertiseIp", advertiseIp);
        s.setValue("sipPort", sipPort);
        s.setValue("rtpPort", rtpPort);
        s.setValue("audioIn", audioIn);
        s.setValue("audioOut", audioOut);
        s.setValue("text", text);
        s.setValue("autoRegister", autoRegister);
        s.setValue("transport", transport);
        s.setValue("tlsVerify", tlsVerify);
        s.setValue("tlsCaFile", tlsCaFile);
        s.setValue("tlsCertFile", tlsCertFile);
        s.setValue("tlsKeyFile", tlsKeyFile);
        s.setValue("srtp", srtp);
        s.setValue("stunServer", stunServer);
        s.setValue("codecs", codecs);
    }
};
