/* `mtps kill -tree` on a machine whose processes this file makes up. Windows
 * gives a process number to a new process as it likes, so that a tree with a
 * reused number cannot be arranged with real ones. Includes the authored
 * implementation; no production test switches. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <stdio.h>
#include <string.h>
#include "../../src/machteld.h"

/* The snapshot is taken at 1000, and ready at 2000. `closed` processes cannot be
 * opened. */
typedef struct {
    DWORD pid, ppid, created;
    int closed, killed;
} made_up;
static made_up world[] = {
    { 100,   1,  500, 0, 0 }, /* the one to end; its number belonged to another before */
    { 200, 100,  300, 0, 0 }, /* a child of that other one */
    { 210, 200,  310, 0, 0 }, /* and a grandchild */
    { 300, 100,  600, 0, 0 }, /* a child of 100 */
    { 310, 300,  600, 0, 0 }, /* a grandchild, started within the same tick */
    { 320, 300,  550, 0, 0 }, /* older than its parent: not its child */
    { 400, 100, 1500, 0, 0 }, /* the number went to a new process after the snapshot */
    { 410, 400,  700, 0, 0 }, /* a child of the one that had it at the time */
    { 500, 100,  700, 1, 0 }, /* cannot be looked at */
    { 510, 500,  800, 0, 0 }, /* so this one cannot be judged */
    { 600,   1,  400, 0, 0 }, /* nothing to do with it */
};
enum { COUNT = sizeof(world) / sizeof(world[0]) };
static int place, open_handles;
static DWORD hour = 1000;

static made_up *from_handle(HANDLE h) { return &world[(size_t)h - 1000]; }
static HANDLE fake_snapshot(DWORD flags, DWORD pid) { (void)flags; (void)pid; open_handles++; hour = 2000; return (HANDLE)(size_t)1; }
static BOOL fake_next(HANDLE snapshot, PROCESSENTRY32W *e) {
    (void)snapshot;
    if (place >= COUNT) { SetLastError(ERROR_NO_MORE_FILES); return FALSE; }
    e->th32ProcessID = world[place].pid;
    e->th32ParentProcessID = world[place].ppid;
    e->cntThreads = 1;
    wcscpy(e->szExeFile, L"made-up.exe");
    place++;
    return TRUE;
}
static BOOL fake_first(HANDLE snapshot, PROCESSENTRY32W *e) { place = 0; return fake_next(snapshot, e); }
static HANDLE fake_open(DWORD access, BOOL inherit, DWORD pid) {
    (void)access; (void)inherit;
    for (size_t i = 0; i < COUNT; i++) {
        if (world[i].pid != pid) continue;
        if (world[i].closed) { SetLastError(ERROR_ACCESS_DENIED); return NULL; }
        open_handles++;
        return (HANDLE)(i + 1000);
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return NULL;
}
static BOOL fake_close(HANDLE h) { (void)h; open_handles--; return TRUE; }
static BOOL fake_times(HANDLE h, FILETIME *created, FILETIME *exited, FILETIME *kernel, FILETIME *user) {
    *exited = *kernel = *user = (FILETIME){0};
    *created = (FILETIME){ .dwLowDateTime = from_handle(h)->created };
    return TRUE;
}
static BOOL fake_terminate(HANDLE h, UINT code) { (void)code; from_handle(h)->killed++; return TRUE; }
static BOOL fake_exit_code(HANDLE h, DWORD *code) { *code = from_handle(h)->killed ? 1 : STILL_ACTIVE; return TRUE; }
static DWORD fake_wait(HANDLE h, DWORD patience) { (void)patience; return from_handle(h)->killed ? WAIT_OBJECT_0 : WAIT_TIMEOUT; }
static void fake_now(FILETIME *now) { *now = (FILETIME){ .dwLowDateTime = hour }; }

#define CreateToolhelp32Snapshot fake_snapshot
#define Process32FirstW fake_first
#define Process32NextW fake_next
#define OpenProcess fake_open
#define CloseHandle fake_close
#define GetProcessTimes fake_times
#define TerminateProcess fake_terminate
#define GetExitCodeProcess fake_exit_code
#define WaitForSingleObject fake_wait
#define GetSystemTimePreciseAsFileTime fake_now
#ifndef PROCESS_TREE_SOURCE
#define PROCESS_TREE_SOURCE "../../src/ps.c"
#endif
#include PROCESS_TREE_SOURCE

static int failures;
static void check(const char *name, int condition) {
    printf("%s %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) failures++;
}
static int killed(DWORD pid) {
    for (size_t i = 0; i < COUNT; i++) if (world[i].pid == pid) return world[i].killed;
    return -1;
}

int main(int argc, char **argv) {
    (void)argc;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    Tcl_FindExecutable(argv[0]);
    Tcl_Interp *interp = Tcl_CreateInterp();
    if (Tcl_Eval(interp, "namespace eval ::machteld {}") != TCL_OK || Machteldps_Init(interp) != TCL_OK) return 2;

    int rc = Tcl_Eval(interp, "::machteld::mtps kill 100 -tree");
    printf("result: %s\n", Tcl_GetStringResult(interp));
    check("the tree is its children, deepest first, and then the process itself",
          rc == TCL_OK && strcmp(Tcl_GetStringResult(interp), "killed {310 300 100} failed {{pid 500 code denied}}") == 0);
    check("each of them is ended once", killed(100) == 1 && killed(300) == 1 && killed(310) == 1);
    check("children of an earlier process with the same number live on", !killed(200) && !killed(210));
    check("a process older than its parent is not its child", !killed(320));
    check("a number that changed hands after the snapshot is left alone", !killed(400) && !killed(410));
    check("nothing is ended below a process that cannot be looked at", !killed(510));
    check("nothing else is touched", !killed(600));
    check("every handle is closed", open_handles == 0);

    rc = Tcl_Eval(interp, "::machteld::mtps kill 500 -tree");
    check("a root that cannot be opened is reported and nothing is ended", rc == TCL_OK && !killed(510) &&
          strcmp(Tcl_GetStringResult(interp), "killed {} failed {{pid 500 code denied}}") == 0);
    rc = Tcl_Eval(interp, "::machteld::mtps kill 999 -tree");
    check("a root that is not there is reported", rc == TCL_OK &&
          strcmp(Tcl_GetStringResult(interp), "killed {} failed {{pid 999 code notfound}}") == 0);
    rc = Tcl_Eval(interp, "::machteld::mtps info 300");
    check("a process that has ended is not there any more", rc == TCL_ERROR &&
          strcmp(Tcl_GetVar(interp, "errorCode", TCL_GLOBAL_ONLY), "MACHTELD MTPS notfound") == 0);
    check("every handle is still closed", open_handles == 0);
    Tcl_DeleteInterp(interp);
    Tcl_Finalize();
    printf("process tree: %d failures\n", failures);
    return failures ? 1 : 0;
}
