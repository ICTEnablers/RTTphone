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

#include "MainWindow.h"

#include "RttEdit.h"
#include "SettingsDialog.h"
#include "SipConfig.h"
#include "SipEngine.h"
#include "Version.h"

#include <QApplication>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("RTTphone"));
    resize(720, 640);

    auto *central = new QWidget;
    auto *root = new QVBoxLayout(central);

    // --- uppringning ---
    auto *row = new QHBoxLayout;
    dial_ = new QLineEdit;
    dial_->setPlaceholderText(tr("Nummer eller SIP-adress (sip:namn@domän)"));
    callBtn_ = new QPushButton(tr("Ring"));
    answerBtn_ = new QPushButton(tr("Svara"));
    hangupBtn_ = new QPushButton(tr("Lägg på"));
    row->addWidget(dial_, 1);
    row->addWidget(callBtn_);
    row->addWidget(answerBtn_);
    row->addWidget(hangupBtn_);
    root->addLayout(row);

    callStatus_ = new QLabel(tr("Ingen pågående samtal"));
    root->addWidget(callStatus_);

    // --- realtidstext ---
    auto *remoteBox = new QGroupBox(tr("Mottagen text"));
    auto *rl = new QVBoxLayout(remoteBox);
    remote_ = new RttEdit(false);
    rl->addWidget(remote_);

    auto *localBox = new QGroupBox(tr("Din text (skickas medan du skriver)"));
    auto *ll = new QVBoxLayout(localBox);
    local_ = new RttEdit(true);
    local_->setEnabled(false);
    ll->addWidget(local_);

    root->addWidget(remoteBox, 3);
    root->addWidget(localBox, 2);

    // --- knappsats för DTMF (RFC 4733) ---
    auto *keyBox = new QGroupBox(tr("Knappsats (DTMF)"));
    auto *kl = new QHBoxLayout(keyBox);
    for (const char *k : {"1", "2", "3", "4", "5", "6", "7", "8", "9", "*", "0", "#"}) {
        auto *b = new QPushButton(QString::fromLatin1(k));
        b->setFixedWidth(36);
        b->setFocusPolicy(Qt::NoFocus);
        b->setEnabled(false);
        keys_ << b;
        kl->addWidget(b);
        const char digit = k[0];
        connect(b, &QPushButton::clicked, this, [this, digit] { engine_->sendDtmf(digit); });
    }
    kl->addStretch(1);
    root->addWidget(keyBox);

    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(500);
    log_->setMaximumHeight(100);
    root->addWidget(log_);

    setCentralWidget(central);

    regStatus_ = new QLabel(tr("Inte registrerad"));
    secStatus_ = new QLabel;
    statusBar()->addWidget(secStatus_, 1);
    statusBar()->addPermanentWidget(regStatus_);

    // --- meny ---
    QMenu *file = menuBar()->addMenu(tr("&Arkiv"));
    file->addAction(tr("&Inställningar …"), this, &MainWindow::onSettings);
    file->addSeparator();
    file->addAction(tr("&Avsluta"), this, &QWidget::close);
    QMenu *help = menuBar()->addMenu(tr("&Hjälp"));
    help->addAction(tr("&Om RTTphone"), this, &MainWindow::onAbout);

    // --- motor ---
    engine_ = new SipEngine(this);
    connect(engine_, &SipEngine::callStateChanged, this, &MainWindow::onCallState);
    connect(engine_, &SipEngine::registrationChanged, this, &MainWindow::onRegistration);
    connect(engine_, &SipEngine::textReady, this, &MainWindow::onTextReady);
    connect(engine_, &SipEngine::logMessage, this, &MainWindow::appendLog);
    connect(engine_, &SipEngine::callInfo, this, &MainWindow::onCallInfo);
    connect(engine_, &SipEngine::dtmfReceived, this, [this](const QString &d) { appendLog(tr("Mottog DTMF: %1").arg(d)); });
    connect(engine_, &SipEngine::textReceived, remote_, &RttEdit::appendRemote);
    connect(local_, &RttEdit::textTyped, engine_, &SipEngine::sendText);
    connect(engine_, &SipEngine::incomingCall, this, [] { QApplication::beep(); });

    connect(callBtn_, &QPushButton::clicked, this, &MainWindow::onCallClicked);
    connect(dial_, &QLineEdit::returnPressed, this, &MainWindow::onCallClicked);
    connect(answerBtn_, &QPushButton::clicked, engine_, &SipEngine::answer);
    connect(hangupBtn_, &QPushButton::clicked, engine_, &SipEngine::hangup);

    updateButtons(SipEngine::Idle);

    startEngine();
}

