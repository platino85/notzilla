/*
 * startup.c - Win98 SafeBrowser: process entry point
 *
 * The MinGW-w64 CRT startup objects (crtexewin.o, pseudo-reloc.o) are
 * shipped precompiled for i686 and contain CMOV instructions, which raise
 * "Illegal Instruction" on an original Pentium (P5) or Pentium MMX. We link
 * with -nostartfiles and use this minimal entry point instead. msvcrt.dll
 * initialises itself in its own DllMain, so malloc/printf work unchanged.
 * Nothing here needs C++ constructors, TLS callbacks or pseudo-relocations.
 */
#include "app.h"

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show);

void __cdecl sb_start(void)
{
    STARTUPINFOA si;
    char *cmd = GetCommandLineA();
    int show = SW_SHOWDEFAULT;

    /* skip the program name (possibly quoted), then blanks */
    if (*cmd == '"') {
        cmd++;
        while (*cmd && *cmd != '"') cmd++;
        if (*cmd == '"') cmd++;
    } else {
        while (*cmd && *cmd != ' ' && *cmd != '\t') cmd++;
    }
    while (*cmd == ' ' || *cmd == '\t') cmd++;

    si.cb = sizeof si;
    GetStartupInfoA(&si);
    if (si.dwFlags & STARTF_USESHOWWINDOW) show = si.wShowWindow;

    ExitProcess((UINT)WinMain(GetModuleHandleA(NULL), NULL, cmd, show));
}
