/* fault.c -- the end of a process that cannot start or cannot go on.
 *
 * Windows is told to show no window about it, a setting that every child
 * inherits. It then keeps no record either, so the host says itself what
 * happened: on the error stream, and in a log file when nobody can read that.
 *
 * Running out of memory is the usual cause, and then the thread's stack cannot
 * grow. A damaged heap is another. So all text is composed in static storage,
 * and the message is out and in the log before anything here takes memory. */
#undef USE_TCL_STUBS
#include "machteld.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

#define TEXT_MAX 32768
#define PATH_UNITS 1024
#define LOG_BYTES_MAX (1024 * 1024)
#define BOX_MILLISECONDS (5 * 60 * 1000)
#define WINDOWS_FLOOR 26100      /* Windows 11 24H2 and Windows Server 2025 */

static char text[TEXT_MAX];      /* UTF-8, as it is written to a file or pipe */
static WCHAR wide[TEXT_MAX];     /* the same for a console or a message box */
static WCHAR log_folders[2][PATH_UNITS];
static WCHAR log_path[PATH_UNITS];
static typeof(NtCreateFile) *create_file;   /* what CreateFileW calls */
static DWORD error_type;         /* what the error stream was at the start */
static BY_HANDLE_FILE_INFORMATION error_file;
static void *reserve;            /* given back when memory has run out */
static Tcl_Interp *main_interp;  /* whose Tcl stack a panic shows */
static DWORD main_thread;
static LONG ending;              /* the thread that is ending the process */
static UINT ending_status;

/* abort() calls its handler on the same thread, as it calls any function.
 * Windows has no asynchronous signals, so GCC's rule for handlers does not
 * apply. */
#pragma GCC diagnostic ignored "-Wanalyzer-unsafe-call-within-signal-handler"

static int
is_console(HANDLE stream)
{
    DWORD mode;
    return GetConsoleMode(stream, &mode) != 0;
}

/* Windows gives the number of a closed handle to the next file that is opened.
 * When a program has closed its error stream, that may be its database. So a
 * message goes to a file only when it is the one the process started with. */
static HANDLE
error_stream(void)
{
    HANDLE stream = GetStdHandle(STD_ERROR_HANDLE);
    BY_HANDLE_FILE_INFORMATION now;
    if (stream == NULL || stream == INVALID_HANDLE_VALUE ||
            GetFileType(stream) != error_type) return NULL;
    if (error_type == FILE_TYPE_DISK &&
            (!GetFileInformationByHandle(stream, &now) ||
             now.dwVolumeSerialNumber != error_file.dwVolumeSerialNumber ||
             now.nFileIndexHigh != error_file.nFileIndexHigh ||
             now.nFileIndexLow != error_file.nFileIndexLow)) return NULL;
    return stream;
}

static void
say(const char *message)
{
    HANDLE stream = error_stream();
    DWORD count;
    if (stream == NULL) return;
    if (is_console(stream)) {
        int units = MultiByteToWideChar(CP_UTF8, 0, message, -1, wide, TEXT_MAX);
        if (units > 1) (void)WriteConsoleW(stream, wide, (DWORD)units - 1, &count, NULL);
    } else {
        (void)WriteFile(stream, message, (DWORD)strlen(message), &count, NULL);
    }
}

/* The null device swallows a message, and so does the console without a window
 * that CREATE_NO_WINDOW gives a process. */
static int
error_stream_is_read(void)
{
    HANDLE stream = error_stream();
    if (stream == NULL) return 0;
    if (is_console(stream)) return GetConsoleWindow() != NULL;
    return error_type == FILE_TYPE_DISK || error_type == FILE_TYPE_PIPE;
}

/* The log goes into the first of two folders that can be written. They are
 * looked up at the start: Windows keeps the environment on the heap, and after
 * a fault that is often damaged. */
static void
find_log_folders(void)
{
    static const WCHAR *const variables[] = {L"LOCALAPPDATA", L"TEMP"};
    WCHAR path[PATH_UNITS];
    for (int i = 0; i < 2; i++) {
        DWORD length = GetEnvironmentVariableW(variables[i], path, PATH_UNITS);
        if (length == 0 || length >= PATH_UNITS - 32) continue;
        wcscat(path, L"\\Machteld");
        length = GetFullPathNameW(path, PATH_UNITS, log_folders[i], NULL);
        if (length >= PATH_UNITS - 32) log_folders[i][0] = L'\0';
    }
}

/* Opens a file or a folder and makes it when it is not there. CreateFileW would
 * first copy the path to the heap. The call below it takes the path from where
 * it is, in the spelling of the kernel. */
