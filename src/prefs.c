/*
 * prefs.c - NotZilla 98: options and favourites in NOTZILLA.INI
 *
 * Plain Win95 profile API (Get/WritePrivateProfileStringA), file kept next
 * to the .exe with an 8.3, FAT-safe name. Nothing is written anywhere else
 * (no registry, no temp files).
 */
#include "app.h"
#include "url.h"
#include "extractors.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static char ini[MAX_PATH];

/* Schema 4 (Dec 10 2026, final reorganisation): the Links bar holds the
 * sites used most, the sidebar folders group everything by subject, one
 * folder per kind of site, no duplicate entries inside a folder. */
#define FAV_SCHEMA 4
#define GNEWS "https://news.google.com/rss?hl=it&gl=IT&ceid=IT:it"
#define GNEWS_TECH "https://news.google.com/rss/headlines/section/topic/TECHNOLOGY?hl=it&gl=IT&ceid=IT:it"
static const sb_fav default_favs[] = {
    { "", "Wikipedia",       "https://it.wikipedia.org/" },
    { "", "FrogFind",        "http://frogfind.com/" },
    { "", "68k.news",        "http://68k.news/" },
    { "", "Google News",     GNEWS },
    { "", "PeerTube",        "https://sepiasearch.org/" },
    { "", "archive.org",     "https://archive.org/" },
    { "", "Meteo",           "https://wttr.in/Roma?lang=it&T" },
    { "Retro Web", "FrogFind (motore per vecchi PC)", "http://frogfind.com/" },
    { "Retro Web", "68k.news (notizie leggere)",      "http://68k.news/" },
    { "Retro Web", "The Old Net (siti d'epoca)",      "http://theoldnet.com/" },
    { "Retro Web", "The Retro Millennial",            "https://retromillennial.neocities.org/" },
    { "Retro Web", "Wayback Machine",                 "https://web.archive.org/" },
    { "Notizie", "Google News Italia (RSS)",     GNEWS },
    { "Notizie", "Google News Tecnologia (RSS)", GNEWS_TECH },
    { "Notizie", "NPR Text (inglese)",           "https://text.npr.org/" },
    { "Notizie", "CNN Lite (inglese)",           "https://lite.cnn.com/" },
    { "Notizie", "Hacker News",                  "https://news.ycombinator.com/" },
    { "Ricerca & Sapere", "Wikipedia Italia",    "https://it.wikipedia.org/" },
    { "Ricerca & Sapere", "Wikizionario",        "https://it.wiktionary.org/" },
    { "Ricerca & Sapere", "DuckDuckGo HTML",     "https://html.duckduckgo.com/html/" },
    { "Video", "PeerTube - Sepia Search",         "https://sepiasearch.org/" },
    { "Video", "PeerTube - Framatube",            "https://framatube.org/" },
    { "Video", "archive.org - i piu' visti",      "https://archive.org/" },
    { "Video", "archive.org - Prelinger (film d'epoca)", "https://archive.org/details/prelinger" },
    { "Video", "YouTube (miniature + QR)",        "https://www.youtube.com/results?search_query=windows+98" },
    { "Community", "r/windows98",                 "https://www.reddit.com/r/windows98/.json" },
    { "Community", "r/vintagecomputing",          "https://www.reddit.com/r/vintagecomputing/.json" },
    { "Community", "r/retrobattlestations",       "https://www.reddit.com/r/retrobattlestations/.json" },
    { "Strumenti", "Meteo Italia",                "https://wttr.in/Roma?lang=it&T" },
    { "Strumenti", "Convertitore UTF-8",          "about:utf8" },
    { "Strumenti", "Stato Proxy Ponte",           "about:ponte" },
    { "Strumenti", "Guida Win98",                 "about:guida" },
};
/* defaults of schemas 1-3, recognised when an older NOTZILLA.INI is upgraded */
static const char *const old_defaults[] = {
    GNEWS, "https://wttr.in/Roma?lang=it&T", "https://html.duckduckgo.com/html/", "about:guida", "about:ponte",
    "http://frogfind.com/", "http://68k.news/", "http://theoldnet.com/", "https://retromillennial.neocities.org/",
    "https://it.wikipedia.org/", "https://text.npr.org/", "https://lite.cnn.com/", "https://news.ycombinator.com/",
    "https://www.reddit.com/r/vintagecomputing/.json", "https://www.reddit.com/r/windows98/.json",
    "https://wttr.in/Roma?format=3", "https://www.youtube.com/results?search_query=windows+98",
    "https://www.reddit.com/r/retrobattlestations/.json", NULL
};

