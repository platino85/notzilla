# Optional JavaScript in NotZilla 98: notes so far

**Status (0.5):** QuickJS is integrated, optional and off by default (Visualizza > JavaScript). The code is in `src/nzjs.c` (engine host), `src/domlite.js` (minimal DOM), `src/js_page.c` (worker thread, network, Stop), `src/qjs_win98.c` (maths and vsnprintf for Win98/Pentium) and `vendor/quickjs/`. The rest of this file is the evaluation that led there, plus the TODO list for 0.6.

## Goal

Run page scripts on Win98 SE with a Pentium II or III and 64 to 256 MB of RAM. The feature must be optional and off by default, with caps on time, RAM, timers and requests, and a Stop button that works. The licence must allow closed or open freeware, so MIT, BSD, ISC and public domain are fine. GPL and AGPL are not.

## Engines compared

All builds used MinGW i686 with `-march=i586 -mtune=pentium2`, no SSE or MMX, and `WINVER=0x0400`. The engine object files contain no CMOV, SSE or FCOMI. Any P6 opcodes found came only from the stock MinGW CRT, which the main build already replaces with `startup.c`.

| Engine | Licence | JS level | Win98 imports | Size added to the exe (-O2) | Host bench* | RAM base / bench peak |
|---|---|---|---|---|---|---|
| Duktape 2.7.0 | MIT | ES5.1 | OK once `DUK_USE_DATE_TZO_WINDOWS_NO_DST` is set (the default imports NT-only `SystemTimeToTzSpecificLocalTime`) | +310 KB | 42 ms | 63 KB / 2.8 MB |
| MuJS (last GitHub commit 05cd646) | ISC | ES5 | OK. It has no interrupt hook, so we added a 3-line one in `jsrun.c` | +248 KB | 31 ms | 143 KB / 4.1 MB |
| QuickJS-ng (master, Dec 2026) | MIT | ES2023+ | Fails to link as shipped (`InitOnceExecuteOnce` and `ConditionVariable` are Vista+). Works with Atomics turned off | +950 KB | 23 ms | 152 KB / 3.8 MB |
| **QuickJS (Bellard) 2026-06-04** | MIT | ES2023+ | OK with `NZ_NO_ATOMICS` (a 2-line patch, see `jslab/vendor/quickjs`) | +900 KB at -O2, **+555 KB at -Os** (+313 KB zipped) | **15 ms** | 150 KB / 3.3 MB |
| Elk | AGPL or commercial | ES subset | n/a | n/a | n/a | rejected because of the licence |

\*`bench.js` covers fib(22), building and searching a 5000-item string with regexes, JSON stringify and parse of about 150 KB, and a 3000-node tree. It ran on a modern Xeon core, i586 code, best of 5 runs.

**P2 and P3 estimate (not measured on real hardware):** interpreter code runs about 30 to 50 times slower on a P2-300 than on that Xeon, and about 20 to 30 times slower on a P3-600. That puts the bench at about 0.5 to 0.8 s on a P2-300 with QuickJS. Compiling jQuery 1.12 (97 KB) takes 9 ms on the host, so about 0.3 to 0.5 s on a P2. The PeerTube front-end (1.5 MB of modules) takes 117 ms to compile on the host, so about 4 to 6 s on a P2 just to parse it.

**Decisive point:** current sites ship ES2017+ code (arrow functions, classes, async, modules). Duktape and MuJS fail with a syntax error on line 1 of the framatube bundle and on any arrow function. Only QuickJS can parse what sites ship today. **The recommended engine is QuickJS (Bellard), built with -Os and with Atomics turned off.**

Interrupts were tested on all engines with `while(true){}`, using a 300 ms cap. All of them stopped cleanly.

## Prototype (`/mnt/project-files/jslab/`)

The prototype is QuickJS plus `src/domlite.js`, a DOM written in JS of about 480 lines. It takes a snapshot: it parses the HTML, runs the scripts in order, fires DOMContentLoaded and load, then runs promises and timers on virtual time, so nothing actually waits. It then serializes the HTML and hands it to the classic renderer. There is no layout, no computed CSS and no live interaction.

`src/nzjs.c` and `nzjs.h` provide the host API: a caps struct (8 s, 16 MB, 300 timers, 24 requests, 2 MB per response), `nzjs_stop_flag` for Stop from the UI thread, a 256 KB JS stack, and a partial snapshot even after Stop or a cap is hit. Network access goes through a `fetch` callback. In the browser this callback would be `net_tls`; the CLI uses `tests/fixtures.txt`. `make` builds `build/nzjs.exe` (Win98 console, 648 KB) and a Linux build for the tests. `/mnt` is noexec, so copy the tree to `/tmp` before running `make test`.

