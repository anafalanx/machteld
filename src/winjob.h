/*
 * winjob.h -- machteld's Windows process-supervision substrate. A supervised
 * child is launched born-in-job (assigned to
 * its jobs by the kernel at CreateProcess time, before its first thread runs --
 * race-free), giving die-with-parent, whole-tree kill, resource limits, and an
 * event stream without a separate reaper process.
 */
#ifndef MACHTELD_WINJOB_H
#define MACHTELD_WINJOB_H

#include <stddef.h>

/* ---- command-line quoting (winjob_cmdline.c) --------------------------- *
 *
 * Windows has no argv: a process receives one command-line STRING and parses
 * it back to argv itself. For a normal (PE) target the child uses the
 * CommandLineToArgvW convention, so we quote with the identical rules
 * (wj_escape_arg / wj_make_cmdline) and the child parses back the exact argv we
 * intended -- no shell, no word-splitting.
 *
 * A batch script (.bat/.cmd) is NOT a PE image: CreateProcess runs it by handing
 * the command line to cmd.exe, whose parsing differs, so an EscapeArg command
 * line is exploitable (CVE-2024-24576, "BatBadBut"). Batch targets are launched
 * through an explicitly, defensively quoted cmd.exe instead
 * (wj_make_batch_cmdline).
 *
 * All returned strings are malloc'd, NUL-terminated; the caller frees them.
 */

/* Quote one argument by the CommandLineToArgvW rules (Go's syscall.EscapeArg). */
char *wj_escape_arg(const char *arg);

/* Build a command line from argv[0..argc): each argument EscapeArg-quoted and
 * space-joined. For non-batch (PE) targets. */
char *wj_make_cmdline(int argc, const char *const *argv);

/* True if exe's final path component ends in .bat or .cmd (case-insensitive). */
int wj_is_batch_target(const char *exe);

/*
 * Build a `cmd.exe /e:ON /v:OFF /d /c "<script> <args...>"` command line that
 * runs a batch script safely (the CVE-2024-24576 mitigation, ported from Rust's
 * std::process via drang). `args` are the script's arguments (argv[1:]).
 *
 * On success: returns 0, sets *out to a malloc'd command line (caller frees).
 * On a value that cannot be made safe (a quote or trailing backslash in the
 * script path, or a CR/NL anywhere): returns -1, sets *err to a static message,
 * and does not allocate *out.
 *
 * NOTE: embedded-NUL rejection is enforced at the Tcl boundary (length-aware),
 * since these C-string entry points cannot carry an embedded NUL.
 */
int wj_make_batch_cmdline(const char *script, int argc, const char *const *args,
                          char **out, const char **err);

/* ---- programs and paths (winjob_program.c) ------------------------------ */

/* Find the program that `name` stands for, as cmd does, for a child that is to
 * run in `dir` (NULL: our current directory) with the environment block `env`
 * (NULL: ours). Returns its absolute path as malloc'd UTF-8, or NULL.
 *
 * A name with a path separator or a colon is a path: taken as given, relative
 * to `dir`, and never searched for. Any other name is looked up in the folders
 * of the PATH that the child gets, one folder after the other; the current
 * directory counts only when PATH names it. In each folder a name that already
 * ends in .com, .exe, .bat or .cmd is tried as it is; then these endings are
 * appended, in the order of the child's PATHEXT. What PATHEXT lists beyond
 * them (.vbs, .js ...) is no program that Windows can start by itself and is
 * passed over. A path is tried without an ending last. */
char *wj_find_program(const char *name, const char *dir, const wchar_t *env);

/* The absolute form of a path, with the \\?\ prefix when Windows needs it
 * because of its length. malloc'd; NULL when it cannot be made. */
wchar_t *wj_long_path(const char *path);

/* The absolute form of a path for a place in Windows that takes no more than
 * `limit` characters and not that prefix either: if need be, with the short (8.3)
 * names that most volumes keep beside long ones. malloc'd; NULL when it does not
 * fit in any form, or is too long and does not exist. */