const sb_fav news_links[] = {
    { "", "Google News Italia (RSS)",  GNEWS },
    { "", "68k.news - Notizie dal mondo", "http://68k.news/" },
    { "", "NPR Text (inglese)",        "https://text.npr.org/" },
    { "", "CNN Lite (inglese)",        "https://lite.cnn.com/" },
    { "", "Hacker News",               "https://news.ycombinator.com/" },
    { "", "Google News: Tecnologia (RSS)", GNEWS_TECH },
};
const int n_news_links = (int)(sizeof news_links / sizeof news_links[0]);
#define N_DEFAULT ((int)(sizeof default_favs / sizeof default_favs[0]))

static int is_old_default(const char *url)
{
    int i;
    for (i = 0; old_defaults[i]; i++) if (!strcmp(old_defaults[i], url)) return 1;
    return 0;
}

int prefs_folders(const char *names[SB_MAX_FOLDERS])
{
    int i, j, n = 0;
    for (i = 0; i < g_app.nfavs; i++) {
        const char *f = g_app.favs[i].folder;
        if (!*f) continue;
        for (j = 0; j < n && strcmp(names[j], f); j++) ;
        if (j == n && n < SB_MAX_FOLDERS) names[n++] = f;
    }
    return n;
}

/* 1 if files can be created in dir (Program Files on Win10/11 is read-only) */
static int dir_writable(const char *dir)
{
    char t[MAX_PATH + 16];
    HANDLE h;
    snprintf(t, sizeof t, "%sNZWTEST.TMP", dir);
    h = CreateFileA(t, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    DeleteFileA(t);
    return 1;
}

/* folder for NOTZILLA.INI and saved pages, ending in '\\': next to the
 * program when it can write there (Win98, a folder on the desktop, a USB
 * stick), otherwise Documenti\NotZilla98 (SHGetSpecialFolderPathA, loaded
 * at run time: shell32 4.71, present on Win98). Never the root of C:. */
const char *app_data_dir(void)
{
    static char dir[MAX_PATH];
    if (!dir[0]) {
        char *slash;
        GetModuleFileNameA(NULL, dir, sizeof dir - 32);
        slash = strrchr(dir, '\\');
        if (slash) slash[1] = 0; else dir[0] = 0;
        if (!dir[0] || !dir_writable(dir)) {
            typedef BOOL (WINAPI *sgsfp_fn)(HWND, LPSTR, int, BOOL);
            HMODULE sh = LoadLibraryA("SHELL32.DLL");
            sgsfp_fn f = sh ? (sgsfp_fn)(void (*)(void))GetProcAddress(sh, "SHGetSpecialFolderPathA") : NULL;
            char docs[MAX_PATH];
            docs[0] = 0;
            if (!f || !f(NULL, docs, 5 /* CSIDL_PERSONAL */, TRUE) || !docs[0]) {
                DWORD n = GetTempPathA(sizeof docs, docs);
                if (!n || n >= sizeof docs) snprintf(docs, sizeof docs, "C:\\");
            }
            {
                size_t n = strlen(docs);
                if (n && docs[n - 1] == '\\') docs[n - 1] = 0;
            }
            snprintf(dir, sizeof dir, "%s\\NotZilla98", docs);
            CreateDirectoryA(dir, NULL);
            strcat(dir, "\\");
        }
    }
    return dir;
}

static int lang_missing;
int prefs_lang_missing(void) { return lang_missing; }

const char *prefs_path(void)
{
    if (!ini[0]) {
        char old[MAX_PATH], *slash;
        snprintf(ini, sizeof ini, "%sNOTZILLA.INI", app_data_dir());
        /* program folder read-only: bring the settings that were there */
        GetModuleFileNameA(NULL, old, sizeof old - 16);
        slash = strrchr(old, '\\');
        if (slash) {
            strcpy(slash + 1, "NOTZILLA.INI");
            if (lstrcmpiA(old, ini) && GetFileAttributesA(old) != 0xFFFFFFFFu) CopyFileA(old, ini, TRUE);
        }
    }
    return ini;
}

static int geti(const char *sec, const char *key, int def)
{
    return (int)GetPrivateProfileIntA(sec, key, def, prefs_path());
}

static void puti(const char *sec, const char *key, int v)
{
    char b[16];
    snprintf(b, sizeof b, "%d", v);
    WritePrivateProfileStringA(sec, key, b, prefs_path());
}

static char *mru[SB_MRU];

const char *prefs_mru(int i) { return i >= 0 && i < SB_MRU ? mru[i] : NULL; }

void prefs_mru_add(const char *url)
{
    int i, j;
    char *d;
    size_t n;
    if (!url || (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))) return;
    n = strlen(url);
    if (n >= 400) return;                          /* long query URLs are not worth keeping */
    for (i = 0; i < SB_MRU && mru[i]; i++)
        if (!strcmp(mru[i], url)) break;
    if (i < SB_MRU && mru[i]) d = mru[i];          /* already there: move to the top */
    else {
        if (mru[SB_MRU - 1]) free(mru[SB_MRU - 1]);
        i = SB_MRU - 1;
        d = (char *)malloc(n + 1);
        if (!d) { mru[i] = NULL; return; }
        memcpy(d, url, n + 1);
    }
    for (j = i; j > 0; j--) mru[j] = mru[j - 1];
    mru[0] = d;
}

