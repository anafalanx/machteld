/* log.c -- the file behind `log`: every record whole, at the end of the file.
 *
 * ONE WRITE PER RECORD. A channel passes on what fits in its buffer. A longer
 * record would leave in pieces, with another program's record between them.
 *
 * AT THE END, WHICH ONLY THE PC WITH THE DISK KNOWS. There Windows itself puts a
 * write at the end of the file, in one step, when asked to. Tcl does not ask: it
 * looks up the end and writes there, and another program can have written in
 * between. For a file on a share Windows does not do it either: it writes where
 * this PC last saw the end, over whatever another PC has added since, also
 * minutes ago. So ask the server, with every other writer waiting.
 */
#undef USE_TCL_STUBS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "winfile.h"

static int log_error(Tcl_Interp *interp, const char *code, Tcl_Obj *message) {
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", "LOG", code, NULL);
    return TCL_ERROR;
}

static DWORD append_record(HANDLE file, const unsigned char *bytes, DWORD length) {
    /* A turn is a lock on one byte that no log will ever reach, so it does not
     * stand in the way of a reader. Programs on the PC with the disk take it too,
     * or they would write while a program elsewhere has just asked for the end.
     * A server that knows no locks gets the record without one. */
    OVERLAPPED turn = {.OffsetHigh = 0x40000000};
    OVERLAPPED end = {.Offset = 0xffffffff, .OffsetHigh = 0xffffffff};
    FILE_REMOTE_PROTOCOL_INFO remote;
    LARGE_INTEGER size;
    BOOL mine = LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &turn);
    if (GetFileInformationByHandleEx(file, FileRemoteProtocolInfo, &remote, sizeof remote) &&
            GetFileSizeEx(file, &size)) {
        end.Offset = size.LowPart;
        end.OffsetHigh = (DWORD)size.HighPart;
    }
    DWORD written, error = ERROR_SUCCESS;
    if (!WriteFile(file, bytes, length, &written, &end)) {
        error = GetLastError();
    } else if (written != length) {
        error = ERROR_WRITE_FAULT;
    }
    if (mine) UnlockFileEx(file, 0, 1, 0, &turn);
    return error;
}

/* LogFile open path             -> the channel
 * LogFile append channel bytes  -> one write at the end */
static int LogFileCmd(void *unused, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    int append = objc == 4 && strcmp(Tcl_GetString(objv[1]), "append") == 0;
    if (!append && !(objc == 3 && strcmp(Tcl_GetString(objv[1]), "open") == 0)) {
        return log_error(interp, "usage", Tcl_NewStringObj("usage: LogFile open path | append channel bytes", -1));
    }
    if (append) {
        Tcl_Size length;
        void *file;
        Tcl_Channel channel = Tcl_GetChannel(interp, Tcl_GetString(objv[2]), NULL);
        const unsigned char *bytes = Tcl_GetBytesFromObj(interp, objv[3], &length);
        if (channel == NULL || bytes == NULL) return TCL_ERROR;
        /* Past the channel's buffer and encoding. */
        DWORD error = length > MAXDWORD ? ERROR_FILE_TOO_LARGE :
            Tcl_GetChannelHandle(channel, TCL_WRITABLE, &file) != TCL_OK ? ERROR_INVALID_HANDLE :
            append_record((HANDLE)file, bytes, (DWORD)length);
        if (error != ERROR_SUCCESS) {
            return log_error(interp, "oserror", Tcl_ObjPrintf(
                "cannot write to the log file (Windows error %lu)", (unsigned long)error));
        }
        return TCL_OK;
    }
    const wchar_t *name = Machteld_NativePath(interp, "LOG", objv[2]);
    if (name == NULL) return TCL_ERROR;
    HANDLE file = CreateFileW(name, FILE_APPEND_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        DWORD attributes = error == ERROR_ACCESS_DENIED ? GetFileAttributesW(name) : INVALID_FILE_ATTRIBUTES;
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            return log_error(interp, "badvalue", Tcl_ObjPrintf(
                "cannot log to \"%s\": it is a folder", Tcl_GetString(objv[2])));
        }
        return Machteld_FileError(interp, "LOG", "log to", objv[2], error);
    }
    Tcl_Channel channel = Tcl_MakeFileChannel(file, TCL_WRITABLE);
    if (channel == NULL) {
        CloseHandle(file);
        return log_error(interp, "oserror", Tcl_NewStringObj("cannot make a channel of the log file", -1));
    }
    Tcl_RegisterChannel(interp, channel);
    Tcl_SetObjResult(interp, Tcl_NewStringObj(Tcl_GetChannelName(channel), -1));
    return TCL_OK;
}

int Machteldlog_Init(Tcl_Interp *interp) {
    return Tcl_CreateObjCommand(interp, "::machteld::LogFile", LogFileCmd, NULL, NULL) != NULL ? TCL_OK : TCL_ERROR;
}
