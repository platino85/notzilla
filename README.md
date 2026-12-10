# NotZilla 98

**Un browser web nativo per Windows 98 SE, scritto oggi.**
Ideato e sviluppato da **Antonio Mazzariello**. Software libero, licenza [MIT](LICENSE).

*English summary: NotZilla 98 is a native C99 / Win32 ANSI web browser for Windows 98 SE on a
Pentium II or III. One self-contained .exe with TLS 1.2 (BearSSL), a streaming zero-DOM HTML parser,
256-colour images, tabs, a download manager, site "extractors" that turn JavaScript-heavy sites into
plain pages, and a built-in H.264/AAC video player for PeerTube, archive.org and YouTube. MIT licence.
Contributions welcome; the UI and docs are in Italian, the code comments in English.*

NotZilla 98 traduce il Web moderno (HTTPS, pagine pesanti, siti fatti di JavaScript) in pagine
semplici e sicure che un Pentium II con 64 MB di RAM puo' mostrare. Un solo `.exe`, niente
installazione, niente componenti di Internet Explorer. Interfaccia in italiano, inglese, tedesco e
spagnolo.

## Scaricare

Il pacchetto pronto (`NOTZILLA98-<versione>.zip`) e' nelle **Releases** di questo repository:

- `NOTZILLA98.EXE` per Windows 98 SE / ME (gira anche su XP ... 11);
- `NZ98W11.EXE`, lo stesso browser compilato per Windows 10/11 (avvio CRT standard, ASLR e DEP);
- `NOTZILLA.INI`, `README.TXT`, `CHANGELOG.TXT`, `LICENZE.TXT`.

Requisiti: Windows 98 SE (Winsock 2), Pentium o superiore (niente CMOV, MMX, SSE), 32 MB di RAM
(consigliati 64), 800x600 a 256 colori consigliati.

## Cosa fa

- **HTTPS con TLS 1.2** (BearSSL 0.6) e certificati radice di Mozilla compilati nell'exe: Windows 98
  non ha un archivio certificati utilizzabile.
- **Parser HTML a flusso, zero-DOM**: memoria fissa per pagina, script/stili/SVG/iframe scartati,
  blocchi ripetuti (menu, footer) rimossi, testo convertito da UTF-8 a Windows-1252.
- **Motori di pagina**: Moderno (colori, CSS in linea, tabelle, immagini), Classico HTML 3.2, Solo
  testo. Immagini JPEG/PNG/GIF ridotte a 256 colori con dithering.
- **Estrattori** per i siti che senza JavaScript sarebbero vuoti: YouTube (pagine, canali, feed),
  Reddit (`.json`), Wikipedia mobile, RSS/Atom, Wayback Machine, **PeerTube** (Sepia Search e qualsiasi
  istanza, via API JSON) e **archive.org** (ricerca, elementi, collezioni).
- **NotZilla Video**: lettore MP4 interno. minimp4 + lettore MP4 frammentato proprio, **h264bsd** per
  H.264 Baseline, **OpenH264** (Cisco, BSD) per Main e High, decoder **AAC PacketVideo** per l'audio.
  Uscita a 1 bit, 256 grigi, 256 colori o overlay YUV DirectDraw. `nzmp4:URL` apre qualsiasi MP4.