static void mru_load(void)
{
    int i, k = 0;
    if (mru[0]) return;                             /* already loaded */
    for (i = 0; i < SB_MRU; i++) {
        char key[8], v[400];
        snprintf(key, sizeof key, "U%d", i + 1);
        GetPrivateProfileStringA("Indirizzi", key, "", v, sizeof v, prefs_path());
        if (v[0] && k < SB_MRU) {
            size_t n = strlen(v);
            mru[k] = (char *)malloc(n + 1);
            if (mru[k]) { memcpy(mru[k], v, n + 1); k++; }
        }
    }
}

static void mru_save(void)
{
    int i;
    for (i = 0; i < SB_MRU; i++) {
        char key[8];
        snprintf(key, sizeof key, "U%d", i + 1);
        WritePrivateProfileStringA("Indirizzi", key, mru[i] ? mru[i] : NULL, prefs_path());
    }
}

void prefs_load(void)
{
    int i, n;
    mru_load();
    g_app.opt_dieta     = geti("Opzioni", "DietaWeb", 1);
    g_app.opt_testo     = geti("Opzioni", "SoloTesto", 0);
    {   /* [Opzioni] Lingua=it|en|de|es ; missing: ask at start, guess from Windows */
        char v[8];
        int l;
        GetPrivateProfileStringA("Opzioni", "Lingua", "", v, sizeof v, prefs_path());
        l = lang_from_code(v);
        if (l < 0) {
            LANGID id = GetUserDefaultLangID();
            int p = PRIMARYLANGID(id);
            lang_missing = 1;
            l = p == LANG_ITALIAN ? LANG_IT : p == LANG_GERMAN ? LANG_DE : p == LANG_SPANISH ? LANG_ES : LANG_EN;
        }
        lang_set(l);
    }
    g_app.opt_adblock   = geti("Opzioni", "AdBlock98", 1);
    g_app.engine        = geti("Opzioni", "MotoreV2", ENGINE_MODERN);
    g_app.opt_images    = geti("Opzioni", "Immagini", 1) != 0;
    g_app.opt_js        = geti("Opzioni", "JavaScript", 0);      /* [JS] 0 = spento (default), 1 = auto, 2 = sempre */
    if (g_app.opt_js < 0 || g_app.opt_js > 2) g_app.opt_js = 0;
    g_app.text_size     = geti("Opzioni", "DimensioneTesto", 2);
    if (g_app.text_size < 0 || g_app.text_size > 4) g_app.text_size = 2;
    g_app.side_visible  = geti("Opzioni", "BarraLaterale", 1);
    g_app.links_visible = geti("Opzioni", "BarraLinks", 1);
    GetPrivateProfileStringA("Ponte", "Host", "", g_app.ponte_host, sizeof g_app.ponte_host, prefs_path());
    {   /* [Ricerca] Motore=frogfind | ddg | <prefix URL ending in q=> */
        char m[200];
        GetPrivateProfileStringA("Ricerca", "Motore", "frogfind", m, sizeof m, prefs_path());
        if (!lstrcmpiA(m, "ddg") || !lstrcmpiA(m, "duckduckgo")) url_set_search_prefix("https://html.duckduckgo.com/html/?q=");
        else if (!strncmp(m, "http://", 7) || !strncmp(m, "https://", 8)) url_set_search_prefix(m);
    }
    prefs_yt_instances();
    g_app.opt_ponte = g_app.ponte_host[0] ? geti("Opzioni", "PonteWeb", 0) : 0;
    if (g_app.engine < 0 || g_app.engine > ENGINE_PROXY) g_app.engine = ENGINE_MODERN;
    if (g_app.engine == ENGINE_PROXY && !g_app.opt_ponte) g_app.engine = ENGINE_MODERN;

    n = geti("Preferiti", "Numero", -1);
    g_app.nfavs = 0;
    if (n < 0) {
        for (i = 0; i < N_DEFAULT; i++) g_app.favs[g_app.nfavs++] = default_favs[i];
        return;
    }
    /* P<n> = name|url (top level) or folder|name|url */
    for (i = 0; i < n && g_app.nfavs < SB_MAX_FAVS; i++) {
        char key[16], val[400], *b1, *b2;
        sb_fav *f = &g_app.favs[g_app.nfavs];
        snprintf(key, sizeof key, "P%d", i + 1);
        GetPrivateProfileStringA("Preferiti", key, "", val, sizeof val, prefs_path());
        b1 = strchr(val, '|');
        if (!b1) continue;
        *b1++ = 0;
        b2 = strchr(b1, '|');
        if (b2) {
            *b2++ = 0;
            snprintf(f->folder, sizeof f->folder, "%s", val);
            snprintf(f->name, sizeof f->name, "%s", b1);
            snprintf(f->url, sizeof f->url, "%s", b2);
        } else {
            f->folder[0] = 0;
            snprintf(f->name, sizeof f->name, "%s", val);
            snprintf(f->url, sizeof f->url, "%s", b1);
        }
        g_app.nfavs++;
    }
    /* an older NOTZILLA.INI: new default layout + the favourites the user added */
    if (geti("Preferiti", "Schema", 1) < FAV_SCHEMA) {
        sb_fav mine[SB_MAX_FAVS];
        int nm = 0;
        for (i = 0; i < g_app.nfavs; i++) {
            int j, dup = is_old_default(g_app.favs[i].url);
            for (j = 0; j < N_DEFAULT && !dup; j++) dup = !strcmp(default_favs[j].url, g_app.favs[i].url);
            if (!dup) mine[nm++] = g_app.favs[i];
        }
        g_app.nfavs = 0;
        for (i = 0; i < N_DEFAULT; i++) g_app.favs[g_app.nfavs++] = default_favs[i];
        for (i = 0; i < nm && g_app.nfavs < SB_MAX_FAVS; i++) g_app.favs[g_app.nfavs++] = mine[i];
    }
}

