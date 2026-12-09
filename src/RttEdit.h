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
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTextCursor>

// Textfält för realtidstext.
//  - lokalt läge: varje tecken skickas direkt via textTyped() (T.140: \b = backsteg,
//    U+2028 = ny rad). Markören hålls i slutet så att motpartens bild alltid stämmer.
//  - fjärrläge: skrivskyddat, fylls av appendRemote().
class RttEdit : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit RttEdit(bool local, QWidget *parent = nullptr) : QPlainTextEdit(parent), local_(local)
    {
        setReadOnly(!local);
        setAttribute(Qt::WA_InputMethodEnabled, local);
        setLineWrapMode(WidgetWidth);
    }

    void appendRemote(const QString &text)
    {
        QTextCursor c(document());
        c.movePosition(QTextCursor::End);
        QString run;
        auto flush = [&] { if (!run.isEmpty()) { c.insertText(run); run.clear(); } };
        for (const QChar ch : text) {
            const ushort u = ch.unicode();
            if (u == 0x08) { flush(); c.deletePreviousChar(); lastCr_ = false; }
            else if (u == 0x2028 || u == '\r') { flush(); c.insertBlock(); lastCr_ = (u == '\r'); }
            else if (u == '\n') { if (!lastCr_) { flush(); c.insertBlock(); } lastCr_ = false; }
            else if (u == 0xFEFF || u == 0x07 || (u < 0x20 && u != '\t')) { lastCr_ = false; }
            else { run += ch; lastCr_ = false; }
        }
        flush();
        ensureCursorVisible();
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    }

signals:
    void textTyped(const QString &text);

protected:
    void keyPressEvent(QKeyEvent *e) override
    {
        if (!local_) { QPlainTextEdit::keyPressEvent(e); return; }
        if (e->matches(QKeySequence::Paste)) { paste(); return; }
        if (e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) { e->ignore(); return; }

        switch (e->key()) {
        case Qt::Key_Backspace:
            if (!document()->isEmpty()) {
                moveCursor(QTextCursor::End);
                textCursor().deletePreviousChar();
                emit textTyped(QString(QChar(0x08)));
            }
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            moveCursor(QTextCursor::End);
            insertPlainText(QStringLiteral("\n"));
            emit textTyped(QString(QChar(0x2028)));
            return;
        default:
            break;
        }
        const QString t = e->text();
        if (!t.isEmpty() && t.at(0).isPrint()) typeText(t);
        else e->ignore();
    }

    void inputMethodEvent(QInputMethodEvent *e) override
    {
        if (!local_) { QPlainTextEdit::inputMethodEvent(e); return; }
        if (!e->commitString().isEmpty()) typeText(e->commitString());
        e->accept();
    }

    void insertFromMimeData(const QMimeData *src) override
    {
        if (local_ && src->hasText()) typeText(src->text());
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        QPlainTextEdit::mousePressEvent(e);
        if (local_) moveCursor(QTextCursor::End);
    }

private:
    void typeText(QString t)
    {
        t.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        moveCursor(QTextCursor::End);
        insertPlainText(t);
        t.replace(QChar('\n'), QChar(0x2028));
        emit textTyped(t);
    }

    bool local_;
    bool lastCr_ = false;
};