// Startar SIP-stacken med sparade inställningar och registrerar kontot.
bool MainWindow::startEngine()
{
    const SipConfig cfg = SipConfig::load();
    QString err;
    if (!engine_->start(cfg, &err)) {
        appendLog(tr("Kunde inte starta SIP-stacken: %1").arg(err));
        QMessageBox::critical(this, tr("Fel"), tr("Kunde inte starta SIP-stacken:\n%1").arg(err));
        return false;
    }
    if (!cfg.valid()) {
        appendLog(tr("Inget konto konfigurerat – öppna Arkiv → Inställningar."));
    } else if (cfg.autoRegister) {
        engine_->registerAccount();
    }
    return true;
}

MainWindow::~MainWindow() { engine_->stop(); }

void MainWindow::updateButtons(int s)
{
    callBtn_->setEnabled(s == SipEngine::Idle);
    answerBtn_->setEnabled(s == SipEngine::Incoming);
    hangupBtn_->setEnabled(s != SipEngine::Idle);
    hangupBtn_->setText(s == SipEngine::Incoming ? tr("Avvisa") : tr("Lägg på"));
    for (QPushButton *b : keys_) b->setEnabled(s == SipEngine::Connected);
}

void MainWindow::onCallClicked()
{
    const QString target = dial_->text().trimmed();
    if (target.isEmpty()) return;
    remote_->clear();
    local_->clear();
    engine_->call(target);
}

void MainWindow::onCallState(int state, const QString &text)
{
    callStatus_->setText(text);
    appendLog(text);
    updateButtons(state);
    if (state == SipEngine::Calling || state == SipEngine::Incoming) {
        remote_->clear();
        local_->clear();
    }
}

void MainWindow::onRegistration(bool ok, const QString &text)
{
    regStatus_->setText(text);
    regStatus_->setStyleSheet(ok ? QStringLiteral("color: green;") : QString());
    appendLog(text);
}

void MainWindow::onTextReady(bool available)
{
    local_->setEnabled(available);
    if (available) local_->setFocus();
    appendLog(available ? tr("Realtidstext aktiv (T.140)") : tr("Realtidstext inaktiv"));
}

void MainWindow::appendLog(const QString &text) { log_->appendPlainText(text); }

void MainWindow::onCallInfo(const QString &text) { secStatus_->setText(text); }

void MainWindow::onSettings()
{
    SettingsDialog dlg(SipConfig::load(), engine_->audioDevices(), engine_->codecs(),
                       SipEngine::hasTls(), SipEngine::hasSrtp(), this);
    if (dlg.exec() != QDialog::Accepted) return;
    const SipConfig cfg = dlg.config();
    cfg.save();

    // SIP-stacken startas om så att transport, TLS, STUN och portar får effekt direkt.
    // Ett pågående samtal avslutas då.
    appendLog(tr("Inställningar sparade – startar om SIP-stacken …"));
    engine_->stop();
    updateButtons(SipEngine::Idle);
    onTextReady(false);
    secStatus_->clear();
    regStatus_->setText(tr("Inte registrerad"));
    regStatus_->setStyleSheet(QString());
    startEngine();
}

void MainWindow::onAbout()
{
    QMessageBox::about(this, tr("Om RTTphone"),
        tr("<b>RTTphone %1</b><br>SIP-telefon med ljud (G.711 m.fl.), realtidstext (RFC 4103 / T.140),<br>"
           "TLS, SRTP och STUN.<br><br>"
           "Byggd på PJSIP/PJMEDIA och Qt.<br>"
           "Fri programvara licensierad under GNU General Public License, version 3 eller senare. "
           "Programmet levereras utan någon som helst garanti.")
        .arg(QStringLiteral(RTTPHONE_APP_VERSION)));
}
