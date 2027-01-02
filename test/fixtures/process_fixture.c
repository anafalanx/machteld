#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum {
    EXIT_USAGE = 64,
    EXIT_PIDFILE = 65,
    EXIT_ENCODING = 66,
    EXIT_OUTPUT = 67,
    EXIT_LAUNCH = 68,
    EXIT_ENVIRONMENT = 69
};

static int write_all(HANDLE stream, const void *buffer, DWORD length) {
    const unsigned char *bytes = (const unsigned char *)buffer;
    DWORD offset = 0;
    while (offset < length) {
        DWORD written = 0;
        if (!WriteFile(stream, bytes + offset, length - offset, &written, NULL) ||
            written == 0) {
            return 0;
        }
        offset += written;
    }
    return 1;
}

static int write_text(HANDLE stream, const char *text) {
    size_t length = strlen(text);
    return length <= UINT32_MAX && write_all(stream, text, (DWORD)length);
}

static int write_pid_path(const wchar_t *path, DWORD pid) {
    if (path == NULL || path[0] == L'\0') {
        return 0;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    char text[32];
    int length = snprintf(text, sizeof(text), "%lu", (unsigned long)pid);
    int ok = length > 0 && (size_t)length < sizeof(text) &&
             write_all(file, text, (DWORD)length) && FlushFileBuffers(file);
    if (!CloseHandle(file)) {
        ok = 0;
    }
    return ok;
}

static int write_environment_pidfile(void) {
    const wchar_t *path = _wgetenv(L"MACHTELD_TEST_PIDFILE");
    return path == NULL || path[0] == L'\0' ||
           write_pid_path(path, GetCurrentProcessId());
}

static char *utf8_from_wide(const wchar_t *text, DWORD *length) {
    int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
                                     NULL, 0, NULL, NULL);
    if (needed <= 0) {
        return NULL;
    }
    char *result = (char *)malloc((size_t)needed);
    if (result == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
                            result, needed, NULL, NULL) != needed) {
        free(result);
        return NULL;
    }
    *length = (DWORD)(needed - 1);
    return result;
}

static DWORD milliseconds(const wchar_t *text) {
    wchar_t *end = NULL;
    unsigned long value = wcstoul(text, &end, 10);
    if (end == text || *end != L'\0' || value > UINT32_MAX) {
        return UINT32_MAX;
    }
    return (DWORD)value;
}

static int descendant_child(DWORD hold_ms) {
    Sleep(hold_ms);
    if (!write_text(GetStdHandle(STD_OUTPUT_HANDLE), "DESCENDANT-OUT\n") ||
        !write_text(GetStdHandle(STD_ERROR_HANDLE), "DESCENDANT-ERR\n")) {
        return EXIT_OUTPUT;
    }
    return 0;
}

static int descendant_parent(DWORD hold_ms, const wchar_t *pidfile) {
    wchar_t executable[MAX_PATH];
    DWORD size = GetModuleFileNameW(NULL, executable, MAX_PATH);
    if (size == 0 || size == MAX_PATH) {
        return EXIT_LAUNCH;
    }

    size_t command_size = wcslen(executable) + 80;
    wchar_t *command = (wchar_t *)calloc(command_size, sizeof(wchar_t));
    if (command == NULL) {
        return EXIT_LAUNCH;
    }
    int n = swprintf(command, command_size, L"\"%ls\" descendant-child %lu",
                     executable, (unsigned long)hold_ms);
    if (n < 0 || (size_t)n >= command_size) {
        free(command);
        return EXIT_LAUNCH;
    }

    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    startup.cb = sizeof(startup);
    /* This descendant writes to its parent's capture pipes, including when
     * the parent itself was started without a console. */
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    BOOL launched = CreateProcessW(executable, command, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                                   NULL, NULL, &startup, &process);
    free(command);
    if (!launched) {
        return EXIT_LAUNCH;
    }

    int ok = write_pid_path(pidfile, process.dwProcessId) &&
             write_text(GetStdHandle(STD_OUTPUT_HANDLE), "PARENT-OUT\n") &&
             write_text(GetStdHandle(STD_ERROR_HANDLE), "PARENT-ERR\n");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return ok ? 0 : EXIT_PIDFILE;
}

