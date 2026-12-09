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

#include "SipEngine.h"
#include "PjUtil.h"
#include "Srtp.h"

#include <QThread>
#include <QDebug>
#include <QDir>
#include <QRegularExpression>
#include <cstdio>
#include <algorithm>
#include <cstring>

static SipEngine *g_self = nullptr;
static std::FILE *g_logFile = nullptr;

static void pjLogFunc(int, const char *data, int len)
{
    if (g_logFile) { std::fwrite(data, 1, size_t(len), g_logFile); std::fflush(g_logFile); }
}

// ----------------------------------------------------------------------------
// C-callbacks
// ----------------------------------------------------------------------------
static pj_bool_t cbRxRequest(pjsip_rx_data *rdata) { return g_self ? g_self->onRxRequest(rdata) : PJ_FALSE; }
static void cbInvState(pjsip_inv_session *inv, pjsip_event *) { if (g_self) g_self->onInvState(inv); }
static void cbNewSession(pjsip_inv_session *, pjsip_event *) {}
static void cbMediaUpdate(pjsip_inv_session *inv, pj_status_t st) { if (g_self) g_self->onMediaUpdate(inv, st); }
static void cbRegc(pjsip_regc_cbparam *p) { if (g_self) g_self->onRegState(p); }

static pjsip_module g_mod = {
    nullptr, nullptr,
    { const_cast<char *>("mod-rttphone"), 12 },
    -1, PJSIP_MOD_PRIORITY_APPLICATION,
    nullptr, nullptr, nullptr, nullptr,
    &cbRxRequest, nullptr, nullptr, nullptr, nullptr
};

static pj_str_t cstr(const char *s) { return pj_str(const_cast<char *>(s)); }

static pj_str_t dupStr(pj_pool_t *pool, const char *s)
{
    pj_str_t r;
    pj_strdup2(pool, &r, s);
    return r;
}

// ----------------------------------------------------------------------------
SipEngine::SipEngine(QObject *parent) : QObject(parent)
{
    text_ = new T140Stream(this);
    connect(text_, &T140Stream::textReceived, this, &SipEngine::textReceived);
    connect(text_, &T140Stream::log, this, &SipEngine::logMessage);
    audio_ = new AudioStream;
    audio_->log = [this](const QString &s) { emit logMessage(s); };
    audio_->dtmfIn = [this](const QString &d) { emit dtmfReceived(d); };
}

SipEngine::~SipEngine()
{
    stop();
    delete audio_;
    audio_ = nullptr;
}

void SipEngine::logPjError(const char *what, pj_status_t st)
{
    char buf[160];
    pj_strerror(st, buf, sizeof(buf));
    emit logMessage(QStringLiteral("%1 misslyckades: %2").arg(QString::fromLatin1(what), QString::fromLocal8Bit(buf)));
}

bool SipEngine::start(const SipConfig &cfg, QString *err)
{
    cfg_ = cfg;
    g_self = this;
    pj_status_t st;

    st = pj_init();
    if (st != PJ_SUCCESS) { if (err) *err = "pj_init"; return false; }
    {   // SIP-logg (alla skickade/mottagna meddelanden) till %TEMP%\rttphone-pjsip.log
        const QByteArray path = QDir::temp().filePath("rttphone-pjsip.log").toLocal8Bit();
        g_logFile = std::fopen(path.constData(), "w");
        pj_log_set_level(5);
        pj_log_set_log_func(&pjLogFunc);
        emit logMessage(QStringLiteral("SIP-logg: %1").arg(QDir::toNativeSeparators(QDir::temp().filePath("rttphone-pjsip.log"))));
    }
    pjEnsureThread();
    pjlib_util_init();
    pj_caching_pool_init(&cp_, nullptr, 0);
    cpInit_ = true;
    g_pjFactory = &cp_.factory;
    g_stunBroken = false;
    pool_ = pj_pool_create(&cp_.factory, "rttphone", 4000, 4000, nullptr);

    st = pjsip_endpt_create(&cp_.factory, "rttphone", &endpt_);
    if (st != PJ_SUCCESS) { if (err) *err = "pjsip_endpt_create"; return false; }

    {
        QString terr;
        if (!startSipTransports(&terr)) { if (err) *err = terr; return false; }
    }

    pjsip_tsx_layer_init_module(endpt_);
    pjsip_ua_init_module(endpt_, nullptr);
    pjsip_100rel_init_module(endpt_);

    pjsip_inv_callback inv_cb;
    pj_bzero(&inv_cb, sizeof(inv_cb));
    inv_cb.on_state_changed = &cbInvState;
    inv_cb.on_new_session = &cbNewSession;
    inv_cb.on_media_update = &cbMediaUpdate;
    st = pjsip_inv_usage_init(endpt_, &inv_cb);
    if (st != PJ_SUCCESS) { if (err) *err = "pjsip_inv_usage_init"; return false; }
    pjsip_endpt_register_module(endpt_, &g_mod);

    st = pjmedia_endpt_create(&cp_.factory, pjsip_endpt_get_ioqueue(endpt_), 0, &medEndpt_);
    if (st != PJ_SUCCESS) { if (err) *err = "pjmedia_endpt_create"; return false; }
    st = pjmedia_aud_subsys_init(&cp_.factory);
    if (st != PJ_SUCCESS) { if (err) *err = "pjmedia_aud_subsys_init"; return false; }
    // Alla codecs som pjproject byggts med (G.711, G.722, GSM, iLBC, Speex, L16 ...)
    st = pjmedia_codec_register_audio_codecs(medEndpt_, nullptr);
    if (st != PJ_SUCCESS) {
        emit logMessage(QStringLiteral("Kunde inte registrera alla codecs (%1) - endast G.711").arg(pjErrStr(st)));
        st = pjmedia_codec_g711_init(medEndpt_);
        if (st != PJ_SUCCESS) { if (err) *err = "pjmedia_codec_g711_init"; return false; }
    }
    allCodecs_ = enumerateCodecs(medEndpt_);
    selCodecs_ = selectCodecs(allCodecs_, cfg_.codecs);
    audio_->setEndpoint(medEndpt_);

    running_ = true;
    worker_ = std::thread([this] {
        pjEnsureThread();
        while (running_) {
            pj_time_val tv = {0, 50};
            pjsip_endpt_handle_events(endpt_, &tv);
        }
    });
    started_ = true;
    return true;
}

