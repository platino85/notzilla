# Note tecniche (storiche)

> Appunti scritti durante lo sviluppo, fino alla versione 0.4. Alcune parti sono superate
> (per esempio il decoder AAC Helix, sostituito dal decoder PacketVideo, e le istanze Invidious/Piped,
> oggi quasi tutte bloccate). Il README principale descrive lo stato attuale.


Browser testuale nativo e autonomo (un solo `.exe`, `notzilla98.exe`) per **Windows 98 SE**, scritto in
C99 + Win32 ANSI, con l'interfaccia del mockup NotZilla 98. Il motore interno si chiama Win98 SafeBrowser.
Niente JavaScript, ActiveX, MSHTML o componenti di Internet Explorer: tutto ciò che arriva dalla rete
è trattato come testo inerte.

## Interfaccia NotZilla 98

Segue l'immagine di riferimento di Antonio (dicembre 2026), pensata per 800x600 (4:3):

- Barra menu: File, Modifica, Visualizza, Vai, Preferiti, Strumenti, Notizie, Aiuto.
- Toolbar con icone 32x32 ed etichette: Indietro e Avanti (con freccetta per l'elenco delle
  pagine visitate), Ferma, Ricarica, Home | Diretto / Ponte, Codice QR | Preferiti, Stampa,
  Download (salva la pagina tradotta in .TXT). A destra il throbber: il T-rex che sputa fuoco sul
  mappamondo con la scritta N98, animato durante il caricamento.
- Barra Links con i preferiti principali (Wikipedia, FrogFind, 68k.news, The Old Net, Google
  News IT, r/windows98, Meteo, YouTube Extract), ognuno con la sua iconcina.
- Riga "Indirizzo:" con casella a discesa (pagine della sessione) e pulsante **VAI!**.
- **Centro NotZilla** (barra laterale chiudibile) con tre schede: *Segnalibri* (albero a cartelle:
  Retro Web, Notizie & Ricerca, Community, Estrattori Rapidi, Strumenti & Utility, Barra Links),
  *Estrattori* (traduttore attivo, interruttori Dieta Web / Solo Testo / AdBlock 98 / Ponte,
  stato TLS e RAM della pagina), *Cronologia*.
- Barra di stato a 4 pannelli: lucchetto e "TLS 1.2 OK (BearSSL 0.6)" | avanzamento o
  "Completato (KB) in s" | "Ponte Web: Disattivato (Diretto)" | "CPU: Pentium III - 32-bit Win32"
  (rilevata con CPUID).
- Tutto disegnato con GDI in classi di finestra proprie (`ui_chrome.c`), senza comctl32. Le
  icone (`tools/make_art.py`) usano solo i 16 colori VGA: identiche a 16, 256 e milioni di colori.
- Opzioni e Preferiti salvati in `NOTZILLA.INI` accanto all'exe (`P<n>=cartella|nome|url`); se la cartella del
  programma non e' scrivibile (es. Programmi su Windows 10/11) in `Documenti\NotZilla98\`, insieme a `OFFLINE\`
  (Lista di lettura). Le pagine gia' salvate in `C:\NOTZILLA98\OFFLINE` continuano a essere usate.
