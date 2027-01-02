/* Run the packaged host's desktop regression on a private, never-switched
 * desktop. The awaited job owns the test's fixture windows and descendants.
 * Message boxes and the bell of the program are not heard (quiet_start.h). It
 * has to be one that is linked with user32.dll.
 *
 * desktop_runner ?--timeout-seconds N? program script ?file? ?file?
 * desktop_runner --suite output ?--own-station? ?--timeout-seconds N? program ?argument ...?
 *
 * The second form is for upstream's test suites. It hands the arguments on as
 * they are, gives the program a console without a window and writes what it
 * says to the file. --own-station puts the desktop on a window station of its
 * own, whose clipboard is its own too. Windows are never mapped there. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "quiet_start.h"

static HANDLE inherit_stream(DWORD stream, DWORD access) {
    HANDLE original = GetStdHandle(stream), copy = NULL;
    if (original && original != INVALID_HANDLE_VALUE &&
        DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &copy,
                        0, TRUE, DUPLICATE_SAME_ACCESS)) return copy;
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = TRUE};
    return CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &sa, OPEN_EXISTING, 0, NULL);
}

/* What follows the first count arguments on this process' command line. None
 * of them may hold a quote, a space or a tab inside. */
static const wchar_t *command_after(int count) {
    const wchar_t *p = GetCommandLineW();
    for (int quoted = 0; count > 0; count--) {
        for (; *p && (quoted || (*p != L' ' && *p != L'\t')); p++) if (*p == L'"') quoted = !quoted;
        while (*p == L' ' || *p == L'\t') p++;
    }
    return p;
}

