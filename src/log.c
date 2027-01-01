/* log.c -- the file behind `log`: every record whole, at the end of the file.
 *
 * APPEND, AND NOTHING ELSE. Windows itself puts each write at the end of the
 * file when the handle may append and may not write anywhere else. So two
 * programs cannot land on the same place, whichever wrote last. A channel that
 * Tcl opens for appending may write anywhere. It looks up the end first and
 * writes then, and another program can have written in between: one record lands
 * on the other.
 *
 * ONE WRITE PER RECORD. A channel passes on what fits in its buffer. A longer
 * record would leave in pieces, with another program's record between them.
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

/* LogFile open path             -> the channel
 * LogFile append channel bytes  -> one write at the end */
static int LogFileCmd(void *unused, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)unused;
    int append = objc == 4 && strcmp(Tcl_GetString(objv[1]), "append") == 0;
    if (!append && !(objc == 3 && strcmp(Tcl_GetString(objv[1]), "open") == 0)) {
        return log_error(interp, "usage", Tcl_NewStringObj("usage: LogFile open path | append channel bytes", -1));
    }
    if (append) {
        int mode;
        Tcl_Size length;
        Tcl_Channel channel = Tcl_GetChannel(interp, Tcl_GetString(objv[2]), &mode);
        const unsigned char *bytes = Tcl_GetBytesFromObj(interp, objv[3], &length);
        if (channel == NULL || bytes == NULL) return TCL_ERROR;
        /* Past the channel's buffer and encoding, straight into one WriteFile. */
        if (Tcl_WriteRaw(channel, (const char *)bytes, length) != length) {
            return log_error(interp, "oserror", Tcl_ObjPrintf("cannot write to the log file: %s", Tcl_PosixError(interp)));
        }
        return TCL_OK;
    }
    const wchar_t *name = Machteld_NativePath(interp, "LOG", objv[2]);
    if (name == NULL) return TCL_ERROR;
    HANDLE file = CreateFileW(name, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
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
