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
#include "Version.h"

#include <QApplication>
#include <QIcon>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("RttPhone"));
    QApplication::setApplicationName(QStringLiteral("RttPhone"));      // (oförändrat så att sparade inställningar finns kvar)
    QApplication::setApplicationDisplayName(QStringLiteral("RTTphone"));
    QIcon icon;
    for (int n : {16, 24, 32, 48, 64, 128, 256})
        icon.addFile(QStringLiteral(":/icons/icons/rttphone-%1.png").arg(n));
    QApplication::setWindowIcon(icon);
    QApplication::setApplicationVersion(QStringLiteral(RTTPHONE_APP_VERSION));

    MainWindow w;
    w.show();
    return app.exec();
}