void SipEngine::stop()
{
    if (!started_) return;
    hangup();
    unregisterAccount();
    QThread::msleep(300);

    running_ = false;
    if (worker_.joinable()) worker_.join();
    pjEnsureThread();
    stopStreams();
    closeTransports();
    if (regc_) { pjsip_regc_destroy(regc_); regc_ = nullptr; }
    pjmedia_aud_subsys_shutdown();
    if (medEndpt_) { pjmedia_endpt_destroy(medEndpt_); medEndpt_ = nullptr; }
    if (endpt_) { pjsip_endpt_destroy(endpt_); endpt_ = nullptr; }
    if (pool_) { pj_pool_release(pool_); pool_ = nullptr; }
    if (cpInit_) { pj_caching_pool_destroy(&cp_); cpInit_ = false; }
    pj_shutdown();
    if (g_logFile) { std::fclose(g_logFile); g_logFile = nullptr; }
    started_ = false;
    g_self = nullptr;
}

void SipEngine::setConfig(const SipConfig &cfg)
{
    cfg_ = cfg;
    if (started_) selCodecs_ = selectCodecs(allCodecs_, cfg_.codecs);
}

bool SipEngine::hasTls()
{
#if defined(PJSIP_HAS_TLS_TRANSPORT) && PJSIP_HAS_TLS_TRANSPORT
    return true;
#else
    return false;
#endif
}

bool SipEngine::hasSrtp() { return RTTPHONE_HAS_SRTP != 0; }

// Värdnamnet/adressen ur en SIP-URI eller "användare@värd[:port]".
static QString hostOf(QString s);

bool SipEngine::startSipTransports(QString *err)
{
    // UDP (med STUN-uppslagning om den behövs), TCP och ev. TLS.
    const QString peer = hostOf(cfg_.proxy.trimmed().isEmpty() ? cfg_.domain : cfg_.proxy);
    const bool useStun = !cfg_.stunServer.trimmed().isEmpty() && cfg_.advertiseIp.trimmed().isEmpty()
                         && !peer.isEmpty() && !isLanAddress(peer);

    sipPubIp_.clear();
    sipPubPort_ = 0;
    pj_status_t st = PJ_EUNKNOWN;
    pj_sockaddr_in addr;
    pj_bzero(&addr, sizeof(addr));
    addr.sin_family = pj_AF_INET();
    addr.sin_addr.s_addr = 0;
    addr.sin_port = pj_htons(pj_uint16_t(cfg_.sipPort));

    bool udpDone = false;
    if (useStun) {
        pj_sock_t sock = PJ_INVALID_SOCKET;
        if (pj_sock_socket(pj_AF_INET(), pj_SOCK_DGRAM(), 0, &sock) == PJ_SUCCESS) {
            if (pj_sock_bind(sock, &addr, sizeof(addr)) == PJ_SUCCESS) {
                const StunResult r = stunMap(sock, cfg_.stunServer);
                pjsip_host_port an;
                pj_bzero(&an, sizeof(an));
                if (r.ok) {
                    sipPubIp_ = r.ip;
                    sipPubPort_ = r.port;
                    sipPubIpBytes_ = r.ip.toLatin1();
                    an.host = pj_str(sipPubIpBytes_.data());
                    an.port = r.port;
                    emit logMessage(QStringLiteral("STUN (SIP): publik adress %1:%2").arg(r.ip).arg(r.port));
                } else {
                    g_stunBroken = true;
                    emit logMessage(QStringLiteral("STUN misslyckades (%1) - använder lokal adress").arg(r.error));
                }
                st = pjsip_udp_transport_attach(endpt_, sock, r.ok ? &an : nullptr, 1, nullptr);
                udpDone = (st == PJ_SUCCESS);
            }
            if (!udpDone) pj_sock_close(sock);
        }
    }
    if (!udpDone) st = pjsip_udp_transport_start(endpt_, &addr, nullptr, 1, nullptr);
    if (st != PJ_SUCCESS) {
        if (err) *err = QStringLiteral("Kunde inte öppna UDP-port %1 (används den redan?)").arg(cfg_.sipPort);
        return false;
    }
    pjsip_tcp_transport_start(endpt_, &addr, 1, nullptr);   // valfritt; fel ignoreras

#if defined(PJSIP_HAS_TLS_TRANSPORT) && PJSIP_HAS_TLS_TRANSPORT
    if (cfg_.transport == SipConfig::Tls || !cfg_.tlsCertFile.trimmed().isEmpty()) {
        pjsip_tls_setting tls;
        pjsip_tls_setting_default(&tls);
        const QByteArray ca = QDir::toNativeSeparators(cfg_.tlsCaFile.trimmed()).toLocal8Bit();
        const QByteArray cert = QDir::toNativeSeparators(cfg_.tlsCertFile.trimmed()).toLocal8Bit();
        const QByteArray key = QDir::toNativeSeparators(cfg_.tlsKeyFile.trimmed()).toLocal8Bit();
        if (!ca.isEmpty())   tls.ca_list_file = pj_str(const_cast<char *>(ca.constData()));
        if (!cert.isEmpty()) tls.cert_file = pj_str(const_cast<char *>(cert.constData()));
        if (!key.isEmpty())  tls.privkey_file = pj_str(const_cast<char *>(key.constData()));
        tls.verify_server = cfg_.tlsVerify ? PJ_TRUE : PJ_FALSE;
        tls.verify_client = PJ_FALSE;
        tls.require_client_cert = PJ_FALSE;
        pj_sockaddr taddr;
        pj_sockaddr_init(pj_AF_INET(), &taddr, nullptr, pj_uint16_t(cfg_.sipPort + 1));
        st = pjsip_tls_transport_start2(endpt_, &tls, &taddr, nullptr, 1, nullptr);
        if (st != PJ_SUCCESS) {
            const QString m = QStringLiteral("TLS kunde inte startas (port %1): %2").arg(cfg_.sipPort + 1).arg(pjErrStr(st));
            if (cfg_.transport == SipConfig::Tls) { if (err) *err = m; return false; }
            emit logMessage(m);
        }
    }
#else
    if (cfg_.transport == SipConfig::Tls) {
        if (err) *err = QStringLiteral("Det här bygget av pjproject saknar TLS (bygg om med PJ_HAS_SSL_SOCK=1, se README)");
        return false;
    }
#endif
    return true;
}

// ";transport=..." att lägga på SIP-URI:er som skickas ut.
QString SipEngine::transportParam() const
{
    switch (cfg_.transport) {
    case SipConfig::Tcp: return QStringLiteral(";transport=tcp");
    case SipConfig::Tls: return QStringLiteral(";transport=tls");
    default: return QString();
    }
}

int SipEngine::contactPort() const
{
    return cfg_.transport == SipConfig::Tls ? cfg_.sipPort + 1 : cfg_.sipPort;
}