static HANDLE
open_path(const WCHAR *path, ACCESS_MASK access, ULONG kind)
{
    static WCHAR name[PATH_UNITS + 8];
    int share = path[0] == L'\\';
    wcscpy(name, share ? L"\\??\\UNC" : L"\\??\\");
    wcscat(name, path + share);
    USHORT bytes = (USHORT)(wcslen(name) * sizeof *name);
    UNICODE_STRING counted = {bytes, bytes, name};
    OBJECT_ATTRIBUTES object = {.Length = sizeof object, .ObjectName = &counted,
        .Attributes = OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK status;
    HANDLE file;
    return create_file(&file, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &object, &status,
        NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        FILE_OPEN_IF, kind | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0) >= 0 ? file : INVALID_HANDLE_VALUE;
}

static HANDLE
open_log(const WCHAR *folder)
{
    if (folder[0] == L'\0') return INVALID_HANDLE_VALUE;
    HANDLE parent = open_path(folder, 0, FILE_DIRECTORY_FILE);
    if (parent == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    CloseHandle(parent);
    wcscpy(log_path, folder);
    wcscat(log_path, L"\\errors.log");
    return open_path(log_path, FILE_APPEND_DATA, FILE_NON_DIRECTORY_FILE);
}

/* Returns where the message is now, or NULL when it could not be written. One
 * write per entry, because several processes may fail at the same moment. */
static const WCHAR *
write_log(const char *message)
{
    static WCHAR older[PATH_UNITS];
    static char entry[TEXT_MAX + 4096];
    static char image[PATH_UNITS * 3];
    HANDLE log = open_log(log_folders[0]);
    if (log == INVALID_HANDLE_VALUE) log = open_log(log_folders[1]);
    if (log == INVALID_HANDLE_VALUE) return NULL;

    if (GetModuleFileNameW(NULL, wide, PATH_UNITS) == 0 ||
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, image, sizeof image, NULL, NULL) == 0) {
        image[0] = '\0';
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    size_t end = strlen(message);
    int bytes = snprintf(entry, sizeof entry,
        "%04u-%02u-%02u %02u:%02u:%02u  %s (Machteld " MACHTELD_VERSION ", process %lu)\n%s%s\n",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
        image, GetCurrentProcessId(), message, end != 0 && message[end - 1] == '\n' ? "" : "\n");
    if (bytes >= (int)sizeof entry) bytes = (int)sizeof entry - 1;
    DWORD count = 0;
    BOOL written = bytes > 0 && WriteFile(log, entry, (DWORD)bytes, &count, NULL);
    LARGE_INTEGER size;
    BOOL full = GetFileSizeEx(log, &size) && size.QuadPart > LOG_BYTES_MAX;
    CloseHandle(log);
    if (!written) return NULL;
    if (!full) return log_path;

    /* A full log replaces the one before it, and the next message begins a new
     * one. This comes last, because it needs the heap. */
    wcscpy(older, log_path);
    wcscat(older, L".old");
    return MoveFileExW(log_path, older, MOVEFILE_REPLACE_EXISTING) ? older : log_path;
}

/* A box waits for a person, so it is shown only where one started the program
 * and would otherwise see nothing.
 *
 * Explorer gives a program no stream at all, and neither does a prompt give one
 * to a windowed program. Where there is a stream, some program chose it. It need
 * not have been the last one: cmd.exe and scripts hand theirs on, but without
 * the flag that says so.
 *
 * Many unattended scripts run in a console without a window. What they start
 * through the shell gets neither that console nor a stream, and the same goes
 * for a windowed program. Then the console of the parent tells.
 *
 * Services run on a window station without a screen. */
static int
person_is_waiting(void)
{
    STARTUPINFOW start;
    GetStartupInfoW(&start);
    if ((start.dwFlags & STARTF_USESTDHANDLES) != 0 || GetConsoleCP() != 0 ||
            GetStdHandle(STD_INPUT_HANDLE) != NULL || GetStdHandle(STD_OUTPUT_HANDLE) != NULL ||
            GetStdHandle(STD_ERROR_HANDLE) != NULL) return 0;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        HWND window = GetConsoleWindow();
        FreeConsole();
        if (window == NULL) return 0;
    }
    USEROBJECTFLAGS station;
    return GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS,
            &station, sizeof station, NULL) && (station.dwFlags & WSF_VISIBLE) != 0;
}

static DWORD WINAPI
show_box(void *title)
{
    (void)MessageBoxW(NULL, wide, title, MB_OK | MB_ICONERROR);
    return 0;
}

