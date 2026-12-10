NotZilla 98 - versione 0.5 (10 dicembre 2026)
==============================================
Ideato e sviluppato da Antonio Mazzariello. Software libero (licenza MIT).

Browser web leggero per Windows 98 SE. Traduce il Web moderno (HTTPS,
pagine pesanti, siti che chiedono JavaScript) in pagine semplici e sicure
che un Pentium II con 64 MB di RAM puo' mostrare.

Non installa nulla e non modifica il sistema: si avvia da qualsiasi cartella.


CONTENUTO DEL PACCHETTO
-----------------------
  NOTZILLA98.EXE     il browser per Windows 98 SE / ME (e anche XP-11)
  NZ98W11.EXE        stessa versione compilata per Windows 10/11
                     (runtime C standard, ASLR/DEP): usala sui PC moderni
  NOTZILLA.INI       configurazione di default, modificabile con il Blocco note
  README.TXT         questo file
  LICENZE.TXT        licenza MIT e licenze dei componenti
  CHANGELOG.TXT      novita' di ogni versione


REQUISITI MINIMI
----------------
  Sistema    Windows 98 SE. Anche ME, 2000, XP, 7, 10 e 11. Windows 95
             OSR2 con Winsock 2 dovrebbe funzionare ma non e' provato.
  Rete       Winsock 2 (gia' presente in Windows 98 SE; su Windows 95
             serve l'aggiornamento "Winsock 2")
  CPU        Pentium, Pentium MMX, Pentium II/III, AMD K6/K6-2 o superiore.
             L'eseguibile non usa CMOV, MMX, SSE, SSE2 ne' 3DNow!
  RAM        32 MB (consigliati 64 MB)
  Disco      circa 2 MB, piu' lo spazio per download e Lista di lettura
  Video      640x480 a 16 colori; consigliati 800x600 a 256 colori o piu'

Nessuna DLL esterna: SSL/TLS (BearSSL), immagini, video e codice QR sono
dentro l'EXE. Usa solo DLL di Windows 98: KERNEL32, USER32, GDI32,
COMDLG32, WINMM, MSVCRT e WS2_32 (Winsock 2, caricata all'avvio).


INSTALLAZIONE
-------------
  1. Copia la cartella dove vuoi (es. C:\NOTZILLA).
  2. Avvia NOTZILLA98.EXE. Al primo avvio chiede la lingua
     (Italiano, English, Deutsch, Espanol).
  3. Le impostazioni restano in NOTZILLA.INI accanto all'EXE. Se la
     cartella e' di sola lettura (CD-ROM, Programmi su Windows 11) il
     browser usa Documenti\NotZilla98.
  Per disinstallare basta cancellare la cartella.


COSA SUPPORTA
-------------
  - HTTP e HTTPS con TLS 1.2 (BearSSL 0.6), certificati verificati con
    l'elenco delle autorita' radice di Mozilla. Le versioni vecchie e
    insicure (SSL 3, TLS 1.0/1.1) sono disattivate.
  - HTML 4/5: testo, titoli, liste, tabelle, colori, moduli (login,
    ricerche), immagini JPEG, PNG e GIF ridotte a 256 colori.
  - CSS: colori e stili scritti nella pagina; i fogli di stile esterni
    sono ignorati.
  - JavaScript: spento di default. Per i siti che ne hanno bisogno,
    NotZilla estrae il testo da solo; per YouTube, Reddit e Wikipedia usa
    le loro versioni leggere (feed, .json, mobile). Da Visualizza >
    JavaScript si puo' accendere il motore QuickJS: esegue gli script
    delle pagine semplici (anche jQuery) in secondo piano, con un tempo
    massimo (15 s) e un limite di memoria (16 MB); Esc lo ferma subito.
    I siti pesanti (Gmail, Angular/React, captcha) restano in Modalita'
    Lettura Testo. Limiti modificabili in NOTZILLA.INI, sezione
    [JavaScript]: TempoMax=secondi, MemoriaMB=megabyte.
  - Schede leggere: fino a 12. Quelle in secondo piano tengono solo
    l'indirizzo e si caricano quando le apri, per risparmiare memoria.
    Clic centrale o Ctrl+clic su un link = nuova scheda in background.
  - Download manager (Strumenti > Download, Ctrl+J): i file .zip, .exe,
    .pdf ecc. si salvano su disco nella cartella che scegli, con barra
    di avanzamento, velocita', tempo mancante, Ferma e Riprova (ripresa
    da dove si era fermato, se il server lo permette). Fino a 3 file
    insieme. Durante lo scaricamento il file si chiama NOME.part.
  - Preferiti in NOTZILLA.INI, sezione [Preferiti], una riga per sito:
        P1=Nome|https://indirizzo
        P2=Cartella|Nome|https://indirizzo
    Numero= dice quante righe leggere. Si possono modificare a mano a
    browser chiuso.
  - Lista di lettura offline, Salva con nome (HTML o testo), Stampa,
    Codice QR della pagina per aprirla sul telefono, cronologia,
    modalita' lettura (F9), dimensione del testo, AdBlock 98.
  - Pulsante Ferma (Esc) sempre attivo; ogni connessione ha un timeout
    e la rete lavora in un thread separato, quindi la finestra non si
    blocca mai in attesa di un server.
  - Lingue: italiano, inglese, tedesco, spagnolo (Strumenti > Lingua).
  - Video senza plug-in, decodificati dall'EXE (MP4 H.264 + AAC):
    PeerTube (ricerca Sepia Search su sepiasearch.org, pagine video,
    canali e playlist di qualsiasi istanza), archive.org (ricerca,
    pagine degli elementi, film del Prelinger Archive) e YouTube (itag
    18). Due decoder: h264bsd per i video Baseline e OpenH264 (Cisco,
    BSD) per Main e High, anche nei file MP4 frammentati di PeerTube.
    Ogni file MP4 si apre anche scrivendo nzmp4:indirizzo nella barra.
    Colori "Overlay YUV (DirectDraw)": la scheda video (TNT2, GeForce 2,
    ATI Rage, Matrox, Voodoo 3...) converte i colori e ingrandisce
    l'immagine, cosi' la CPU fa solo la decodifica. Serve DirectX 3 o
    superiore (Windows 98 SE ha la 6.1); se la scheda non ha l'overlay,
    il lettore torna da solo a 256 colori.
  - Accesso a YouTube facoltativo (Strumenti > Accesso a YouTube):
    si importa un file cookies.txt esportato da un browser moderno. Di
    default e' spento; i cookie restano solo in NZCOOKIE.TXT su questo PC.
    Meglio un account secondario: Google puo' chiedere di nuovo la verifica.


SCORCIATOIE
-----------
  Ctrl+T nuova scheda       Ctrl+W chiudi scheda    Ctrl+Maiusc+T riapri
  Ctrl+Tab scheda seguente  Ctrl+1..9 vai alla scheda
  Ctrl+L / F6 indirizzo     F5 ricarica             Esc ferma
  Alt+Freccia indietro/avanti                       Alt+Home pagina iniziale
  Ctrl+D aggiungi ai Preferiti                      Ctrl+J download
  Ctrl+S salva con nome     Ctrl+Maiusc+S Lista di lettura
  Ctrl+P stampa             F9 modalita' lettura    F1 guida


LIMITAZIONI NOTE
----------------
  - Niente Flash, Java o ActiveX; JavaScript solo facoltativo e di base:
    le applicazioni web (Gmail, mappe, giochi online) non funzionano.
  - TLS 1.3 non c'e': i pochissimi siti che accettano solo TLS 1.3 non
    si aprono; nemmeno i server molto vecchi che conoscono solo TLS 1.0.
  - Fogli di stile esterni ignorati: i siti hanno un aspetto semplificato.
  - Video YouTube: le pagine, i canali e le miniature funzionano, ma la
    riproduzione oggi non e' affidabile (per i video usa PeerTube o
    archive.org, che funzionano senza account). YouTube chiede di "confermare
    di non essere un bot" alle richieste senza account, e le istanze
    pubbliche Invidious/Piped sono quasi tutte bloccate. L'accesso con i
    cookie puo' aiutare ma non e' garantito: senza JavaScript NotZilla non
    puo' usare i flussi "cifrati" che YouTube da' a certi client. Il file
    NZVIDEO.LOG accanto a NOTZILLA.INI registra ogni tentativo.
  - Video Main/High (PeerTube, archive.org): su un Pentium II usa la
    risoluzione piu' bassa (240p) e 160x120 o 240x180 nel lettore.
  - Download fino a 2 GB per file (limite di FAT32: 4 GB).
  - Il riquadro di salvataggio di Windows 98 mostra i nomi lunghi solo
    su dischi FAT32/VFAT.
  - L'EXE non ha firma digitale: Windows 10/11 (SmartScreen) e alcuni
    antivirus possono mostrare un avviso al primo avvio.


LICENZA E CREDITI
-----------------
NotZilla 98 - ideato e sviluppato da Antonio Mazzariello.
Copyright (C) 2026 Antonio Mazzariello. Licenza MIT: software libero e
open source, si puo' usare, copiare, modificare e ridistribuire, anche
dentro altri progetti, lasciando la nota di copyright. Il codice
sorgente completo e' pubblico. Testo completo in LICENZE.TXT.

Componenti di terze parti inclusi nell'EXE (testi completi in LICENZE.TXT):
  BearSSL 0.6               (c) Thomas Pornin - licenza MIT
  QR Code generator         (c) Project Nayuki - licenza MIT
  stb_image                 Sean Barrett - pubblico dominio
  h264bsd (decoder H.264)   Android Open Source Project - Apache 2.0
  OpenH264 2.6.0 (H.264)    (c) Cisco Systems - licenza BSD 2 clausole
  Decoder AAC PacketVideo   Android Open Source Project - Apache 2.0
  minimp4                   lieff - CC0 1.0
  QuickJS (JavaScript)      (c) Fabrice Bellard, Charlie Gordon - licenza MIT
  Certificati radice        Mozilla CA list - MPL 2.0
