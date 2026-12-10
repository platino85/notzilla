/* NotZilla 98 - motore JavaScript opzionale (prototipo).
 * Esegue gli script di una pagina su un DOM minimo e restituisce l'HTML risultante
 * ("istantanea"), che poi passa al parser/renderer classico di NotZilla.
 * Spento di default; tetti su tempo, memoria, timer e richieste; Stop immediato. */
#ifndef NZJS_H
#define NZJS_H
#include <stddef.h>

typedef struct nzjs_limits {
    unsigned max_ms;          /* tempo reale massimo per pagina (es. 8000 su P2) */
    size_t   max_bytes;       /* memoria massima del motore (es. 16 MB) */
    unsigned max_timers;      /* esecuzioni massime di setTimeout/setInterval */
    unsigned max_virtual_ms;  /* orizzonte del tempo virtuale dei timer */
    unsigned max_fetches;     /* richieste di rete massime per pagina */
    size_t   max_fetch_bytes; /* dimensione massima di ogni risposta */
    volatile long *stop;      /* Stop dal thread della UI: basta scrivere 1 (puo' essere NULL) */
} nzjs_limits;

/* Scarica url (GET) e restituisce un buffer malloc'ato terminato da 0, o NULL.
 * Nel browser vero è net_tls/net_async; nel prototipo legge da fixtures. */
typedef char *(*nzjs_fetch_fn)(void *user, const char *url, const char *method, size_t max_bytes, size_t *out_len);
typedef void (*nzjs_log_fn)(void *user, const char *msg);

typedef struct nzjs_stats {
    unsigned ms_total, ms_scripts;
    size_t   peak_bytes;
    unsigned timers_run, fetches;
    int      stopped;          /* 1 = fermato da Stop o da un tetto */
    char     reason[96];
} nzjs_stats;

void nzjs_default_limits(nzjs_limits *l);
/* Restituisce l'HTML finale malloc'ato (da liberare con free) o NULL se il motore non parte.
 * Anche se uno script fallisce o si supera un tetto, restituisce l'istantanea parziale. */
char *nzjs_render(const char *html, size_t html_len, const char *url,
                  const nzjs_limits *lim, nzjs_fetch_fn fetch, nzjs_log_fn log, void *user,
                  nzjs_stats *st);
#endif