// Contact-adress mot en viss motpart. Prioritet: manuell adress > STUN (bara UDP, och bara
// om motparten inte finns på lokalnätet) > nätkort mot motparten.
QString SipEngine::contactFor(const QString &peerHost) const
{
    QString ip;
    int port = contactPort();
    if (cfg_.advertiseIp.trimmed().isEmpty() && cfg_.transport == SipConfig::Udp &&
        !sipPubIp_.isEmpty() && !isLanAddress(peerHost)) {
        ip = sipPubIp_;
        port = sipPubPort_;
    } else {
        ip = chooseMediaIp(peerHost);
    }
    return QStringLiteral("<sip:%1@%2:%3%4>").arg(cfg_.user, ip).arg(port).arg(transportParam());
}

QList<AudioDevice> SipEngine::audioDevices() const
{
    QList<AudioDevice> list;
    if (!started_) return list;
    pjEnsureThread();
    const unsigned n = pjmedia_aud_dev_count();
    for (unsigned i = 0; i < n; ++i) {
        pjmedia_aud_dev_info info;
        if (pjmedia_aud_dev_get_info(pjmedia_aud_dev_index(i), &info) == PJ_SUCCESS) {
            list.push_back({int(i), QString::fromLocal8Bit(info.name),
                            info.input_count > 0, info.output_count > 0});
        }
    }
    return list;
}

// ----------------------------------------------------------------------------
// Hjälpare för adresser
// ----------------------------------------------------------------------------
QString SipEngine::localIp() const
{
    pj_sockaddr a;
    if (pj_gethostip(pj_AF_INET(), &a) == PJ_SUCCESS) {
        char b[64];
        pj_sockaddr_print(&a, b, sizeof(b), 0);
        return QString::fromLatin1(b);
    }
    return QStringLiteral("127.0.0.1");
}

QString SipEngine::localUri() const
{
    const QString uri = QStringLiteral("sip:%1@%2").arg(cfg_.user, cfg_.domain);
    return cfg_.displayName.isEmpty() ? QStringLiteral("<%1>").arg(uri)
                                      : QStringLiteral("\"%1\" <%2>").arg(cfg_.displayName, uri);
}

// Lokal adress för det nätkort som används för att nå 'dest' (adress eller värdnamn).
// Viktigt på datorer med flera nätkort: SIP och all media måste annonsera samma adress.
QString SipEngine::ifaceFor(const QString &dest) const
{
    if (!dest.isEmpty()) {
        pjEnsureThread();
        PjStr d(dest);
        pj_sockaddr itf;
        if (pj_getipinterface(pj_AF_INET(), &d.s, &itf, PJ_TRUE, nullptr) == PJ_SUCCESS) {
            char b[64];
            pj_sockaddr_print(&itf, b, sizeof(b), 0);
            const QString ip = QString::fromLatin1(b);
            if (!ip.isEmpty() && !ip.startsWith(QLatin1String("0."))) return ip;
        }
    }
    return localIp();
}

// Värdnamnet/adressen ur en SIP-URI eller "användare@värd[:port]".
static QString hostOf(QString s)
{
    s = s.trimmed();
    if (s.startsWith("sips:", Qt::CaseInsensitive)) s = s.mid(5);
    else if (s.startsWith("sip:", Qt::CaseInsensitive)) s = s.mid(4);
    const int at = s.lastIndexOf('@');
    if (at >= 0) s = s.mid(at + 1);
    const int end = s.indexOf(QRegularExpression("[;:>?]"));
    if (end >= 0) s = s.left(end);
    return s;
}

// Vilken adress som annonseras i SIP-kontakt och SDP:
//  1. Inställningen "Annonserad lokal IP" om den är ifylld.
//  2. Är motparten loopback (t.ex. Asterisk på samma dator) används datorns vanliga adress,
//     eftersom media oftast ska till andra datorer.
//  3. Annars det nätkort operativsystemet använder mot motparten.
QString SipEngine::chooseMediaIp(const QString &peerHost) const
{
    const QString manual = cfg_.advertiseIp.trimmed();
    if (!manual.isEmpty()) return manual;
    const QString p = peerHost.trimmed().toLower();
    if (p.startsWith(QLatin1String("127.")) || p == QLatin1String("localhost") || p == QLatin1String("::1"))
        return localIp();
    return ifaceFor(peerHost);
}

QString SipEngine::contactUri(const QString &ip) const
{
    return QStringLiteral("<sip:%1@%2:%3%4>").arg(cfg_.user, ip.isEmpty() ? localIp() : ip).arg(contactPort()).arg(transportParam());
}

QString SipEngine::normalizeTarget(const QString &t) const
{
    QString s = t.trimmed();
    if (s.startsWith("sips:", Qt::CaseInsensitive)) return s;
    if (!s.startsWith("sip:", Qt::CaseInsensitive)) {
        if (!s.contains('@')) s += "@" + cfg_.domain;
        s = "sip:" + s;
    }
    if (!s.contains(QLatin1String("transport="), Qt::CaseInsensitive)) s += transportParam();
    return s;
}

static void makeRouteSet(pj_pool_t *pool, const QString &proxy, const QString &tp, pjsip_route_hdr &rs, bool &valid)
{
    valid = false;
    pj_list_init(&rs);
    if (proxy.trimmed().isEmpty()) return;
    QString u = proxy.trimmed();
    if (!u.startsWith("sip:", Qt::CaseInsensitive) && !u.startsWith("sips:", Qt::CaseInsensitive))
        u = "sip:" + u;
    if (!u.contains(";lr")) u += ";lr";
    if (!u.contains(QLatin1String("transport="), Qt::CaseInsensitive)) u += tp;
    const QByteArray b = u.toUtf8();
    char *buf = static_cast<char *>(pj_pool_alloc(pool, b.size() + 1));
    memcpy(buf, b.constData(), b.size());
    buf[b.size()] = 0;
    pjsip_uri *uri = pjsip_parse_uri(pool, buf, b.size(), 0);
    if (!uri) return;
    pjsip_route_hdr *r = pjsip_route_hdr_create(pool);
    r->name_addr.uri = uri;
    pj_list_push_back(&rs, r);
    valid = true;
}

static void makeCred(const SipConfig &c, pjsip_cred_info &cred, PjStr &user, PjStr &pass)
{
    pj_bzero(&cred, sizeof(cred));
    cred.realm = cstr("*");
    cred.scheme = cstr("digest");
    cred.username = user.s;
    cred.data_type = PJSIP_CRED_DATA_PLAIN_PASSWD;
    cred.data = pass.s;
    (void)c;
}

