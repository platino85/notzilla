/*
 * compat.h - Win98 SafeBrowser: C runtime shims for the Win98 msvcrt.dll
 *
 * MinGW-w64's snprintf calls _vscprintf, which Win98's msvcrt.dll lacks;
 * MinGW then emulates it through GetModuleHandleW (a stub on Win9x).
 * We route snprintf to the msvcrt _vsnprintf that Win98 does export.
 * sb_snprintf always NUL-terminates and returns the number of characters
 * actually stored (never more than n-1), which is what callers here use.
 */
#ifndef SB_COMPAT_H
#define SB_COMPAT_H

#include <stdio.h>
#include <stddef.h>

#ifdef _WIN32
int sb_snprintf(char *buf, size_t n, const char *fmt, ...);
#undef snprintf
#define snprintf sb_snprintf
#endif

#endif
