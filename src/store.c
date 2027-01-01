/*
 * store.c -- machteld's purpose-built SQLite bridge for the C tier.
 *
 * The SQLite amalgamation is compiled statically into every host. This bridge
 * deliberately exposes a narrow key/value API rather than a generic SQL command.
 *
 *   ::machteld::store open ?path?     open (default :memory:); create the schema
 *   ::machteld::store put key value   upsert
 *   ::machteld::store get key         bytearray value; notfound if absent
 *   ::machteld::store keys            sorted list of keys
 *   ::machteld::store del key         delete
 *   ::machteld::store close           close the database
 *   ::machteld::store version         sqlite3 library version
 *
 * Registered by Machteldstore_Init, which the host calls behind
 * MACHTELD_STATIC_SQLITE.
 */

#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "winfile.h"
#include "sqlite3.h"

/* --- paths over 260 characters -------------------------------------------------
 *
 * SQLite gives Windows a name as it is, and Windows refuses one of more than 259
 * characters that does not have its long form, \\?\C:\... . SQLite also opens
 * names that it derives from the given one: "-journal", "-wal", "-shm", and for
 * a transaction over several files twelve more characters. Every one of them
 * begins with what xFullPathname returned, so that is the one place to put the
 * long form. It serves the store, the sqlite3 package, ATTACH and backups alike.
 * What is under it is SQLite's own "win32-longpath", which differs from its
 * default in nothing but the length it allows. */
static int (*sqlite_full_pathname)(sqlite3_vfs *, const char *, int, char *);

static int long_full_pathname(sqlite3_vfs *vfs, const char *name, int size, char *out) {
    int rc = sqlite_full_pathname(vfs, name, size, out);
    size_t length = rc == SQLITE_OK ? strlen(out) : 0;     /* never below its UTF-16 length */
    if (length + 12 >= MAX_PATH && strncmp(out, "\\\\?\\", 4) != 0) {
        /* \\server\share\x becomes \\?\UNC\server\share\x. */
        int share = out[0] == '\\' && out[1] == '\\';
        const char *prefix = share ? "\\\\?\\UNC" : "\\\\?\\";
        size_t added = strlen(prefix);
        if (length + added >= (size_t)size) return SQLITE_CANTOPEN;
        memmove(out + added, out + share, length - (size_t)share + 1);
        memcpy(out, prefix, added);
    }
    return rc;
}

static BOOL CALLBACK register_long_paths(PINIT_ONCE once, void *unused, void **context) {
    static sqlite3_vfs vfs;
    (void)once; (void)unused; (void)context;
    const sqlite3_vfs *base = sqlite3_vfs_find("win32-longpath");
    if (base == NULL) return FALSE;
    vfs = *base;
    vfs.pNext = NULL;
    vfs.zName = "machteld";
    sqlite_full_pathname = base->xFullPathname;
    vfs.xFullPathname = long_full_pathname;
    return sqlite3_vfs_register(&vfs, 1) == SQLITE_OK;
}

typedef struct {
    sqlite3 *db;
} StoreCtx;

/* SQLite's message is diagnostic and may change; callers trap the stable code. */
static int fail_code(Tcl_Interp *interp, const char *code, const char *msg) {
    Tcl_SetObjResult(interp, Tcl_NewStringObj(msg ? msg : "error", -1));
    Tcl_SetErrorCode(interp, "MACHTELD", "STORE", code, (char *)NULL);
    return TCL_ERROR;
}

static int fail(Tcl_Interp *interp, const char *msg) {
    return fail_code(interp, "sqlite", msg);
}

/* SQLite says "unable to open database file" for a missing folder, for no
 * access, for a folder in the place of the file and for a file in use. It also
 * tries again to read only, so Windows' last error is about that. Ask Windows
 * once more. */
static int open_failed(Tcl_Interp *interp, StoreCtx *ctx, Tcl_Obj *path, const wchar_t *name, int rc) {
    DWORD error = ERROR_SUCCESS;
    int folder = 0;
    if ((rc & 0xff) == SQLITE_CANTOPEN && path != NULL) {
        DWORD attributes = GetFileAttributesW(name);
        folder = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
        HANDLE file = folder ? INVALID_HANDLE_VALUE : CreateFileW(name, GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) error = GetLastError();
        else CloseHandle(file);
        if (!folder && error == ERROR_FILE_NOT_FOUND) error = Machteld_FolderAnswer(name);
    }
    int result = folder ? fail_code(interp, "badvalue", "the path of the store is a folder") :
        error != ERROR_SUCCESS ? Machteld_FileError(interp, "STORE", "open store", path, error) :
        fail(interp, sqlite3_errmsg(ctx->db));
    sqlite3_close(ctx->db);
    ctx->db = NULL;
    return result;
}

