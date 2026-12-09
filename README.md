# RTTphone

A SIP softphone for Windows 11 with audio, **real-time text** (**RFC 4103 / T.140**), **TLS**, **SRTP** and **STUN**.
Built on **PJSIP/PJMEDIA** with a **Qt 6** user interface.

Copyright (C) 2026 Erik Zetterström

## License

RTTphone is free software, licensed under the **GNU General Public License, version 3 or (at your option) any later version** (`GPL-3.0-or-later`). See [`COPYING`](COPYING) for the full text. The program comes with **no warranty**.

**PJSIP/pjproject and Qt are not included in this repository.** They are downloaded and built separately (see below) and remain under their own licenses.

## Features

- Registration (digest authentication), UDP, TCP and **TLS** (Windows Schannel), incoming and outgoing calls
- **Audio codecs**: everything your pjproject build contains (G.711 PCMU/PCMA, G.722, GSM, iLBC, Speex, L16, ...). Choose and order them under Settings → Audio. G.711 uses built-in code; the other codecs go through PJMEDIA.
- DTMF (RFC 4733) with an on-screen keypad
- **SRTP** (SDES key exchange, AES_CM_128_HMAC_SHA1_80/_32) for audio and text: Off / Optional / Required
- **STUN** for SIP (UDP) and media. It is used only when "Advertised local IP" is empty and the peer is not on a local network.
- Real-time text (T.140) with RED redundancy, 300 ms buffering and a BOM at the start of the stream
- The status bar shows transport, codec and whether the call is encrypted

## Building (Windows)

Requirements: Visual Studio 2022 or later (C++), CMake 3.21 or later, Qt 6 (MSVC 64-bit), and pjproject (tested with 2.17).

1. Download pjproject from <https://github.com/pjsip/pjproject> and copy `docs/config_site.h` to `pjproject/pjlib/include/pj/config_site.h`. This enables Schannel TLS and SRTP.
2. Build pjproject completely (**Release | x64**) from `pjproject-vs14.sln`. The UWP/WinRT sample projects may fail; they are not needed. The third-party projects (srtp, gsm, ilbc, speex, ...) are part of the solution.
3. Build RTTphone:

```
cmake -S . -B build -DPJPROJECT_ROOT=C:/src/pjproject -DCMAKE_PREFIX_PATH=C:/Qt/6.x.x/msvc2022_64
cmake --build build --config Release
```

The executable is `build/Release/RTTphone.exe`. `windeployqt` runs automatically after the build.
If your pjproject `.lib` files are named differently, adjust `PJ_LIB_SUFFIX` in `CMakeLists.txt`.

Rebuild RTTphone with `--clean-first` whenever pjproject's `config_site.h` changes.

## Usage

- **Account:** Settings → Account. Enter user, password and domain. Call a number or `sip:name@domain`. The "Your text" field is enabled when the peer has negotiated T.140.
- **TLS:** choose transport TLS and usually put the server's TLS port in the domain field (for example `sip.example.com:5061`). For a self-signed server certificate, clear "Verify server certificate" or provide a CA file. Incoming TLS needs your own certificate and key; the TLS listener uses the SIP port + 1.
- **SRTP:** use it together with TLS, since keys are exchanged in the SDP. On Asterisk: `media_encryption=sdes`.
- **STUN:** for example `stun.l.google.com:19302`.
- Saving settings restarts the SIP stack; an ongoing call is ended.
- SIP log: `%TEMP%\rttphone-pjsip.log`.

## Known limitations

- TLS, SRTP, STUN and the extra codecs are compile-checked but have had limited testing. Please report problems together with the log file.
- No DNS SRV, no ICE, no DTLS-SRTP, no video.
- The password is stored in clear text in the Windows registry.
- Only Windows is supported at the moment (macOS may follow).