void prefs_save(void)
{
    int i;
    mru_save();
    WritePrivateProfileStringA("Opzioni", "Lingua", lang_code(lang_get()), prefs_path());
    puti("Opzioni", "DietaWeb", g_app.opt_dieta);
    puti("Opzioni", "SoloTesto", g_app.opt_testo);
    puti("Opzioni", "AdBlock98", g_app.opt_adblock);
    puti("Opzioni", "PonteWeb", g_app.opt_ponte);
    puti("Opzioni", "MotoreV2", g_app.engine);
    puti("Opzioni", "Immagini", g_app.opt_images);
    puti("Opzioni", "JavaScript", g_app.opt_js);                 /* [JS] */
    puti("Opzioni", "DimensioneTesto", g_app.text_size);
    puti("Opzioni", "BarraLaterale", g_app.side_visible);
    puti("Opzioni", "BarraLinks", g_app.links_visible);
    WritePrivateProfileStringA("Preferiti", NULL, NULL, prefs_path());     /* rewrite section */
    puti("Preferiti", "Numero", g_app.nfavs);
    puti("Preferiti", "Schema", FAV_SCHEMA);
    for (i = 0; i < g_app.nfavs; i++) {
        char key[16], val[400];
        snprintf(key, sizeof key, "P%d", i + 1);
        if (g_app.favs[i].folder[0])
            snprintf(val, sizeof val, "%s|%s|%s", g_app.favs[i].folder, g_app.favs[i].name, g_app.favs[i].url);
        else
            snprintf(val, sizeof val, "%s|%s", g_app.favs[i].name, g_app.favs[i].url);
        WritePrivateProfileStringA("Preferiti", key, val, prefs_path());
    }
}

