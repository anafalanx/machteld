/* publish.c -- put a finished file in the place of another in one step.
 *
 * ONE RENAME DOES IT. FileRenameInfoEx with POSIX semantics moves the new file
 * onto the name and takes the old one away in the same NTFS transaction. So no
 * reader finds the name absent, a crash leaves the old file or the new one, and
 * there is no second name to restore or to clean up. ReplaceFileW, which this
 * file used before, is two renames with nothing under the name in between.
 *
 * A filesystem that does not know that operation answers "invalid parameter":
 * a share, or a FAT volume. The older replacing rename serves there. On a share
 * the server's filesystem carries it out, again in one operation, but refuses
 * while any program has the old file open.
 *
 * NOTHING IS LEFT BEHIND. A file made here carries Windows' delete mark until
 * the moment before its rename. When the process ends before that, however it
 * ends, Windows removes the file.
 */
#undef USE_TCL_STUBS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "winfile.h"

static int
publish_error(Tcl_Interp *interp, const char *code, Tcl_Obj *message)
{
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", "PUBLISH", code, NULL);
    return TCL_ERROR;
}

static int
publish_win_error(Tcl_Interp *interp, const char *action, Tcl_Obj *path, DWORD error)
{
    return Machteld_FileError(interp, "PUBLISH", action, path, error);
}

/* A file with content of its own: no folder, no device and no symbolic link. A
 * link is a name for another file, and replacing it would silently cut it. A
 * reparse tag that only says where the content is kept (deduplicated, packed,
 * in the cloud) does not stand in the way. */
static int
is_ordinary(HANDLE file, BY_HANDLE_FILE_INFORMATION *info)
{
    FILE_ATTRIBUTE_TAG_INFO tag;
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, info) ||
            (info->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return 0;
    }
    return !(info->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
           (GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof tag) &&
            !IsReparseTagNameSurrogate(tag.ReparseTag));
}

static int
is_same_file(HANDLE left, HANDLE right)
{
    FILE_ID_INFO a, b;
    return GetFileInformationByHandleEx(left, FileIdInfo, &a, sizeof a) &&
           GetFileInformationByHandleEx(right, FileIdInfo, &b, sizeof b) &&
           a.VolumeSerialNumber == b.VolumeSerialNumber &&
           memcmp(&a.FileId, &b.FileId, sizeof a.FileId) == 0;
}

/* The file that has the name now. INVALID_HANDLE_VALUE in `file`: none has. */
typedef struct {
    HANDLE file;
    BY_HANDLE_FILE_INFORMATION info;
} Present;

