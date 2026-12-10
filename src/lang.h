/*
 * lang.h - NotZilla 98: interface languages (Italiano, English, Deutsch, Espanol)
 *
 * T("testo italiano") returns the text in the current language (Windows-1252,
 * for menus and windows); TH() the same in UTF-8 for HTML pages. The Italian
 * text is the key, so an untranslated string simply stays Italian.
 * Portable C99 (used by the host tests too).
 */
#ifndef NZ_LANG_H
#define NZ_LANG_H

enum { LANG_IT = 0, LANG_EN, LANG_DE, LANG_ES, LANG_COUNT };

typedef struct { const char *it; const char *t[3]; } lang_entry;

void        lang_set(int l);
int         lang_get(void);
const char *lang_code(int l);            /* "it", "en", "de", "es" */
int         lang_from_code(const char *s); /* -1 if unknown */
const char *T(const char *it);
const char *TH(const char *it);          /* UTF-8 (rotating static buffers) */

/* built-in pages */
enum { PAGE_HOME, PAGE_HELP, PAGE_NOTEXT };
const char *lang_page(int which);

#endif
