/*
 * cxx_rt.c - the few C++ runtime pieces OpenH264 needs (NotZilla 98)
 *
 * OpenH264 is compiled as C++ without exceptions and RTTI; instead of
 * linking libstdc++ (bigger, and parts of it want post-Win98 APIs) the
 * program supplies operator new/delete and __cxa_pure_virtual itself.
 * The names are the Itanium-ABI mangled ones used by MinGW on i686.
 */
#include <stdlib.h>

void *_Znwj(unsigned n);                /* operator new(size_t) */
void *_Znaj(unsigned n);                /* operator new[](size_t) */
void  _ZdlPv(void *p);                  /* operator delete(void*) */
void  _ZdaPv(void *p);                  /* operator delete[](void*) */
void  _ZdlPvj(void *p, unsigned n);     /* sized delete */
void  _ZdaPvj(void *p, unsigned n);
void  __cxa_pure_virtual(void);

void *_Znwj(unsigned n) { return malloc(n ? n : 1); }
void *_Znaj(unsigned n) { return malloc(n ? n : 1); }
void  _ZdlPv(void *p) { free(p); }
void  _ZdaPv(void *p) { free(p); }
void  _ZdlPvj(void *p, unsigned n) { (void)n; free(p); }
void  _ZdaPvj(void *p, unsigned n) { (void)n; free(p); }
void  __cxa_pure_virtual(void) { abort(); }