static int stdin_echo(void) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    unsigned char buffer[16384];
    uint64_t total = 0;
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(input, buffer, sizeof(buffer), &count, NULL)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) {
                break;
            }
            return EXIT_OUTPUT;
        }
        if (count == 0) {
            break;
        }
        if (!write_all(output, buffer, count)) {
            return EXIT_OUTPUT;
        }
        total += count;
    }
    char summary[64];
    int length = snprintf(summary, sizeof(summary), "BYTES:%llu\n",
                          (unsigned long long)total);
    return length > 0 && write_all(GetStdHandle(STD_ERROR_HANDLE), summary,
                                   (DWORD)length)
               ? 0
               : EXIT_OUTPUT;
}

/* ConPTY starts in cooked console-input mode, so a newline terminates one
 * logical record. Count (rather than echo) the record to make a large `pty
 * send` verifiable without depending on terminal echo or output chunking. */
static int stdin_line_count(void) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    unsigned char buffer[16384];
    uint64_t total = 0;
    int complete = 0;
    while (!complete) {
        DWORD count = 0;
        if (!ReadFile(input, buffer, sizeof(buffer), &count, NULL) || count == 0) {
            return EXIT_OUTPUT;
        }
        for (DWORD index = 0; index < count; index++) {
            if (buffer[index] == '\r' || buffer[index] == '\n') {
                complete = 1;
                break;
            }
            total++;
        }
    }
    char summary[64];
    int length = snprintf(summary, sizeof(summary), "PTY-BYTES:%llu\n",
                          (unsigned long long)total);
    return length > 0 && write_all(GetStdHandle(STD_OUTPUT_HANDLE), summary,
                                   (DWORD)length)
               ? 0
               : EXIT_OUTPUT;
}

static int flood_capture(void) {
    enum { CHUNK = 16384, TOTAL = (1 << 20) + 8192 };
    unsigned char out[CHUNK];
    unsigned char err[CHUNK];
    memset(out, 'O', sizeof(out));
    memset(err, 'E', sizeof(err));
    for (int offset = 0; offset < TOTAL; offset += CHUNK) {
        DWORD count = (DWORD)((TOTAL - offset) < CHUNK ? TOTAL - offset : CHUNK);
        if (!write_all(GetStdHandle(STD_OUTPUT_HANDLE), out, count)) {
            return EXIT_OUTPUT;
        }
    }
    for (int offset = 0; offset < TOTAL; offset += CHUNK) {
        DWORD count = (DWORD)((TOTAL - offset) < CHUNK ? TOTAL - offset : CHUNK);
        if (!write_all(GetStdHandle(STD_ERROR_HANDLE), err, count)) {
            return EXIT_OUTPUT;
        }
    }
    return 0;
}

static int daemon_marker(const wchar_t *path, DWORD delay_ms) {
    Sleep(delay_ms);
    return write_pid_path(path, GetCurrentProcessId()) ? 0 : EXIT_PIDFILE;
}

/* Wait until the test makes a file. Without one the fixture ends by itself. */
static int await_file(const wchar_t *path) {
    for (int i = 0; i < 6000; i++) {
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return 1;
        Sleep(10);
    }
    return 0;
}

/* Start a process that asks to leave this process's job and then waits for the
 * file `go` before it writes its marker. It inherits stdout
 * when it is to hold that pipe open, and nothing otherwise. */