wchar_t *wj_short_path(const char *path, size_t limit);

/* ---- Job Objects (winjob_job.c) ---------------------------------------- *
 *
 * A Job Object is the kernel container machteld supervises processes through:
 * die-with-parent (KILL_ON_JOB_CLOSE), whole-tree kill (Terminate), and
 * resource caps. HANDLEs cross this API as void* so winjob.h stays Win32-free
 * (the cmdline unit test includes it without <windows.h>).
 */
typedef struct wj_job wj_job;

/* Create a Job Object. Closing its last handle terminates every process still in
 * it -- the die-with-parent guarantee -- and none of them may leave it. The handle is
 * non-inheritable so no child can pin the job open and defeat it. Returns NULL
 * and sets *err on failure. */
wj_job *wj_job_new(const char **err);

/* Caps for every single process in the job; 0 means no cap. Memory is commit
 * bytes; CPU is USER cpu time in 100ns ticks (wall-clock timeouts are the
 * caller's job). Call before the child is launched. */
int wj_job_set_limits(wj_job *j, unsigned long long memory_bytes, unsigned long long cpu_100ns,
                      const char **err);

/* Let processes of this job start others outside it (CREATE_BREAKAWAY_FROM_JOB).
 * What does not ask for it stays in the job. */
int wj_job_allow_breakaway(wj_job *j, const char **err);

/* Kill every process in the job and its nested child jobs -- whole-tree kill. */
void wj_job_terminate(wj_job *j, unsigned int exit_code);

/* Query the number of processes still active in the job. This is the
 * supervision completion condition: the direct child may exit while one of
 * its descendants remains alive and keeps stdout/stderr pipes open. */
int wj_job_active(wj_job *j, unsigned int *active, const char **err);

/* One process that still runs in the job, to wait for its end: 1 and a handle in
 * *process that the caller closes. 0 when nothing of the job is left, also none
 * that wj_job_terminate ended and that is still closing its files. -1 when there
 * is something in it, but nothing that we may open: look again in a while. */
int wj_job_member(wj_job *j, void **process);

/* Release machteld's handle (triggers die-with-parent for a kill_on_close job).
 * Idempotent. wj_job_free also frees the struct. */
void wj_job_close(wj_job *j);
void wj_job_free(wj_job *j);

/* Raw job handle (as void*), for the launcher's born-in-job attribute list. */
void *wj_job_handle(wj_job *j);

/* A job can be closed concurrently by another thread. Check membership
 * while holding the job's handle lock, so a recycled handle cannot match. */
int wj_job_contains(wj_job *job, void *process_handle);

/* ---- windows (winjob_window.c) ------------------------------------------ */

/* Per-child presentation history; windows and processes themselves remain
 * owned by Windows. No handles escape to the Tcl caller. */
typedef struct {
    void *prepared_window;
    unsigned long prepared_pid, prepared_tid;
    int show_requested, placement_requested, attention_requested;
} wj_presentation;

typedef struct {
    int visible, iconic, cloaked, on_screen, foreground;
} wj_window_facts;

int wj_present(wj_job *job, const wchar_t *window_class, wj_presentation *history,
               wj_window_facts *facts, const char **err);

/* A desktop of our own beside the one on the screen. Nothing on it is ever
 * visible to the user or gets the keyboard. It is gone when it is freed and no
 * process uses it any more. */
typedef struct wj_desktop wj_desktop;
wj_desktop *wj_desktop_new(const char **err);
void wj_desktop_free(wj_desktop *desktop);
wchar_t *wj_desktop_name(wj_desktop *desktop); /* with its window station, for CreateProcess */

/* Post WM_CLOSE to ordinary top-level windows owned by this job on `desktop`
 * (NULL: the caller's). The application decides whether to honor each request. */
int wj_request_close(wj_job *job, wj_desktop *desktop, unsigned *posted);

