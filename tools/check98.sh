#!/bin/sh
# check98.sh - static audit of a PE for Windows 98 SE / Pentium (P5) compatibility
# usage: tools/check98.sh build/sbrowser.exe [objdump]
EXE=${1:-build/sbrowser.exe}
OBJDUMP=${2:-i686-w64-mingw32-objdump}
fail=0

echo "== PE header"
$OBJDUMP -p "$EXE" | grep -E "^(MajorSubsystemVersion|MinorSubsystemVersion|Subsystem)"
$OBJDUMP -p "$EXE" | grep -q "MinorSubsystemVersion	10" || { echo "FAIL: subsystem is not 4.10"; fail=1; }

echo "== DLLs"
dlls=$($OBJDUMP -p "$EXE" | sed -n 's/.*DLL Name: //p')
echo "$dlls"
for d in $dlls; do
  case $(echo "$d" | tr a-z A-Z) in
    KERNEL32.DLL|USER32.DLL|GDI32.DLL|MSVCRT.DLL|ADVAPI32.DLL|WS2_32.DLL|WSOCK32.DLL|COMDLG32.DLL|COMCTL32.DLL|WINMM.DLL|SHELL32.DLL) ;;
    *) echo "FAIL: DLL not guaranteed on Win98 SE: $d"; fail=1;;
  esac
done

echo "== Imported functions"
funcs=$($OBJDUMP -p "$EXE" | awk '/DLL Name/{on=1;next} on && NF==3 && $2 ~ /^[0-9]+$/ {print $3}')
echo "$(echo "$funcs" | wc -l) functions"
# Unicode entry points (stubs on Win9x)
w=$(echo "$funcs" | grep -E '[a-z0-9]W$')
[ -n "$w" ] && { echo "FAIL: Unicode (*W) imports: $w"; fail=1; }
# APIs added in Windows 2000/XP or later, and msvcrt functions missing from Win98's msvcrt.dll
for f in IsDebuggerPresent GetLongPathNameA SetFilePointerEx GetFileSizeEx GetTickCount64 \
         AddVectoredExceptionHandler SetThreadStackGuarantee InitializeCriticalSectionAndSpinCount \
         GetModuleHandleExA GetModuleHandleExW GetProcessMemoryInfo GetGuiResources \
         FlsAlloc FlsGetValue InitOnceExecuteOnce SRWLock GetSystemTimeAsFileTime_ \
         _aligned_malloc _aligned_free _vscprintf _scprintf __lc_codepage ___lc_codepage_func \
         _set_invalid_parameter_handler _get_output_format AttachConsole GetConsoleWindow \
         WTSRegisterSessionNotification SetLayeredWindowAttributes UpdateLayeredWindow \
         GetLayeredWindowAttributes AlphaBlend TransparentBlt GradientFill; do
  echo "$funcs" | grep -qx "$f" && { echo "FAIL: post-Win98 import: $f"; fail=1; }
done

echo "== CPU instructions (must run on a P5 Pentium: no CMOV/FCOMI/MMX/SSE)"
n=$($OBJDUMP -d "$EXE" | grep -cE '\s(cmov[a-z]+|fcmov[a-z]+|fcomip?|fucomip?)\s|%xmm|%mm[0-7]')
echo "$n forbidden instructions"
[ "$n" -ne 0 ] && fail=1

echo "== Resources"
$OBJDUMP -h "$EXE" | grep -q "\.rsrc" && echo "resource section present" || { echo "FAIL: no .rsrc (icon)"; fail=1; }

[ $fail -eq 0 ] && echo "RESULT: OK for Windows 98 SE / Pentium" || echo "RESULT: PROBLEMS FOUND"
exit $fail
