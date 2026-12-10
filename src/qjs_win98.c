/* qjs_win98.c - NotZilla 98: C runtime pieces for QuickJS on Windows 98 / Pentium.
 *
 * MinGW-w64's libmingwex provides some C99 maths functions compiled for the P6
 * (CMOV, FCOMI) and a vsnprintf/gettimeofday that need _vscprintf and
 * GetModuleHandleW (missing or stubs on Win98). Defining them here keeps the
 * linker from pulling those objects: `make check98` stays clean.
 *  - pow, exp: the ones in Win98's own msvcrt.dll (plain i386 code), found at run time;
 *  - frexp, ldexp: pure integer code on the IEEE-754 bits;
 *  - cbrt, round, fmin, fmax, asinh, acosh, atanh, expm1, sqrt: short C versions,
 *    accurate to a few ulps, plenty for page scripts;
 *  - vsnprintf with C99 return value (QuickJS relies on it), over msvcrt _vsnprintf;
 *  - gettimeofday over GetSystemTimeAsFileTime (Windows 95 and later).
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

typedef double (*d_dd)(double, double);
typedef double (*d_d)(double);
static d_dd crt_pow;
static d_d  crt_exp;

static void crt_load(void)
{
    HMODULE m = GetModuleHandleA("msvcrt.dll");
    if (!m) m = LoadLibraryA("msvcrt.dll");
    if (m) {
        crt_pow = (d_dd)(void *)GetProcAddress(m, "pow");
        crt_exp = (d_d)(void *)GetProcAddress(m, "exp");
    }
}

static uint64_t bits(double x) { uint64_t u; memcpy(&u, &x, 8); return u; }
static double from_bits(uint64_t u) { double x; memcpy(&x, &u, 8); return x; }

double frexp(double x, int *e)
{
    uint64_t u = bits(x);
    int ee = (int)((u >> 52) & 0x7ff);
    if (!ee) {                                    /* zero or subnormal */
        if (x == 0) { *e = 0; return x; }
        x = frexp(x * 18446744073709551616.0, e); /* * 2^64 */
        *e -= 64;
        return x;
    }
    if (ee == 0x7ff) { *e = 0; return x; }        /* inf / nan */
    *e = ee - 1022;
    u &= 0x800fffffffffffffULL;
    u |= 0x3fe0000000000000ULL;
    return from_bits(u);
}

double ldexp(double x, int n)                     /* as musl scalbn: exact powers of two */
{
    if (n > 1023) {
        x *= 0x1p1023; n -= 1023;
        if (n > 1023) { x *= 0x1p1023; n -= 1023; if (n > 1023) n = 1023; }
    } else if (n < -1022) {
        x *= 0x1p-1022 * 0x1p53; n += 1022 - 53;
        if (n < -1022) { x *= 0x1p-1022 * 0x1p53; n += 1022 - 53; if (n < -1022) n = -1022; }
    }
    return x * from_bits((uint64_t)(n + 1023) << 52);
}

double sqrt(double x)
{
    double r;
    if (x < 0) return (x - x) / (x - x);          /* NaN */
    __asm__("fsqrt" : "=t"(r) : "0"(x));
    return r;
}

double pow(double x, double y)
{
    if (!crt_pow) crt_load();
    if (crt_pow) return crt_pow(x, y);
    return 0.0 / 0.0;
}

double exp(double x)
{
    if (!crt_exp) crt_load();
    if (crt_exp) return crt_exp(x);
    return 0.0 / 0.0;
}

double fmax(double a, double b) { if (a != a) return b; if (b != b) return a; if (a == b && a == 0) return bits(a) >> 63 ? b : a; return a > b ? a : b; }
double fmin(double a, double b) { if (a != a) return b; if (b != b) return a; if (a == b && a == 0) return bits(a) >> 63 ? a : b; return a < b ? a : b; }

double round(double x)
{
    double t;
    if (x != x || x == 1.0 / 0.0 || x == -1.0 / 0.0) return x;
    if (x >= 4503599627370496.0 || x <= -4503599627370496.0) return x;     /* already an integer */
    if (x >= 0) { t = floor(x); if (x - t >= 0.5) t += 1.0; return t; }
    t = ceil(x); if (t - x >= 0.5) t -= 1.0;
    return t == 0 ? -0.0 : t;
}

double cbrt(double x)
{
    double r, a;
    if (x == 0 || x != x || x == 1.0 / 0.0 || x == -1.0 / 0.0) return x;
    a = x < 0 ? -x : x;
    r = pow(a, 1.0 / 3.0);
    r = r - (r * r * r - a) / (3.0 * r * r);      /* one Newton step: 27 -> exactly 3 */
    return x < 0 ? -r : r;
}

double expm1(double x)
{
    double u;
    if (x > -1e-8 && x < 1e-8) return x + x * x * 0.5;
    if (x > 0.7 || x < -0.7) return exp(x) - 1.0;
    u = exp(x);                                   /* Kahan: no cancellation near 0 */
    if (u == 1.0) return x;
    return (u - 1.0) * x / log(u);
}

double asinh(double x)
{
    double a = x < 0 ? -x : x, r;
    if (a < 1e-8) return x;
    r = a > 1e150 ? log(a) + 0.6931471805599453 : log1p(a + a * a / (1.0 + sqrt(1.0 + a * a)));
    return x < 0 ? -r : r;
}

double acosh(double x)
{
    if (x < 1) return (x - x) / (x - x);
    if (x > 1e150) return log(x) + 0.6931471805599453;
    return log1p((x - 1.0) + sqrt((x - 1.0) * (x + 1.0)));
}

double atanh(double x)
{
    double a = x < 0 ? -x : x, r;
    if (a > 1) return (x - x) / (x - x);
    if (a == 1) return x / 0.0;
    if (a < 1e-8) return x;
    r = 0.5 * log1p(2.0 * a / (1.0 - a));
    return x < 0 ? -r : r;
}

/* C99 vsnprintf: always NUL-terminates, returns the length the full output needs */
int __cdecl __ms_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    char small[512], *tmp = small;
    size_t cap = sizeof small;
    int r;
    for (;;) {
        va_list cp;
        va_copy(cp, ap);
        r = _vsnprintf(tmp, cap, fmt, cp);
        va_end(cp);
        if (r >= 0 && (size_t)r < cap) break;
        if (cap >= (16u << 20)) { r = -1; break; }
        if (tmp != small) free(tmp);
        cap *= 4;
        tmp = (char *)malloc(cap);
        if (!tmp) return -1;
    }
    if (n) {
        size_t k = r < 0 ? 0 : (size_t)r;
        if (k >= n) k = n - 1;
        memcpy(buf, tmp, k);
        buf[k] = 0;
    }
    if (tmp != small) free(tmp);
    return r;
}


struct timezone;
int gettimeofday(struct timeval *tv, void *tz)
{
    FILETIME ft;
    uint64_t t;
    (void)tz;
    GetSystemTimeAsFileTime(&ft);
    t = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10 - 11644473600000000ULL;   /* us since 1970 */
    tv->tv_sec = (long)(t / 1000000);
    tv->tv_usec = (long)(t % 1000000);
    return 0;
}
