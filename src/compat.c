/*
 * compat.c - Win98 SafeBrowser (see compat.h)
 */
#include "compat.h"
#include <stdarg.h>

#ifdef _WIN32
int sb_snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    int r;
    if (n == 0) return 0;
    va_start(ap, fmt);
    r = _vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    if (r < 0 || (size_t)r >= n) { buf[n - 1] = 0; r = (int)n - 1; }
    return r;
}
#endif
