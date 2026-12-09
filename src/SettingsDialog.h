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
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QVBoxLayout>

#include "Codecs.h"
#include "SipConfig.h"
#include "SipEngine.h"

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(const SipConfig &cfg, const QList<AudioDevice> &devices,
                   const QList<CodecDef> &codecs, bool hasTls, bool hasSrtp, QWidget *parent = nullptr)
        : QDialog(parent), keepCodecs_(cfg.codecs)
    {
        setWindowTitle(tr("Inställningar"));
        setMinimumWidth(520);
        auto *outer = new QVBoxLayout(this);
        auto *tabs = new QTabWidget;
        outer->addWidget(tabs);

        // ---------------- Konto ----------------
        auto *accPage = new QWidget;
        auto *acc = new QFormLayout(accPage);
        name_ = new QLineEdit(cfg.displayName);
        user_ = new QLineEdit(cfg.user);
        pass_ = new QLineEdit(cfg.password);
        pass_->setEchoMode(QLineEdit::Password);
        domain_ = new QLineEdit(cfg.domain);
        domain_->setPlaceholderText("sip.example.com");
        proxy_ = new QLineEdit(cfg.proxy);
        proxy_->setPlaceholderText(tr("(valfri)"));
        autoReg_ = new QCheckBox(tr("Registrera vid start"));
        autoReg_->setChecked(cfg.autoRegister);
        acc->addRow(tr("Visningsnamn"), name_);
        acc->addRow(tr("Användarnamn"), user_);
        acc->addRow(tr("Lösenord"), pass_);
        acc->addRow(tr("Domän / registrar"), domain_);
        acc->addRow(tr("Utgående proxy"), proxy_);
        acc->addRow(autoReg_);
        tabs->addTab(accPage, tr("Konto"));

        // ---------------- Nätverk och säkerhet ----------------
        auto *netPage = new QWidget;
        auto *net = new QFormLayout(netPage);

        transport_ = new QComboBox;
        transport_->addItem(QStringLiteral("UDP"), SipConfig::Udp);
        transport_->addItem(QStringLiteral("TCP"), SipConfig::Tcp);
        transport_->addItem(hasTls ? QStringLiteral("TLS") : tr("TLS (saknas i detta bygge)"), SipConfig::Tls);
        if (!hasTls) setItemEnabled(transport_, 2, false);
        transport_->setCurrentIndex(qMax(0, transport_->findData(hasTls || cfg.transport != SipConfig::Tls ? cfg.transport : SipConfig::Udp)));

        tlsVerify_ = new QCheckBox(tr("Verifiera serverns certifikat"));
        tlsVerify_->setChecked(cfg.tlsVerify);
        tlsVerify_->setToolTip(tr("Stäng av för servrar med självsignerat certifikat."));
        caFile_ = new QLineEdit(cfg.tlsCaFile);
        caFile_->setPlaceholderText(tr("(tom = systemets certifikatlager)"));
        certFile_ = new QLineEdit(cfg.tlsCertFile);
        certFile_->setPlaceholderText(tr("(valfritt)"));
        keyFile_ = new QLineEdit(cfg.tlsKeyFile);
        keyFile_->setPlaceholderText(tr("(valfritt)"));

        srtp_ = new QComboBox;
        srtp_->addItem(tr("Av"), SipConfig::SrtpOff);
        srtp_->addItem(tr("Valfritt (erbjud kryptering, tillåt okrypterat)"), SipConfig::SrtpOptional);
        srtp_->addItem(tr("Obligatoriskt (RTP/SAVP)"), SipConfig::SrtpRequired);
        if (!hasSrtp) {
            srtp_->setItemText(1, tr("Valfritt (saknas i detta bygge)"));
            srtp_->setItemText(2, tr("Obligatoriskt (saknas i detta bygge)"));
            setItemEnabled(srtp_, 1, false);
            setItemEnabled(srtp_, 2, false);
        }
        srtp_->setCurrentIndex(qMax(0, srtp_->findData(hasSrtp ? cfg.srtp : int(SipConfig::SrtpOff))));
        srtp_->setToolTip(tr("SRTP med nyckelutbyte via SDP (SDES). Använd tillsammans med TLS, annars skickas nycklarna öppet."));

        stun_ = new QLineEdit(cfg.stunServer);
        stun_->setPlaceholderText(tr("(tom = ingen STUN), värdnamn[:port]"));
        adv_ = new QLineEdit(cfg.advertiseIp);
        adv_->setPlaceholderText(tr("(tom = automatiskt)"));
        adv_->setToolTip(tr("Datorns adress så som motparten når den. Används i SIP-kontakt och för ljud/text, "
                            "och har företräde framför STUN."));
        sipPort_ = new QSpinBox; sipPort_->setRange(1024, 65534); sipPort_->setValue(cfg.sipPort);
        rtpPort_ = new QSpinBox; rtpPort_->setRange(1024, 65000); rtpPort_->setValue(cfg.rtpPort);
        sipPort_->setToolTip(tr("UDP/TCP. TLS-lyssnaren använder porten ovanför (normalt 5061)."));

        net->addRow(tr("SIP-transport"), transport_);
        net->addRow(tlsVerify_);
        net->addRow(tr("CA-certifikat (PEM)"), fileRow(caFile_));
        net->addRow(tr("Eget certifikat"), fileRow(certFile_));
        net->addRow(tr("Privat nyckel"), fileRow(keyFile_));
        net->addRow(tr("SRTP"), srtp_);
        net->addRow(tr("STUN-server"), stun_);
        net->addRow(tr("Annonserad lokal IP"), adv_);
        net->addRow(tr("SIP-port (kräver omstart)"), sipPort_);
        net->addRow(tr("RTP-startport (kräver omstart)"), rtpPort_);
        tabs->addTab(netPage, tr("Nätverk och säkerhet"));

        auto updateTls = [this] {
            const bool tls = transport_->currentData().toInt() == SipConfig::Tls;
            tlsVerify_->setEnabled(tls);
            caFile_->parentWidget()->setEnabled(tls);
            certFile_->parentWidget()->setEnabled(tls);
            keyFile_->parentWidget()->setEnabled(tls);
        };
        connect(transport_, &QComboBox::currentIndexChanged, this, updateTls);
        updateTls();

        // ---------------- Ljud ----------------
        auto *audPage = new QWidget;
        auto *aud = new QVBoxLayout(audPage);
        auto *devForm = new QFormLayout;
        in_ = new QComboBox; out_ = new QComboBox;
        in_->addItem(tr("Standard"), -1);
        out_->addItem(tr("Standard"), -1);
        for (const AudioDevice &d : devices) {
            if (d.input)  in_->addItem(d.name, d.id);
            if (d.output) out_->addItem(d.name, d.id);
        }
        in_->setCurrentIndex(qMax(0, in_->findData(cfg.audioIn)));
        out_->setCurrentIndex(qMax(0, out_->findData(cfg.audioOut)));
        devForm->addRow(tr("Mikrofon"), in_);
        devForm->addRow(tr("Högtalare/hörlur"), out_);
        aud->addLayout(devForm);

        aud->addWidget(new QLabel(tr("Ljudcodecs – bocka för de som ska erbjudas; överst = högst prioritet:")));
        auto *codecRow = new QHBoxLayout;
        codecs_ = new QListWidget;
        codecs_->setSelectionMode(QAbstractItemView::SingleSelection);
        QList<CodecDef> ordered;
        for (const QString &id : cfg.codecs)
            for (const CodecDef &d : codecs)
                if (d.id.compare(id, Qt::CaseInsensitive) == 0) { ordered << d; break; }
        const int nEnabled = ordered.size();
        for (const CodecDef &d : codecs) {
            bool have = false;
            for (const CodecDef &o : ordered) if (o.id == d.id) { have = true; break; }
            if (!have) ordered << d;
        }
        for (int i = 0; i < ordered.size(); ++i) {
            const CodecDef &d = ordered[i];
            auto *it = new QListWidgetItem(QStringLiteral("%1   [%2/%3]").arg(d.label, d.name).arg(d.rtpClock));
            it->setData(Qt::UserRole, d.id);
            it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
            it->setCheckState(i < nEnabled ? Qt::Checked : Qt::Unchecked);
            codecs_->addItem(it);
        }
        codecRow->addWidget(codecs_, 1);
        auto *btnCol = new QVBoxLayout;
        auto *up = new QPushButton(tr("Upp"));
        auto *down = new QPushButton(tr("Ner"));
        btnCol->addWidget(up);
        btnCol->addWidget(down);
        btnCol->addStretch(1);
        codecRow->addLayout(btnCol);
        aud->addLayout(codecRow, 1);
        if (codecs.isEmpty()) {
            codecs_->setEnabled(false);
            aud->addWidget(new QLabel(tr("(Codec-listan är inte tillgänglig förrän SIP-stacken startats.)")));
        }
        connect(up, &QPushButton::clicked, this, [this] { moveCodec(-1); });
        connect(down, &QPushButton::clicked, this, [this] { moveCodec(1); });
        tabs->addTab(audPage, tr("Ljud"));

        // ---------------- Text ----------------
        auto *txtPage = new QWidget;
        auto *txt = new QVBoxLayout(txtPage);
        text_ = new QCheckBox(tr("Aktivera realtidstext (T.140 / RFC 4103)"));
        text_->setChecked(cfg.text);
        txt->addWidget(text_);
        txt->addStretch(1);
        tabs->addTab(txtPage, tr("Text"));

        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
        outer->addWidget(bb);
    }

    SipConfig config() const
    {
        SipConfig c;
        c.displayName = name_->text().trimmed();
        c.user = user_->text().trimmed();
        c.password = pass_->text();
        c.domain = domain_->text().trimmed();
        c.proxy = proxy_->text().trimmed();
        c.advertiseIp = adv_->text().trimmed();
        c.sipPort = sipPort_->value();
        c.rtpPort = rtpPort_->value();
        c.audioIn = in_->currentData().toInt();
        c.audioOut = out_->currentData().toInt();
        c.text = text_->isChecked();
        c.autoRegister = autoReg_->isChecked();
        c.transport = transport_->currentData().toInt();
        c.tlsVerify = tlsVerify_->isChecked();
        c.tlsCaFile = caFile_->text().trimmed();
        c.tlsCertFile = certFile_->text().trimmed();
        c.tlsKeyFile = keyFile_->text().trimmed();
        c.srtp = srtp_->currentData().toInt();
        c.stunServer = stun_->text().trimmed();
        if (codecs_->isEnabled()) {
            c.codecs.clear();
            for (int i = 0; i < codecs_->count(); ++i)
                if (codecs_->item(i)->checkState() == Qt::Checked)
                    c.codecs << codecs_->item(i)->data(Qt::UserRole).toString();
            if (c.codecs.isEmpty()) c.codecs = { QStringLiteral("PCMU/8000/1"), QStringLiteral("PCMA/8000/1") };
        } else {
            c.codecs = keepCodecs_;       // listan var inte tillgänglig: behåll tidigare val
        }
        return c;
    }

