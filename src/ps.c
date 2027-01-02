/*
 * ps.c -- ::machteld::mtps: see and signal processes machteld did NOT start.
 *
 * The execution core supervises children it launched: born-in-job, tree-kill,
 * caps, timeouts. It has no view of the machine at all -- `child list` returns
 * only machteld's own children. This is the other half: enumerate every
 * process, read what the OS will tell us about it, and terminate one by pid.
 *
 * WHAT DEGRADES, AND HOW. A normal token cannot open every process: protected
 * processes, services and anything at a higher integrity level refuse
 * PROCESS_QUERY_LIMITED_INFORMATION. Rather than failing the whole listing --
 * useless for a task manager, where the interesting rows are often exactly the
 * ones you cannot open -- an unreadable process still appears with the fields
 * the snapshot gives (pid, ppid, name, threads) and empty/zero for the rest,
 * plus `access` reporting whether the details are real. A field that reads 0
 * because we were denied must not look like a field that is genuinely 0.
 *
 * CPU IS CUMULATIVE, NOT A PERCENTAGE. A percentage is a rate, and a rate needs
 * two samples and a clock; computing it inside the verb would mean hidden state
 * and an answer that depends on when you last called. So `cpu` is total
 * kernel+user milliseconds since the process started, and a caller that wants a
 * percentage takes two readings and divides -- determinism over cleverness.
 */
#undef USE_TCL_STUBS
#include "machteld.h"
#include "wintext.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <string.h>
#include <stdlib.h>

static int ps_error(Tcl_Interp *interp, const char *code, Tcl_Obj *message) {
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", "MTPS", code, (char *)NULL);
    return TCL_ERROR;
}
#define ps_errorf(interp, code, ...) ps_error(interp, code, Tcl_ObjPrintf(__VA_ARGS__))

/* FILETIME is 100ns units. Windows epoch is 1601; Unix is 1970. */
static Tcl_WideInt ft_to_100ns(const FILETIME *ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft->dwLowDateTime;
    u.HighPart = ft->dwHighDateTime;
    return (Tcl_WideInt)u.QuadPart;
}

static void dict_put_str(Tcl_Obj *d, const char *k, const char *v) {
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj(k, -1), Tcl_NewStringObj(v ? v : "", -1));
}
static void dict_put_wide(Tcl_Obj *d, const char *k, Tcl_WideInt v) {
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj(k, -1), Tcl_NewWideIntObj(v));
}

/* One row. `snap` fields are always present; the rest need a handle. NULL for a
 * process that has ended: Windows lists it for as long as any program holds a
 * handle to it, but there is nothing left of it to see or to end. */
