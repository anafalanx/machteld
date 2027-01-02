/* Start a program the way different parents do, on a private, never-switched
 * desktop and without a sound (quiet_start.h), and tell what it shows there. No
 * window reaches the screen, unless a program without a console asks for one:
 * Windows may open that as a terminal on the person's desktop. So never start
 * cmd.exe as shortcut or service.
 *
 *     start_fixture.exe start HOW EXE ?ARG ...?
 *     start_fixture.exe error-mode
 *     start_fixture.exe screen
 *
 * HOW is shortcut (like Explorer: the parent has no console and no streams and
 * says nothing about either), service (the same on a window station without a
 * screen), detached (the same with DETACHED_PROCESS), hidden (CREATE_NO_WINDOW,
 * no streams), null (the null device for all three streams), output (only
 * standard output) or streams (three pipes that are read). "screen" tells
 * whether the window station of this process has one.
 *
 * Every window that the program or a child of it shows is one line, "window
 * CLASS|TITLE|TEXT", its newlines written as \n, and is then closed. At the
 * end comes "exit CODE", or "timeout" when the program had to be ended. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "quiet_start.h"

static HANDLE report;
static HWND known[64];
static int count;

static void
say(const wchar_t *line)
{
    static char bytes[32768];
    DWORD written;
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, bytes, sizeof bytes - 1, NULL, NULL);
    if (n <= 0) return;
    bytes[n - 1] = '\n';
    WriteFile(report, bytes, (DWORD)n, &written, NULL);
}

static BOOL CALLBACK
collect_text(HWND control, LPARAM data)
{
    wchar_t *line = (wchar_t *)data;
    wchar_t class[64], text[4096] = {0};
    GetClassNameW(control, class, 64);
    if (_wcsicmp(class, L"Static") != 0) return TRUE;
    SendMessageTimeoutW(control, WM_GETTEXT, 4096, (LPARAM)text, SMTO_ABORTIFHUNG, 2000, NULL);
    size_t at = wcslen(line);
    for (const wchar_t *p = text; *p != L'\0' && at < 8000; p++) {
        if (*p == L'\r') continue;
        if (*p == L'\n') line[at++] = L'\\';
        line[at++] = *p == L'\n' ? L'n' : *p;
    }
    line[at] = L'\0';
    return TRUE;
}

static BOOL CALLBACK
visit(HWND window, LPARAM unused)
{
    (void)unused;
    if (!IsWindowVisible(window)) return TRUE;
    for (int i = 0; i < count; i++) if (known[i] == window) return TRUE;
    if (count == 64) return FALSE;
    known[count++] = window;
    static wchar_t line[8192];
    wchar_t class[64], title[1024] = {0};
    GetClassNameW(window, class, 64);
    /* Windows itself adds two small ones with the first window on a desktop. */
    if (wcsncmp(class, L"UAC", 3) == 0) return TRUE;
    SendMessageTimeoutW(window, WM_GETTEXT, 1024, (LPARAM)title, SMTO_ABORTIFHUNG, 2000, NULL);
    swprintf(line, 2048, L"window %ls|%ls|", class, title);
    EnumChildWindows(window, collect_text, (LPARAM)line);
    say(line);
    PostMessageW(window, WM_CLOSE, 0, 0);
    return TRUE;
}

static HANDLE
stream(const wchar_t *path, SECURITY_ATTRIBUTES *inherit)
{
    return CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        inherit, OPEN_EXISTING, 0, NULL);
}

static DWORD WINAPI
drain(void *pipe)
{
    char bytes[4096];
    DWORD got;
    while (ReadFile(pipe, bytes, sizeof bytes, &got, NULL) && got != 0) {}
    return 0;
}