void
Machteld_StartFailed(const char *message)
{
    if (error_stream_is_read()) return;
    const WCHAR *log = write_log(message);
    if (!person_is_waiting()) return;

    /* A script's error can be long. The box shows how it begins. */
    static WCHAR name[PATH_UNITS];
    int units = MultiByteToWideChar(CP_UTF8, 0, message, -1, wide, TEXT_MAX);
    if (units == 0) wide[TEXT_MAX - 1] = L'\0';
    int lines = 0, shown = 0;
    while (wide[shown] != L'\0' && shown < 1000 && lines < 15) {
        if (wide[shown++] == L'\n') lines++;
    }
    const WCHAR *more = wide[shown] == L'\0' ? L"" : L"\n...";
    while (shown > 0 && wide[shown - 1] == L'\n') shown--;
    wcscpy(wide + shown, more);
    if (log != NULL) {
        wcscat(wide, L"\n\nThis message is in ");
        wcscat(wide, log);
    }
    if (GetModuleFileNameW(NULL, name, PATH_UNITS) == 0) wcscpy(name, L"Machteld");
    WCHAR *title = wcsrchr(name, L'\\');
    title = title == NULL ? name : title + 1;
    WCHAR *extension = wcsrchr(title, L'.');
    if (extension != NULL && extension != title) *extension = L'\0';
    /* On a thread of its own, because a box hands out the events of all
     * windows of its thread, and those belong to a program that has ended.
     * And for a limited time: nobody may be there after all. */
    HANDLE box = CreateThread(NULL, 0, show_box, title, 0, NULL);
    if (box != NULL) {
        (void)WaitForSingleObject(box, BOX_MILLISECONDS);
        CloseHandle(box);
    }
}

TCL_NORETURN void
Machteld_Refuse(int status, const wchar_t *format, ...)
{
    va_list words;
    va_start(words, format);
    int units = vswprintf(wide, TEXT_MAX, format, words);
    va_end(words);
    if (units < 0) wide[TEXT_MAX - 1] = L'\0';
    int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, TEXT_MAX - 1, NULL, NULL);
    if (bytes == 0) bytes = TEXT_MAX - 1;
    text[bytes - 1] = '\n';
    text[bytes] = '\0';
    say(text);
    Machteld_StartFailed(text);
    ExitProcess((UINT)status);
}

/* The Tcl stack, written as in errorInfo. Collecting it is an attempt: when
 * Tcl's own allocator gave up, it may fail too. The last two frames are this
 * script's own. The first is the program's main script while that runs; the
 * host evaluates it from memory, so Tcl does not know its file. */
static const char stack_script[] =
    "::apply {{} {\n"
    "    set text {}\n"
    "    set how {while executing}\n"
    "    for {set i [expr {[info frame] - 2}]} {$i > 0 && [string length $text] < 8000} {incr i -1} {\n"
    "        set frame [info frame $i]\n"
    "        if {$i == 1 && [info script] ne {} && ![dict exists $frame file]} {dict set frame file $::argv0}\n"
    "        set line [lindex [split [dict get $frame cmd] \\n] 0]\n"
    "        if {[string length $line] > 120} {set line [string range $line 0 119]...}\n"
    "        append text \"    $how\\n\\\"$line\\\"\\n\"\n"
    "        set how {invoked from within}\n"
    "        set where {}\n"
    "        if {[dict exists $frame proc]} {lappend where \"procedure \\\"[dict get $frame proc]\\\"\"}\n"
    "        if {[dict exists $frame file]} {lappend where \"file \\\"[dict get $frame file]\\\"\"}\n"
    "        if {[dict exists $frame line] && [llength $where]} {\n"
    "            append text \"    ([join $where {, }] line [dict get $frame line])\\n\"\n"
    "        }\n"
    "    }\n"
    "    return $text\n"
    "}}";

static TCL_NORETURN void
end_process(UINT status)
{
    /* No exit handler and no library's detach code: they would run on state
     * that is known to be broken. Windows closes what is open, and with the
     * job the supervised children go too. */
    TerminateProcess(GetCurrentProcess(), status);
    for (;;) Sleep(INFINITE);
}

/* One thread ends the process. It comes here again when collecting the Tcl
 * stack fails in turn; the message is out by then. */
static void
begin_end(UINT status)
{
    LONG self = (LONG)GetCurrentThreadId();
    LONG first = InterlockedCompareExchange(&ending, self, 0);
    if (first == self) end_process(ending_status);
    while (first != 0) Sleep(INFINITE);
    ending_status = status;
    if (reserve != NULL) VirtualFree(reserve, 0, MEM_RELEASE);
}