static Tcl_Obj *ps_row(DWORD pid, DWORD ppid, const wchar_t *name, DWORD threads) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (h != NULL && WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
        CloseHandle(h);
        return NULL;
    }
    if (h == NULL) h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);

    Tcl_Obj *d = Tcl_NewDictObj();
    char *nm = mt_wide_to_utf8(name, -1);
    dict_put_wide(d, "pid", (Tcl_WideInt)pid);
    dict_put_wide(d, "ppid", (Tcl_WideInt)ppid);
    dict_put_str(d, "name", nm ? nm : "");
    free(nm);
    dict_put_wide(d, "threads", (Tcl_WideInt)threads);

    if (h == NULL) {
        /* Denied or gone. Say so, and leave the unreadable fields empty rather
         * than zero -- 0 bytes of memory and "unknown" must not look alike. */
        dict_put_wide(d, "access", 0);
        dict_put_str(d, "exe", "");
        dict_put_str(d, "mem", "");
        dict_put_str(d, "private", "");
        dict_put_str(d, "cpu", "");
        dict_put_str(d, "started", "");
        return d;
    }
    dict_put_wide(d, "access", 1);

    wchar_t *path = (wchar_t *)malloc(32768u * sizeof(wchar_t));
    DWORD n = 32768u;
    if (path != NULL && QueryFullProcessImageNameW(h, 0, path, &n)) {
        path[n] = L'\0';
        char *p = mt_wide_to_utf8(path, -1);
        dict_put_str(d, "exe", p ? p : "");
        free(p);
    } else {
        dict_put_str(d, "exe", "");
    }
    free(path);

    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof pmc);
    pmc.cb = sizeof pmc;
    if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc)) {
        dict_put_wide(d, "mem", (Tcl_WideInt)pmc.WorkingSetSize);
        dict_put_wide(d, "private", (Tcl_WideInt)pmc.PrivateUsage);
    } else {
        dict_put_str(d, "mem", "");
        dict_put_str(d, "private", "");
    }

    FILETIME ftCreate, ftExit, ftKernel, ftUser;
    if (GetProcessTimes(h, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
        Tcl_WideInt cpu100 = ft_to_100ns(&ftKernel) + ft_to_100ns(&ftUser);
        dict_put_wide(d, "cpu", cpu100 / 10000); /* milliseconds */
        /* Creation time as Unix epoch seconds, so Tcl's own `clock format`
         * reads it without anyone doing 1601 arithmetic at the call site. */
        Tcl_WideInt created = ft_to_100ns(&ftCreate);
        dict_put_wide(d, "started", (created - 116444736000000000LL) / 10000000LL);
    } else {
        dict_put_str(d, "cpu", "");
        dict_put_str(d, "started", "");
    }
    CloseHandle(h);
    return d;
}

/* End one process. Returns NULL on success, or a code for the caller to raise.
 *
 * THE CORPSE CASE. TerminateProcess on a process that has ALREADY exited fails
 * with ERROR_ACCESS_DENIED -- indistinguishable, at the call site, from a
 * genuinely protected process. Taken at face value that makes `mtps kill` tell you
 * to re-run as administrator when the thing you aimed at simply finished on its
 * own, which is both wrong and the likeliest case in a task manager: you click
 * End Task on the row that was already on its way out. Windows keeps a pid
 * reserved for as long as anyone holds a handle to the dead process, so the
 * window for this is not narrow. The exit code tells the two apart, so the query
 * right is asked for alongside TERMINATE and the failure is re-read before it is
 * reported. */
static const char *ps_end(HANDLE process) {
    DWORD code = STILL_ACTIVE;
    if (TerminateProcess(process, 1)) return NULL;
    return GetExitCodeProcess(process, &code) && code != STILL_ACTIVE ? "notfound" : "denied";
}

static const char *ps_kill_one(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    /* A token may be permitted to kill but not to inspect; ask for less. */
    if (h == NULL) h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (h == NULL) return GetLastError() == ERROR_INVALID_PARAMETER ? "notfound" : "denied";
    const char *reason = ps_end(h);
    CloseHandle(h);
    return reason;
}

/* ---- kill -tree --------------------------------------------------------- *
 *
 * Windows keeps no tree. All it tells is the number of the process that started
 * another one, and it gives the number of an ended process to a new one. So
 * the number alone can lead to a stranger: to the child of an earlier process that
 * had the same number as this one. A child is never older than its parent, which
 * sorts those out. And a process opened here counts only when it was there
 * before the snapshot; otherwise its number has changed hands since. Each one
 * is ended through the handle it was judged by. What cannot be judged is left
 * alone. */

typedef struct {
    DWORD pid, ppid;
    HANDLE process;
    Tcl_WideInt created;
} ps_node;

/* Look at a process of the snapshot. NULL when it is still that one and its age
 * is known; otherwise why not, as a code. */
static const char *ps_look(ps_node *n, Tcl_WideInt taken) {
    FILETIME created, exited, kernel, user;
    n->process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, n->pid);
    if (n->process == NULL) n->process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, n->pid);
    if (n->process == NULL) return GetLastError() == ERROR_INVALID_PARAMETER ? "notfound" : "denied";
    if (!GetProcessTimes(n->process, &created, &exited, &kernel, &user)) return "denied";
    n->created = ft_to_100ns(&created);
    return n->created <= taken ? NULL : "notfound";
}