static int
start(const wchar_t *how, int argc, wchar_t **argv)
{
    DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_OUTPUT_HANDLE),
        GetCurrentProcess(), &report, 0, FALSE, DUPLICATE_SAME_ACCESS);
    /* Words of a test: no quote, and no backslash at the end. */
    static wchar_t line[32768];
    for (int i = 0; i < argc; i++) {
        size_t n = wcslen(argv[i]);
        if (wcschr(argv[i], L'"') != NULL || (n != 0 && argv[i][n - 1] == L'\\') ||
                wcslen(line) + n + 4 > 32000) return 2;
        if (i != 0) wcscat(line, L" ");
        wcscat(line, L"\"");
        wcscat(line, argv[i]);
        wcscat(line, L"\"");
    }

    wchar_t station[128], name[64], full[256];
    DWORD needed;
    if (wcscmp(how, L"service") == 0 &&
            !SetProcessWindowStation(CreateWindowStationW(NULL, 0, MAXIMUM_ALLOWED, NULL))) return 3;
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof station, &needed)) return 3;
    swprintf(name, 64, L"MachteldStartTest-%lu", GetCurrentProcessId());
    swprintf(full, 256, L"%ls\\%ls", station, name);
    HDESK desktop = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (desktop == NULL) return 3;

    STARTUPINFOW info = {.cb = sizeof info, .lpDesktop = full};
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    DWORD flags = CREATE_SUSPENDED | DEBUG_ONLY_THIS_PROCESS;
    SetEnvironmentVariableW(L"_NO_DEBUG_HEAP", L"1");
    HANDLE end = NULL, mine = NULL;
    int detached = wcscmp(how, L"detached") == 0;
    /* With neither a console nor streams a program may show a box. */
    int bare = detached || wcscmp(how, L"shortcut") == 0 || wcscmp(how, L"service") == 0;
    if (bare) {
        FreeConsole();
        SetStdHandle(STD_INPUT_HANDLE, NULL);
        SetStdHandle(STD_OUTPUT_HANDLE, NULL);
        SetStdHandle(STD_ERROR_HANDLE, NULL);
        if (detached) flags |= DETACHED_PROCESS;
    } else if (wcscmp(how, L"hidden") == 0) {
        flags |= CREATE_NO_WINDOW;
    } else {
        flags |= DETACHED_PROCESS;
        info.dwFlags |= STARTF_USESTDHANDLES;
        if (wcscmp(how, L"null") == 0) {
            info.hStdInput = info.hStdOutput = info.hStdError = stream(L"NUL", &inherit);
        } else if (wcscmp(how, L"output") == 0) {
            info.hStdOutput = stream(L"NUL", &inherit);
        } else if (wcscmp(how, L"streams") == 0) {
            if (!CreatePipe(&mine, &end, &inherit, 0)) return 3;
            SetHandleInformation(mine, HANDLE_FLAG_INHERIT, 0);
            info.hStdInput = stream(L"NUL", &inherit);
            info.hStdOutput = info.hStdError = end;
        } else return 2;
    }

    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    PROCESS_INFORMATION process;
    if (job == NULL || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits) ||
            !CreateProcessW(argv[0], line, NULL, NULL, TRUE, flags, NULL, NULL, &info, &process)) return 3;
    if (!AssignProcessToJobObject(job, process.hProcess)) {
        TerminateProcess(process.hProcess, 3);
        return 3;
    }
    ResumeThread(process.hThread);
    if (!quiet_start(process.hProcess, bare)) return 3;
    if (end != NULL) {
        CloseHandle(end);
        CloseHandle(CreateThread(NULL, 0, drain, mine, 0, NULL));
    }
    ULONGLONG limit = GetTickCount64() + 60000;
    DWORD code = 0;
    wchar_t last[64] = L"timeout";
    while (GetTickCount64() < limit) {
        DWORD wait = WaitForSingleObject(process.hProcess, 20);
        EnumDesktopWindows(desktop, visit, 0);
        if (wait == WAIT_OBJECT_0) {
            GetExitCodeProcess(process.hProcess, &code);
            swprintf(last, 64, L"exit %ld", (long)code);
            break;
        }
    }
    CloseHandle(job);
    say(last);
    CloseDesktop(desktop);
    return 0;
}

int
wmain(int argc, wchar_t **argv)
{
    if (argc == 2 && wcscmp(argv[1], L"error-mode") == 0) {
        printf("%u\n", GetErrorMode());
        return 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"screen") == 0) {
        USEROBJECTFLAGS station;
        printf("%d\n", GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS,
            &station, sizeof station, NULL) && (station.dwFlags & WSF_VISIBLE) != 0);
        return 0;
    }
    if (argc >= 4 && wcscmp(argv[1], L"start") == 0) return start(argv[2], argc - 3, argv + 3);
    return 2;
}