- **Schede** stile Firefox (fino a 12, quelle in background tengono solo l'indirizzo), **download
  manager** con ripresa, **Preferiti** a cartelle in `NOTZILLA.INI`, Lista di lettura offline, stampa,
  codice QR della pagina, cronologia, modalita' lettura, AdBlock 98.
- Rete in un thread separato con timeout su ogni socket: il pulsante Ferma risponde sempre.
- **JavaScript facoltativo** (spento di default, Visualizza > JavaScript): **QuickJS** (Bellard, MIT)
  con un DOM minimo scritto in JavaScript (`src/domlite.js`). Gli script girano in un thread a bassa
  priorita' con tetti di tempo e memoria, poi la pagina risultante passa al parser normale; Esc ferma
  subito. Note e limiti in [docs/JS-ENGINE-NOTES.md](docs/JS-ENGINE-NOTES.md).

YouTube: pagine e miniature funzionano; la riproduzione oggi e' quasi sempre bloccata da YouTube
("conferma di non essere un bot") per i client senza JavaScript. L'accesso con i cookie e' facoltativo
e spento di default. Per i video usa PeerTube o archive.org.

## Compilare

Su Linux (o MSYS2) con MinGW-w64 a 32 bit. Su Debian/Ubuntu:

```
sudo apt install gcc-mingw-w64-i686-win32 g++-mingw-w64-i686-win32 binutils-mingw-w64-i686 make python3 zip
make            # build/notzilla98.exe       (Windows 98 SE, i586)
make win11      # build/notzilla98-win11.exe (Windows 10/11)
make check98    # audit dell'exe: subsystem 4.10, DLL e API presenti in Win98, nessuna istruzione P6/MMX/SSE
make test       # test sull'host (parser, URL, QR, immagini, estrattori, video) con AddressSanitizer
make test-net   # client HTTPS contro un server TLS locale (python3 tests/tls_server.py)
make release    # build/NOTZILLA98-<versione>/ e .zip
```

Le regole che ogni modifica deve rispettare (in gran parte le controlla `make check98`):

- codice i586: `-march=i586 -mtune=pentium2`, niente CMOV/MMX/SSE; entry point proprio
  (`src/startup.c`, `-nostartfiles`) perche' l'avvio precompilato di MinGW contiene CMOV;
- solo API ANSI presenti in Windows 98 SE; importa KERNEL32, USER32, GDI32, COMDLG32, WINMM e
  MSVCRT; `ws2_32.dll` e `ddraw.dll` sono caricate a runtime;
- `snprintf` e' `sb_snprintf` (`src/compat.h`): l'msvcrt di Win98 non termina le stringhe troncate;
- su Win9x `CreateThread` vuole un puntatore all'id del thread non NULL;
- nessun oggetto GDI creato per pagina, palette 256 colori, limiti di RAM fissi, nomi file 8.3 in
  `%TEMP%`;
- ogni nuova libreria deve avere una licenza compatibile con MIT (niente GPL/AGPL nell'exe).

## Struttura

```
src/            codice di NotZilla 98 (C99)
  main.c          navigazione, caricamento pagine, comandi
  ui_*.c          finestra, toolbar/sidebar/stato (ui_chrome), schede (ui_tabs), moduli (ui_forms)
  stream_parser.c lexer HTML a flusso -> token binari, hash FNV-1a
  net_tls.c       HTTP/1.1 + BearSSL; net_async.c thread di rete ed entropia
  extractors.c    YouTube, Reddit, RSS, Wikipedia, PeerTube, archive.org -> HTML semplice
  video_core.c    MP4/fMP4 + h264bsd/OpenH264 + AAC -> fotogrammi su disco; video_win.c finestra video
  ddoverlay.c     overlay YUV DirectDraw (DX3); download.c download manager; prefs.c NOTZILLA.INI
  lang*.c         T("testo italiano") -> lingua scelta; tabella generata da tools/
  trust_anchors.c certificati radice (generato, MPL 2.0)
res/            icone e bitmap a 16 colori VGA, notzilla.rc
tools/          check98.sh, make_art.py, make_tas.sh, lang_catalog.py + make_lang.py
tests/          test portabili sull'host e file di prova
dist/           file del pacchetto: NOTZILLA.INI, README.TXT, CHANGELOG.TXT, LICENZE.TXT
docs/           note tecniche e di progetto
vendor/         librerie di terze parti, ognuna con la sua licenza
```

## Traduzioni

I testi dell'interfaccia sono scritti in italiano dentro `T("...")` (Windows-1252) o `TH("...")`
(UTF-8, per le pagine HTML). Il testo italiano e' la chiave: le traduzioni stanno in
`tools/lang_catalog.py`, e `python3 tools/make_lang.py` rigenera `src/lang_table.h`. Un testo senza
traduzione resta in italiano.

## Stato e prove

Il codice portabile (parser, rete TLS, estrattori, decodifica video) e' provato sull'host con
AddressSanitizer. L'interfaccia si prova su Windows 98 SE e Windows 11 veri (Wine non basta).
Da provare ancora su hardware vero: l'overlay DirectDraw e la velocita' dei video Main/High su un
Pentium II (consigliati 240p e 160x120 nel lettore).

Idee aperte per chi vuole contribuire: fogli di stile esterni, dimensione del testo nel motore
Classico, traduzione delle pagine about:info/ponte/test, altre lingue.

## Licenza

NotZilla 98 - Copyright (c) 2026 Antonio Mazzariello - licenza MIT ([LICENSE](LICENSE)).

Le librerie in `vendor/` mantengono la loro licenza (testi completi in `dist/LICENZE.TXT` e nella
cartella di ogni libreria): BearSSL (MIT), QR Code generator di Nayuki (MIT), stb_image (pubblico
dominio / MIT), minimp4 (CC0), h264bsd (Apache 2.0 / MIT), decoder AAC PacketVideo da Android (Apache
2.0), OpenH264 (BSD 2 clausole), QuickJS (MIT). `src/trust_anchors.c` deriva da `certdata.txt` di Mozilla (MPL 2.0).
