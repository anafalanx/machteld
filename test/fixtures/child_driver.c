/* `run` and `child` against a Windows that this file makes up where a check needs
 * it: a clock that passes a deadline while the rest of a tree is being ended. The
 * real one cannot be had to do that at the right moment. The processes are real.
 * Includes the authored implementation; no production test switches. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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

#define GetTickCount64 fake_ticks
#define wj_job_terminate slow_terminate
#define wj_job_member slow_member
#ifndef PROC_SOURCE
#define PROC_SOURCE "../../src/proc.c"
#endif
#include PROC_SOURCE
#undef GetTickCount64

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

    Tcl_DeleteInterp(interp);
    Tcl_Finalize();
    printf("child: %d failures\n", failures);
    return failures ? 1 : 0;
}
