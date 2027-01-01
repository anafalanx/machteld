/* Runs the production code of publish on real private files, with one Windows
 * call made to fail, or with the process ended right after one. The script
 * that says which is publish_recovery.tcl. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../../src/wintext.h"

/* The calls by the names the script uses. "look" opens the file that has the
 * name, "create" makes the staging file, "reopen" takes the second handle on
 * it, "drop" gives up its first name. "encrypted" is no call: it makes the next
 * file that is looked at appear encrypted. */
static const char *const words[] = {"look", "create", "reopen", "mark", "unmark", "drop", "rights", "basics", "link",
                                    "posix", "classic", "flush", "write", "sleep", "encrypted", NULL};
enum Word {LOOK, CREATE, REOPEN, MARK, UNMARK, DROP, RIGHTS, BASICS, LINK,
           POSIX, CLASSIC, FLUSH, WRITE, SLEEP, ENCRYPTED, WORDS};
static struct {int skip, count; DWORD error; int die;} plan[WORDS];
static char trace[4000];
static int open_handles, on_share, scans;
static HANDLE scanner = INVALID_HANDLE_VALUE;
static DWORD slept;

/* Notes the call and says whether it has to fail. */
static int meets_fault(enum Word word) {
    size_t used = strlen(trace);
    if (word == LINK || word == POSIX || word == CLASSIC) {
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
    else if (kind == FileDispositionInfoEx) word = DROP;
    else if (kind == FileRenameInfoEx) word = POSIX;
    else if (kind == FileRenameInfo) word = CLASSIC;
    return meets_fault(word) ? FALSE : done(word, SetFileInformationByHandle(file, kind, data, size));
}
/* The kernel's interface, which publish uses for the link. What the script gives
 * for a fault of "link" is a status, not a Windows error. */
static NTSTATUS NTAPI set_kernel_information(HANDLE file, IO_STATUS_BLOCK *io, void *data, ULONG size,
                                             FILE_INFORMATION_CLASS kind) {
    union {FARPROC address; typeof(NtSetInformationFile) *call;} real = {
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationFile")};
    if (meets_fault(LINK)) return (NTSTATUS)GetLastError();
    NTSTATUS status = real.call(file, io, data, size, kind);
    done(LINK, TRUE);
    return status;
}
static FARPROC WINAPI find_address(HMODULE module, const char *name) {
    union {typeof(NtSetInformationFile) *call; FARPROC address;} mine = {set_kernel_information};
    return strcmp(name, "NtSetInformationFile") == 0 ? mine.address : GetProcAddress(module, name);
}
/* A server gives the list, and 0 for its size. */
static BOOL WINAPI get_rights(HANDLE file, SECURITY_INFORMATION what, PSECURITY_DESCRIPTOR list, DWORD room, DWORD *size) {
    BOOL ok = GetKernelObjectSecurity(file, what, list, room, size);
    if (ok && on_share) *size = 0;
    return ok;
}
static BOOL WINAPI set_rights(HANDLE file, SECURITY_INFORMATION what, PSECURITY_DESCRIPTOR list) {
    return meets_fault(RIGHTS) ? FALSE : done(RIGHTS, SetKernelObjectSecurity(file, what, list));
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
static HANDLE counted(enum Word word, HANDLE file) {
    if (file != INVALID_HANDLE_VALUE) ++open_handles;
    if (word != WORDS) done(word, TRUE);
    return file;
}
static HANDLE WINAPI open_file(const wchar_t *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *security,
                               DWORD disposition, DWORD flags, HANDLE template) {
    enum Word word = disposition == CREATE_NEW ? CREATE :
        access == (READ_CONTROL | FILE_READ_ATTRIBUTES) ? LOOK : WORDS;
    if (word != WORDS && meets_fault(word)) return INVALID_HANDLE_VALUE;
    HANDLE file = CreateFileW(path, access, share, security, disposition, flags, template);
    if (word == CREATE && scans) {
        scanner = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
            OPEN_EXISTING, 0, NULL);
    }
    return counted(word, file);
}
static HANDLE WINAPI reopen_file(HANDLE original, DWORD access, DWORD share, DWORD flags) {
    return meets_fault(REOPEN) ? INVALID_HANDLE_VALUE : counted(REOPEN, ReOpenFile(original, access, share, flags));
}
static BOOL WINAPI close_file(HANDLE file) {--open_handles; return CloseHandle(file);}

#define SetFileInformationByHandle set_information
#define GetFileInformationByHandle file_information
#define GetKernelObjectSecurity get_rights
#define SetKernelObjectSecurity set_rights
#define GetProcAddress find_address
#define FlushFileBuffers flush_file
#define WriteFile write_file
#define CreateFileW open_file
#define ReOpenFile reopen_file
#define CloseHandle close_file
#define Sleep pause_for
#include "../../src/publish.c"
#undef SetFileInformationByHandle
#undef GetFileInformationByHandle
#undef GetKernelObjectSecurity
#undef SetKernelObjectSecurity
#undef GetProcAddress
#undef FlushFileBuffers
#undef WriteFile
#undef CreateFileW
#undef ReOpenFile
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
/* share boolean: whether files answer questions about their rights as on a server. */
static int share_command(void *unused, Tcl_Interp *ip, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    if (objc != 2) {Tcl_WrongNumArgs(ip, 1, objv, "boolean"); return TCL_ERROR;}
    return Tcl_GetBooleanFromObj(ip, objv[1], &on_share);
}
/* scanner boolean: open the next file that publish makes, and keep it open until
 * this is turned off. */
static int scanner_command(void *unused, Tcl_Interp *ip, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    if (objc != 2) {Tcl_WrongNumArgs(ip, 1, objv, "boolean"); return TCL_ERROR;}
    if (scanner != INVALID_HANDLE_VALUE) CloseHandle(scanner);
    scanner = INVALID_HANDLE_VALUE;
    return Tcl_GetBooleanFromObj(ip, objv[1], &scans);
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
    Tcl_CreateObjCommand(ip, "share", share_command, NULL, NULL);
    Tcl_CreateObjCommand(ip, "scanner", scanner_command, NULL, NULL);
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
