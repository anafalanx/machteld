/* Runs the production code of publish on real private files, with one Windows
 * call made to fail, or with the process ended right after one. The script
 * that says which is publish_recovery.tcl. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../../src/wintext.h"

/* The calls by the names the script uses. "encrypted" is none: it makes the
 * next file that is looked at appear encrypted. */
static const char *const words[] = {"mark", "unmark", "basics", "posix", "classic", "flush", "write",
                                    "sleep", "encrypted", NULL};
enum Word {MARK, UNMARK, BASICS, POSIX, CLASSIC, FLUSH, WRITE, SLEEP, ENCRYPTED, WORDS};
static struct {int skip, count; DWORD error; int die;} plan[WORDS];
static char trace[4000];
static int open_handles;
static DWORD slept;

/* Notes the call and says whether it has to fail. */
static int meets_fault(enum Word word) {
    size_t used = strlen(trace);
    if (word == POSIX || word == CLASSIC) {
        snprintf(trace + used, sizeof trace - used, "%s:%d ", words[word], open_handles);
    } else {
        snprintf(trace + used, sizeof trace - used, "%s ", words[word]);
    }
    if (plan[word].count == 0) return 0;
    if (plan[word].skip > 0) {--plan[word].skip; return 0;}
    --plan[word].count;
    SetLastError(plan[word].error);
    return 1;
}
static BOOL done(enum Word word, BOOL ok) {
    DWORD error = GetLastError();
    if (plan[word].die && --plan[word].die == 0) TerminateProcess(GetCurrentProcess(), 99);
    SetLastError(error);
    return ok;
}
static BOOL WINAPI set_information(HANDLE file, FILE_INFO_BY_HANDLE_CLASS kind, void *data, DWORD size) {
    enum Word word = BASICS;
    if (kind == FileDispositionInfo) word = ((FILE_DISPOSITION_INFO *)data)->DeleteFile ? MARK : UNMARK;
    else if (kind == FileRenameInfoEx) word = POSIX;
    else if (kind == FileRenameInfo) word = CLASSIC;
    return meets_fault(word) ? FALSE : done(word, SetFileInformationByHandle(file, kind, data, size));
}
static BOOL WINAPI flush_file(HANDLE file) {
    return meets_fault(FLUSH) ? FALSE : done(FLUSH, FlushFileBuffers(file));
}
static BOOL WINAPI write_file(HANDLE file, const void *data, DWORD size, DWORD *written, OVERLAPPED *overlapped) {
    return meets_fault(WRITE) ? FALSE : done(WRITE, WriteFile(file, data, size, written, overlapped));
}
static BOOL WINAPI file_information(HANDLE file, BY_HANDLE_FILE_INFORMATION *info) {
    BOOL ok = GetFileInformationByHandle(file, info);
    if (ok && plan[ENCRYPTED].count > 0) {--plan[ENCRYPTED].count; info->dwFileAttributes |= FILE_ATTRIBUTE_ENCRYPTED;}
    return ok;
}
static void WINAPI pause_for(DWORD milliseconds) {meets_fault(SLEEP); slept += milliseconds;}
static HANDLE WINAPI open_file(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security,
                               DWORD disposition, DWORD flags, HANDLE template) {
    HANDLE file = CreateFileW(path, access, share, security, disposition, flags, template);
    if (file != INVALID_HANDLE_VALUE) ++open_handles;
    return file;
}
static BOOL WINAPI close_file(HANDLE file) {--open_handles; return CloseHandle(file);}

#define SetFileInformationByHandle set_information
#define GetFileInformationByHandle file_information
#define FlushFileBuffers flush_file
#define WriteFile write_file
#define CreateFileW open_file
#define CloseHandle close_file
#define Sleep pause_for
#include "../../src/publish.c"
#undef SetFileInformationByHandle
#undef GetFileInformationByHandle
#undef FlushFileBuffers
#undef WriteFile
#undef CreateFileW
#undef CloseHandle
#undef Sleep

/* fault call count error ?skip?: let the next `count` such calls fail. */
static int fault_command(void *unused, Tcl_Interp *ip, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    int word, count, skip = 0;
    Tcl_WideInt error;
    if (objc < 4 || objc > 5) {Tcl_WrongNumArgs(ip, 1, objv, "call count error ?skip?"); return TCL_ERROR;}
    if (Tcl_GetIndexFromObj(ip, objv[1], words, "call", TCL_EXACT, &word) != TCL_OK ||
        Tcl_GetIntFromObj(ip, objv[2], &count) != TCL_OK || Tcl_GetWideIntFromObj(ip, objv[3], &error) != TCL_OK ||
        (objc == 5 && Tcl_GetIntFromObj(ip, objv[4], &skip) != TCL_OK)) return TCL_ERROR;
    plan[word].count = count; plan[word].error = (DWORD)error; plan[word].skip = skip;
    return TCL_OK;
}
/* die call nth: end the process as TerminateProcess does, after that call. */
static int die_command(void *unused, Tcl_Interp *ip, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    int word, nth;
    if (objc != 3) {Tcl_WrongNumArgs(ip, 1, objv, "call nth"); return TCL_ERROR;}
    if (Tcl_GetIndexFromObj(ip, objv[1], words, "call", TCL_EXACT, &word) != TCL_OK ||
        Tcl_GetIntFromObj(ip, objv[2], &nth) != TCL_OK) return TCL_ERROR;
    plan[word].die = nth;
    return TCL_OK;
}
/* What was called since the last time, how long it slept, and the handles that
 * are still open. Clears the plan. */
static int trace_command(void *unused, Tcl_Interp *ip, int objc, Tcl_Obj *const objv[]) {
    (void)unused; (void)objc; (void)objv;
    Tcl_Obj *values[] = {Tcl_NewStringObj(trace, -1), Tcl_NewWideIntObj(slept), Tcl_NewIntObj(open_handles)};
    Tcl_SetObjResult(ip, Tcl_NewListObj(3, values));
    trace[0] = '\0'; slept = 0;
    memset(plan, 0, sizeof plan);
    return TCL_OK;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    char *executable = mt_wide_to_utf8(argv[0], -1);
    if (!executable) return 2;
    Tcl_FindExecutable(executable);
    free(executable);
    Tcl_Interp *ip = Tcl_CreateInterp();
    if (Machteldpublish_Init(ip) != TCL_OK) return 2;
    Tcl_CreateObjCommand(ip, "fault", fault_command, NULL, NULL);
    Tcl_CreateObjCommand(ip, "die", die_command, NULL, NULL);
    Tcl_CreateObjCommand(ip, "calls", trace_command, NULL, NULL);
    Tcl_Obj *arguments = Tcl_NewListObj(0, NULL);
    for (int i = 1; i < argc; ++i) {
        char *text = mt_wide_to_utf8(argv[i], -1);
        Tcl_ListObjAppendElement(NULL, arguments, Tcl_NewStringObj(text ? text : "", -1));
        free(text);
    }
    Tcl_SetVar2Ex(ip, "argv", NULL, arguments, TCL_GLOBAL_ONLY);
    Tcl_Obj *script;
    Tcl_ListObjIndex(NULL, arguments, 0, &script);
    int rc = Tcl_FSEvalFileEx(ip, script, "utf-8");
    if (rc != TCL_OK) fprintf(stderr, "%s\n", Tcl_GetStringResult(ip));
    Tcl_DeleteInterp(ip);
    Tcl_Finalize();
    return rc == TCL_OK ? 0 : 1;
}