// ----------------------------------------------------------------------------
// Registrering
// ----------------------------------------------------------------------------
void SipEngine::registerAccount()
{
    if (!started_ || !cfg_.valid()) { emit registrationChanged(false, "Ingen giltig konfiguration"); return; }
    pjEnsureThread();
    if (regc_) { pjsip_regc_destroy(regc_); regc_ = nullptr; }

    pj_status_t st = pjsip_regc_create(endpt_, this, &cbRegc, &regc_);
    if (st != PJ_SUCCESS) { logPjError("pjsip_regc_create", st); return; }

    PjStr srv(QStringLiteral("sip:%1%2").arg(cfg_.domain, transportParam()));
    PjStr from(localUri());
    PjStr contact(contactFor(hostOf(cfg_.proxy.trimmed().isEmpty() ? cfg_.domain : cfg_.proxy)));
    st = pjsip_regc_init(regc_, &srv.s, &from.s, &from.s, 1, &contact.s, 300);
    if (st != PJ_SUCCESS) { logPjError("pjsip_regc_init", st); return; }

    PjStr user(cfg_.user), pass(cfg_.password);
    pjsip_cred_info cred;
    makeCred(cfg_, cred, user, pass);
    pjsip_regc_set_credentials(regc_, 1, &cred);

    pj_pool_t *tmp = pjsip_endpt_create_pool(endpt_, "route", 1024, 1024);
    pjsip_route_hdr rs; bool ok;
    makeRouteSet(tmp, cfg_.proxy, transportParam(), rs, ok);
    if (ok) pjsip_regc_set_route_set(regc_, &rs);
    pjsip_endpt_release_pool(endpt_, tmp);

    pjsip_tx_data *tdata = nullptr;
    st = pjsip_regc_register(regc_, PJ_TRUE, &tdata);
    if (st == PJ_SUCCESS) st = pjsip_regc_send(regc_, tdata);
    if (st != PJ_SUCCESS) logPjError("registrering", st);
    else emit registrationChanged(false, QStringLiteral("Registrerar …"));
}

void SipEngine::unregisterAccount()
{
    if (!started_ || !regc_) return;
    pjEnsureThread();
    pjsip_tx_data *tdata = nullptr;
    if (pjsip_regc_unregister(regc_, &tdata) == PJ_SUCCESS && tdata)
        pjsip_regc_send(regc_, tdata);
}

void SipEngine::onRegState(pjsip_regc_cbparam *p)
{
    const bool ok = (p->status == PJ_SUCCESS && p->code / 100 == 2);
    if (ok && p->expiration > 0)
        emit registrationChanged(true, QStringLiteral("Registrerad som %1@%2").arg(cfg_.user, cfg_.domain));
    else if (ok)
        emit registrationChanged(false, QStringLiteral("Avregistrerad"));
    else {
        char sb[160] = "";
        if (p->status != PJ_SUCCESS) pj_strerror(p->status, sb, sizeof(sb));
        QString msg = QStringLiteral("Registrering misslyckades (%1 %2) %3")
                          .arg(p->code)
                          .arg(QString::fromLatin1(p->reason.ptr, int(p->reason.slen)),
                               QString::fromLocal8Bit(sb));
        if (p->status != PJ_SUCCESS && cfg_.transport == SipConfig::Tls)
            msg += QStringLiteral(" - kontrollera TLS-inställningarna (port, certifikat, \"Verifiera servercertifikat\")");
        emit registrationChanged(false, msg);
    }
}

// ----------------------------------------------------------------------------
// Medietransporter och SDP
// ----------------------------------------------------------------------------
bool SipEngine::prepareTransports(const QString &peerHost)
{
    closeTransports();
    // STUN bara när ingen adress angetts manuellt och motparten inte finns på lokalnätet.
    const bool useStun = !cfg_.stunServer.trimmed().isEmpty() && cfg_.advertiseIp.trimmed().isEmpty()
                         && !isLanAddress(peerHost) && !g_stunBroken;
    const QString stun = useStun ? cfg_.stunServer : QString();

    if (!audio_->open(cfg_.rtpPort, stun)) { emit logMessage("Kunde inte öppna RTP-port för ljud"); return false; }
    if (cfg_.text && !text_->open(medEndpt_, cfg_.rtpPort + 2, stun))
        emit logMessage("Kunde inte öppna RTP-port för text; fortsätter utan realtidstext");

    // En enda lokal adress för SIP-kontakt och all media, vald efter vart samtalet går.
    mediaIp_ = chooseMediaIp(peerHost);
    audio_->setHost(mediaIp_);
    text_->setLocalHost(mediaIp_);
    audioAdvIp_ = mediaIp_;  audioAdvPort_ = audio_->localPort();
    textAdvIp_  = mediaIp_;  textAdvPort_  = text_->localPort();
    if (useStun && !audio_->stunIp().isEmpty()) { audioAdvIp_ = audio_->stunIp(); audioAdvPort_ = audio_->stunPort(); }
    if (useStun && !text_->stunIp().isEmpty())  { textAdvIp_  = text_->stunIp();  textAdvPort_  = text_->stunPort(); }
    emit logMessage(QStringLiteral("Lokal adress för samtalet: %1 (mot %2); annonserar ljud %3:%4, text %5:%6")
                        .arg(mediaIp_, peerHost, audioAdvIp_).arg(audioAdvPort_).arg(textAdvIp_).arg(textAdvPort_));
    return true;
}

void SipEngine::closeTransports()
{
    pjEnsureThread();
    text_->close();
    audio_->close();
}

// --- SDP-hjälpare -----------------------------------------------------------
static QList<Srtp::Crypto> cryptoLines(const pjmedia_sdp_media *m)
{
    QList<Srtp::Crypto> out;
    for (unsigned i = 0; i < m->attr_count; ++i) {
        const pjmedia_sdp_attr *at = m->attr[i];
        if (pj_stricmp2(&at->name, "crypto") != 0) continue;
        const Srtp::Crypto c = Srtp::parseCrypto(QString::fromLatin1(at->value.ptr, int(at->value.slen)));
        if (c.valid()) out << c;
    }
    return out;
}

static bool isSavp(const pjmedia_sdp_media *m)
{
    return QString::fromLatin1(m->desc.transport.ptr, int(m->desc.transport.slen)).contains(QLatin1String("SAVP"), Qt::CaseInsensitive);
}

static void addAttr(pj_pool_t *pool, pjmedia_sdp_media *m, const char *name, const QString &value)
{
    const QByteArray v = value.toLatin1();
    pj_str_t pv = dupStr(pool, v.constData());
    pjmedia_sdp_media_add_attr(m, pjmedia_sdp_attr_create(pool, name, value.isNull() ? nullptr : &pv));
}