static int
find_present(Tcl_Interp *interp, Tcl_Obj *path, const wchar_t *name, Present *present)
{
    memset(present, 0, sizeof *present);
    present->file = CreateFileW(name, READ_CONTROL | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (present->file == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND ? TCL_OK :
            publish_win_error(interp, "publish", path, error);
    }
    if (!is_ordinary(present->file, &present->info)) {
        CloseHandle(present->file);
        return publish_error(interp, "badvalue", Tcl_ObjPrintf(
            "cannot replace \"%s\": it is not an ordinary file", Tcl_GetString(path)));
    }
    /* The mark is there to protect a file. Someone has to take it away first. */
    if (present->info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
        CloseHandle(present->file);
        return publish_error(interp, "denied", Tcl_ObjPrintf(
            "cannot replace \"%s\": it is marked read-only", Tcl_GetString(path)));
    }
    return TCL_OK;
}

static void
forget_present(Present *present)
{
    if (present->file != INVALID_HANDLE_VALUE) {
        CloseHandle(present->file);
        present->file = INVALID_HANDLE_VALUE;
    }
}

/* The rights a handle on the new file needs: to rename it, to flush it, and to
 * take over what the old file had. Whether it must also change the access
 * rights is not known yet, and some shares never allow that: take what is
 * there. */
static DWORD
fresh_access(const Present *present, int flush)
{
    DWORD access = DELETE | READ_CONTROL | SYNCHRONIZE | FILE_READ_ATTRIBUTES | MAXIMUM_ALLOWED;
    if (present->file != INVALID_HANDLE_VALUE) {
        access |= FILE_WRITE_ATTRIBUTES;
        if (present->info.dwFileAttributes & FILE_ATTRIBUTE_COMPRESSED) {
            access |= FILE_READ_DATA | FILE_WRITE_DATA;
        }
    }
    return flush ? access | FILE_WRITE_DATA : access;
}

/* The list of who may do what, as Windows keeps it. NULL with ERROR_SUCCESS: a
 * filesystem that has no such lists. */
static PSECURITY_DESCRIPTOR
access_list(HANDLE file, DWORD *size, DWORD *error)
{
    *size = 0;
    *error = ERROR_SUCCESS;
    if (GetKernelObjectSecurity(file, DACL_SECURITY_INFORMATION, NULL, 0, size) ||
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return NULL;
    }
    PSECURITY_DESCRIPTOR list = malloc(*size);
    if (list == NULL) {
        *error = ERROR_NOT_ENOUGH_MEMORY;
    } else if (!GetKernelObjectSecurity(file, DACL_SECURITY_INFORMATION, list, *size, size)) {
        *error = GetLastError();
        free(list);
        list = NULL;
    }
    return list;
}

static DWORD
take_over_access(HANDLE old, HANDLE fresh)
{
    DWORD wanted_size, found_size, error;
    PSECURITY_DESCRIPTOR found = NULL, wanted = access_list(old, &wanted_size, &error);
    if (wanted != NULL) {
        found = access_list(fresh, &found_size, &error);
    }
    /* Two files that inherit from one folder have the same list already. */
    if (error == ERROR_SUCCESS && wanted != NULL &&
            (found == NULL || found_size != wanted_size || memcmp(found, wanted, wanted_size) != 0)) {
        SECURITY_DESCRIPTOR_CONTROL control;
        DWORD revision;
        /* SetKernelObjectSecurity takes the list as it is, also the entries the
         * old file inherited. Windows drops its "inherited automatically" mark
         * unless the request repeats it. */
        if (!GetSecurityDescriptorControl(wanted, &control, &revision) ||
                ((control & SE_DACL_AUTO_INHERITED) && !SetSecurityDescriptorControl(wanted,
                    SE_DACL_AUTO_INHERIT_REQ, SE_DACL_AUTO_INHERIT_REQ)) ||
                !SetKernelObjectSecurity(fresh, DACL_SECURITY_INFORMATION, wanted)) {
            error = GetLastError();
        }
    }
    free(found);
    free(wanted);
    return error;
}

/* Who may do what with the file, when it was created, whether it is hidden:
 * these belong to the name in the eyes of its users, and stay with it. */
static DWORD
take_over(const Present *present, HANDLE fresh)
{
    const DWORD kept = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_ATTRIBUTE_PINNED | FILE_ATTRIBUTE_UNPINNED;
    DWORD had = present->info.dwFileAttributes;
    DWORD error = take_over_access(present->file, fresh);
    if (error != ERROR_SUCCESS) {
        return error;
    }
    FILE_BASIC_INFO basic = {
        .CreationTime = {.LowPart = present->info.ftCreationTime.dwLowDateTime,
                         .HighPart = (LONG)present->info.ftCreationTime.dwHighDateTime},
        .FileAttributes = (had & kept) | FILE_ATTRIBUTE_ARCHIVE
    };
    if (!SetFileInformationByHandle(fresh, FileBasicInfo, &basic, sizeof basic)) {
        return GetLastError();
    }
    if (had & FILE_ATTRIBUTE_COMPRESSED) {
        USHORT format = COMPRESSION_FORMAT_DEFAULT;
        DWORD returned;
        if (!DeviceIoControl(fresh, FSCTL_SET_COMPRESSION, &format, sizeof format,
                NULL, 0, &returned, NULL)) {
            return GetLastError();
        }
    }
    return ERROR_SUCCESS;
}

static void
delete_with_handle(HANDLE file, int wanted)
{
    FILE_DISPOSITION_INFO mark = {.DeleteFile = wanted != 0};
    SetFileInformationByHandle(file, FileDispositionInfo, &mark, sizeof mark);
}

/* One rename. Without `replace` an existing name wins, whoever made it and
 * however late. */
static DWORD
rename_onto(HANDLE file, const wchar_t *name, int replace)
{
    size_t bytes = wcslen(name) * sizeof(wchar_t);
    DWORD size = (DWORD)(sizeof(FILE_RENAME_INFO) + bytes);
    FILE_RENAME_INFO *request = calloc(1, size);
    if (request == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    request->FileNameLength = (DWORD)bytes;
    memcpy(request->FileName, name, bytes);
    request->Flags = FILE_RENAME_FLAG_POSIX_SEMANTICS |
                     (replace ? FILE_RENAME_FLAG_REPLACE_IF_EXISTS : 0);
    DWORD error = SetFileInformationByHandle(file, FileRenameInfoEx, request, size) ?
        ERROR_SUCCESS : GetLastError();
    if (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED ||
            error == ERROR_INVALID_FUNCTION) {
        request->Flags = 0;
        request->ReplaceIfExists = replace != 0;
        error = SetFileInformationByHandle(file, FileRenameInfo, request, size) ?
            ERROR_SUCCESS : GetLastError();
    }
    free(request);
    return error;
}

/* Windows answers "access denied" both for a file one may not replace and for
 * one that is in use: as a running program or, on a server, by anyone. Ask for
 * the two rights a replacement takes. Who has both was kept out by a user. */
static DWORD
why_denied(const wchar_t *name)
{
    const DWORD all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    DWORD error = ERROR_SHARING_VIOLATION;
    HANDLE probe = CreateFileW(name, DELETE, all, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
    } else if (GetLastError() == ERROR_FILE_NOT_FOUND) {
        error = ERROR_ACCESS_DENIED;
    } else {
        return GetLastError();
    }
    const wchar_t *last = wcsrchr(name, L'\\');
    size_t length = last != NULL ? (size_t)(last - name) + 1 : 0;
    wchar_t *folder = malloc((length + 1) * sizeof *folder);
    if (folder == NULL) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    wmemcpy(folder, name, length);
    folder[length] = L'\0';
    probe = CreateFileW(folder, FILE_ADD_FILE, all, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (probe == INVALID_HANDLE_VALUE) {
        error = GetLastError();
    } else {
        CloseHandle(probe);
    }
    free(folder);
    return error;
}

/* A virus scanner, an indexer or a reader usually lets go within moments, so a
 * file in use is asked for again, for half a second in all. */
static int
try_again(DWORD error, DWORD *pause)
{
    if (error != ERROR_SHARING_VIOLATION || *pause > 256) {
        return 0;
    }
    Sleep(*pause);
    *pause *= 2;
    return 1;
}

static DWORD
switch_name(HANDLE fresh, const wchar_t *name, int replace, int ours)
{
    DWORD error, pause = 1;
    do {
        if (ours) {
            delete_with_handle(fresh, 0);
        }
        error = rename_onto(fresh, name, replace);
        if (ours && error != ERROR_SUCCESS) {
            delete_with_handle(fresh, 1);
        }
        if (error == ERROR_ACCESS_DENIED) {
            error = why_denied(name);
        }
    } while (try_again(error, &pause));
    return error;
}

/* Give `fresh` the name, and close it. Everything that can fail comes before
 * the rename, with the old file untouched. With `flush` that includes writing
 * the new bytes to the disk; the second flush writes the rename itself. */
static int
install(Tcl_Interp *interp, HANDLE fresh, Present *present, Tcl_Obj *path,
        const wchar_t *name, int replace, int flush, int ours)
{
    DWORD error = present->file != INVALID_HANDLE_VALUE ? take_over(present, fresh) : ERROR_SUCCESS;
    /* A server counts this handle too as a user of the old file. */
    forget_present(present);
    if (error == ERROR_SUCCESS && flush && !FlushFileBuffers(fresh)) {
        error = GetLastError();
    }
    if (error == ERROR_SUCCESS) {
        error = switch_name(fresh, name, replace, ours);
    }
    DWORD unconfirmed = error == ERROR_SUCCESS && flush && !FlushFileBuffers(fresh) ?
        GetLastError() : ERROR_SUCCESS;
    /* This handle keeps out every reader that does not share deletion, as Tcl's
     * own channels do not. Close it before anything else. */
    CloseHandle(fresh);
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
        return publish_error(interp, "exists", Tcl_ObjPrintf(
            "\"%s\" already exists", Tcl_GetString(path)));
    }
    if (error == ERROR_NOT_SAME_DEVICE) {
        return publish_error(interp, "badvalue", Tcl_ObjPrintf(
            "the staged file must be on the same volume as \"%s\"", Tcl_GetString(path)));
    }
    if (error != ERROR_SUCCESS) {
        return publish_win_error(interp, "publish", path, error);
    }
    if (unconfirmed != ERROR_SUCCESS) {
        return publish_error(interp, "unconfirmed", Tcl_ObjPrintf(
            "published \"%s\", but could not confirm its flush (Windows error %lu)",
            Tcl_GetString(path), (unsigned long)unconfirmed));
    }
    Tcl_SetObjResult(interp, path);
    return TCL_OK;
}

/* Publish staged destination ?-createonly|-flush? */
static int
PublishCmd(void *unused, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    (void)unused;
    int create_only = objc == 4 && strcmp(Tcl_GetString(objv[3]), "-createonly") == 0;
    int flush = objc == 4 && strcmp(Tcl_GetString(objv[3]), "-flush") == 0;
    if (objc != 3 && !create_only && !flush) {
        return publish_error(interp, "usage", Tcl_NewStringObj(
            "usage: ::machteld::Publish staged destination ?-createonly|-flush?", -1));
    }
    const wchar_t *staged = Machteld_NativePath(interp, "PUBLISH", objv[1]);
    const wchar_t *name = staged != NULL ? Machteld_NativePath(interp, "PUBLISH", objv[2]) : NULL;
    if (name == NULL) {
        return TCL_ERROR;
    }
    Present present = {.file = INVALID_HANDLE_VALUE};
    if (!create_only && find_present(interp, objv[2], name, &present) != TCL_OK) {
        return TCL_ERROR;
    }
    int result = TCL_ERROR;
    HANDLE fresh;
    DWORD error, pause = 1;
    /* Not sharing the file for writing makes this fail while another program
     * still writes it. It is not finished then. */
    do {
        fresh = CreateFileW(staged, fresh_access(&present, flush),
            FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        error = fresh == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    } while (try_again(error, &pause));
    BY_HANDLE_FILE_INFORMATION info;
    if (fresh == INVALID_HANDLE_VALUE) {
        publish_win_error(interp, "take the staged file", objv[1], error);
    } else if (!is_ordinary(fresh, &info)) {
        CloseHandle(fresh);
        publish_error(interp, "badvalue", Tcl_ObjPrintf(
            "the staged \"%s\" is not an ordinary file", Tcl_GetString(objv[1])));
    } else if (present.file != INVALID_HANDLE_VALUE && is_same_file(fresh, present.file)) {
        CloseHandle(fresh);
        publish_error(interp, "badvalue", Tcl_ObjPrintf(
            "the staged file and \"%s\" are the same file", Tcl_GetString(objv[2])));
    } else if (present.file != INVALID_HANDLE_VALUE &&
               (present.info.dwFileAttributes & ~info.dwFileAttributes & FILE_ATTRIBUTE_ENCRYPTED)) {
        CloseHandle(fresh);
        publish_error(interp, "badvalue", Tcl_ObjPrintf(
            "\"%s\" is encrypted and the staged file is not", Tcl_GetString(objv[2])));
    } else {
        result = install(interp, fresh, &present, objv[2], name, !create_only, flush, 0);
    }
    forget_present(&present);
    return result;
}

static DWORD
write_all(HANDLE file, const unsigned char *bytes, Tcl_Size length)
{
    while (length > 0) {
        DWORD part = length > (1 << 30) ? 1 << 30 : (DWORD)length, written;
        if (!WriteFile(file, bytes, part, &written, NULL)) {
            return GetLastError();
        }
        bytes += written;
        length -= written;
    }
    return ERROR_SUCCESS;
}

/* A new file beside `name`, with the delete mark on it. An encrypted file gets
 * an encrypted successor, or its contents would end up on the disk in clear. */
static HANDLE
create_stage(const wchar_t *name, const Present *present, DWORD *error)
{
    const wchar_t *last = wcsrchr(name, L'\\');
    size_t folder = last != NULL ? (size_t)(last - name) + 1 : 0;
    const size_t room = 48;
    wchar_t *stage = malloc((folder + room) * sizeof *stage);
    unsigned long long random;
    if (stage == NULL || BCryptGenRandom(NULL, (unsigned char *)&random, sizeof random,
            BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        *error = stage == NULL ? ERROR_NOT_ENOUGH_MEMORY : ERROR_GEN_FAILURE;
        free(stage);
        return INVALID_HANDLE_VALUE;
    }
    wmemcpy(stage, name, folder);
    swprintf(stage + folder, room, L".machteld-save-%016llx.tmp", random);
    DWORD encrypted = present->file != INVALID_HANDLE_VALUE ?
        present->info.dwFileAttributes & FILE_ATTRIBUTE_ENCRYPTED : 0;
    HANDLE file = CreateFileW(stage, fresh_access(present, 1), FILE_SHARE_READ | FILE_SHARE_DELETE,
        NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | encrypted, NULL);
    *error = file == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    free(stage);
    if (file != INVALID_HANDLE_VALUE) {
        delete_with_handle(file, 1);
    }
    return file;
}

/* PublishBytes destination value ?-flush? */
static int
PublishBytesCmd(void *unused, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    (void)unused;
    int flush = objc == 4 && strcmp(Tcl_GetString(objv[3]), "-flush") == 0;
    if (objc != 3 && !flush) {
        return publish_error(interp, "usage", Tcl_NewStringObj(
            "usage: ::machteld::PublishBytes destination value ?-flush?", -1));
    }
    const wchar_t *name = Machteld_NativePath(interp, "PUBLISH", objv[1]);
    Present present;
    if (name == NULL || find_present(interp, objv[1], name, &present) != TCL_OK) {
        return TCL_ERROR;
    }
    Tcl_Size length;
    Tcl_DString scratch;
    const unsigned char *bytes = Machteld_ValueBytes(objv[2], &length, &scratch);
    DWORD error;
    HANDLE fresh = create_stage(name, &present, &error);
    int result;
    if (fresh != INVALID_HANDLE_VALUE) {
        error = write_all(fresh, bytes, length);
    }
    Tcl_DStringFree(&scratch);
    if (error == ERROR_SUCCESS) {
        result = install(interp, fresh, &present, objv[1], name, 1, flush, 1);
    } else {
        if (fresh != INVALID_HANDLE_VALUE) {
            CloseHandle(fresh);
        }
        result = publish_win_error(interp, "write", objv[1], error);
    }
    forget_present(&present);
    return result;
}

/* The verified reference is written into a new folder beside its destination
 * and then renamed. Tcl's "file rename a b" would move a into an existing b.
 *
 *     DirectoryStage create path
 *     DirectoryStage publish staged destination */
static int
DirectoryStageCmd(void *unused, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    (void)unused;
    int create = objc == 3 && strcmp(Tcl_GetString(objv[1]), "create") == 0;
    if (!create && !(objc == 4 && strcmp(Tcl_GetString(objv[1]), "publish") == 0)) {
        return publish_error(interp, "usage", Tcl_NewStringObj(
            "expected create path or publish staged destination", -1));
    }
    const wchar_t *stage = Machteld_NativePath(interp, "PUBLISH", objv[2]);
    if (stage == NULL) {
        return TCL_ERROR;
    }
    Tcl_Obj *path = objv[objc - 1];
    DWORD error;
    if (create) {
        error = CreateDirectoryW(stage, NULL) ? ERROR_SUCCESS : GetLastError();
    } else {
        const wchar_t *name = Machteld_NativePath(interp, "PUBLISH", path);
        if (name == NULL) {
            return TCL_ERROR;
        }
        /* A scanner that looks at the new files keeps their folder in place for
         * a moment. */
        for (DWORD pause = 20; ; pause *= 2) {
            error = MoveFileExW(stage, name, 0) ? ERROR_SUCCESS : GetLastError();
            if (error != ERROR_SUCCESS && GetFileAttributesW(name) != INVALID_FILE_ATTRIBUTES) {
                error = ERROR_ALREADY_EXISTS;
            }
            if ((error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED) || pause > 160) {
                break;
            }
            Sleep(pause);
        }
    }
    if (error == ERROR_ALREADY_EXISTS) {
        return publish_error(interp, "exists", Tcl_ObjPrintf(
            "\"%s\" already exists", Tcl_GetString(path)));
    }
    return error == ERROR_SUCCESS ? TCL_OK :
        publish_win_error(interp, "create", path, error);
}

int
Machteldpublish_Init(Tcl_Interp *interp)
{
    if (Tcl_FindNamespace(interp, "::machteld", NULL, TCL_GLOBAL_ONLY) == NULL &&
            Tcl_CreateNamespace(interp, "::machteld", NULL, NULL) == NULL) {
        return TCL_ERROR;
    }
    Tcl_CreateObjCommand(interp, "::machteld::DirectoryStage", DirectoryStageCmd, NULL, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::Publish", PublishCmd, NULL, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::PublishBytes", PublishBytesCmd, NULL, NULL);
    return TCL_OK;
}
