/* Starts a program whose message boxes and bell nobody hears.
 *
 * With every box that has an icon Windows plays a sound through the person's
 * loudspeakers, also when the box is on a desktop that nobody sees. The program
 * that shows the box asks for it, by NtUserMessageBeep in win32u.dll. In a
 * program that starts here this function returns at once. The box is the same,
 * and no setting of the PC changes.
 *
 * Only a debugger hears of a DLL before its code can run. So the thread that
 * starts the program is its debugger for some milliseconds, until win32u.dll is
 * there, and then lets go of it. What the program starts in turn is not changed:
 * a box of that would be heard. */
#ifndef MACHTELD_QUIET_START_H
#define MACHTELD_QUIET_START_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

/* Call it on the thread that made the program, with DEBUG_ONLY_THIS_PROCESS and
 * with _NO_DEBUG_HEAP=1 in its environment. Without that variable Windows gives
 * a program under a debugger another kind of heap.
 *
 * A program that may show a box goes on only when it is silent. One that may not
 * also goes on when it is linked with nothing that has windows, as cmd.exe is.
 * FALSE means that something failed, and the program is ended. */
static BOOL
quiet_start(HANDLE program, BOOL may_show_box)
{
    static const unsigned char silent[] = {0xB0, 0x01, 0xC3};   /* mov al, 1; ret */
    const char *dll = (const char *)GetModuleHandleW(L"win32u.dll");
    const char *beep = (const char *)(void *)GetProcAddress((HMODULE)dll, "NtUserMessageBeep");
    DWORD id = GetProcessId(program);
    DEBUG_EVENT event;
    while (beep != NULL && WaitForDebugEvent(&event, 60000)) {
        DWORD kind = event.dwDebugEventCode;
        if (kind == LOAD_DLL_DEBUG_EVENT) {
            /* It is win32u.dll when the same code is at the same place in it. */
            char code[8], *there = (char *)event.u.LoadDll.lpBaseOfDll + (beep - dll);
            BOOL found = ReadProcessMemory(program, there, code, sizeof code, NULL) &&
                memcmp(code, beep, sizeof code) == 0;
            CloseHandle(event.u.LoadDll.hFile);
            if (found && WriteProcessMemory(program, there, silent, sizeof silent, NULL) &&
                    DebugActiveProcessStop(id)) return TRUE;
            if (found) break;
        }
        if (kind == CREATE_PROCESS_DEBUG_EVENT) CloseHandle(event.u.CreateProcessInfo.hFile);
        /* With a breakpoint Windows tells a debugger that everything is there
         * which the program is linked with. */
        BOOL loaded = kind == EXCEPTION_DEBUG_EVENT &&
            event.u.Exception.ExceptionRecord.ExceptionCode == EXCEPTION_BREAKPOINT;
        if (loaded && may_show_box) break;
        ContinueDebugEvent(id, event.dwThreadId, loaded ? DBG_CONTINUE : DBG_EXCEPTION_NOT_HANDLED);
        if (kind == EXIT_PROCESS_DEBUG_EVENT || (loaded && DebugActiveProcessStop(id))) return TRUE;
    }
    /* In this order it does not run again. */
    TerminateProcess(program, 3);
    DebugActiveProcessStop(id);
    return FALSE;
}

#endif