static void setConn(pj_pool_t *pool, pjmedia_sdp_media *m, const QString &ip)
{
    m->conn = PJ_POOL_ZALLOC_T(pool, pjmedia_sdp_conn);
    m->conn->net_type = cstr("IN");
    m->conn->addr_type = cstr("IP4");
    m->conn->addr = dupStr(pool, ip.toLatin1().constData());
}

// Beslut om SRTP för en media-rad.
struct SrtpPlan {
    bool reject = false;
    bool savp = false;
    QList<Srtp::Crypto> lines;      // våra crypto-rader (med nya nycklar)
};

static SrtpPlan planSrtp(int mode, bool avail, const pjmedia_sdp_media *offerM)
{
    SrtpPlan p;
    if (!avail) mode = SipConfig::SrtpOff;
    if (offerM) {                                   // vi svarar på ett erbjudande
        const bool offSavp = isSavp(offerM);
        const QList<Srtp::Crypto> ol = cryptoLines(offerM);
        if (mode == SipConfig::SrtpOff) { p.reject = offSavp; return p; }
        if (ol.isEmpty()) { p.reject = offSavp || mode == SipConfig::SrtpRequired; return p; }
        Srtp::Crypto pick = ol.first();
        for (const Srtp::Crypto &c : ol) if (c.suite == Srtp::AesCm128Sha1_80) { pick = c; break; }
        p.savp = offSavp;
        Srtp::Crypto mine;
        mine.tag = pick.tag; mine.suite = pick.suite; mine.key = Srtp::randomKey();
        p.lines << mine;
        return p;
    }
    if (mode == SipConfig::SrtpOff) return p;       // vi erbjuder
    p.savp = (mode == SipConfig::SrtpRequired);
    Srtp::Crypto c1; c1.tag = 1; c1.suite = Srtp::AesCm128Sha1_80; c1.key = Srtp::randomKey();
    Srtp::Crypto c2; c2.tag = 2; c2.suite = Srtp::AesCm128Sha1_32; c2.key = Srtp::randomKey();
    p.lines << c1 << c2;
    return p;
}

static void addCrypto(pj_pool_t *pool, pjmedia_sdp_media *m, const SrtpPlan &p)
{
    for (const Srtp::Crypto &c : p.lines)
        addAttr(pool, m, "crypto", Srtp::cryptoValue(c.tag, c.suite, c.key));
}

pjmedia_sdp_session *SipEngine::buildLocalSdp(pj_pool_t *pool, const pjmedia_sdp_session *offer)
{
    const QByteArray host = audio_->localHost().toLatin1();

    auto *sdp = PJ_POOL_ZALLOC_T(pool, pjmedia_sdp_session);
    pj_time_val tv;
    pj_gettimeofday(&tv);
    sdp->origin.user = cstr("rttphone");
    sdp->origin.id = pj_uint32_t(tv.sec);
    sdp->origin.version = sdp->origin.id;
    sdp->origin.net_type = cstr("IN");
    sdp->origin.addr_type = cstr("IP4");
    sdp->origin.addr = dupStr(pool, host.constData());
    sdp->name = cstr("rttphone");
    sdp->conn = PJ_POOL_ZALLOC_T(pool, pjmedia_sdp_conn);
    sdp->conn->net_type = cstr("IN");
    sdp->conn->addr_type = cstr("IP4");
    sdp->conn->addr = dupStr(pool, audioAdvIp_.toLatin1().constData());
    sdp->time.start = sdp->time.stop = 0;

    auto findOffer = [&](const char *type) -> const pjmedia_sdp_media * {
        if (!offer) return nullptr;
        for (unsigned i = 0; i < offer->media_count; ++i)
            if (pj_stricmp2(&offer->media[i]->desc.media, type) == 0) return offer->media[i];
        return nullptr;
    };

    {   // ----- ljud: de codecs användaren valt, i prioritetsordning, + DTMF (RFC 4733)
        const pjmedia_sdp_media *om = findOffer("audio");
        const SrtpPlan plan = planSrtp(cfg_.srtp, hasSrtp(), om);

        auto *a = PJ_POOL_ZALLOC_T(pool, pjmedia_sdp_media);
        a->desc.media = cstr("audio");
        a->desc.port = pj_uint16_t(plan.reject ? 0 : audioAdvPort_);
        a->desc.port_count = 1;
        a->desc.transport = cstr((plan.reject && om) ? (isSavp(om) ? "RTP/SAVP" : "RTP/AVP")
                                                       : (plan.savp ? "RTP/SAVP" : "RTP/AVP"));
        setConn(pool, a, audioAdvIp_);

        if (plan.reject) {
            a->desc.fmt_count = 1;
            a->desc.fmt[0] = cstr("0");
        } else {
            QList<int> used;
            unsigned n = 0;
            for (const CodecDef &d : selCodecs_) {
                if (used.contains(d.pt) || n >= PJMEDIA_MAX_SDP_FMT - 2) continue;
                used << d.pt;
                a->desc.fmt[n++] = dupStr(pool, QByteArray::number(d.pt).constData());
            }
            int dtmfPt = 101;
            while (used.contains(dtmfPt)) ++dtmfPt;
            a->desc.fmt[n++] = dupStr(pool, QByteArray::number(dtmfPt).constData());
            a->desc.fmt_count = n;

            used.clear();
            for (const CodecDef &d : selCodecs_) {
                if (used.contains(d.pt)) continue;
                used << d.pt;
                addAttr(pool, a, "rtpmap", QStringLiteral("%1 %2/%3").arg(d.pt).arg(d.name).arg(d.rtpClock));
                if (!d.fmtp.isEmpty())
                    addAttr(pool, a, "fmtp", QStringLiteral("%1 %2").arg(d.pt).arg(d.fmtp.join(QLatin1Char(';'))));
            }
            addAttr(pool, a, "rtpmap", QStringLiteral("%1 telephone-event/8000").arg(dtmfPt));
            addAttr(pool, a, "fmtp", QStringLiteral("%1 0-16").arg(dtmfPt));
            addAttr(pool, a, "ptime", QString::number(selCodecs_.isEmpty() ? 20 : selCodecs_.first().packetMs()));
            addCrypto(pool, a, plan);
        }
        sdp->media[sdp->media_count++] = a;
    }

    if (cfg_.text && text_->localPort() > 0) {   // ----- realtidstext: T.140 med RED
        const pjmedia_sdp_media *om = findOffer("text");
        const SrtpPlan plan = planSrtp(cfg_.srtp, hasSrtp(), om);

        auto *m = PJ_POOL_ZALLOC_T(pool, pjmedia_sdp_media);
        m->desc.media = cstr("text");
        m->desc.port = pj_uint16_t(plan.reject ? 0 : textAdvPort_);
        m->desc.port_count = 1;
        m->desc.transport = cstr((plan.reject && om) ? (isSavp(om) ? "RTP/SAVP" : "RTP/AVP")
                                                       : (plan.savp ? "RTP/SAVP" : "RTP/AVP"));
        m->desc.fmt_count = 2;
        m->desc.fmt[0] = cstr("100");     // red
        m->desc.fmt[1] = cstr("98");      // t140
        setConn(pool, m, textAdvIp_);
        if (!plan.reject) {
            addAttr(pool, m, "rtpmap", QStringLiteral("98 t140/1000"));
            addAttr(pool, m, "rtpmap", QStringLiteral("100 red/1000"));
            addAttr(pool, m, "fmtp", QStringLiteral("100 98/98/98"));
            addCrypto(pool, m, plan);
        }
        sdp->media[sdp->media_count++] = m;
    }
    return sdp;
}

