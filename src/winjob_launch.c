/*
 * winjob_launch.c -- born-in-job process launch.
 * The child is placed into its jobs by the kernel at CreateProcess time (the
 * PROC_THREAD_ATTRIBUTE_JOB_LIST attribute), before its first thread runs, so
 * nothing it spawns can escape supervision -- race-free, no suspend/resume dance.
 * Exactly the three stdio handles are inherited, as private duplicates; the
 * caller's handles are never mutated. Batch targets are routed through a
 * defensively quoted cmd.exe (the CVE-2024-24576 mitigation, in winjob_cmdline.c).
 */
#include "winjob.h"
#include "wintext.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00 /* Windows 10/11: STARTUPINFOEX, ProcThreadAttribute* */
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>

#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
#define PROC_THREAD_ATTRIBUTE_JOB_LIST 0x0002000D
#endif
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

static int path_is_absolute(const char *p) {
    if (p == NULL || p[0] == '\0') return 0;
    if ((p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/')) return 1; /* UNC */
    int drive = (p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z');
    return drive && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}

/* Resolve cmd.exe from OUR OWN environment and the system directory -- never a
 * child's custom env, which could point ComSpec at a hostile "cmd.exe" and turn
 * the batch mitigation into an execution vector of its own. Returns UTF-8. */
static char *comspec_path(const char **err) {
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(L"ComSpec", buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
        char *u = mt_wide_to_utf8(buf, -1);
        if (u != NULL && path_is_absolute(u)) return u;
        free(u);
    }
    wchar_t sys[MAX_PATH];
    UINT m = GetSystemDirectoryW(sys, MAX_PATH);
    if (m > 0 && m < MAX_PATH) {
        wchar_t full[MAX_PATH + 16];
        lstrcpynW(full, sys, MAX_PATH);
        lstrcatW(full, L"\\cmd.exe");
        return mt_wide_to_utf8(full, -1);
    }
    *err = "cannot locate cmd.exe to run a batch file";
    return NULL;
}

/* What CreateProcess objected to, in Windows' own words where it has some. */
static const char *launch_error(const wj_start *s, DWORD code) {
    static char text[2048];
    wchar_t wide[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code,
                             0, wide, (DWORD)(sizeof(wide) / sizeof(wide[0])), NULL);
    while (n > 0 && (wide[n - 1] == L'\r' || wide[n - 1] == L'\n' || wide[n - 1] == L'.')) n--;
    char *reason = n > 0 ? mt_wide_to_utf8(wide, (int)n) : NULL;
    snprintf(text, sizeof(text), "cannot start \"%.700s\"%s%.700s%s: Windows error %lu%s%s", s->exe,
             s->dir ? " in \"" : "", s->dir ? s->dir : "", s->dir ? "\"" : "",
             (unsigned long)code, reason ? ", " : "", reason ? reason : "");
    free(reason);
    return text;
}

/* A process that is to outlive us may not stay in a job that ends with us.
 *
 * Being in a job says little by itself: current Windows keeps every process of
 * a session in one. What counts is what the job around us does to its members.
 * It lets them start others outside it, or it does not; and it ends them when
 * it is closed, or it does not. Only a job that ends them and lets none leave
 * rules out an independent process. Windows does not tell about jobs further out. */
static int may_outlive_us(DWORD *flags, const char **err) {
    BOOL in_job = FALSE;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {0};
    if (!IsProcessInJob(GetCurrentProcess(), NULL, &in_job) ||
        (in_job && !QueryInformationJobObject(NULL, JobObjectExtendedLimitInformation,
                                              &info, sizeof(info), NULL))) {
        *err = "cannot ask Windows about the job that this program runs in";
        return 0;
    }
    DWORD limits = info.BasicLimitInformation.LimitFlags;
    if (limits & JOB_OBJECT_LIMIT_BREAKAWAY_OK) {
        *flags |= CREATE_BREAKAWAY_FROM_JOB;
    } else if ((limits & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) &&
               !(limits & JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK)) {
        *err = "this program runs in a Windows job that ends every process in it and lets none leave; "
               "a Machteld program allows it with: run -breakaway allow, or child start -breakaway allow";
        return 0;
    }
    return 1;
}

/* CreateProcess takes a working directory of at most 258 characters, in no form
 * that lifts that limit. */
static wchar_t *working_directory(const wj_start *s, const char **err) {
    wchar_t *dir = wj_short_path(s->dir, MAX_PATH - 2);
    if (dir != NULL) return dir;
    wchar_t *full = wj_long_path(s->dir);
    DWORD attributes = full != NULL ? GetFileAttributesW(full) : INVALID_FILE_ATTRIBUTES;
    free(full);
    *err = launch_error(s, attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
                               ? ERROR_FILENAME_EXCED_RANGE : ERROR_DIRECTORY);
    return NULL;
}

/* The command line that lets cmd.exe run a batch file. cmd opens no file whose
 * path has 260 characters or more, so such a one goes by its short name. */
static char *batch_line(const wj_start *s, const char **err) {
    char *line = NULL;
    wchar_t *wide = wj_short_path(s->exe, MAX_PATH - 1);
    char *script = wide != NULL ? mt_wide_to_utf8(wide, -1) : NULL;
    free(wide);
    if (script == NULL) *err = launch_error(s, ERROR_FILENAME_EXCED_RANGE);
    else (void)wj_make_batch_cmdline(script, s->argc - 1, s->argv + 1, &line, err);
    free(script);
    return line;
}

int wj_launch(const wj_start *s, int *pid, void **proc, const char **err) {
    for (int i = 0; i < s->njobs; i++) {
        if (s->jobs[i] == NULL) { *err = "the job is closed"; return -1; }
    }

    int      rc = -1;
    char    *cmdText = NULL;
    wchar_t *wApp = NULL, *wCmd = NULL, *wDir = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST al = NULL;
    HANDLE   dups[3] = { NULL, NULL, NULL };
    HANDLE   inheritList[3];
    int      ninherit = 0;
    HANDLE   jobs[2];
    DWORD    flags = EXTENDED_STARTUPINFO_PRESENT;
    PROCESS_INFORMATION pi = {0};
    STARTUPINFOEXW six = {0};

    /* Batch targets go through cmd.exe with a defensively quoted line; PE targets
     * use the CommandLineToArgvW convention. */
    if (wj_is_batch_target(s->exe)) {
        char *comspec = comspec_path(err);
        if (comspec == NULL) return -1;
        wApp = wj_long_path(comspec);
        free(comspec);
        cmdText = batch_line(s, err);
        if (cmdText == NULL) goto done;
    } else {
        wApp = wj_long_path(s->exe);
        cmdText = wj_make_cmdline(s->argc, s->argv);
        if (cmdText == NULL) { *err = "out of memory"; goto done; }
    }
    wCmd = mt_utf8_to_wide(cmdText); /* CreateProcessW may modify this buffer: it's our own copy */
    if (wApp == NULL || wCmd == NULL) { *err = "bad executable path or command line"; goto done; }
    if (s->dir != NULL && (wDir = working_directory(s, err)) == NULL) goto done;

    /* JOB_LIST: born into the jobs at spawn time. HANDLE_LIST: restrict
     * inheritance to exactly the stdio dups. All buffers outlive the spawn. */
    SIZE_T alSize = 0;
    InitializeProcThreadAttributeList(NULL, 2, 0, &alSize);
    LPPROC_THREAD_ATTRIBUTE_LIST room = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(alSize ? alSize : 1);
    if (room == NULL || !InitializeProcThreadAttributeList(room, 2, 0, &alSize)) {
        free(room);
        *err = "InitializeProcThreadAttributeList failed";
        goto done;
    }
    al = room;
    for (int i = 0; i < s->njobs; i++) jobs[i] = (HANDLE)s->jobs[i];
    if (s->njobs > 0 &&
        !UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                   jobs, (size_t)s->njobs * sizeof(HANDLE), NULL, NULL)) {
        *err = "UpdateProcThreadAttribute(JOB_LIST) failed";
        goto done;
    }

    six.StartupInfo.cb = sizeof(six);
    six.lpAttributeList = al;
    /* STARTF_USESTDHANDLES always, per microsoft/terminal guidance also with the
     * NULL handles of a pseudoconsole:
     * without it, CreateProcess duplicates a parent's NON-console std handles
     * into a console child even with bInheritHandles=FALSE, so a parent whose
     * own stdout is a pipe or file (CI, `run` capture, hidden launches) gets
     * the child's output on its own stream instead of through the ConPTY. The
     * explicit null handles suppress that duplication; the pseudoconsole
     * attribute then binds the child's console I/O to the ConPTY alone. */
    six.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    if (s->pseudoconsole != NULL) {
        if (!UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                       s->pseudoconsole, sizeof(s->pseudoconsole), NULL, NULL)) {
            *err = "UpdateProcThreadAttribute(PSEUDOCONSOLE) failed";
            goto done;
        }
    } else {
        /* Duplicate each DISTINCT stdio handle into a private, inheritable copy; we
         * never mutate the caller's handles, and only our dups can be inherited. */
        HANDLE cur = GetCurrentProcess();
        HANDLE origs[3] = { (HANDLE)s->io->in, (HANDLE)s->io->out, (HANDLE)s->io->err };
        for (int i = 0; i < 3; i++) {
            for (int k = 0; k < i && dups[i] == NULL; k++) {
                if (origs[k] == origs[i]) dups[i] = dups[k]; /* shared handle: dup once */
            }
            if (dups[i] != NULL) continue;
            if (!DuplicateHandle(cur, origs[i], cur, &dups[i], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
                *err = "DuplicateHandle failed";
                goto done;
            }
            inheritList[ninherit++] = dups[i];
        }
        six.StartupInfo.hStdInput = dups[0];
        six.StartupInfo.hStdOutput = dups[1];
        six.StartupInfo.hStdError = dups[2];
        if (!UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       inheritList, (size_t)ninherit * sizeof(HANDLE), NULL, NULL)) {
            *err = "UpdateProcThreadAttribute(HANDLE_LIST) failed";
            goto done;
        }
    }
    if (s->desktop != NULL) {
        six.StartupInfo.lpDesktop = wj_desktop_name(s->desktop);
        /* The user will see no window of this program, so the mouse pointer
         * should not announce one. */
        six.StartupInfo.dwFlags |= STARTF_FORCEOFFFEEDBACK;
    }
    if (s->window != WJ_WINDOW_DEFAULT) {
        six.StartupInfo.dwFlags |= STARTF_USESHOWWINDOW;
        six.StartupInfo.wShowWindow = s->window == WJ_WINDOW_HIDDEN ? SW_HIDE : SW_SHOWNORMAL;
    }

    if (s->window == WJ_WINDOW_VISIBLE) flags |= CREATE_SUSPENDED;
    if (s->env != NULL) flags |= CREATE_UNICODE_ENVIRONMENT; /* a UTF-16 env block was supplied */
    if (s->njobs == 0) {
        if (!may_outlive_us(&flags, err)) goto done;
        /* A console of its own, so that closing ours does not end it; without a
         * window, and there for the console programs it starts. */
        flags |= CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
    } else if (s->console == WJ_CONSOLE_NONE) {
        /* DETACHED_PROCESS controls console attachment only. Explicit pipes and
         * the Job Objects still belong to the supervised launch. */
        flags |= DETACHED_PROCESS;
    } else if (s->console == WJ_CONSOLE_OWN ||
               (s->pseudoconsole == NULL && GetConsoleCP() == 0 && s->window != WJ_WINDOW_VISIBLE)) {
        /* When we have no console that it could share, Windows would open a new
         * one for a console program, with a window on the screen. This is one
         * without, which the console programs it starts share in turn. Programs
         * with windows of their own are not affected. */
        flags |= CREATE_NO_WINDOW;
    }
    if (!CreateProcessW(wApp, wCmd, NULL, NULL, s->pseudoconsole == NULL, flags, s->env, wDir,
                        &six.StartupInfo, &pi)) {
        *err = launch_error(s, GetLastError());
        goto done;
    }
    if (s->window == WJ_WINDOW_VISIBLE) {
        /* Windows may deny foreground permission. Launch is still successful:
         * an attended child can be used without taking the user's focus. */
        (void)AllowSetForegroundWindow(pi.dwProcessId);
        if (ResumeThread(pi.hThread) == (DWORD)-1) {
            *err = launch_error(s, GetLastError());
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            goto done;
        }
    }
    CloseHandle(pi.hThread);
    *pid = (int)pi.dwProcessId;
    *proc = (void *)pi.hProcess;
    rc = 0;

done:
    if (al != NULL) DeleteProcThreadAttributeList(al);
    free(al);
    for (int i = 0; i < ninherit; i++) {
        CloseHandle(inheritList[i]); /* the child holds its own inherited copies now */
    }
    free(wApp);
    free(wCmd);
    free(wDir);
    free(cmdText);
    return rc;
}

void wj_proc_close(void *proc) {
    if (proc != NULL) {
        CloseHandle((HANDLE)proc);
    }
}