int wmain(int argc, wchar_t **argv) {
    DWORD timeout = 90000, longest = 300;
    int all = argc, suite = argc > 2 && !wcscmp(argv[1], L"--suite");
    const wchar_t *output = suite ? argv[2] : NULL;
    if (suite) {
        longest = 1200;
        argc -= 2;
        argv += 2;
    }
    int own_station = suite && argc > 1 && !wcscmp(argv[1], L"--own-station");
    argc -= own_station;
    argv += own_station;
    if (argc > 2 && !wcscmp(argv[1], L"--timeout-seconds")) {
        wchar_t *end;
        unsigned long seconds = wcstoul(argv[2], &end, 10);
        if (*end || seconds < 1 || seconds > longest) return 2;
        timeout = seconds * 1000;
        argc -= 2;
        argv += 2;
    }
    if (argc < (suite ? 2 : 3) || (argc > 5 && !suite)) return 2;
    /* All dynamic arguments are Windows file paths. A valid file name cannot
     * contain a quote or end in a directory separator. */
    const wchar_t *rest = suite ? command_after(all - argc + 1) : L"";
    size_t count = 32 + wcslen(rest);
    for (int i = 1; i < argc && !suite; i++) {
        size_t n = wcslen(argv[i]);
        if (!n || n > 32767 || wcschr(argv[i], L'"') || argv[i][n - 1] == L'\\' ||
                argv[i][n - 1] == L'/') return 2;
        count += n;
    }
    if (count > 32767) return 2;
    wchar_t *line = calloc(count, sizeof(*line));
    if (!line) return 2;
    if (suite)
        wcscpy(line, rest);
    else if (argc == 5)
        swprintf(line, count, L"\"%ls\" \"%ls\" --windows \"%ls\" \"%ls\"", argv[1], argv[2], argv[3], argv[4]);
    else if (argc == 4)
        swprintf(line, count, L"\"%ls\" \"%ls\" \"%ls\"", argv[1], argv[2], argv[3]);
    else
        swprintf(line, count, L"\"%ls\" \"%ls\"", argv[1], argv[2]);

    int result = 1;
    const char *step = "desktop setup";
    DWORD error = 0, needed;
    wchar_t station[256], name[96], full[384];
    swprintf(name, 96, L"MachteldDesktopTest-%lu-%llu", GetCurrentProcessId(), GetTickCount64());
    HWINSTA original_station = GetProcessWindowStation(), private_station = NULL;
    HDESK original = GetThreadDesktop(GetCurrentThreadId());
    HDESK desktop = NULL;
    HANDLE job = NULL, streams[3] = {NULL};
    STARTUPINFOEXW startup = {0};
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
    int attributes_ready = 0;
    PROCESS_INFORMATION process = {0};
    /* Only administrators may name a window station, so Windows does. */
    if (own_station && (!(private_station = CreateWindowStationW(NULL, 0, GENERIC_ALL, NULL)) ||
            !SetProcessWindowStation(private_station))) goto failed;
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), &needed) ||
            !SetEnvironmentVariableW(L"MACHTELD_TEST_EXPECT_DESKTOP", name) ||
            !SetEnvironmentVariableW(L"_NO_DEBUG_HEAP", L"1")) goto failed;
    swprintf(full, 384, L"%ls\\%ls", station, name);
    desktop = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (!desktop || !SetThreadDesktop(desktop)) goto failed;

    step = "fixture job";
    job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        goto failed;
    step = "fixture streams";
    streams[0] = inherit_stream(STD_INPUT_HANDLE, GENERIC_READ);
    for (int i = 1; i < 3; i++) {
        /* Each appends, so that both can write to one file. */
        SECURITY_ATTRIBUTES sa = {.nLength = sizeof(sa), .bInheritHandle = TRUE};
        streams[i] = suite ? CreateFileW(output, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         &sa, OPEN_ALWAYS, 0, NULL)
            : inherit_stream(i == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, GENERIC_WRITE);
    }
    for (int i = 0; i < 3; i++) if (streams[i] == INVALID_HANDLE_VALUE) goto failed;

    SIZE_T size = 0;
    step = "process attributes";
    InitializeProcThreadAttributeList(NULL, 2, 0, &size);
    if (!size || !(attributes = malloc(size)) ||
            !InitializeProcThreadAttributeList(attributes, 2, 0, &size)) goto failed;
    attributes_ready = 1;
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
            &job, sizeof(job), NULL, NULL) ||
        !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            streams, sizeof(streams), NULL, NULL)) goto failed;

    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.lpDesktop = full;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_FORCEOFFFEEDBACK;
    startup.StartupInfo.hStdInput = streams[0];
    startup.StartupInfo.hStdOutput = streams[1];
    startup.StartupInfo.hStdError = streams[2];
    startup.lpAttributeList = attributes;
    step = "private host launch";
    if (!CreateProcessW(argv[1], line, NULL, NULL, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | DEBUG_ONLY_THIS_PROCESS | (suite ? CREATE_NO_WINDOW : DETACHED_PROCESS),
            NULL, NULL, &startup.StartupInfo, &process)) goto failed;
    step = "quiet start";
    if (!quiet_start(process.hProcess, TRUE)) goto failed;
    step = "private host exit";
    DWORD wait = WaitForSingleObject(process.hProcess, timeout), code;
    if (wait == WAIT_TIMEOUT) {
        error = WAIT_TIMEOUT;
        goto failed;
    }
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process.hProcess, &code)) goto failed;
    result = code == 0 ? 0 : 1;
    if (code && suite) fprintf(stderr, "desktop_runner: the program ended with exit code 0x%08lX\n", code);
    goto cleanup;
failed:
    if (!error) error = GetLastError();
    fprintf(stderr, "desktop_runner: %s failed (Windows error %lu)\n", step, error);
cleanup:
    if (job) CloseHandle(job);
    if (process.hThread) CloseHandle(process.hThread);
    if (process.hProcess) CloseHandle(process.hProcess);
    if (attributes_ready) DeleteProcThreadAttributeList(attributes);
    free(attributes);
    for (int i = 0; i < 3; ++i)
        if (streams[i] && streams[i] != INVALID_HANDLE_VALUE) CloseHandle(streams[i]);
    if (private_station) SetProcessWindowStation(original_station);
    if (desktop) {
        SetThreadDesktop(original);
        CloseDesktop(desktop);
    }
    if (private_station) CloseWindowStation(private_station);
    free(line);
    return result;
}