__attribute__((format(printf, 1, 2)))
static void
panic(const char *format, ...)
{
    begin_end(MACHTELD_EXIT_PANIC);
    static const char prefix[] = "panic: ";
    memcpy(text, prefix, sizeof prefix);
    va_list words;
    va_start(words, format);
    (void)vsnprintf(text + sizeof prefix - 1, TEXT_MAX - sizeof prefix - 1, format, words);
    va_end(words);
    strcat(text, "\n");
    say(text);
    (void)write_log(text);
    if (main_interp != NULL && GetCurrentThreadId() == main_thread &&
            Tcl_EvalEx(main_interp, stack_script, -1, TCL_EVAL_GLOBAL) == TCL_OK) {
        (void)snprintf(text, TEXT_MAX, "Tcl stack:\n%s", Tcl_GetStringResult(main_interp));
        say(text);
        (void)write_log(text);
    }
    end_process(MACHTELD_EXIT_PANIC);
}

/* A C library gives up with a failed assertion or with abort(). Left alone,
 * the C runtime ends the process past every handler, and the text of the
 * assertion is only on the error stream. Both are panics here. The libraries
 * that are linked in find this _assert before the C runtime's. One in a DLL
 * that a program loads uses the runtime's and then comes by aborted. */
void
_assert(const char *condition, const char *file, unsigned line)
{
    panic("assertion failed: %s, file %s, line %u", condition, file, line);
}

static void
aborted(int signal_number)
{
    (void)signal_number;
    panic("native code called abort()");
}

/* A fault in native code keeps the exit code that Windows gives it. */
static LONG WINAPI
native_fault(EXCEPTION_POINTERS *fault)
{
    DWORD code = fault->ExceptionRecord->ExceptionCode;
    begin_end(code);
    static char name[PATH_UNITS * 3];
    const char *address = fault->ExceptionRecord->ExceptionAddress;
    HMODULE module = NULL;
    name[0] = '\0';
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)address, &module) &&
            GetModuleFileNameW(module, wide, PATH_UNITS) != 0) {
        (void)WideCharToMultiByte(CP_UTF8, 0, wide, -1, name, sizeof name, NULL, NULL);
    }
    (void)snprintf(text, TEXT_MAX, "fault 0x%08lX in native code at %s+0x%llx\n", code, name,
        (unsigned long long)(address - (const char *)module));
    say(text);
    (void)write_log(text);
    end_process(code);
}

/* When Windows finds the heap damaged, it ends the process without calling the
 * handler for unhandled faults. Only a vectored handler hears of it, and that
 * one is called for every exception, also for those that somebody handles. */
static LONG WINAPI
damaged_heap(EXCEPTION_POINTERS *fault)
{
    return fault->ExceptionRecord->ExceptionCode == STATUS_HEAP_CORRUPTION ?
        native_fault(fault) : EXCEPTION_CONTINUE_SEARCH;
}

void
Machteld_ContainFaults(void)
{
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    error_type = GetFileType(GetStdHandle(STD_ERROR_HANDLE));
    (void)GetFileInformationByHandle(GetStdHandle(STD_ERROR_HANDLE), &error_file);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    create_file = (typeof(create_file))(void (*)(void))GetProcAddress(ntdll, "NtCreateFile");
    find_log_folders();
    reserve = VirtualAlloc(NULL, 256 * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    /* Room for native_fault when the stack itself has overflowed. */
    ULONG stack = 32 * 1024;
    (void)SetThreadStackGuarantee(&stack);
    (void)SetUnhandledExceptionFilter(native_fault);
    (void)AddVectoredExceptionHandler(1, damaged_heap);
    (void)signal(SIGABRT, aborted);

    typedef LONG (WINAPI *version_proc)(OSVERSIONINFOW *);
    OSVERSIONINFOW version = {.dwOSVersionInfoSize = sizeof version};
    version_proc get_version = (version_proc)(void (*)(void))GetProcAddress(ntdll, "RtlGetVersion");
    if (get_version != NULL && get_version(&version) == 0 &&
            version.dwBuildNumber < WINDOWS_FLOOR) {
        Machteld_Refuse(1, L"Machteld %hs needs Windows 11 24H2 or Windows Server 2025 (build %d)"
            L" or newer; this is Windows build %lu", MACHTELD_VERSION, WINDOWS_FLOOR, version.dwBuildNumber);
    }
    (void)Tcl_SetPanicProc(panic);
}

void
Machteld_WatchStack(Tcl_Interp *interp)
{
    main_interp = interp;
    main_thread = GetCurrentThreadId();
}
