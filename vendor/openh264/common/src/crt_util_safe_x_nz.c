/*
 * crt_util_safe_x_nz.c - NotZilla 98 replacement for OpenH264's
 * common/src/crt_util_safe_x.cpp (removed from this tree).
 *
 * The upstream file uses MinGW's C99 printf (__mingw_vsnprintf, which drags
 * in code with P6 instructions and a GetModuleHandleW import) and the
 * 64-bit time functions that the Windows 98 MSVCRT.DLL does not have.
 * Here: MSVCRT's _vsnprintf, no clock at all (the decoder only uses the
 * time for the names of debug dump files, which NotZilla never enables).
 */
#include "crt_util_safe_x.h"

int32_t WelsVsnprintf (char* buffer, int32_t sizeOfBuffer, const char* format, va_list argptr) {
  int r;
  if (!buffer || sizeOfBuffer <= 0) return -1;
  r = _vsnprintf (buffer, (size_t)sizeOfBuffer, format, argptr);
  buffer[sizeOfBuffer - 1] = 0;
  return r;
}

int32_t WelsSnprintf (char* buffer, int32_t sizeOfBuffer, const char* format, ...) {
  va_list ap;
  int32_t r;
  va_start (ap, format);
  r = WelsVsnprintf (buffer, sizeOfBuffer, format, ap);
  va_end (ap);
  return r;
}

char* WelsStrncpy (char* dest, int32_t sizeInBytes, const char* src) {
  if (sizeInBytes <= 0) return dest;
  strncpy (dest, src, (size_t)sizeInBytes);
  dest[sizeInBytes - 1] = 0;
  return dest;
}

char* WelsStrcat (char* dest, uint32_t sizeInBytes, const char* src) {
  size_t n = strlen (dest);
  if (n + 1 < sizeInBytes) WelsStrncpy (dest + n, (int32_t)(sizeInBytes - n), src);
  return dest;
}

WelsFileHandle* WelsFopen (const char* filename, const char* mode) { return fopen (filename, mode); }
int32_t WelsFclose (WelsFileHandle* fp) { return fclose (fp); }
int32_t WelsFread (void* buffer, int32_t size, int32_t count, WelsFileHandle* fp) { return (int32_t)fread (buffer, (size_t)size, (size_t)count, fp); }
int32_t WelsFwrite (const void* buffer, int32_t size, int32_t count, WelsFileHandle* fp) { return (int32_t)fwrite (buffer, (size_t)size, (size_t)count, fp); }
int32_t WelsFseek (WelsFileHandle* fp, int32_t offset, int32_t origin) { return fseek (fp, offset, origin); }
int32_t WelsFflush (WelsFileHandle* fp) { return fflush (fp); }

int32_t WelsGetTimeOfDay (SWelsTime* tp) {
  memset (tp, 0, sizeof *tp);
  return 0;
}

int32_t WelsStrftime (char* buffer, int32_t size, const char* format, const SWelsTime* tp) {
  (void)format; (void)tp;
  if (size <= 1) return 0;
  buffer[0] = '0'; buffer[1] = 0;
  return 1;
}

uint16_t WelsGetMillisecond (const SWelsTime* tp) { return (uint16_t)tp->millitm; }