// ----------------------------------------------------------------------------
// Samtal
// ----------------------------------------------------------------------------
pjsip_inv_session *SipEngine::currentInv()
{
    std::lock_guard<std::mutex> lk(mtx_);
    return inv_;
}

void SipEngine::call(const QString &target)
{
    if (!started_) return;
    pjEnsureThread();
    if (currentInv()) { emit logMessage("Ett samtal pågår redan"); return; }
    if (!cfg_.valid()) { emit logMessage("Konfigurera konto först"); return; }
    if (!prepareTransports(hostOf(cfg_.proxy.trimmed().isEmpty() ? normalizeTarget(target) : cfg_.proxy))) return;

    pj_pool_t *tmp = pjsip_endpt_create_pool(endpt_, "call", 4000, 4000);
    pjmedia_sdp_session *sdp = buildLocalSdp(tmp, nullptr);
    if (!sdp) { emit logMessage("Kunde inte skapa SDP"); pjsip_endpt_release_pool(endpt_, tmp); closeTransports(); return; }

    PjStr local(localUri()), contact(contactFor(hostOf(cfg_.proxy.trimmed().isEmpty() ? normalizeTarget(target) : cfg_.proxy))), remote(normalizeTarget(target));
    pjsip_dialog *dlg = nullptr;
    pj_status_t st = pjsip_dlg_create_uac(pjsip_ua_instance(), &local.s, &contact.s,
                                          &remote.s, &remote.s, &dlg);
    if (st != PJ_SUCCESS) {
        logPjError("pjsip_dlg_create_uac", st);
        pjsip_endpt_release_pool(endpt_, tmp); closeTransports(); return;
    }

    PjStr user(cfg_.user), pass(cfg_.password);
    pjsip_cred_info cred;
    makeCred(cfg_, cred, user, pass);
    pjsip_auth_clt_set_credentials(&dlg->auth_sess, 1, &cred);

    pjsip_route_hdr rs; bool haveRoute;
    makeRouteSet(tmp, cfg_.proxy, transportParam(), rs, haveRoute);
    if (haveRoute) pjsip_dlg_set_route_set(dlg, &rs);

    pjsip_inv_session *inv = nullptr;
    st = pjsip_inv_create_uac(dlg, sdp, 0, &inv);
    if (st != PJ_SUCCESS) {
        logPjError("pjsip_inv_create_uac", st);
        pjsip_dlg_terminate(dlg);
        pjsip_endpt_release_pool(endpt_, tmp); closeTransports(); return;
    }
    pjsip_inv_add_ref(inv);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        inv_ = inv;
        incoming_ = false;
    }

    pjsip_tx_data *tdata = nullptr;
    st = pjsip_inv_invite(inv, &tdata);
    if (st == PJ_SUCCESS) st = pjsip_inv_send_msg(inv, tdata);
    pjsip_endpt_release_pool(endpt_, tmp);
    if (st != PJ_SUCCESS) {
        logPjError("INVITE", st);
        cleanupCall();
        return;
    }
    emit callStateChanged(Calling, QStringLiteral("Ringer upp %1 …").arg(target));
}

pj_bool_t SipEngine::onRxRequest(pjsip_rx_data *rdata)
{
    const pjsip_method *m = &rdata->msg_info.msg->line.req.method;
    if (m->id == PJSIP_ACK_METHOD) return PJ_FALSE;
    if (m->id == PJSIP_OPTIONS_METHOD) {
        pjsip_endpt_respond_stateless(endpt_, rdata, 200, nullptr, nullptr, nullptr);
        return PJ_TRUE;
    }
    if (m->id != PJSIP_INVITE_METHOD) {
        pjsip_endpt_respond_stateless(endpt_, rdata, 501, nullptr, nullptr, nullptr);
        return PJ_TRUE;
    }

    if (currentInv()) {                                   // upptagen
        pjsip_endpt_respond_stateless(endpt_, rdata, 486, nullptr, nullptr, nullptr);
        return PJ_TRUE;
    }
    unsigned options = 0;
    if (pjsip_inv_verify_request(rdata, &options, nullptr, nullptr, endpt_, nullptr) != PJ_SUCCESS) {
        pjsip_endpt_respond_stateless(endpt_, rdata, 500, nullptr, nullptr, nullptr);
        return PJ_TRUE;
    }
    if (!prepareTransports(QString::fromLatin1(rdata->pkt_info.src_name))) {
        pjsip_endpt_respond_stateless(endpt_, rdata, 480, nullptr, nullptr, nullptr);
        return PJ_TRUE;
    }

    pj_pool_t *tmp = pjsip_endpt_create_pool(endpt_, "uas", 4000, 4000);
    pjmedia_sdp_session *offer = nullptr;
    if (rdata->msg_info.msg->body && rdata->msg_info.msg->body->len > 0) {
        const pjsip_msg_body *bd = rdata->msg_info.msg->body;
        if (pjmedia_sdp_parse(tmp, static_cast<char *>(bd->data), bd->len, &offer) != PJ_SUCCESS) offer = nullptr;
    }
    pjmedia_sdp_session *sdp = buildLocalSdp(tmp, offer);
    PjStr contact(contactFor(QString::fromLatin1(rdata->pkt_info.src_name)));
    pjsip_dialog *dlg = nullptr;
    pjsip_inv_session *inv = nullptr;
    pjsip_tx_data *tdata = nullptr;
    pj_status_t st = sdp ? PJ_SUCCESS : PJ_EINVAL;

    if (st == PJ_SUCCESS)
        st = pjsip_dlg_create_uas_and_inc_lock(pjsip_ua_instance(), rdata, &contact.s, &dlg);
    if (st == PJ_SUCCESS) {
        st = pjsip_inv_create_uas(dlg, rdata, sdp, 0, &inv);
        if (st == PJ_SUCCESS) {
            pjsip_inv_add_ref(inv);
            {
                std::lock_guard<std::mutex> lk(mtx_);
                inv_ = inv;
                incoming_ = true;
            }
            st = pjsip_inv_initial_answer(inv, rdata, 180, nullptr, nullptr, &tdata);
            if (st == PJ_SUCCESS) st = pjsip_inv_send_msg(inv, tdata);
        }
        pjsip_dlg_dec_lock(dlg);
    }
    pjsip_endpt_release_pool(endpt_, tmp);

    if (st != PJ_SUCCESS) {
        pjsip_endpt_respond_stateless(endpt_, rdata, 488, nullptr, nullptr, nullptr);
        cleanupCall();
        return PJ_TRUE;
    }

    char buf[256];
    pjsip_uri_print(PJSIP_URI_IN_FROMTO_HDR, rdata->msg_info.from->uri, buf, sizeof(buf));
    emit incomingCall(QString::fromLatin1(buf));
    emit callStateChanged(Incoming, QStringLiteral("Inkommande samtal från %1").arg(QString::fromLatin1(buf)));
    return PJ_TRUE;
}