static int leave_job(const wchar_t *marker, const wchar_t *go, int hold_stdout) {
    wchar_t executable[MAX_PATH];
    DWORD size = GetModuleFileNameW(NULL, executable, MAX_PATH);
    if (size == 0 || size == MAX_PATH) return EXIT_LAUNCH;
    wchar_t command[2048];
    int n = swprintf(command, 2048, L"\"%ls\" await-marker \"%ls\" \"%ls\"", executable, marker, go);
    if (n < 0 || n >= 2048) return EXIT_LAUNCH;
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    startup.cb = sizeof(startup);
    if (hold_stdout) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    char text[64];
    if (!CreateProcessW(executable, command, NULL, NULL, hold_stdout,
                        CREATE_BREAKAWAY_FROM_JOB | CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) {
        n = snprintf(text, sizeof(text), "REFUSED:%lu\n", (unsigned long)GetLastError());
    } else {
        n = snprintf(text, sizeof(text), "LEFT:%lu\n", (unsigned long)process.dwProcessId);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    return n > 0 && write_text(GetStdHandle(STD_OUTPUT_HANDLE), text) ? 0 : EXIT_OUTPUT;
}

static int job_limits(void) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    if (!QueryInformationJobObject(NULL, JobObjectExtendedLimitInformation, &limits, sizeof(limits), NULL))
        return EXIT_LAUNCH;
    DWORD flags = limits.BasicLimitInformation.LimitFlags;
    char text[160];
    int n = snprintf(text, sizeof(text), "kill %d breakaway %d memory %llu cpu %lld\n",
                     (flags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) != 0,
                     (flags & JOB_OBJECT_LIMIT_BREAKAWAY_OK) != 0,
                     (flags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) ? (unsigned long long)limits.ProcessMemoryLimit : 0,
                     (flags & JOB_OBJECT_LIMIT_PROCESS_TIME)
                         ? (long long)limits.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart : 0);
    return n > 0 && write_text(GetStdHandle(STD_OUTPUT_HANDLE), text) ? 0 : EXIT_OUTPUT;
}

/* What kind of console this process has, and whether Ctrl+C reaches it. The
 * number of processes on the console tells a console of its own from a shared one. */
static int console_report(char *text, size_t room) {
    DWORD processes[4];
    BOOL in_job = FALSE;
    if (!IsProcessInJob(GetCurrentProcess(), NULL, &in_job)) return 0;
    int n = snprintf(text, room, "codepage %u window %d job %d shared %lu\n", (unsigned)GetConsoleCP(),
                     GetConsoleWindow() != NULL, !!in_job,
                     (unsigned long)GetConsoleProcessList(processes, 4));
    return n > 0 && (size_t)n < room;
}

static int process_handle_count(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == NULL) {
        return EXIT_LAUNCH;
    }
    DWORD count = 0;
    BOOL ok = GetProcessHandleCount(process, &count);
    CloseHandle(process);
    if (!ok) {
        return EXIT_OUTPUT;
    }
    char text[32];
    int length = snprintf(text, sizeof(text), "%lu\n", (unsigned long)count);
    return length > 0 && (size_t)length < sizeof(text) &&
                   write_all(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)length)
               ? 0
               : EXIT_OUTPUT;
}

/* Deliberately bypass text-mode stdio: record boundaries, short UTF-8 writes,
 * and unterminated records must reach the reader exactly as requested. */
