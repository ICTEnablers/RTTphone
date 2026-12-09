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
#include <pjsip.h>
#include <pjsip_ua.h>
#include <pjmedia.h>
#include <pjmedia-codec.h>
#include <pjlib-util.h>
#include <pjlib.h>

#include <QList>
#include <QObject>
#include <QString>
#include <atomic>
#include <mutex>
#include <thread>

#include "AudioStream.h"
#include "Codecs.h"
#include "SipConfig.h"
#include "T140Stream.h"

struct AudioDevice {
    int id;
    QString name;
    bool input;
    bool output;
};

// SIP-användaragent byggd direkt på PJSIP (signalering) och PJMEDIA (G.711-ljud).
// Realtidstext (T.140) hanteras av T140Stream. Alla signaler kan sändas från
// PJ-trådar; Qt köar dem automatiskt till mottagarens tråd.
class SipEngine : public QObject {
    Q_OBJECT
public:
    enum CallState { Idle, Calling, Incoming, Early, Connected };
    Q_ENUM(CallState)

    explicit SipEngine(QObject *parent = nullptr);
    ~SipEngine() override;

    bool start(const SipConfig &cfg, QString *err);
    void stop();
    void setConfig(const SipConfig &cfg);          // SIP-/RTP-port gäller först vid omstart
    QList<AudioDevice> audioDevices() const;
    QList<CodecDef> codecs() const { return allCodecs_; }   // alla codecs i mediamotorn (efter start)
    static bool hasTls();                           // TLS inbyggt i pjproject-bygget?
    static bool hasSrtp();                          // SRTP inbyggt i pjproject-bygget?

    void registerAccount();
    void unregisterAccount();

    void call(const QString &target);
    void answer();
    void hangup();                                  // lägg på / avvisa / avbryt
    void sendText(const QString &text);
    void sendDtmf(char digit);                      // 0-9, *, #, A-D

    // --- interna callbacks (anropas från PJ-trådar) ---
    pj_bool_t onRxRequest(pjsip_rx_data *rdata);
    void onInvState(pjsip_inv_session *inv);
    void onMediaUpdate(pjsip_inv_session *inv, pj_status_t status);
    void onRegState(pjsip_regc_cbparam *param);

signals:
    void registrationChanged(bool registered, const QString &text);
    void callStateChanged(int state, const QString &text);
    void incomingCall(const QString &from);
    void textReceived(const QString &text);
    void textReady(bool available);
    void logMessage(const QString &text);
    void callInfo(const QString &text);              // t.ex. "TLS · SRTP · PCMU/8000"
    void dtmfReceived(const QString &digit);

private:
    bool prepareTransports(const QString &peerHost);
    QString ifaceFor(const QString &dest) const;
    QString chooseMediaIp(const QString &peerHost) const;
    void closeTransports();
    void stopStreams();
    void cleanupCall();
    pjmedia_sdp_session *buildLocalSdp(pj_pool_t *pool, const pjmedia_sdp_session *offer);
    bool startAudio(const pjmedia_sdp_session *loc, const pjmedia_sdp_session *rem, int idx, QString *info);
    bool startText(const pjmedia_sdp_session *loc, const pjmedia_sdp_session *rem, int idx, QString *info);
    int contactPort() const;
    QString contactFor(const QString &peerHost) const;
    bool startSipTransports(QString *err);
    QString transportParam() const;
    QString localIp() const;
    QString localUri() const;
    QString contactUri(const QString &ip = QString()) const;
    QString mediaIp_;
    QString audioAdvIp_, textAdvIp_;                // annonserad adress (STUN eller lokal)
    int audioAdvPort_ = 0, textAdvPort_ = 0;
    QString sipPubIp_;                              // SIP-adress enligt STUN (tom = ingen)
    int sipPubPort_ = 0;
    QByteArray sipPubIpBytes_;
    QList<CodecDef> allCodecs_, selCodecs_;
    QString normalizeTarget(const QString &t) const;
    pjsip_inv_session *currentInv();
    void logPjError(const char *what, pj_status_t st);

    SipConfig cfg_;
    pj_caching_pool cp_{};
    bool cpInit_ = false;
    pj_pool_t *pool_ = nullptr;
    pjsip_endpoint *endpt_ = nullptr;
    pjmedia_endpt *medEndpt_ = nullptr;
    pjsip_regc *regc_ = nullptr;
    bool started_ = false;

    std::thread worker_;
    std::atomic<bool> running_{false};

    std::mutex mtx_;
    pjsip_inv_session *inv_ = nullptr;
    bool incoming_ = false;

    AudioStream *audio_ = nullptr;
    T140Stream *text_ = nullptr;
};