static void ps_failed(Tcl_Obj *failed, DWORD pid, const char *code) {
    Tcl_Obj *row = Tcl_NewDictObj();
    dict_put_wide(row, "pid", (Tcl_WideInt)pid);
    dict_put_str(row, "code", code);
    Tcl_ListObjAppendElement(NULL, failed, row);
}

/* All processes there are; NULL when Windows does not tell or memory is out. */
static ps_node *ps_snapshot(size_t *count) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return NULL;
    ps_node *nodes = NULL;
    size_t n = 0, room = 0;
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    BOOL more = Process32FirstW(snap, &pe);
    for (; more; more = Process32NextW(snap, &pe)) {
        if (n == room) {
            room = room ? room * 2 : 512;
            ps_node *grown = (ps_node *)realloc(nodes, room * sizeof(*nodes));
            if (grown == NULL) break;
            nodes = grown;
        }
        nodes[n++] = (ps_node){ .pid = pe.th32ProcessID, .ppid = pe.th32ParentProcessID };
    }
    if (more || GetLastError() != ERROR_NO_MORE_FILES) {
        free(nodes);
        nodes = NULL;
    }
    CloseHandle(snap);
    *count = n;
    return nodes;
}

/* End `pid` and its descendants, the deepest first. Adds to the lists of ended
 * processes and of failures. Returns 0 when there is no snapshot to go by. */
static int ps_kill_tree(DWORD pid, Tcl_Obj *killed, Tcl_Obj *failed) {
    FILETIME now;
    size_t count = 0, members = 0;
    /* Read before the snapshot. Read after it, a process that got its number in
     * between would pass for the one in the snapshot. */
    GetSystemTimePreciseAsFileTime(&now);
    Tcl_WideInt taken = ft_to_100ns(&now);
    ps_node *nodes = ps_snapshot(&count);
    if (nodes == NULL) return 0;
    size_t *tree = (size_t *)malloc((count + 1) * sizeof(*tree)); /* places in nodes, parents first */
    if (tree == NULL) { free(nodes); return 0; }

    const char *root_code = "notfound";
    for (size_t i = 0; i < count; i++) {
        if (nodes[i].pid != pid) continue;
        root_code = ps_look(&nodes[i], taken);
        if (root_code == NULL) tree[members++] = i;
        break;
    }
    for (size_t at = 0; at < members; at++) {
        const ps_node *parent = &nodes[tree[at]];
        for (size_t i = 0; i < count; i++) {
            if (nodes[i].ppid != parent->pid || nodes[i].process != NULL || nodes[i].pid == 0 || nodes[i].pid == 4)
                continue;
            const char *code = ps_look(&nodes[i], taken);
            if (code == NULL && nodes[i].created >= parent->created) tree[members++] = i;
            else if (code != NULL && strcmp(code, "denied") == 0) ps_failed(failed, nodes[i].pid, code);
        }
    }
    while (members > 0) {
        const ps_node *n = &nodes[tree[--members]];
        const char *code = ps_end(n->process);
        if (code == NULL) Tcl_ListObjAppendElement(NULL, killed, Tcl_NewWideIntObj((Tcl_WideInt)n->pid));
        else ps_failed(failed, n->pid, code);
    }
    if (root_code != NULL) ps_failed(failed, pid, root_code);
    for (size_t i = 0; i < count; i++) if (nodes[i].process != NULL) CloseHandle(nodes[i].process);
    free(tree);
    free(nodes);
    return 1;
}

