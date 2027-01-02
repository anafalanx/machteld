/* `run` and `child` against a Windows that this file makes up where a check needs
 * it: a clock that passes a deadline while the rest of a tree is being ended, a
 * program that does not answer, and a window manager that does not draw. None of
 * these can be had from the real one at the right moment. The processes are real.
 * Includes the authored implementation; no production test switches. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/winjob.h"

/* ---- time, and the end of a tree ---- */

static volatile LONG64 ahead; /* how far the clock is ahead of the real one */
static volatile LONG lingers; /* so many times more there is still something of the tree */

static ULONGLONG fake_ticks(void) { return GetTickCount64() + (ULONGLONG)ahead; }
static void slow_terminate(wj_job *job, unsigned code) {
    ahead += 2 * 3600 * 1000;
    lingers = 1;
    wj_job_terminate(job, code);
}
static int slow_member(wj_job *job, void **process) {
    if (lingers == 0) return wj_job_member(job, process);
    lingers--;
    *process = NULL;
    return -1;
}

/* ---- one window of the program, on a screen scaled to 175 percent ---- */

static struct {
    DWORD pid;             /* whose window it is */
    int hangs;             /* the program does not answer */
    int seems_hung;        /* Windows has come to think so, later */
    HANDLE draws;          /* the window manager does, while this is signaled */
    volatile LONG printed, flags, woken;
} window;
static __thread DPI_AWARENESS_CONTEXT units;

static BOOL fake_windows(HDESK desktop, WNDENUMPROC look, LPARAM data) {
    (void)desktop;
    return look((HWND)(size_t)0x10, data), TRUE;
}
static DWORD fake_owner(HWND w, DWORD *pid) { (void)w; *pid = window.pid; return 1; }
static BOOL fake_yes(HWND w) { (void)w; return TRUE; }
static BOOL fake_no(HWND w) { (void)w; return FALSE; }
static BOOL fake_seems_hung(HWND w) { (void)w; return window.seems_hung; }
static LONG_PTR fake_style(HWND w, int which) { (void)w; (void)which; return 0; }
static BOOL fake_desktop(HDESK desktop) { (void)desktop; return TRUE; }
static DPI_AWARENESS_CONTEXT fake_set_units(DPI_AWARENESS_CONTEXT now) { DPI_AWARENESS_CONTEXT before = units; units = now; return before; }
static DPI_AWARENESS_CONTEXT fake_units(HWND w) { (void)w; return DPI_AWARENESS_CONTEXT_UNAWARE; }
/* The program knows nothing of scaling: 200 by 120 dots for it, 350 by 210 on the
 * screen, seven of which are the invisible border at each side and below. */
static BOOL fake_rect(HWND w, RECT *r) {
    (void)w;
    *r = units == DPI_AWARENESS_CONTEXT_UNAWARE ? (RECT){ 40, 40, 240, 160 } : (RECT){ 70, 70, 420, 280 };
    return TRUE;
}
static HRESULT fake_bounds(HWND w, DWORD which, void *out, DWORD size) {
    (void)w; (void)which; (void)size;
    *(RECT *)out = (RECT){ 77, 70, 413, 273 };
    return S_OK;
}
static LRESULT fake_ask(HWND w, UINT message, WPARAM a, LPARAM b, UINT how, UINT patience, DWORD_PTR *answer) {
    (void)w; (void)message; (void)a; (void)b; (void)how; (void)answer;
    if (!window.hangs) return 1;
    Sleep(patience);
    SetLastError(ERROR_TIMEOUT);
    return 0;
}
static BOOL fake_print(HWND w, HDC dc, UINT flags) {
    (void)w;
    window.flags = (LONG)flags;
    if (flags & 2) WaitForSingleObject(window.draws, INFINITE); /* PW_RENDERFULLCONTENT */
    RECT all = { 0, 0, 200, 120 };
    HBRUSH red = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(dc, &all, red);
    DeleteObject(red);
    InterlockedIncrement(&window.printed);
    return TRUE;
}
static BOOL fake_post(HWND w, UINT message, WPARAM a, LPARAM b) {
    (void)w; (void)a; (void)b;
    if (message == WM_NULL) InterlockedIncrement(&window.woken);
    return TRUE;
}

/* What the implementation has taken and not given back. */
static volatile LONG held;
static void *held_malloc(size_t n) { void *p = malloc(n); if (p) InterlockedIncrement(&held); return p; }
static void *held_calloc(size_t n, size_t size) { void *p = calloc(n, size); if (p) InterlockedIncrement(&held); return p; }
static void held_free(void *p) { if (p) InterlockedDecrement(&held); free(p); }

