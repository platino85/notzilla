/*
 * yt_login.c - optional YouTube login (Strumenti > Accesso a YouTube)
 *
 * NotZilla cannot run Google's sign-in page (JavaScript), so the user signs
 * in with a normal browser on another PC, exports the cookies in the
 * common "cookies.txt" (Netscape) format and loads that file here. Only the
 * youtube.com cookies are kept, in NZCOOKIE.TXT next to NOTZILLA.INI (one
 * "name=value; ..." line). Off by default: without it everything works as
 * before. When on:
 *   - YouTube pages are requested with these cookies (logged-in pages);
 *   - the video player first asks YouTube's player API as a logged-in TV
 *     client (Cookie + SAPISIDHASH Authorization, as yt-dlp does), then
 *     falls back to the anonymous clients and the instances.
 * The cookies are a key to the account: they stay on this PC only.
 */
#include "app.h"
#include "bearssl.h"
#include "extractors.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CK_MAX 6000

static char cookie[CK_MAX];             /* "a=b; c=d" ("" = not signed in) */
static char sapisid[200], sap1[200], sap3[200];

static void cookie_path(char *out, size_t cap)
{
    sb_snprintf(out, cap, "%sNZCOOKIE.TXT", app_data_dir());
}

static void find_sids(void)
{
    static const struct { const char *name; char *dst; } k[3] = {
        { "SAPISID=", sapisid }, { "__Secure-1PAPISID=", sap1 }, { "__Secure-3PAPISID=", sap3 } };
    int i;
    for (i = 0; i < 3; i++) {
        const char *p = cookie;
        size_t n = strlen(k[i].name);
        k[i].dst[0] = 0;
        while ((p = strstr(p, k[i].name)) != NULL) {
            if (p == cookie || p[-1] == ' ') {
                size_t m = strcspn(p + n, ";");
                if (m >= 200) m = 199;
                memcpy(k[i].dst, p + n, m);
                k[i].dst[m] = 0;
                break;
            }
            p += n;
        }
    }
    if (!sapisid[0] && sap3[0]) strcpy(sapisid, sap3);   /* as YouTube itself does */
}

static void publish(void)
{
    find_sids();
    ex_set_yt_cookie(yt_login_active() ? cookie : NULL);
}

void yt_login_load(void)
{
    char path[MAX_PATH];
    HANDLE f;
    DWORD rd = 0;
    cookie[0] = 0;
    cookie_path(path, sizeof path);
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        if (!ReadFile(f, cookie, sizeof cookie - 1, &rd, NULL)) rd = 0;
        cookie[rd] = 0;
        CloseHandle(f);
        cookie[strcspn(cookie, "\r\n")] = 0;
    }
    publish();
}

/* signed in = LOGIN_INFO and a SAPISID kind of cookie (yt-dlp's test) */
int yt_login_active(void)
{
    return cookie[0] && strstr(cookie, "LOGIN_INFO=") && (sapisid[0] || sap1[0] || sap3[0]);
}

/* "Cookie: ...\r\nAuthorization: SAPISIDHASH ...\r\nX-Origin: ...\r\n", "" when off */
void yt_login_headers(char *out, size_t cap, const char *origin)
{
    static const char *const scheme[3] = { "SAPISIDHASH", "SAPISID1PHASH", "SAPISID3PHASH" };
    const char *sid[3];
    char ts[24], auth[400];
    size_t a = 0;
    int i;
    out[0] = 0;
    if (!yt_login_active()) return;
    sid[0] = sapisid; sid[1] = sap1; sid[2] = sap3;
    sb_snprintf(ts, sizeof ts, "%lu", (unsigned long)time(NULL));
    auth[0] = 0;
    for (i = 0; i < 3; i++) {
        br_sha1_context c;
        unsigned char h[20];
        char hex[41];
        int k;
        if (!sid[i][0]) continue;
        br_sha1_init(&c);
        br_sha1_update(&c, ts, strlen(ts));
        br_sha1_update(&c, " ", 1);
        br_sha1_update(&c, sid[i], strlen(sid[i]));
        br_sha1_update(&c, " ", 1);
        br_sha1_update(&c, origin, strlen(origin));
        br_sha1_out(&c, h);
        for (k = 0; k < 20; k++) sb_snprintf(hex + 2 * k, 3, "%02x", h[k]);
        a += (size_t)sb_snprintf(auth + a, sizeof auth - a, "%s%s %s_%s", a ? " " : "", scheme[i], ts, hex);
        if (a >= sizeof auth) break;
    }
    sb_snprintf(out, cap, "Cookie: %s\r\nAuthorization: %s\r\nX-Origin: %s\r\nX-Goog-AuthUser: 0\r\n",
                cookie, auth, origin);
}