void prefs_add_fav(const char *name, const char *url)
{
    int i;
    sb_fav *f;
    for (i = 0; i < g_app.nfavs; i++) if (!strcmp(g_app.favs[i].url, url)) return;
    if (g_app.nfavs >= SB_MAX_FAVS) return;
    f = &g_app.favs[g_app.nfavs++];
    f->folder[0] = 0;
    snprintf(f->name, sizeof f->name, "%s", (name && *name) ? name : url);
    for (i = 0; f->name[i]; i++) if (f->name[i] == '|') f->name[i] = '/';
    snprintf(f->url, sizeof f->url, "%s", url);
    prefs_save();
}

/* YouTube pages and videos: Invidious / Piped instances, best first */
void prefs_yt_instances(void)
{
    static const char *const keys[] = { "Ultima", "Istanza", "Riserva", "Istanze" };
    char list[1200], v[400];
    size_t i, n = 0;
    list[0] = 0;
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        GetPrivateProfileStringA("Video", keys[i], "", v, sizeof v, prefs_path());
        if (v[0] && n + strlen(v) + 2 < sizeof list) n += (size_t)snprintf(list + n, sizeof list - n, "%s%s", n ? "," : "", v);
    }
    ex_set_yt_instances(list);
    /* [YouTube] Pagine=diretto (default) | istanze ; Canali=UC..,UC.. for the home page */
    GetPrivateProfileStringA("YouTube", "Pagine", "diretto", v, sizeof v, prefs_path());
    ex_set_yt_direct(lstrcmpiA(v, "istanze") != 0);
    GetPrivateProfileStringA("YouTube", "Canali", "", list, sizeof list, prefs_path());
    ex_set_yt_channels(list);
}

void prefs_yt_good(const char *inst)
{
    if (inst && inst[0]) WritePrivateProfileStringA("Video", "Ultima", inst, prefs_path());
}
