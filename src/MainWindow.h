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
#include <QMainWindow>

class QLabel;
class QLineEdit;
class QPushButton;
class QPlainTextEdit;
#include <QList>
class RttEdit;
class SipEngine;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private slots:
    void onSettings();
    void onAbout();
    void onCallClicked();
    void onCallState(int state, const QString &text);
    void onRegistration(bool ok, const QString &text);
    void onTextReady(bool available);
    void appendLog(const QString &text);
    void onCallInfo(const QString &text);

private:
    void updateButtons(int state);
    bool startEngine();

    SipEngine *engine_ = nullptr;
    QLineEdit *dial_ = nullptr;
    QPushButton *callBtn_ = nullptr, *answerBtn_ = nullptr, *hangupBtn_ = nullptr;
    QLabel *callStatus_ = nullptr, *regStatus_ = nullptr, *secStatus_ = nullptr;
    QList<QPushButton *> keys_;
    RttEdit *remote_ = nullptr, *local_ = nullptr;
    QPlainTextEdit *log_ = nullptr;
};