static int stream_line(DWORD bytes, int newline, int stderr_mode) {
    HANDLE output = GetStdHandle(stderr_mode ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    char block[8192];
    memset(block, 'x', sizeof(block));
    while (bytes != 0) {
        DWORD count = bytes < sizeof(block) ? bytes : (DWORD)sizeof(block);
        if (!write_all(output, block, count)) return EXIT_OUTPUT;
        bytes -= count;
    }
    if (newline == 2 && !write_text(output, "\r")) return EXIT_OUTPUT;
    if (newline && !write_text(output, "\n")) return EXIT_OUTPUT;
    return 0;
}

static int stream_split(void) {
    const unsigned char text[] = {0x68, 0xc3, 0xab, 0xe4, 0xb8, 0x96,
                                  0xf0, 0x9f, 0x98, 0x80, 0x0d, 0x0a};
    for (size_t i = 0; i < sizeof(text); i++) {
        if (!write_all(GetStdHandle(STD_OUTPUT_HANDLE), text + i, 1)) return EXIT_OUTPUT;
        Sleep(10);
    }
    return write_text(GetStdHandle(STD_OUTPUT_HANDLE), "tail") ? 0 : EXIT_OUTPUT;
}

static int stream_bursts(void) {
    char block[4096];
    memset(block, 'x', sizeof(block));
    block[sizeof(block) - 1] = '\n';
    for (unsigned i = 0; i < 256; i++) {
        if (!write_all(GetStdHandle(STD_OUTPUT_HANDLE), block, sizeof(block)) ||
            !write_all(GetStdHandle(STD_ERROR_HANDLE), block, sizeof(block))) return EXIT_OUTPUT;
    }
    return 0;
}

/* Numbered lines of a given length, in writes of 64 KiB, to one stream or to
 * both in turn. */
static int stream_numbers(DWORD lines, DWORD length, int both) {
    enum { CHUNK = 65536 };
    if (length < 12 || length > CHUNK) return EXIT_USAGE;
    char *chunk = (char *)malloc(CHUNK);
    if (chunk == NULL) return EXIT_OUTPUT;
    DWORD per_chunk = CHUNK / length, number = 0;
    memset(chunk, 'x', CHUNK);
    while (number < lines) {
        DWORD first = number, used = 0;
        for (; used + length <= per_chunk * length && number < lines; number++, used += length) {
            char digits[12];
            snprintf(digits, sizeof(digits), "%010lu ", (unsigned long)number);
            memcpy(chunk + used, digits, 11);
            chunk[used + length - 1] = '\n';
        }
        HANDLE stream = GetStdHandle(both && (first / per_chunk) % 2 ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
        if (!write_all(stream, chunk, used)) {
            free(chunk);
            return EXIT_OUTPUT;
        }
    }
    free(chunk);
    return 0;
}

/* The size of the terminal now, and again once it is `columns` by `rows`. */
static int terminal_size(DWORD columns, DWORD rows) {
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    for (int line = 0; line < 2;) {
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (!GetConsoleScreenBufferInfo(output, &info)) return EXIT_OUTPUT;
        DWORD wide = (DWORD)(info.srWindow.Right - info.srWindow.Left + 1);
        DWORD high = (DWORD)(info.srWindow.Bottom - info.srWindow.Top + 1);
        if (line == 0 || (wide == columns && high == rows)) {
            char text[48];
            snprintf(text, sizeof(text), "%s %lux%lu\n", line++ == 0 ? "FIRST" : "THEN",
                     (unsigned long)wide, (unsigned long)high);
            if (!write_text(output, text)) return EXIT_OUTPUT;
        } else {
            Sleep(10);
        }
    }
    return 9;
}

/* Environment entries normally split at their first '='. The hidden per-drive
 * current-directory entries use =C:=C:\path, whose name is =C:. */
static size_t environment_name_length(const wchar_t *entry) {
    size_t length = entry[0] == L'=' ? 1 : 0;
    while (entry[length] != L'\0' && entry[length] != L'=') {
        length++;
    }
    return length;
}

/* Verify the child's complete environment block is in Windows' required
 * case-insensitive Unicode ordinal order, then print requested entries in the
 * order in which they actually occur. This observes the block passed to
 * CreateProcess rather than relying on lookup APIs, which hide its ordering. */
static int environment_order(int key_count, wchar_t **keys) {
    unsigned char *seen = (unsigned char *)calloc((size_t)key_count, 1);
    LPWCH block = GetEnvironmentStringsW();
    if (seen == NULL || block == NULL) {
        free(seen);
        if (block != NULL) {
            FreeEnvironmentStringsW(block);
        }
        return EXIT_ENVIRONMENT;
    }

    const wchar_t *previous = NULL;
    size_t previous_length = 0;
    int result = 0;
    for (const wchar_t *entry = block; *entry != L'\0'; entry += wcslen(entry) + 1) {
        size_t name_length = environment_name_length(entry);
        if (name_length > INT_MAX) {
            result = EXIT_ENVIRONMENT;
            break;
        }
        if (previous != NULL) {
            int comparison = CompareStringOrdinal(previous, (int)previous_length,
                                                  entry, (int)name_length, TRUE);
            if (comparison == 0 || comparison == CSTR_GREATER_THAN) {
                result = EXIT_ENVIRONMENT;
                break;
            }
        }

        for (int index = 0; index < key_count; index++) {
            size_t key_length = wcslen(keys[index]);
            if (key_length > INT_MAX) {
                result = EXIT_ENVIRONMENT;
                break;
            }
            int comparison = CompareStringOrdinal(entry, (int)name_length,
                                                  keys[index], (int)key_length, TRUE);
            if (comparison == 0) {
                result = EXIT_ENVIRONMENT;
                break;
            }
            if (comparison == CSTR_EQUAL) {
                if (seen[index]) {
                    result = EXIT_ENVIRONMENT;
                    break;
                }
                DWORD utf8_length = 0;
                char *utf8 = utf8_from_wide(entry, &utf8_length);
                if (utf8 == NULL || !write_all(GetStdHandle(STD_OUTPUT_HANDLE),
                                               utf8, utf8_length) ||
                    !write_text(GetStdHandle(STD_OUTPUT_HANDLE), "\n")) {
                    free(utf8);
                    result = EXIT_OUTPUT;
                    break;
                }
                free(utf8);
                seen[index] = 1;
            }
        }
        if (result != 0) {
            break;
        }
        previous = entry;
        previous_length = name_length;
    }

    if (result == 0) {
        for (int index = 0; index < key_count; index++) {
            if (!seen[index]) {
                result = EXIT_ENVIRONMENT;
                break;
            }
        }
    }
    FreeEnvironmentStringsW(block);
    free(seen);
    return result;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2 || !write_environment_pidfile()) {
        return argc < 2 ? EXIT_USAGE : EXIT_PIDFILE;
    }

    if (wcscmp(argv[1], L"ok") == 0 || wcscmp(argv[1], L"fail") == 0) {
        if (argc != 3) {
            return EXIT_USAGE;
        }
        DWORD payload_length = 0;
        char *payload = utf8_from_wide(argv[2], &payload_length);
        if (payload == NULL) {
            return EXIT_ENCODING;
        }
        int ok = write_all(GetStdHandle(STD_OUTPUT_HANDLE), payload, payload_length) &&
                 write_text(GetStdHandle(STD_ERROR_HANDLE), "E:") &&
                 write_all(GetStdHandle(STD_ERROR_HANDLE), payload, payload_length);
        free(payload);
        return ok ? (wcscmp(argv[1], L"ok") == 0 ? 0 : 7) : EXIT_OUTPUT;
    }

    if (wcscmp(argv[1], L"hang") == 0 && argc == 3) {
        DWORD delay = milliseconds(argv[2]);
        if (delay == UINT32_MAX) {
            return EXIT_USAGE;
        }
        Sleep(delay);
        return 0;
    }
    if (wcscmp(argv[1], L"descendant-child") == 0 && argc == 3) {
        DWORD delay = milliseconds(argv[2]);
        return delay == UINT32_MAX ? EXIT_USAGE : descendant_child(delay);
    }
    if (wcscmp(argv[1], L"descendant-parent") == 0 && argc == 4) {
        DWORD delay = milliseconds(argv[2]);
        return delay == UINT32_MAX ? EXIT_USAGE
                                   : descendant_parent(delay, argv[3]);
    }
    if (wcscmp(argv[1], L"desktop-name") == 0 && argc == 2) {
        char name[256];
        DWORD needed;
        return GetUserObjectInformationA(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), &needed) &&
               write_text(GetStdHandle(STD_OUTPUT_HANDLE), name) ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"desktop-exists") == 0 && argc == 3) {
        HDESK desktop = OpenDesktopW(argv[2], 0, FALSE, DESKTOP_READOBJECTS);
        if (desktop != NULL) CloseDesktop(desktop);
        return write_text(GetStdHandle(STD_OUTPUT_HANDLE), desktop != NULL ? "1" : "0") ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"terminal-size") == 0 && argc == 4) {
        return terminal_size(milliseconds(argv[2]), milliseconds(argv[3]));
    }
    if (wcscmp(argv[1], L"console-state") == 0 && argc == 2) {
        char state[96];
        return console_report(state, sizeof(state)) &&
               write_text(GetStdHandle(STD_OUTPUT_HANDLE), state) &&
               write_text(GetStdHandle(STD_ERROR_HANDLE), "console probe\n")
               ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"stdin-echo") == 0 && argc == 2) {
        return stdin_echo();
    }
    if (wcscmp(argv[1], L"stdin-line-count") == 0 && argc == 2) {
        return stdin_line_count();
    }
    if (wcscmp(argv[1], L"flood-capture") == 0 && argc == 2) {
        return flood_capture();
    }
    if (wcscmp(argv[1], L"stream-line") == 0 && argc == 5) {
        DWORD bytes = milliseconds(argv[2]);
        if (bytes == UINT32_MAX) return EXIT_USAGE;
        int newline = wcscmp(argv[3], L"crlf") == 0 ? 2 : wcscmp(argv[3], L"lf") == 0;
        return stream_line(bytes, newline,
                           wcscmp(argv[4], L"err") == 0);
    }
    if (wcscmp(argv[1], L"stream-overflow-tree") == 0 && argc == 3) {
        /* Keep the root marker distinct from the descendant's explicit path. */
        SetEnvironmentVariableW(L"MACHTELD_TEST_PIDFILE", NULL);
        /* The descendant holds past the caller's 20 s deadline, so the lines
         * it writes when its hold ends never land inside the overflowing
         * line. A callback pump took from 3 to 11 s to read 16 MiB on the
         * build PC, and with a 10 s hold the descendant's lines split the line
         * in about half of the runs, which then ended in a timeout instead of
         * the limit. */
        int result = descendant_parent(60000, argv[2]);
        if (result != 0) return result;
        result = stream_line(16u * 1024u * 1024u + 1u, 0, 0);
        Sleep(10000);
        return result;
    }
    if (wcscmp(argv[1], L"stream-numbers") == 0 && argc == 5) {
        return stream_numbers(milliseconds(argv[2]), milliseconds(argv[3]), wcscmp(argv[4], L"both") == 0);
    }
    if (wcscmp(argv[1], L"stream-flushed") == 0 && argc == 3) {
        /* Each line only after the one before has been read: FlushFileBuffers
         * waits until a pipe is empty. So this measures how fast a reader wakes. */
        HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD lines = milliseconds(argv[2]);
        for (DWORD i = 0; i < lines; i++) {
            char text[16];
            snprintf(text, sizeof(text), "%lu\n", (unsigned long)i);
            if (!write_text(output, text) || !FlushFileBuffers(output)) return EXIT_OUTPUT;
            /* Long enough for a reader to find the pipe empty, and far shorter
             * than a sleep. */
            LARGE_INTEGER tick, now, second;
            QueryPerformanceFrequency(&second);
            QueryPerformanceCounter(&tick);
            do QueryPerformanceCounter(&now);
            while ((now.QuadPart - tick.QuadPart) * 5000 < second.QuadPart);
        }
        return 0;
    }
    if (wcscmp(argv[1], L"stream-empty-writes") == 0 && argc == 2) {
        /* A write of no bytes says nothing, and is not the end. */
        for (int i = 0; i < 3; i++) {
            DWORD written;
            Sleep(20);
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "", 0, &written, NULL);
            Sleep(20);
            if (!write_text(GetStdHandle(STD_OUTPUT_HANDLE), "part\n")) return EXIT_OUTPUT;
        }
        return 0;
    }
    if (wcscmp(argv[1], L"stream-split") == 0 && argc == 2) return stream_split();
    if (wcscmp(argv[1], L"stream-bursts") == 0 && argc == 2) return stream_bursts();
    if (wcscmp(argv[1], L"stream-nul") == 0 && argc == 2) {
        return write_all(GetStdHandle(STD_OUTPUT_HANDLE), "a\0b\n", 4) ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"stream-invalid") == 0 && argc == 2) {
        const unsigned char bytes[] = {0xe4, 0xb8};
        return write_all(GetStdHandle(STD_OUTPUT_HANDLE), bytes, sizeof(bytes)) ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"daemon-marker") == 0 && argc == 4) {
        DWORD delay = milliseconds(argv[3]);
        return delay == UINT32_MAX ? EXIT_USAGE
                                   : daemon_marker(argv[2], delay);
    }
    if (wcscmp(argv[1], L"exit") == 0 && argc == 3) return (int)milliseconds(argv[2]);
    if (wcscmp(argv[1], L"read-line") == 0 && argc == 2) {
        /* Answer the first line of the input and leave the rest of it unread. */
        char byte;
        DWORD got;
        while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), &byte, 1, &got, NULL) && got == 1 && byte != '\n') {
            if (!write_all(GetStdHandle(STD_OUTPUT_HANDLE), &byte, 1)) return EXIT_OUTPUT;
        }
        return 0;
    }
    if (wcscmp(argv[1], L"close-stdin") == 0 && argc == 2) {
        CloseHandle(GetStdHandle(STD_INPUT_HANDLE));
        Sleep(200);
        return write_text(GetStdHandle(STD_OUTPUT_HANDLE), "went on") ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"self") == 0 && argc == 2) {
        wchar_t executable[2048];
        DWORD length = 0, size = GetModuleFileNameW(NULL, executable, 2048);
        char *text = size > 0 && size < 2048 ? utf8_from_wide(executable, &length) : NULL;
        int ok = text != NULL && write_all(GetStdHandle(STD_OUTPUT_HANDLE), text, length);
        free(text);
        return ok ? 0 : EXIT_OUTPUT;
    }
    if (wcscmp(argv[1], L"leave-job") == 0 && argc == 4) {
        return leave_job(argv[2], argv[3], 0);
    }
    if (wcscmp(argv[1], L"leave-holding") == 0 && argc == 4) {
        return leave_job(argv[2], argv[3], 1);
    }
    if (wcscmp(argv[1], L"await-marker") == 0 && argc == 4) {
        return await_file(argv[3]) && write_pid_path(argv[2], GetCurrentProcessId()) ? 0 : EXIT_PIDFILE;
    }
    if (wcscmp(argv[1], L"job-limits") == 0 && argc == 2) return job_limits();
    if (wcscmp(argv[1], L"console-marker") == 0 && argc == 4) {
        /* Report only once the test says so: what ended with its terminal reports nothing. */
        char state[96];
        if (!await_file(argv[3]) || !console_report(state, sizeof(state))) return EXIT_OUTPUT;
        HANDLE file = CreateFileW(argv[2], GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) return EXIT_PIDFILE;
        int ok = write_text(file, state);
        CloseHandle(file);
        return ok ? 0 : EXIT_PIDFILE;
    }
    if (wcscmp(argv[1], L"handle-count") == 0 && argc == 3) {
        DWORD pid = milliseconds(argv[2]);
        return pid == UINT32_MAX ? EXIT_USAGE : process_handle_count(pid);
    }
    if (wcscmp(argv[1], L"environment-order") == 0 && argc >= 3) {
        return environment_order(argc - 2, argv + 2);
    }
    return EXIT_USAGE;
}