- Il Ponte Web e il motore Proxy Remoto restano disattivati finché non si configura un server
  ponte (`[Ponte] Host=` nell'INI): il browser funziona da solo.

## Stato

| Modulo | Stato |
|---|---|
| `stream_parser.c` – lexer a flusso zero-DOM + FNV-1a + deduplica | ✅ completo, testato |
| `qr_render.c` – QR (Nayuki) + disegno GDI `Rectangle` | ✅ completo, QR verificato con decoder |
| `url.c` – URL, anti-tracking `utm_*`, redirect DuckDuckGo/Google | ✅ completo, testato |
| `net_tls.c` – HTTP/1.1 + BearSSL 0.6 (TLS 1.2), timeout, Stop, redirect, chunked | ✅ completo, testato con server TLS locale |
| `net_async.c` – thread di download, WM_NET, entropia (CryptoAPI + eventi) | ✅ scritto, compila |
| `json.c` + `extractors.c` – YouTube, Reddit, RSS/Atom | ✅ completo, testato su campioni sintetici |
| `image.c` – stb_image con limiti RAM, 24 bpp o 8 bpp con dithering | ✅ completo, testato |
| `ui_win98.c` / `ui_chrome.c` / `ui_forms.c` / `ui_tabs.c` – interfaccia, motore Moderno, form, schede | ✅ scritto, compila (da provare su Win98) |
| `main.c` – navigazione, caricamento asincrono, miniature, blocco SPA | ✅ scritto, compila |
| `prefs.c` / `print.c` – NOTZILLA.INI, Preferiti a cartelle, stampa | ✅ scritto, compila |

Da sapere: i siti veri non sono raggiungibili dall'ambiente di sviluppo, quindi gli estrattori
sono stati provati su campioni costruiti a mano (struttura JSON di YouTube e Reddit del 2024-2026).
Se YouTube cambia il formato, la pagina viene comunque mostrata come testo o bloccata con QR.

## Struttura

```
win98safe/
├── Makefile                  cross-compilazione MinGW-w64 + test sull'host
├── src/
│   ├── app.h                 stato condiviso dell'applicazione, comandi, ID controlli
│   ├── main.c                WinMain, navigazione, cronologia, caricamento pagine
│   ├── ui_win98.c            finestra, menu, layout del testo, vista scorrevole, popup QR
│   ├── ui_chrome.c           toolbar, throbber, Links, Centro NotZilla, barra di stato
│   ├── stream_parser.c/.h    lexer HTML a flusso -> token binari, hash FNV-1a
│   ├── net_tls.c/.h          HTTP/1.1 su Winsock 2 + BearSSL (portabile, testato)
│   ├── net_async.c/.h        thread di rete + entropia per BearSSL
│   ├── trust_anchors.c/.h    120 certificati radice Mozilla (generati con tools/make_tas.sh)
│   ├── json.c/.h             lettore JSON senza albero (limiti, mai oltre il buffer)
│   ├── extractors.c/.h       estrattori YouTube / Reddit / RSS-Atom
│   ├── image.c/.h            JPEG/PNG -> DIB con limiti di memoria
│   ├── qr_render.c/.h        generazione QR + disegno GDI
│   ├── url.c/.h              URL: parse, resolve, file locali, anti-tracking
│   ├── prefs.c, print.c      NOTZILLA.INI, stampa
│   └── compat.c/.h, startup.c   snprintf per msvcrt di Win98, entry point senza CMOV
├── res/                      icone e bitmap (solo 16 colori VGA), notzilla.rc
├── tools/                    make_art.py, check98.sh, make_tas.sh
├── vendor/
│   ├── bearssl/              BearSSL 0.6 (licenza MIT, sorgenti Debian/Ubuntu)
│   ├── qrcodegen/            Nayuki QR-Code-generator (C, licenza MIT)
│   └── stb/stb_image.h       stb_image v2.34 (pubblico dominio / MIT)
└── tests/                    test portabili (parser, url, qr, image, estrattori, rete TLS)
```

## Compilazione

Su Linux (o MSYS2) con MinGW-w64 a 32 bit:

```
make            # -> build/notzilla98.exe  (~630 KB, BearSSL compreso)
make test       # test unitari sull'host con AddressSanitizer
make test-net   # client HTTPS contro un server TLS locale (python3)
make imports    # elenco delle funzioni DLL importate (verifica compatibilità Win98)
make check98    # audit: subsystem, DLL, API post-Win98, istruzioni P6/SSE/MMX, icona
make win11      # build/notzilla98-win11.exe: solo Windows 10/11 (avvio CRT standard, ASLR+DEP, PE 6.0)
make ARCH=pentium2  # opzionale: usa anche CMOV (solo Pentium Pro/II/III e successivi)
```

Parametri chiave: `-Wl,--subsystem,windows:4.10`, `-march=i586 -mtune=pentium2 -mno-sse -mno-sse2 -mno-mmx -mno-3dnow`
(gira su Pentium II e III, ottimizzato per il loro core P6; niente SSE anche sul Pentium III),
`WINVER=0x0400`, libgcc statica, entry point proprio (`src/startup.c`, `-nostartfiles`): il codice
di avvio precompilato di MinGW-w64 contiene istruzioni CMOV che su un Pentium originale danno
"Illegal Instruction". Risorse (`res/notzilla.rc`) compilate con `windres`: icona 16x16 e 32x32 in 16 e 256 colori
(formato BMP, non PNG), bitmap della toolbar e del throbber, version info; si rigenerano con
`python3 tools/make_art.py res`. L'eseguibile importa solo `KERNEL32`, `USER32`, `GDI32` e
`COMDLG32` e `msvcrt.dll` (tutte presenti in Win98 SE); `ws2_32.dll` viene caricata a runtime, così il
programma parte anche su un Windows 95 senza Winsock 2.

## Uso

- `notzilla98.exe` apre la pagina iniziale; `notzilla98.exe C:\percorso\pagina.html` apre un file.
- Barra indirizzi: un URL, un percorso locale o parole da cercare (FrogFind; `[Ricerca] Motore=ddg` per DuckDuckGo).
  Mentre scrivi propone gli ultimi 20 indirizzi, i Preferiti e la cronologia (es. "wiki" -> it.wikipedia.org)
  e completa il nome del sito come IE 5. La freccia della barra mostra gli ultimi 20 indirizzi.
- Motori (Visualizza > Motore): **Moderno** (predefinito: colori, CSS semplice, tabelle a colonne, immagini),
  Classico HTML 3.2, Solo Testo / Lynx, Proxy Remoto (solo con Ponte).
- Visualizza > Dimensione testo (5 misure, motore Moderno), Mostra immagini (ON/OFF; da spento, clic sul
  segnaposto `[Immagine: ...]` o tasto destro > Mostra immagine), Modalita' lettura (F9).
- Schede: fino a 5, Ctrl+T nuova, Ctrl+W chiudi, Ctrl+Tab passa alla successiva, "+" e "x" sulla barra delle schede.
  Le schede in secondo piano tengono cronologia e posizione e si ricaricano quando le riapri (RAM).
- Tasti: F5 aggiorna, Esc ferma, F1 guida, F9 lettura, Ctrl+O apri, Ctrl+P stampa, Ctrl+D preferiti,
  Ctrl+S salva (HTML o testo), Ctrl+Maiusc+S Lista di lettura, F6 / Ctrl+L barra indirizzi,
  Alt+<- / Alt+-> o Backspace per la cronologia, Tab / Maiusc+Tab tra i collegamenti (Invio li apre),
  Ctrl+A / Ctrl+C selezione e copia, PagSu/PagGiu/Spazio per scorrere.
- Pulsante **QR Code**: mostra il QR della pagina corrente per aprirla sul telefono.
- `about:test` e' una pagina di prova del parser (script, SVG, tracker, deduplica, form).


## Lingue

- Interfaccia in **italiano, inglese, tedesco e spagnolo**: alla prima apertura NotZilla chiede la lingua (proposta
  quella di Windows), poi si cambia da **Strumenti > Lingua / Language**; salvata in `[Opzioni] Lingua=it|en|de|es`.
- `T("testo italiano")` restituisce il testo nella lingua scelta (Windows-1252), `TH()` lo stesso in UTF-8 per le
  pagine HTML; il testo italiano e' la chiave, quindi un testo non tradotto resta in italiano.
- Traduzioni in `tools/lang_catalog.py`; `python3 tools/make_lang.py` rigenera `src/lang_table.h`.
  Pagina iniziale, Guida e pagina "nessun testo" sono in `src/lang_pages.c`. Restano in italiano: about:info,
  about:ponte, about:test e i messaggi di errore di rete/TLS di basso livello.

## Siti JavaScript gestiti direttamente (senza proxy)

- **YouTube diretto** (predefinito, `[YouTube] Pagine=diretto`; `istanze` = come prima via Invidious/Piped):
  - video (`watch?v=`, `youtu.be`, `/shorts/`): `m.youtube.com` con User-Agent mobile; titolo, descrizione, miniatura
    dai tag `og:` (+ descrizione completa, autore, visualizzazioni da `ytInitialPlayerResponse`, correlati da
    `ytInitialData` anche nella forma `\x7b` di m.youtube.com); miniatura 320x180 retinata a 256 colori + QR;
  - canali `/channel/UC..`, `/user/..`, playlist: feed RSS `youtube.com/feeds/videos.xml`; `/@nome` e `/c/nome`:
    la pagina serve solo a trovare l'id del canale, poi il feed;
  - home: i feed dei canali in `[YouTube] Canali=UC..,UC..` (predefiniti: LGR, The 8-Bit Guy, Kurzgesagt, YouTube),
    una richiesta per canale, video piu' recenti per primi; ricerca: `results?search_query=` (ytInitialData);
  - se YouTube non risponde, ultima risorsa: le istanze Invidious/Piped.
- **Reddit**: `.json?raw_json=1` aggiunto da solo, post + albero dei commenti a elenchi annidati (ripiego old.reddit.com).
- **Wikipedia** (e Wikizionario, Wikiquote, ...): `it.wikipedia.org` diventa `it.m.wikipedia.org`.
- **Wayback Machine**: `/web/DATA/` diventa `/web/DATAif_/` (pagina archiviata senza la barra del sito).
- **Modalita' Lettura Testo**: se una pagina e' fatta solo di JavaScript, NotZilla rilegge il codice HTML gia' scaricato
  (primo MB) e ne estrae title, h1-h4, p, li, blockquote, link e i dati JSON-LD (headline/articleBody). La pagina
  "Nessun testo" con il QR resta solo se non c'e' davvero testo. Le pagine fatte di immagini e link (siti anni '90)
  non vengono piu' scambiate per siti JavaScript.

## NotZilla Video (YouTube senza JavaScript)

- Sulla pagina di un video YouTube c'e' il link **>> Guarda il video qui**; oppure scrivi `yt:ID` nella barra indirizzi.
- NotZilla non contatta youtube.com per il video: chiede il flusso a un'istanza **Invidious** (`/api/v1/videos/ID?local=true`)
  o **Piped** (`/streams/ID`). Le pagine youtube.com (home, ricerca, video) passano dalle stesse istanze.
- **Elenco di istanze con passaggio automatico**: NotZilla prova le istanze una dopo l'altra (fino a 8 per pagina);
  quella che risponde diventa la prima e viene ricordata in `[Video] Ultima=`. Ordine: `Ultima`, `Istanza`, `Riserva`,
  `Istanze` (tutte accettano piu' indirizzi separati da virgole), poi quelle incorporate (invidious.nerdvpn.de,
  invidious.tiekoetter.com, yt.chocolatemoo53.com, inv.nadeko.net, pipedapi.kavin.rocks, api.piped.private.coffee):

      [Video]
      Istanza=https://invidious.esempio.it,https://altra.esempio.org

  (nome con "piped" = API Piped, altrimenti Invidious). Elenco aggiornato: https://docs.invidious.io/instances/
- **Ricerca automatica**: se nessuna risponde, un thread scarica gli elenchi pubblici (api.invidious.io e
  piped-instances.kavin.rocks), prova le istanze nuove con la lista "di tendenza" e, se ne trova una, la aggiunge,
  la salva in `Ultima=` e ricarica la pagina (il player video aspetta il risultato da solo).
- **YouTube diretto per il video** (InnerTube, nessun JavaScript e nessuna decifratura): prima prende il
  `visitorData` da una normale pagina m.youtube.com (contro il "conferma di non essere un bot"), poi prova i client
  ANDROID_VR e VISIONOS. Ogni tentativo finisce in `NZVIDEO.LOG` (accanto a NOTZILLA.INI). Usato se
  le prime 6 istanze non danno il video, e per primo se ha funzionato l'ultima volta. Versione del client in
  `[Video] ClientVersion=` (predefinita 1.65.10: se YouTube la rifiuta, si aggiorna li').
- Download da googlevideo.com a pezzi da 4 MB (`&range=`), come yt-dlp, per evitare rallentamenti e tagli.
- Ogni flusso viene provato (solo intestazioni) prima di iniziare: un'istanza che elenca il video ma non lo serve
  passa alla successiva; per Invidious si prova anche `/latest_version?id=..&itag=18&local=true`.
- Flusso usato: itag 18 (360p MP4, H.264 Baseline + AAC), l'unico con audio e video insieme; viene ridotto alla
  risoluzione scelta. Decodifica: minimp4 (CC0), h264bsd (Apache 2.0), Helix AAC a virgola fissa (RPSL), tutto C, niente SSE.
- Due thread: download in `%TEMP%\NZVxxxx.MP4`, decodifica in `NZVxxxx.FRM` (fotogrammi gia' pronti) + `NZVxxxx.WAV`
  (22050 Hz mono). La finestra riproduce da disco con waveOut e un solo buffer DIB; i file si cancellano a Stop/chiusura.
- Opzioni nella finestra (salvate in `[Video]`): 120x90 / 160x120 / 240x180 / 320x240, 1 bit B/N retinato / 256 grigi /
  256 colori, 6/10/12/15 FPS, Streaming diretto (parte dopo 1,5 s) o Pre-caricamento (aspetta finche' il decodificatore
  non puo' piu' essere raggiunto). Clic sulla barra per saltare nella parte gia' pronta. Spazio = pausa.
- Spazio su disco: circa 14 MB al minuto a 160x120, 12 FPS (controllato prima di partire).

## Antivirus e SmartScreen (Windows 10/11)

- Entrambi gli exe hanno informazioni di versione complete (autore, descrizione, copyright) e un manifest `asInvoker`
  (nessuna richiesta UAC, nessuna virtualizzazione; Windows 98 lo ignora). Nessun packer, nessuna sezione strana.
- `notzilla98.exe` (Win98) usa un punto di ingresso proprio e un'intestazione PE 4.10: e' corretto per il Pentium, ma
  alcuni antivirus lo trovano insolito. Su Windows 10/11 usa `notzilla98-win11.exe`: stesso codice, avvio standard
  MinGW, ASLR e DEP attivi.
- SmartScreen avvisa comunque per ogni exe non firmato e scaricato da poco ("Ulteriori informazioni" > "Esegui
  comunque"); l'avviso sparisce solo con una firma digitale Authenticode o con la reputazione accumulata.

## Come funziona il parser (zero-DOM)

- Macchina a stati byte per byte: si può alimentare con blocchi di qualsiasi dimensione
  direttamente dalla socket (testato con blocchi da 1 byte a 100 KB, risultato identico).
- `<script>`, `<style>`, `<textarea>` sono saltati come testo grezzo; `<svg>`, `<iframe>`,
  `<object>`, `<canvas>`, `<video>`, `<template>`, elementi `hidden` / `display:none` vengono
  scartati con tutto il sottoalbero. Il contenuto degli script può essere inoltrato a un
  "sink" (servirà all'estrattore YouTube per `ytInitialData`).
- Output: lista lineare di token da 12 byte (`TOK_HEADING`, `TOK_TEXT`, `TOK_LINK_START`,
  `TOK_INPUT`, ...). Il testo è convertito da UTF-8 a Windows-1252 per le API GDI `*A`.
- Ogni link è indicizzato con FNV-1a a 32 bit. Ogni blocco (paragrafo, voce di menu, ecc.)
  è hashato: i blocchi ripetuti nella pagina e quelli di `nav/header/footer/aside` già visti
  nella pagina precedente dello stesso sito vengono rimossi e sostituiti da un solo segnaposto.
- Memoria fissa allocata una volta: ~2,4 MB per pagina (token 768 KB, testo 1,5 MB, link 64 KB).
  Oltre il limite la pagina viene troncata, mai riallocata.
- Rilevamento SPA (React/Next/Angular/Nuxt): `id="root"`, `__NEXT_DATA__`, `ng-version`... con
  poco testo -> schermata di blocco con spiegazione e QR dell'URL.

## Regole GDI e memoria

- Nessun oggetto GDI creato per pagina: font, palette e back buffer sono creati una volta
  (il back buffer solo al ridimensionamento) e liberati in `ui_shutdown()`; ogni `SelectObject`
  su DC presi in prestito viene ripristinato prima di `ReleaseDC`/`EndPaint`.
- Schermi a 256 colori: palette fissa 6x6x6 realizzata nella vista (`WM_QUERYNEWPALETTE` /
  `WM_PALETTECHANGED`), immagini convertite a 8 bpp con dithering ordinato sulla stessa palette.
- Immagini: input max 1 MB, max 1024x1024 e 2 MB decompressi (controllati dall'header prima di
  decodificare), allocatore di stb_image con budget di 4 MB; niente SIMD né TLS.

## Note importanti

- **TLS 1.3**: BearSSL supporta TLS 1.0–1.2, non 1.3. TLS 1.2 con ECDHE + AES-GCM/ChaCha20 è
  accettato praticamente da tutti i siti attuali, quindi la barra di stato mostra "TLS 1.2".
- **Data e ora**: i certificati si verificano con l'orologio di Windows. Se la pila della scheda
  madre è scarica, le pagine HTTPS danno "certificato scaduto o non ancora valido".
- **Rete**: il download gira in un thread; la finestra resta cliccabile e Ferma risponde entro
  250 ms. Solo la risoluzione DNS di Win98 non è interrompibile, ma il thread viene abbandonato
  e la finestra è subito libera.
- **Windows 11**: l'exe è a 32 bit e usa solo API presenti da Windows 95, quindi parte anche su
  Windows 11 (con o senza modalità compatibilità). La priorità resta Windows 98 SE.
- Test su Windows reale: il codice è compilato e i moduli portabili testati su Linux (Wine non
  funziona nell'ambiente di sviluppo); l'interfaccia va provata su Windows 98 (o una VM / 86Box).

## Schede (stile Firefox)
- Barra schede disegnata a mano: icona pagina (rotellina mentre carica), titolo, X di chiusura, scheda attiva bianca in grassetto con riga blu, "+" per una nuova scheda. Fino a 12 schede: quelle in secondo piano tengono solo l'indirizzo, la pagina si carica quando la apri.
- Link: clic centrale o Ctrl+clic = nuova scheda in background; Ctrl+Maiusc+clic = nuova scheda davanti. Tasto destro: Apri, Apri in una nuova scheda, Apri in una scheda in background, Apri in una nuova finestra, Copia indirizzo, QR.
- Sulla barra: clic centrale chiude, trascina per spostare, doppio clic sul vuoto = nuova scheda, tasto destro = Ricarica / Duplica / Copia indirizzo / Chiudi / Chiudi le altre / Chiudi a destra / Riapri scheda chiusa.
- Tasti: Ctrl+T, Ctrl+W, Ctrl+Maiusc+T, Ctrl+Tab, Ctrl+PagSu/PagGiù, Ctrl+1..8, Ctrl+9 (ultima).
