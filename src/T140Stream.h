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
#include <pjmedia.h>
#include "Srtp.h"
#include <QObject>
#include <QByteArray>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

// Realtidstext enligt RFC 4103 (RTP-payload för T.140) över en egen UDP-socket (valfritt SRTP).
// - Sändning: text buffras och skickas högst var 300:e ms, med RED-redundans (RFC 2198)
//   på två generationer när motparten stöder "red".
// - Mottagning: förlorade paket ersätts via redundans, annars infogas U+FFFD.
class T140Stream : public QObject {
    Q_OBJECT
public:
    explicit T140Stream(QObject *parent = nullptr);
    ~T140Stream() override;

    bool open(pjmedia_endpt *endpt, int basePort, const QString &stunServer = QString());
    void close();                                    // stänger transporten
    QString localHost() const { return host_; }
    void setLocalHost(const QString &h) { host_ = h; }   // adress som annonseras i SDP
    int localPort() const { return port_; }
    QString stunIp() const { return stunIp_; }       // publik adress enligt STUN (tom = ingen)
    int stunPort() const { return stunPort_; }
    void setSrtp(const Srtp::Keys &k) { srtpKeys_ = k; }   // anropas före start()

    // Startar sändning/mottagning. Payload-typer från SDP (-1 = saknas).
    bool start(const QString &remoteHost, int remotePort,
               int txT140, int txRed, int rxT140, int rxRed);
    void stop();
    bool isActive() const { return active_; }

    void sendText(const QString &text);              // trådsäker

signals:
    void textReceived(const QString &text);
    void log(const QString &text);

private:
    struct Block { quint32 ts; QByteArray data; };

    void rxLoop();
    void handleRtp(const quint8 *p, int size);
    void deliver(const QByteArray &utf8);
    void dropLog(const char *why);
    int rawLogged_ = 0;
    int dropLogged_ = 0;
    void flusherLoop();
    void flushOnce();

    pj_sock_t sock_ = PJ_INVALID_SOCKET;
    std::thread rx_;
    pj_sockaddr remote_{};
    QString host_;
    int port_ = 0;
    QString stunIp_;
    int stunPort_ = 0;
    Srtp::Keys srtpKeys_;
    Srtp::Session srtpTx_, srtpRx_;
    bool srtpOn_ = false;

    std::atomic<bool> active_{false};
    bool useRed_ = false;
    int txT140_ = -1, txRed_ = -1, rxT140_ = -1, rxRed_ = -1;

    // sändsidan
    std::mutex mtx_;
    std::condition_variable cv_;
    std::thread flusher_;
    bool running_ = false;
    bool kick_ = false;
    QByteArray pending_;
    std::deque<Block> history_;
    bool bomSent_ = false;
    bool burstStart_ = true;
    int idleSends_ = 2;
    int idleLimit_ = 2;
    quint16 seq_ = 0;
    quint32 ssrc_ = 0;
    quint32 ts0_ = 0;
    qint64 t0Ms_ = 0;
    qint64 lastSendMs_ = 0;

    int txLogged_ = 0;
    int rxLogged_ = 0;

    // mottagarsidan
    bool haveLast_ = false;
    quint16 lastSeq_ = 0;
};
