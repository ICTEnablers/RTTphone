/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * RTTphone - SIP telephone with audio and real-time text (T.140, RFC 4103)
 * Copyright (C) 2026 Erik Zetterström
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* Kopiera till <pjproject>/pjlib/include/pj/config_site.h INNAN pjproject byggs (RTTphone 0.2.0). */
#ifndef __PJ_CONFIG_SITE_H__
#define __PJ_CONFIG_SITE_H__

#define PJ_HAS_IPV6                 0
#define PJMEDIA_HAS_VIDEO           0

/* TLS för SIP via Windows egen Schannel - kräver inga externa bibliotek (OpenSSL behövs inte). */
#define PJ_HAS_SSL_SOCK             1
#define PJ_SSL_SOCK_IMP             PJ_SSL_SOCK_IMP_SCHANNEL

/* SRTP via libsrtp som följer med pjproject (third_party/srtp). */
#define PJMEDIA_HAS_SRTP            1

#endif
