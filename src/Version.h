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

// Programmets versionsnummer (visas under Hjälp -> Om RTTphone och i exe-filens egenskaper).
// Höj vid varje ny version.
#define RTTPHONE_VER_MAJOR 0
#define RTTPHONE_VER_MINOR 2
#define RTTPHONE_VER_PATCH 0

#define RTTPHONE_STR2(x) #x
#define RTTPHONE_STR(x) RTTPHONE_STR2(x)
#define RTTPHONE_APP_VERSION \
    RTTPHONE_STR(RTTPHONE_VER_MAJOR) "." RTTPHONE_STR(RTTPHONE_VER_MINOR) "." RTTPHONE_STR(RTTPHONE_VER_PATCH)
