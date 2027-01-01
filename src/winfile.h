/*
 * winfile.h -- one reading of a file name, and of what Windows answers about
 * it, for every command that opens files.
 *
 * A caller that traps `notfound` may drop what it knew about a file or a tree.
 * So that word is kept for the two answers in which Windows says the name does
 * not exist. No access, in use, and a server that does not answer are words of
 * their own.
 */
#ifndef MACHTELD_WINFILE_H
#define MACHTELD_WINFILE_H

#include <stdlib.h>
#include <wchar.h>
#include <windows.h>
#include "machteld.h"
#include "wintext.h"

static inline const char *
Machteld_FileCode(DWORD error)
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return "notfound";
    case ERROR_ACCESS_DENIED:
    case ERROR_NETWORK_ACCESS_DENIED:
    case ERROR_CLOUD_FILE_ACCESS_DENIED:
        return "denied";
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_USER_MAPPED_FILE:
        return "busy";
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
        return "badvalue";
    default:
        return "oserror";
    }
}

/* Fail with what was tried, on which name, and Windows' own reason. */
static inline int
Machteld_FileError(Tcl_Interp *interp, const char *domain, const char *action,
                   Tcl_Obj *path, DWORD error)
{
    char *reason = mt_win_reason(error);
    Tcl_SetObjResult(interp, Tcl_ObjPrintf("cannot %s \"%s\": %s (Windows error %lu)",
        action, Tcl_GetString(path), reason != NULL ? reason : "unknown error",
        (unsigned long)error));
    free(reason);
    Tcl_SetErrorCode(interp, "MACHTELD", domain, Machteld_FileCode(error), NULL);
    return TCL_ERROR;
}

/* The Windows name of a file, or NULL with a badvalue error. It belongs to
 * `value` and lasts until that object is converted to something else, which
 * nothing here does: one object can be both paths of a command. Tcl writes NUL
 * as C0 80, so its C string shows no NUL at all, while Windows would stop at it
 * and open the file with the shorter name. */
static inline const wchar_t *
Machteld_NativePath(Tcl_Interp *interp, const char *domain, Tcl_Obj *value)
{
    const char *text = Tcl_GetString(value);
    int valid = *text != '\0';
    while (valid && *text != '\0') {
        int character;
        text += Tcl_UtfToUniChar(text, &character);
        valid = character != 0 && (character < 0xd800 || character > 0xdfff);
    }
    Tcl_Obj *normalized = valid ? Tcl_FSGetNormalizedPath(NULL, value) : NULL;
    const wchar_t *native = normalized != NULL ? Tcl_FSGetNativePath(normalized) : NULL;
    if (native == NULL) {
        Tcl_SetObjResult(interp, Tcl_ObjPrintf(
            "expected the path of a Windows file, got \"%s\"", Tcl_GetString(value)));
        Tcl_SetErrorCode(interp, "MACHTELD", domain, "badvalue", NULL);
    }
    return native;
}

/* What Windows answers when asked for the right to add a file to the folder of
 * `name`: ERROR_SUCCESS when it gives it. Windows reports some refusals about
 * the file with an error that hides this one. */
static inline DWORD
Machteld_FolderAnswer(const wchar_t *name)
{
    const wchar_t *last = wcsrchr(name, L'\\');
    size_t length = last != NULL ? (size_t)(last - name) + 1 : 0;
    wchar_t *folder = malloc((length + 1) * sizeof *folder);
    if (folder == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    wmemcpy(folder, name, length);
    folder[length] = L'\0';
    HANDLE probe = CreateFileW(folder, FILE_ADD_FILE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD error = probe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
    }
    free(folder);
    return error;
}

#endif /* MACHTELD_WINFILE_H */