#define EnumDesktopWindows fake_windows
#define GetWindowThreadProcessId fake_owner
#define IsWindowVisible fake_yes
#define IsWindow fake_yes
#define IsIconic fake_no
#define IsHungAppWindow fake_seems_hung
#define GetWindowLongPtrW fake_style
#define SetThreadDesktop fake_desktop
#define SetThreadDpiAwarenessContext fake_set_units
#define GetWindowDpiAwarenessContext fake_units
#define GetWindowRect fake_rect
#define DwmGetWindowAttribute fake_bounds
#define SendMessageTimeoutW fake_ask
#define PrintWindow fake_print
#define PostMessageW fake_post
#define malloc held_malloc
#define calloc held_calloc
#define free held_free
#ifndef WINDOW_SOURCE
#define WINDOW_SOURCE "../../src/winjob_window.c"
#endif
#include WINDOW_SOURCE
#define GetTickCount64 fake_ticks
#define wj_job_terminate slow_terminate
#define wj_job_member slow_member
#ifndef PROC_SOURCE
#define PROC_SOURCE "../../src/proc.c"
#endif
#include PROC_SOURCE
#undef GetTickCount64
#undef malloc
#undef calloc
#undef free

static Tcl_Interp *interp;
static int failures;

static void check(const char *name, int condition) {
    printf("%s %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) failures++;
}
static const char *eval(const char *script) {
    (void)Tcl_EvalEx(interp, script, -1, TCL_EVAL_GLOBAL);
    return Tcl_GetStringResult(interp);
}
static void expect(const char *name, const char *script, const char *wanted) {
    const char *got = eval(script);
    int same = Tcl_StringMatch(got, wanted);
    check(name, same);
    if (!same) printf("     got %.400s\n     not %.400s\n", got, wanted);
}

/* The other end: a program that leaves another one behind, and that one. */
static int leave_behind(void) {
    wchar_t self[MAX_PATH], line[MAX_PATH + 16];
    STARTUPINFOW startup = { .cb = sizeof(startup) };
    PROCESS_INFORMATION process;
    GetModuleFileNameW(NULL, self, MAX_PATH);
    _snwprintf(line, MAX_PATH + 16, L"\"%ls\" stay", self);
    return !CreateProcessW(self, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "stay") == 0) { Sleep(60000); return 0; }
    if (argc == 2 && strcmp(argv[1], "leave-behind") == 0) return leave_behind();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    window.draws = CreateEventW(NULL, TRUE, TRUE, NULL);
    Tcl_FindExecutable(argv[0]);
    interp = Tcl_CreateInterp();
    eval("namespace eval ::machteld {}");
    if (Machteldproc_Init(interp) != TCL_OK) return 2;
    eval("set self [info nameofexecutable]");

    /* The program ends by itself an hour before its deadline. Ending what it has left
     * behind then takes two hours. */
    expect("a program that ended before its deadline has not timed out",
           "set r [::machteld::run -timeout 1h -wait root -- $self leave-behind]; list [dict get $r status] [dict get $r exit]",
           "ok 0");

    eval("set c [::machteld::child start -- $self stay]");
    window.pid = (DWORD)atoi(eval("dict get [::machteld::child info $c] pid"));
    eval("proc photo {args} { if {[catch {::machteld::child photo $::c {*}$args} r o]} { return [list [lindex [dict get $o -errorcode] 2] $r] };"
         "binary scan $r x16II wide high; return \"$wide by $high\" }");
    LONG held_before = held;

    expect("a picture is in the dots of the program, without the invisible border", "photo", "192 by 116");
    check("and shows the window as Windows composes it", window.flags == PW_RENDERFULLCONTENT);

    /* Windows composes nothing for a while. That is not the program's fault. */
    ResetEvent(window.draws);
    expect("a picture that Windows does not draw in time is a timeout, and says who was busy", "photo -timeout 200ms",
           "timeout {Windows has not drawn the window of \"child#*\" within 200 ms: *}");
    window.seems_hung = 1;
    expect("unless the program has stopped answering by then", "photo -timeout 200ms", "hung {*\"child#*\" has not answered *}");
    window.seems_hung = 0;
    LONG before = window.printed;
    expect("what the program draws itself does not need Windows' window manager", "photo -timeout 200ms -source program", "192 by 116");
    check("and is asked for without it", window.flags == 0 && window.printed == before + 1);
    SetEvent(window.draws);
    for (int i = 0; i < 1000 && (window.printed < 4 || window.woken < 4 || held != held_before); i++) Sleep(5);
    check("pictures that came too late are thrown away, with all that they had taken",
          window.printed == 4 && held == held_before);

    /* Tcl looks whether there is a message and then waits for it. What is drawn for a
     * picture can take that message away in between. */
    check("after each picture the program gets a message, so that it does not wait for one", window.woken == window.printed);

    window.hangs = 1;
    before = window.printed;
    expect("a program that does not answer is named", "photo -timeout 1s", "hung {\"child#*\" has not answered for 1 s*}");
    expect("also when it is to draw itself", "photo -timeout 200ms -source program", "hung {\"child#*\" has not answered for 200 ms*}");
    check("and nothing is drawn then", window.printed == before);
    window.hangs = 0;
    for (int i = 0; i < 1000 && held != held_before; i++) Sleep(5);
    check("nothing is left of it", held == held_before);

    Tcl_DeleteInterp(interp); /* with the child still running */
    Tcl_Finalize();
    printf("child: %d failures\n", failures);
    return failures ? 1 : 0;
}