static const char ps_usage[] = "usage: mtps list | mtps info pid | mtps kill pid ?-tree?";
static int PsCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)cd;
    static const char *const subs[] = { "list", "info", "kill", NULL };
    enum { LIST, INFO, KILL };
    int idx;
    if (objc < 2 || Tcl_GetIndexFromObj(NULL, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK ||
        (idx == LIST && objc != 2) || (idx == INFO && objc != 3) ||
        (idx == KILL && objc != 3 && (objc != 4 || strcmp(Tcl_GetString(objv[3]), "-tree") != 0)))
        return ps_errorf(interp, "usage", "%s", ps_usage);

    Tcl_WideInt pid = -1;
    if (idx != LIST && (Tcl_GetWideIntFromObj(NULL, objv[2], &pid) != TCL_OK || pid < 0 || pid > 0xFFFFFFFFLL))
        return ps_errorf(interp, "badvalue", "bad pid \"%s\": expected an integer from 0 to 4294967295",
                         Tcl_GetString(objv[2]));

    if (idx == KILL) {
        if (pid == 0 || pid == 4)
            return ps_errorf(interp, "denied", "process %d is Windows itself and cannot be ended", (int)pid);
        Tcl_Obj *killed = Tcl_NewListObj(0, NULL), *failed = Tcl_NewListObj(0, NULL);
        Tcl_Obj *result = Tcl_NewDictObj();
        Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("killed", -1), killed);
        Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("failed", -1), failed);
        if (objc == 4) {
            if (!ps_kill_tree((DWORD)pid, killed, failed)) {
                Tcl_BounceRefCount(result);
                return ps_errorf(interp, "oserror", "cannot take a snapshot of the processes");
            }
        } else {
            const char *code = ps_kill_one((DWORD)pid);
            if (code != NULL) {
                Tcl_BounceRefCount(result);
                return strcmp(code, "notfound") == 0
                           ? ps_errorf(interp, code, "no process %lu", (unsigned long)pid)
                           : ps_errorf(interp, code, "Windows does not let this user end process %lu", (unsigned long)pid);
            }
            Tcl_ListObjAppendElement(NULL, killed, Tcl_NewWideIntObj(pid));
        }
        Tcl_SetObjResult(interp, result);
        return TCL_OK;
    }

    /* LIST and INFO read the same snapshot; INFO keeps one row of it. */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return ps_errorf(interp, "oserror", "cannot take a snapshot of the processes");
    PROCESSENTRY32W pe = { .dwSize = sizeof pe };
    Tcl_Obj *rows = Tcl_NewListObj(0, NULL), *row = NULL;
    BOOL more = Process32FirstW(snap, &pe);
    for (; more; more = Process32NextW(snap, &pe)) {
        if (idx == INFO && pe.th32ProcessID != (DWORD)pid) continue;
        row = ps_row(pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile, pe.cntThreads);
        if (row != NULL && idx == LIST) Tcl_ListObjAppendElement(NULL, rows, row);
        if (idx == INFO) break;
    }
    int complete = more || GetLastError() == ERROR_NO_MORE_FILES;
    CloseHandle(snap);
    if (complete && idx == LIST) {
        Tcl_SetObjResult(interp, rows);
        return TCL_OK;
    }
    Tcl_BounceRefCount(rows);
    if (!complete) return ps_errorf(interp, "oserror", "the list of processes broke off");
    if (row == NULL) return ps_errorf(interp, "notfound", "no process %lu", (unsigned long)pid);
    Tcl_SetObjResult(interp, row);
    return TCL_OK;
}
int Machteldps_Init(Tcl_Interp *interp) {
    if (Tcl_CreateObjCommand(interp, "::machteld::mtps", PsCmd, NULL, NULL) == NULL) {
        return TCL_ERROR;
    }
    if (Tcl_PkgProvide(interp, "machteld::ps", MACHTELD_VERSION) != TCL_OK) {
        Tcl_DeleteCommand(interp, "::machteld::mtps");
        return TCL_ERROR;
    }
    return TCL_OK;
}