static int needDb(Tcl_Interp *interp, StoreCtx *ctx) {
    if (ctx->db == NULL) {
        fail_code(interp, "notopen", "store not open (::machteld::store open ?path?)");
        return 0;
    }
    return 1;
}

static int StoreCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    StoreCtx *ctx = (StoreCtx *)cd;
    static const char *const subs[] = {
        "open", "put", "get", "keys", "del", "close", "version", NULL
    };
    enum { OPEN, PUT, GET, KEYS, DEL, CLOSE, VERSION };
    int idx;

    if (objc < 2) {
        Tcl_WrongNumArgs(interp, 1, objv, "subcommand ?arg ...?");
        return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK) {
        return TCL_ERROR;
    }

    switch (idx) {
    case VERSION:
        if (objc != 2) { Tcl_WrongNumArgs(interp, 2, objv, ""); return TCL_ERROR; }
        Tcl_SetObjResult(interp, Tcl_NewStringObj(sqlite3_libversion(), -1));
        return TCL_OK;

    case OPEN: {
        if (objc < 2 || objc > 3) {
            Tcl_WrongNumArgs(interp, 2, objv, "?path?");
            return TCL_ERROR;
        }
        Tcl_Obj *path = objc == 3 && strcmp(Tcl_GetString(objv[2]), ":memory:") != 0 ? objv[2] : NULL;
        const wchar_t *name = NULL;
        char *text = NULL;
        if (path != NULL) {
            /* A refused name leaves the store that is open now alone. SQLite
             * takes real UTF-8, which is not how Tcl keeps every character. */
            name = Machteld_NativePath(interp, "STORE", path);
            if (name == NULL) return TCL_ERROR;
            text = mt_wide_to_utf8(name, -1);
            if (text == NULL) return fail_code(interp, "badvalue", "the path of the store is not valid Unicode");
        }
        if (ctx->db) { sqlite3_close(ctx->db); ctx->db = NULL; }
        int rc = sqlite3_open(text != NULL ? text : ":memory:", &ctx->db);
        free(text);
        if (rc == SQLITE_OK) rc = sqlite3_busy_timeout(ctx->db, 5000);
        if (rc == SQLITE_OK) rc = sqlite3_exec(ctx->db,
            "CREATE TABLE IF NOT EXISTS kv(key TEXT PRIMARY KEY, value BLOB) WITHOUT ROWID;",
            NULL, NULL, NULL);
        return rc == SQLITE_OK ? TCL_OK : open_failed(interp, ctx, path, name, rc);
    }

    case PUT: {
        if (objc != 4) { Tcl_WrongNumArgs(interp, 2, objv, "key value"); return TCL_ERROR; }
        if (!needDb(interp, ctx)) return TCL_ERROR;
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(ctx->db,
                "INSERT INTO kv(key,value) VALUES(?1,?2) "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value;",
                -1, &st, NULL) != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_Size klen, vlen;
        const char *k = Tcl_GetStringFromObj(objv[2], &klen);
        /* Bytearrays are stored verbatim; other values as UTF-8 (the byte
         * rule in machteld.h), so ordinary Unicode text remains convenient. */
        Tcl_DString vds;
        const unsigned char *v = Machteld_ValueBytes(objv[3], &vlen, &vds);
        int rc = sqlite3_bind_text64(st, 1, k, (sqlite3_uint64)klen,
                                     SQLITE_TRANSIENT, SQLITE_UTF8);
        if (rc == SQLITE_OK) {
            rc = sqlite3_bind_blob64(st, 2, v, (sqlite3_uint64)vlen,
                                     SQLITE_TRANSIENT);
        }
        Tcl_DStringFree(&vds); /* SQLITE_TRANSIENT copied the bytes at bind time */
        if (rc != SQLITE_OK) {
            sqlite3_finalize(st);
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        rc = sqlite3_step(st);
        int frc = sqlite3_finalize(st);
        if (rc != SQLITE_DONE || frc != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        return TCL_OK;
    }

    case GET: {
        if (objc != 3) { Tcl_WrongNumArgs(interp, 2, objv, "key"); return TCL_ERROR; }
        if (!needDb(interp, ctx)) return TCL_ERROR;
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(ctx->db, "SELECT value FROM kv WHERE key=?1;",
                -1, &st, NULL) != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_Size klen;
        const char *k = Tcl_GetStringFromObj(objv[2], &klen);
        int rc = sqlite3_bind_text64(st, 1, k, (sqlite3_uint64)klen,
                                     SQLITE_TRANSIENT, SQLITE_UTF8);
        if (rc != SQLITE_OK) {
            sqlite3_finalize(st);
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_Obj *res = NULL;
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            const unsigned char *val = sqlite3_column_blob(st, 0);
            int n = sqlite3_column_bytes(st, 0);
            res = Tcl_NewByteArrayObj(
                val ? val : (const unsigned char *)"", n);
            Tcl_IncrRefCount(res);
        }
        int frc = sqlite3_finalize(st);
        if (rc == SQLITE_DONE && frc == SQLITE_OK) {
            return fail_code(interp, "notfound", "store key not found");
        }
        if (rc != SQLITE_ROW || frc != SQLITE_OK) {
            if (res != NULL) Tcl_DecrRefCount(res);
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_SetObjResult(interp, res);
        Tcl_DecrRefCount(res);
        return TCL_OK;
    }

    case KEYS: {
        if (objc != 2) { Tcl_WrongNumArgs(interp, 2, objv, ""); return TCL_ERROR; }
        if (!needDb(interp, ctx)) return TCL_ERROR;
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(ctx->db, "SELECT key FROM kv ORDER BY key;",
                -1, &st, NULL) != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_Obj *list = Tcl_NewListObj(0, NULL);
        Tcl_IncrRefCount(list);
        int rc;
        while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
            const char *k = (const char *)sqlite3_column_text(st, 0);
            int n = sqlite3_column_bytes(st, 0);
            Tcl_ListObjAppendElement(interp, list, Tcl_NewStringObj(k ? k : "", n));
        }
        int frc = sqlite3_finalize(st);
        if (rc != SQLITE_DONE || frc != SQLITE_OK) {
            Tcl_DecrRefCount(list);
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_SetObjResult(interp, list);
        Tcl_DecrRefCount(list);
        return TCL_OK;
    }

    case DEL: {
        if (objc != 3) { Tcl_WrongNumArgs(interp, 2, objv, "key"); return TCL_ERROR; }
        if (!needDb(interp, ctx)) return TCL_ERROR;
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(ctx->db, "DELETE FROM kv WHERE key=?1;",
                -1, &st, NULL) != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_Size klen;
        const char *k = Tcl_GetStringFromObj(objv[2], &klen);
        int rc = sqlite3_bind_text64(st, 1, k, (sqlite3_uint64)klen,
                                     SQLITE_TRANSIENT, SQLITE_UTF8);
        if (rc == SQLITE_OK) rc = sqlite3_step(st);
        int frc = sqlite3_finalize(st);
        if (rc != SQLITE_DONE || frc != SQLITE_OK) {
            return fail(interp, sqlite3_errmsg(ctx->db));
        }
        Tcl_SetObjResult(interp, Tcl_NewWideIntObj(sqlite3_changes(ctx->db)));
        return TCL_OK;
    }

    case CLOSE:
        if (objc != 2) { Tcl_WrongNumArgs(interp, 2, objv, ""); return TCL_ERROR; }
        if (ctx->db) {
            int rc = sqlite3_close(ctx->db);
            if (rc != SQLITE_OK) return fail(interp, sqlite3_errmsg(ctx->db));
            ctx->db = NULL;
        }
        return TCL_OK;
    }
    return TCL_OK;
}

static void StoreDelete(void *cd) {
    StoreCtx *ctx = (StoreCtx *)cd;
    if (ctx->db) sqlite3_close(ctx->db);
    free(ctx);
}

/* Called by the host (behind MACHTELD_STATIC_SQLITE) to register the bridge. */
int Machteldstore_Init(Tcl_Interp *interp) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    if (!InitOnceExecuteOnce(&once, register_long_paths, NULL, NULL)) {
        return fail_code(interp, "sqlite", "cannot register the filesystem of the store");
    }
    StoreCtx *ctx = (StoreCtx *)malloc(sizeof(StoreCtx));
    if (ctx == NULL) {
        return fail_code(interp, "sqlite", "out of memory creating store");
    }
    ctx->db = NULL;
    if (Tcl_Eval(interp, "namespace eval ::machteld {}") != TCL_OK) {
        free(ctx);
        return TCL_ERROR;
    }
    if (Tcl_CreateObjCommand(interp, "::machteld::store", StoreCmd, ctx,
                             StoreDelete) == NULL) {
        free(ctx);
        return TCL_ERROR;
    }
    if (Tcl_PkgProvide(interp, "machteld::store", MACHTELD_VERSION) != TCL_OK) {
        Tcl_DeleteCommand(interp, "::machteld::store");
        return TCL_ERROR;
    }
    return TCL_OK;
}