/* cookies.txt (Netscape): domain \t flag \t path \t secure \t expiry \t name \t value */
static int parse_cookies_txt(const char *txt, char *out, size_t cap, int *n_out)
{
    const char *p = txt;
    size_t o = 0;
    int n = 0;
    out[0] = 0;
    while (*p) {
        const char *e = p + strcspn(p, "\r\n");
        char line[4096], *f[7];
        size_t len = (size_t)(e - p);
        int k = 0;
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        p = *e ? e + 1 : e;
        if (!strncmp(line, "#HttpOnly_", 10)) memmove(line, line + 10, strlen(line + 10) + 1);
        if (!line[0] || line[0] == '#') continue;
        f[0] = line;
        for (k = 1; k < 7; k++) {
            char *t = strchr(f[k - 1], '\t');
            if (!t) break;
            *t = 0;
            f[k] = t + 1;
        }
        if (k < 7) continue;
        {
            size_t dl = strlen(f[0]);
            if (!(dl >= 11 && !strcmp(f[0] + dl - 11, "youtube.com"))) continue;
        }
        if (o + strlen(f[5]) + strlen(f[6]) + 4 >= cap) break;
        o += (size_t)sb_snprintf(out + o, cap - o, "%s%s=%s", o ? "; " : "", f[5], f[6]);
        n++;
    }
    *n_out = n;
    return n > 0;
}

static void save_cookie(void)
{
    char path[MAX_PATH];
    HANDLE f;
    DWORD wr;
    cookie_path(path, sizeof path);
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    WriteFile(f, cookie, (DWORD)strlen(cookie), &wr, NULL);
    CloseHandle(f);
}

static void logout(void)
{
    char path[MAX_PATH];
    cookie_path(path, sizeof path);
    SecureZeroMemory(cookie, sizeof cookie);
    DeleteFileA(path);
    publish();
}

/* Strumenti > Accesso a YouTube */
void yt_login_dialog(HWND owner)
{
    OPENFILENAMEA of;
    char path[MAX_PATH] = "cookies.txt", msg[900], *buf, tmp[CK_MAX];
    HANDLE f;
    DWORD size, rd = 0;
    int n = 0;
    if (yt_login_active()) {
        int r = MessageBoxA(owner, T("Sei collegato a YouTube con i cookie importati.\n\n"
                                     "Si' = importa un file cookies.txt nuovo\n"
                                     "No = esci (cancella i cookie da questo PC)"),
                            SB_APPNAME, MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDNO) {
            logout();
            MessageBoxA(owner, T("Uscito da YouTube: i cookie sono stati cancellati."), SB_APPNAME, MB_ICONINFORMATION);
            return;
        }
        if (r != IDYES) return;
    } else if (MessageBoxA(owner, T("Accesso a YouTube (facoltativo)\n\n"
            "NotZilla 98 non puo' aprire la pagina di accesso di Google. Fai cosi':\n"
            "1. Su un PC moderno accedi a youtube.com con il browser (meglio un account secondario).\n"
            "2. Esporta i cookie di youtube.com in formato cookies.txt (estensione 'Get cookies.txt LOCALLY' o simili).\n"
            "3. Copia il file qui e caricalo nella finestra che segue.\n\n"
            "Con l'accesso YouTube chiede meno spesso di 'confermare di non essere un bot'. "
            "Google puo' pero' chiedere di nuovo la verifica o limitare l'account, e i cookie scadono: "
            "in quel caso ripeti l'esportazione. I cookie restano solo su questo PC (NZCOOKIE.TXT).\n\n"
            "Continuare?"), SB_APPNAME, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return;

    app_file_dialog(&of);
    of.hwndOwner = owner;
    of.lpstrFilter = "cookies.txt\0*.txt\0Tutti i file (*.*)\0*.*\0";
    of.lpstrFile = path;
    of.nMaxFile = sizeof path;
    of.lpstrTitle = T("Carica il file cookies.txt di YouTube");
    of.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameA(&of)) return;
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { MessageBoxA(owner, T("Impossibile leggere il file."), SB_APPNAME, MB_ICONEXCLAMATION); return; }
    size = GetFileSize(f, NULL);
    if (size == INVALID_FILE_SIZE || size > 2u * 1024u * 1024u) size = 2u * 1024u * 1024u;
    buf = (char *)malloc(size + 1);
    if (buf && !ReadFile(f, buf, size, &rd, NULL)) rd = 0;
    CloseHandle(f);
    if (!buf) return;
    buf[rd] = 0;
    parse_cookies_txt(buf, tmp, sizeof tmp, &n);
    SecureZeroMemory(buf, rd);
    free(buf);
    if (!n || !strstr(tmp, "LOGIN_INFO=") || (!strstr(tmp, "SAPISID=") && !strstr(tmp, "PAPISID="))) {
        SecureZeroMemory(tmp, sizeof tmp);
        MessageBoxA(owner, T("Il file non contiene i cookie di un accesso a youtube.com (servono LOGIN_INFO e SAPISID). "
                             "Esporta i cookie dalla scheda di youtube.com dopo aver fatto l'accesso."),
                    SB_APPNAME, MB_ICONEXCLAMATION);
        return;
    }
    memcpy(cookie, tmp, sizeof cookie);
    SecureZeroMemory(tmp, sizeof tmp);
    save_cookie();
    publish();
    sb_snprintf(msg, sizeof msg, T("Accesso a YouTube attivo (%d cookie importati). Puoi cancellare il file cookies.txt originale."), n);
    MessageBoxA(owner, msg, SB_APPNAME, MB_ICONINFORMATION);
}
