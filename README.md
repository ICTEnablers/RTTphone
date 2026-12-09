# RTTphone 0.2.0

SIP-telefon för Windows 11 med ljud, **realtidstext** (**RFC 4103 / T.140**), **TLS**, **SRTP** och
**STUN**, byggd på **PJSIP/PJMEDIA** med **Qt 6**-gränssnitt. (Tidigare namn: RttPhone.)

Licens: **GNU GPL v3 eller senare** (`GPL-3.0-or-later`). Lägg licenstexten i `COPYING`.

## Funktioner

- Registrering (digest), UDP, TCP och **TLS** (Schannel), inkommande/utgående samtal
- **Ljudcodecs**: alla som ditt pjproject-bygge innehåller (G.711 PCMU/PCMA, G.722, GSM, iLBC,
  Speex, L16 m.fl.). Välj och prioritera under Inställningar → Ljud. G.711 sköts av egen kod,
  övriga via PJMEDIA:s codecs. DTMF (RFC 4733) med knappsats i fönstret.
- **SRTP** (SDES, AES_CM_128_HMAC_SHA1_80/_32) för både ljud och text: Av / Valfritt / Obligatoriskt
- **STUN** för SIP (UDP) och media; används bara om "Annonserad lokal IP" är tom och motparten
  inte finns på lokalnätet
- Realtidstext T.140 med RED, 300 ms buffring, BOM i början av strömmen
- Statusraden visar transport, codec och om samtalet är krypterat

## Bygga

1. Kopiera `docs/config_site.h` till `pjproject/pjlib/include/pj/config_site.h` och **bygg om
   pjproject helt** (Release | x64). Den nya filen slår på Schannel-TLS och SRTP.
   Bygg även third_party-projekten (srtp, gsm, ilbc, speex ...) – de ingår i `pjproject-vs14.sln`.
2. CMake som tidigare:

```
cmake -S . -B build -DPJPROJECT_ROOT=D:/pjproject-2.17 -DCMAKE_PREFIX_PATH=D:/Qt/6.x.x/msvc2022_64
cmake --build build --config Release
```

Nytt i CMakeLists.txt: RC/qrc (ikon, versionsinfo), include-kataloger för libsrtp, extra
länkbibliotek `secur32 crypt32 ncrypt bcrypt`. Programfilen heter nu `RTTphone.exe`.
Sparade inställningar behålls (samma registernyckel).

## Användning

- **TLS**: välj transport TLS, ange vanligtvis serverns TLS-port i domänfältet (t.ex. `sip.example.com:5061`).
  Självsignerat servercertifikat: avmarkera "Verifiera servercertifikat" eller ange CA-fil.
  Inkommande TLS kräver eget certifikat + nyckel (TLS-lyssnaren använder SIP-port + 1).
- **SRTP**: kombinera med TLS (nycklarna skickas i SDP). Asterisk: `media_encryption=sdes`.
- **STUN**: t.ex. `stun.l.google.com:19302`.
- Ändrade inställningar startar om SIP-stacken (pågående samtal avslutas).
- SIP-logg: `%TEMP%\rttphone-pjsip.log`.

## Kända begränsningar

- Nya funktioner (TLS/SRTP/STUN/codecs) är kompileringskontrollerade mot pjproject 2.17 men
  ännu inte provkörda på Windows; skicka loggarna om något beter sig fel.
- Ingen DNS-SRV, ingen ICE, ingen DTLS-SRTP.
- Lösenordet sparas i klartext i registret.