void SipEngine::answer()
{
    pjEnsureThread();
    pjsip_inv_session *inv = currentInv();
    if (!inv) return;
    pjsip_dlg_inc_lock(inv->dlg);
    pjsip_tx_data *tdata = nullptr;
    pj_status_t st = pjsip_inv_answer(inv, 200, nullptr, nullptr, &tdata);
    if (st == PJ_SUCCESS) st = pjsip_inv_send_msg(inv, tdata);
    pjsip_dlg_dec_lock(inv->dlg);
    if (st != PJ_SUCCESS) logPjError("svara", st);
}

void SipEngine::hangup()
{
    if (!started_) return;
    pjEnsureThread();
    pjsip_inv_session *inv = currentInv();
    if (!inv) return;
    pjsip_dlg_inc_lock(inv->dlg);
    pjsip_tx_data *tdata = nullptr;
    pj_status_t st = pjsip_inv_end_session(inv, 603, nullptr, &tdata);
    if (st == PJ_SUCCESS && tdata) st = pjsip_inv_send_msg(inv, tdata);
    pjsip_dlg_dec_lock(inv->dlg);
    if (st != PJ_SUCCESS) logPjError("lägg på", st);
}

void SipEngine::onInvState(pjsip_inv_session *inv)
{
    switch (inv->state) {
    case PJSIP_INV_STATE_EARLY:
        emit callStateChanged(Early, QStringLiteral("Det ringer …"));
        break;
    case PJSIP_INV_STATE_CONFIRMED:
        emit callStateChanged(Connected, QStringLiteral("Samtal pågår"));
        break;
    case PJSIP_INV_STATE_DISCONNECTED: {
        const QString reason = QStringLiteral("Samtalet avslutades (%1 %2)")
            .arg(inv->cause)
            .arg(QString::fromLatin1(inv->cause_text.ptr, int(inv->cause_text.slen)));
        cleanupCall();
        emit callStateChanged(Idle, reason);
        break;
    }
    default:
        break;
    }
}

void SipEngine::cleanupCall()
{
    stopStreams();
    closeTransports();
    pjsip_inv_session *old = nullptr;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        old = inv_;
        inv_ = nullptr;
    }
    if (old) pjsip_inv_dec_ref(old);
    emit textReady(false);
    emit callInfo(QString());
}

// ----------------------------------------------------------------------------
// Media
// ----------------------------------------------------------------------------
void SipEngine::onMediaUpdate(pjsip_inv_session *inv, pj_status_t status)
{
    if (status != PJ_SUCCESS) { logPjError("mediaförhandling", status); return; }
    const pjmedia_sdp_session *loc = nullptr, *rem = nullptr;
    pjmedia_sdp_neg_get_active_local(inv->neg, &loc);
    pjmedia_sdp_neg_get_active_remote(inv->neg, &rem);
    if (!loc || !rem) return;

    stopStreams();                                   // re-INVITE: starta om strömmarna

    const unsigned n = std::min(loc->media_count, rem->media_count);
    bool audioDone = false, textDone = false;
    QString audioInfo, textInfo;
    for (unsigned i = 0; i < n; ++i) {
        if (loc->media[i]->desc.port == 0 || rem->media[i]->desc.port == 0) continue;
        if (!audioDone && pj_stricmp2(&loc->media[i]->desc.media, "audio") == 0) {
            startAudio(loc, rem, int(i), &audioInfo);
            audioDone = true;
        } else if (!textDone && pj_stricmp2(&loc->media[i]->desc.media, "text") == 0) {
            startText(loc, rem, int(i), &textInfo);
            textDone = true;
        }
    }
    emit textReady(text_->isActive());

    static const char *tn[] = {"UDP", "TCP", "TLS"};
    QStringList parts;
    parts << QString::fromLatin1(tn[std::clamp(cfg_.transport, 0, 2)]);
    if (!audioInfo.isEmpty()) parts << audioInfo;
    if (!textInfo.isEmpty())  parts << textInfo;
    emit callInfo(parts.join(QStringLiteral(" · ")));
}

// Payload-typer i en media-rad: (pt, namn, klockfrekvens). Statiska typer utan rtpmap
// slås upp bland våra codecs.
struct SdpFmt { int pt; QString name; int clock; };

static QList<SdpFmt> sdpFormats(const pjmedia_sdp_media *m, const QList<CodecDef> &known)
{
    QList<SdpFmt> out;
    for (unsigned i = 0; i < m->desc.fmt_count; ++i) {
        SdpFmt f{int(pj_strtoul(&m->desc.fmt[i])), QString(), 0};
        for (unsigned a = 0; a < m->attr_count; ++a) {
            const pjmedia_sdp_attr *at = m->attr[a];
            if (pj_stricmp2(&at->name, "rtpmap") != 0) continue;
            pjmedia_sdp_rtpmap rm;
            if (pjmedia_sdp_attr_get_rtpmap(at, &rm) != PJ_SUCCESS) continue;
            if (int(pj_strtoul(&rm.pt)) != f.pt) continue;
            f.name = QString::fromLatin1(rm.enc_name.ptr, int(rm.enc_name.slen));
            f.clock = int(rm.clock_rate);
            break;
        }
        if (f.name.isEmpty() && f.pt < 96) {
            for (const CodecDef &d : known)
                if (d.pt == f.pt) { f.name = d.name; f.clock = d.rtpClock; break; }
        }
        out << f;
    }
    return out;
}