/* A picture of a window: rows of 24-bit RGB from the top, each row preceded by
 * one zero byte, as PNG wants them. Free pixels. */
typedef struct {
    unsigned char *pixels;
    size_t size;
    int width, height;
} wj_picture;

typedef enum {
    WJ_PHOTO_DONE,
    WJ_PHOTO_NO_WINDOW,         /* none fits */
    WJ_PHOTO_HUNG,              /* the program did not answer in time */
    WJ_PHOTO_BUSY,              /* the program answers, but Windows did not draw its window in time */
    WJ_PHOTO_FAILED             /* *err says why */
} wj_photo;

/* Photograph the topmost visible window of this job on `desktop` (NULL: the
 * caller's) whose class and title fit; NULL accepts any. The class is compared
 * without regard to case, the title is a pattern for string match.
 *
 * The window manager of Windows composes the picture, as it does for the screen. It
 * can be held up for many seconds by programs that have nothing to do with this one.
 * With `by_program` it is not needed: the program draws its window itself. Then what
 * is drawn with DirectX is missing, and the title bar is not that of the screen. */
wj_photo wj_photograph(wj_job *job, wj_desktop *desktop, const wchar_t *window_class, const char *title,
                       int by_program, unsigned long patience_ms, wj_picture *picture, const char **err);

/* ---- born-in-job launch (winjob_launch.c) ------------------------------ */

/* The child's three standard handles. All must be non-NULL concrete handles;
 * the caller picks inheritance, a pipe end, or the null device. */
typedef struct {
    void *in;
    void *out;
    void *err;
} wj_stdio;

typedef enum {
    WJ_WINDOW_DEFAULT, WJ_WINDOW_VISIBLE, WJ_WINDOW_HIDDEN
} wj_window_mode;

typedef enum {
    WJ_CONSOLE_SHARED,          /* ours; where we have none, one without a window */
    WJ_CONSOLE_OWN,             /* one of its own, without a window */
    WJ_CONSOLE_NONE
} wj_console;

typedef struct {
    const char *exe;            /* absolute, from wj_find_program */
    int argc;
    const char *const *argv;    /* what the child sees */
    const char *dir;            /* NULL: our current directory */
    wchar_t *env;               /* UTF-16 "K=V\0...\0\0", or NULL: ours */
    void *const *jobs;          /* the jobs it is born into, root first */
    int njobs;                  /* 0: a process that is to outlive us */
    const wj_stdio *io;         /* or: */
    void *pseudoconsole;        /* which supplies the standard handles itself */
    wj_console console;
    wj_window_mode window;
    wj_desktop *desktop;        /* NULL: ours */
} wj_start;

/* Start a process born into its jobs at CreateProcess
 * time -- before its first thread runs, so nothing it spawns escapes those jobs.
 * Exactly the three stdio handles are inherited (as private duplicates) and the
 * caller's handles are never mutated. Batch targets (.bat/.cmd) are routed
 * through a defensively quoted cmd.exe.
 *
 * What `console` says holds for a console program. One without a window is shared
 * by the console programs it starts in turn. Where we have no console, a window
 * is left to it only when `window` asks for a visible one. WJ_WINDOW_VISIBLE also
 * grants foreground permission before the first thread runs.
 *
 * Without jobs the process gets a console and a process group of its own and
 * leaves the job that we are in ourselves. When that job ends its members with
 * it and lets none leave, nothing is started.
 *
 * On success sets *pid and *proc (a process HANDLE the caller waits then closes)
 * and returns 0. On failure returns -1. Then *err is a static text that says why, or
 * NULL when it was Windows that refused, with the number of its error in *code. */
int wj_launch(const wj_start *start, int *pid, void **proc, const char **err, unsigned long *code);

/* Close a process handle returned by wj_launch. */
#define WJ_INFINITE 0xFFFFFFFFu
void wj_proc_close(void *proc);

#endif /* MACHTELD_WINJOB_H */