Host results:
- `t1_fetch_moderno`: class, async/await, fetch, template literals, `?.` and `??` rendering real framatube JSON. 6 ms, 735 KB.
- `t2_jquery`: jQuery 1.12 with `$(fn)`, addClass, attr, html and getJSON all working. 15 ms, 1.4 MB.
- `t3_docwrite_timer`: document.write, setInterval with clearInterval, and setTimeout changing the title. OK.
- `t4_ciclo_infinito`: stopped at 8000 ms with a partial snapshot. `t5_memoria`: stopped at 16 MB with no crash.
- `t6_spa_moduli`: `type="module"` scripts are skipped. A module loader is not done yet.

Not done yet:
- Module loader
- Wiring into `net_async` and the UI (a menu toggle, off by default, and the Stop button)
- Real timings on a P2
- Supplying math functions from msvcrt so that `check98` stays clean
- Precompiling `domlite.js` to bytecode

## What it could make usable, and what it could not

- **Realistic:** older sites built on jQuery, Prototype or document.write. Pages that fill their content with fetch or XHR plus innerHTML. Menus and tabs built at load time. Simple Cloudflare-style "please wait" redirects, perhaps.
- **Not realistic:** Angular, React and Vue SPAs such as the PeerTube front-end (framatube), Google login, hCaptcha and reCAPTCHA. These need a near-complete DOM, layout and events, plus MB-sized bundles that take tens of seconds on a P2. For PeerTube, the REST API extractor already in NotZilla is the right approach.
- **Comparison:** K-Meleon 76 on Goanna 3 (roytam1, a Pale Moon 27 fork) is the ceiling. It is a full Gecko-class engine and needs XP and much more than a P2. They also ship FFmpeg as separate "lite" DLLs without SSE, which is a useful pattern for optional components.

## YouTube and BotGuard

- K-Meleon plays YouTube on Antonio's Win11 PC because it runs YouTube's whole web player: BotGuard, PO token, signature and n-parameter, plus cookies.
- **Signature and n-parameter challenges:** yt-dlp's EJS solver officially supports QuickJS (2023-12-09 or later) and quickjs-ng as runtimes ([yt-dlp-ejs](https://pypi.org/project/yt-dlp-ejs/)). So QuickJS inside NotZilla could solve these challenges itself, without a bridge PC. This is the most useful YouTube outcome of a JS engine.
- **BotGuard and PO token:** the known open tools run it on V8 with web APIs but no full DOM ([rustypipe-botguard](https://docs.rs/crate/rustypipe-botguard/0.1.2/source/src/lib.rs) uses deno_core, and it requires a WebKit user agent). Running it on QuickJS with domlite is possible in principle but untested. It would be slow (an obfuscated VM, plausibly tens of seconds on a P2) and fragile, because Google changes it often. It also does not guarantee anything: LOGIN_REQUIRED depends on the IP, the client and the cookies as well. Treat it as an experiment, not a promise.

## How it works in 0.5

The page is shown normally first, or in Text Reading Mode if it is an empty JS shell. If JavaScript is on (`[Opzioni] JavaScript=` 0 off, 1 only pages that are empty without JS, 2 all pages), `jsp_start()` copies the raw HTML and runs `nzjs_render()` in a worker thread at BELOW_NORMAL priority. The scripts run there, external scripts and fetch/XHR go through `net_fetch()`, and known trackers are skipped. The worker then posts `WM_NZJS_DONE`. The UI shows the snapshot only if it has at least 200 characters of text; otherwise it keeps what is on screen. Stop, a new page or a new tab abandon the job at once (`jsp_stop()`), and the late result is freed unseen. The caps are `[JavaScript] TempoMax=15` (seconds) and `MemoriaMB=16`, plus 300 timers and 24 requests per page, a 2 MB limit per response and a 256 KB JS stack.

## TODO for 0.6

- Measure on a real P2/P3 and tune the default caps.
- Module scripts (`type="module"`) are skipped: a module loader over net_fetch is needed.
- Cookies are not sent with the scripts' requests, and `document.cookie` is local to the page.
- No live interaction yet: clicks on the snapshot do not run JS event handlers. A "re-run with this click" mode could reuse the job.
- Forms built by scripts work only if they end up in the snapshot as plain HTML forms.
- External CSS is not loaded, so `getComputedStyle` returns only inline styles.
- Precompile `domlite.js` to QuickJS bytecode to save about 30 ms on a P2 at every page.
- YouTube: try the yt-dlp EJS signature/n solver on QuickJS (see above).