static int findPt(const QList<SdpFmt> &fmts, const CodecDef &d)
{
    for (const SdpFmt &f : fmts)
        if (f.name.compare(d.name, Qt::CaseInsensitive) == 0 && f.clock == d.rtpClock) return f.pt;
    return -1;
}

static int findEventPt(const QList<SdpFmt> &fmts)
{
    for (const SdpFmt &f : fmts)
        if (f.name.compare(QLatin1String("telephone-event"), Qt::CaseInsensitive) == 0) return f.pt;
    return -1;
}

// Nycklar för en media-rad: vår crypto-rad (loc) matchas mot motpartens (rem) med samma tagg.
static Srtp::Keys srtpKeysFor(const pjmedia_sdp_media *lm, const pjmedia_sdp_media *rm)
{
    Srtp::Keys k;
    const QList<Srtp::Crypto> ll = cryptoLines(lm), rl = cryptoLines(rm);
    for (const Srtp::Crypto &l : ll)
        for (const Srtp::Crypto &r : rl)
            if (l.tag == r.tag && l.suite == r.suite) {
                k.on = true;
                k.txKey = l.key; k.txSuite = l.suite;
                k.rxKey = r.key; k.rxSuite = r.suite;
                return k;
            }
    return k;
}

bool SipEngine::startAudio(const pjmedia_sdp_session *loc, const pjmedia_sdp_session *rem, int idx, QString *info)
{
    const pjmedia_sdp_media *lm = loc->media[idx];
    const pjmedia_sdp_media *rm = rem->media[idx];
    const QList<SdpFmt> lf = sdpFormats(lm, selCodecs_), rf = sdpFormats(rm, selCodecs_);

    // Den codec som förhandlats fram: motpartens svar (vi ringde) eller vårt svar (vi blev uppringda).
    const QList<SdpFmt> &primary = incoming_ ? lf : rf;
    const CodecDef *chosen = nullptr;
    for (const SdpFmt &f : primary) {
        if (f.name.compare(QLatin1String("telephone-event"), Qt::CaseInsensitive) == 0) continue;
        for (const CodecDef &d : selCodecs_)
            if (f.name.compare(d.name, Qt::CaseInsensitive) == 0 && f.clock == d.rtpClock) { chosen = &d; break; }
        if (chosen) break;
    }
    if (!chosen) { emit logMessage("Ingen gemensam ljudcodec förhandlades"); return false; }

    AudioStream::Params p;
    p.codec = *chosen;
    p.txPt = findPt(rf, *chosen);
    p.rxPt = findPt(lf, *chosen);
    p.dtmfTxPt = findEventPt(rf);
    p.dtmfRxPt = findEventPt(lf);
    if (p.txPt < 0 || p.rxPt < 0) { emit logMessage("Codec-förhandlingen gav inga användbara payload-typer"); return false; }

    p.srtp = srtpKeysFor(lm, rm);
    if (cfg_.srtp == SipConfig::SrtpRequired && !p.srtp.on) {
        emit logMessage("SRTP krävs men ingen gemensam krypteringsnyckel förhandlades - ljudet startas inte");
        return false;
    }

    const pjmedia_sdp_conn *c = rm->conn ? rm->conn : rem->conn;
    if (!c) return false;
    p.remoteHost = QString::fromLatin1(c->addr.ptr, int(c->addr.slen));
    p.remotePort = rm->desc.port;
    p.inDev = cfg_.audioIn;
    p.outDev = cfg_.audioOut;
    if (!audio_->start(p)) { emit logMessage("Kunde inte starta ljudet"); return false; }
    if (info) *info = QStringLiteral("%1 · %2").arg(chosen->name, p.srtp.on ? QStringLiteral("SRTP") : QStringLiteral("okrypterat"));
    return true;
}

static void extractPts(const pjmedia_sdp_media *m, int &t140, int &red)
{
    t140 = red = -1;
    for (unsigned a = 0; a < m->attr_count; ++a) {
        const pjmedia_sdp_attr *at = m->attr[a];
        if (pj_stricmp2(&at->name, "rtpmap") != 0) continue;
        pjmedia_sdp_rtpmap rm;
        if (pjmedia_sdp_attr_get_rtpmap(at, &rm) != PJ_SUCCESS) continue;
        const int pt = int(pj_strtoul(&rm.pt));
        if (pj_stricmp2(&rm.enc_name, "t140") == 0) t140 = pt;
        else if (pj_stricmp2(&rm.enc_name, "red") == 0) red = pt;
    }
}

bool SipEngine::startText(const pjmedia_sdp_session *loc, const pjmedia_sdp_session *rem, int idx, QString *info)
{
    const pjmedia_sdp_media *rm = rem->media[idx];
    const pjmedia_sdp_media *lm = loc->media[idx];
    int txT, txR, rxT, rxR;
    extractPts(rm, txT, txR);
    extractPts(lm, rxT, rxR);
    if (txT < 0) { emit logMessage("Motparten erbjöd inte T.140"); return false; }

    const Srtp::Keys keys = srtpKeysFor(lm, rm);
    if (cfg_.srtp == SipConfig::SrtpRequired && !keys.on) {
        emit logMessage("SRTP krävs men ingen gemensam nyckel förhandlades för text - texten startas inte");
        return false;
    }
    text_->setSrtp(keys);

    const pjmedia_sdp_conn *c = rm->conn ? rm->conn : rem->conn;
    if (!c) return false;
    const QString host = QString::fromLatin1(c->addr.ptr, int(c->addr.slen));
    if (!text_->start(host, rm->desc.port, txT, txR, rxT, rxR)) {
        emit logMessage("Kunde inte starta realtidstext");
        return false;
    }
    if (info) *info = QStringLiteral("T.140 · %1").arg(keys.on ? QStringLiteral("SRTP") : QStringLiteral("okrypterat"));
    return true;
}

void SipEngine::stopStreams()
{
    pjEnsureThread();
    text_->stop();
    audio_->stop();
}

void SipEngine::sendText(const QString &text) { text_->sendText(text); }

void SipEngine::sendDtmf(char digit)
{
    if (!started_ || !audio_->isRunning()) return;
    if (!audio_->sendDtmf(digit)) emit logMessage("DTMF kunde inte skickas (motparten stöder inte telephone-event?)");
}