private:
    static void setItemEnabled(QComboBox *cb, int index, bool on)
    {
        if (auto *m = qobject_cast<QStandardItemModel *>(cb->model()))
            if (auto *it = m->item(index)) it->setEnabled(on);
    }

    QWidget *fileRow(QLineEdit *edit)
    {
        auto *w = new QWidget;
        auto *l = new QHBoxLayout(w);
        l->setContentsMargins(0, 0, 0, 0);
        auto *b = new QPushButton(tr("Bläddra …"));
        l->addWidget(edit, 1);
        l->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, edit] {
            const QString f = QFileDialog::getOpenFileName(this, tr("Välj fil"), edit->text(),
                                tr("Certifikat och nycklar (*.pem *.crt *.cer *.key);;Alla filer (*)"));
            if (!f.isEmpty()) edit->setText(f);
        });
        return w;
    }

    void moveCodec(int delta)
    {
        const int r = codecs_->currentRow();
        const int n = r + delta;
        if (r < 0 || n < 0 || n >= codecs_->count()) return;
        QListWidgetItem *it = codecs_->takeItem(r);
        codecs_->insertItem(n, it);
        codecs_->setCurrentRow(n);
    }

    QLineEdit *name_, *user_, *pass_, *domain_, *proxy_, *adv_, *stun_, *caFile_, *certFile_, *keyFile_;
    QSpinBox *sipPort_, *rtpPort_;
    QComboBox *in_, *out_, *transport_, *srtp_;
    QCheckBox *text_, *autoReg_, *tlsVerify_;
    QListWidget *codecs_;
    QStringList keepCodecs_;
};
