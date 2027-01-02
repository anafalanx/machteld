/* "db changeset": what a script changes in a database, as a value.
 *
 * SQLite's session extension follows chosen tables through the connection's
 * preupdate hook and writes their changes down as a changeset. The bytes can be
 * kept, sent, turned around and applied to this or another copy of the tables.
 * Called from the pinned SQLite Tcl binding. */
#define SQLITE_ENABLE_SESSION 1
#define SQLITE_ENABLE_PREUPDATE_HOOK 1
#include "tcl.h"
#include "sqlite3.h"
#include <limits.h>
#include <string.h>

static int
changeset_error(Tcl_Interp *interp, const char *code, Tcl_Obj *message)
{
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", "SQLITE", code, NULL);
    return TCL_ERROR;
}

/* The bytes of a changeset, in an object of their own: a script that runs in
 * the meantime can give the caller's object another form. */
static Tcl_Obj *
private_copy(Tcl_Interp *interp, Tcl_Obj *changes)
{
    Tcl_Size size;
    const unsigned char *bytes = Tcl_GetBytesFromObj(NULL, changes, &size);
    if (bytes == NULL || size > INT_MAX) {
        changeset_error(interp, "changeset", Tcl_NewStringObj("expected the bytes of a changeset", -1));
        return NULL;
    }
    Tcl_Obj *copy = Tcl_NewByteArrayObj(bytes, size);
    Tcl_IncrRefCount(copy);
    return copy;
}

/* What went wrong, for an operation that fails only for damaged bytes or for
 * want of memory. */
static int
damaged(Tcl_Interp *interp, int rc)
{
    return changeset_error(interp, "changeset", rc == SQLITE_CORRUPT
        ? Tcl_NewStringObj("not a changeset, or a damaged one", -1)
        : Tcl_NewStringObj(sqlite3_errstr(rc), -1));
}

/* The session extension passes over a name that is no ordinary table, without
 * a word. Ask the schema, so that a mistyped name is an error. And it reads the
 * number of a row as _rowid_, which is something else in a table with a column
 * of that name. */
static int
attach_tables(Tcl_Interp *interp, sqlite3 *db, sqlite3_session *session, Tcl_Obj *tables)
{
    Tcl_Size count;
    Tcl_Obj **names;
    if (Tcl_ListObjGetElements(interp, tables, &count, &names) != TCL_OK) return TCL_ERROR;
    if (count == 0) {
        return changeset_error(interp, "table",
            Tcl_NewStringObj("expected a list with the names of the tables to record", -1));
    }
    sqlite3_stmt *lookup = NULL;
    int rc = sqlite3_prepare_v2(db, "SELECT t.name, (SELECT max(c.pk)=0 AND max(lower(c.name)='_rowid_')"
        " FROM pragma_table_xinfo(t.name,'main') AS c) FROM pragma_table_list(?1) AS t"
        " WHERE t.schema='main' AND t.type='table'", -1, &lookup, NULL);
    for (Tcl_Size i = 0; i < count && rc == SQLITE_OK; i++) {
        sqlite3_bind_text(lookup, 1, Tcl_GetString(names[i]), -1, SQLITE_TRANSIENT);
        rc = sqlite3_step(lookup);
        if (rc == SQLITE_DONE) {
            sqlite3_finalize(lookup);
            return changeset_error(interp, "table", Tcl_ObjPrintf(
                "no table \"%s\" in main whose changes can be recorded", Tcl_GetString(names[i])));
        }
        if (rc == SQLITE_ROW && sqlite3_column_int(lookup, 1)) {
            sqlite3_finalize(lookup);
            return changeset_error(interp, "table", Tcl_ObjPrintf("the changes of table \"%s\" cannot be recorded:"
                " it has no primary key, and its column _rowid_ hides the number of a row", Tcl_GetString(names[i])));
        }
        if (rc == SQLITE_ROW)
            rc = sqlite3session_attach(session, (const char *)sqlite3_column_text(lookup, 0));
        if (rc == SQLITE_OK) rc = sqlite3_reset(lookup);
    }
    Tcl_Obj *problem = rc == SQLITE_OK ? NULL : Tcl_NewStringObj(sqlite3_errmsg(db), -1);
    sqlite3_finalize(lookup);
    return problem == NULL ? TCL_OK : changeset_error(interp, "changeset", problem);
}

static int
record(Tcl_Interp *interp, sqlite3 *db, Tcl_Obj *tables, Tcl_Obj *script)
{
    sqlite3_session *session = NULL;
    int rc = sqlite3session_create(db, "main", &session);
    /* Without this, a table without a primary key is passed over in silence.
     * With it, the rowid stands for the key. */
    int rowid = 1;
    if (rc == SQLITE_OK) rc = sqlite3session_object_config(session, SQLITE_SESSION_OBJCONFIG_ROWID, &rowid);
    if (rc != SQLITE_OK) {
        sqlite3session_delete(session);
        return changeset_error(interp, "changeset", Tcl_NewStringObj(sqlite3_errstr(rc), -1));
    }
    int status = attach_tables(interp, db, session, tables);
    if (status == TCL_OK) status = Tcl_EvalObjEx(interp, script, 0);
    if (status == TCL_OK) {
        int size = 0;
        void *bytes = NULL;
        rc = sqlite3session_changeset(session, &size, &bytes);
        if (rc == SQLITE_OK) Tcl_SetObjResult(interp, Tcl_NewByteArrayObj(bytes, size));
        else status = changeset_error(interp, "changeset", Tcl_NewStringObj(sqlite3_errstr(rc), -1));
        sqlite3_free(bytes);
    }
    sqlite3session_delete(session);
    return status;
}

static int
invert(Tcl_Interp *interp, Tcl_Obj *changes)
{
    Tcl_Obj *input = private_copy(interp, changes);
    if (input == NULL) return TCL_ERROR;
    Tcl_Size length;
    const unsigned char *bytes = Tcl_GetBytesFromObj(NULL, input, &length);
    int size = 0;
    void *inverse = NULL;
    int rc = sqlite3changeset_invert((int)length, bytes, &size, &inverse);
    if (rc == SQLITE_OK) Tcl_SetObjResult(interp, Tcl_NewByteArrayObj(inverse, size));
    sqlite3_free(inverse);
    Tcl_DecrRefCount(input);
    return rc == SQLITE_OK ? TCL_OK : damaged(interp, rc);
}

enum { POLICY_ABORT, POLICY_OMIT, POLICY_REPLACE };

typedef struct {
    sqlite3 *db;
    int policy;
    int exchanging;          /* the second attempt, see apply() */
    int refused;             /* a trigger refused a change */
    Tcl_WideInt obstructed;  /* updates of the first attempt that met a constraint */
    Tcl_WideInt conflicts;
    Tcl_Obj *problem;   /* what stopped the changes, or NULL */
    Tcl_Obj *tables;    /* a dictionary of the tables that no change has reached yet */
} Application;

/* The tables that a changeset names. Reading it to its end first also finds
 * damage before anything is changed. */
static int
named_tables(Tcl_Obj *tables, int length, void *bytes)
{
    sqlite3_changeset_iter *change = NULL;
    int rc = sqlite3changeset_start(&change, length, bytes);
    if (rc != SQLITE_OK) return rc;
    while (sqlite3changeset_next(change) == SQLITE_ROW) {
        const char *table;
        int columns, operation;
        sqlite3changeset_op(change, &table, &columns, &operation, NULL);
        Tcl_DictObjPut(NULL, tables, Tcl_NewStringObj(table, -1), Tcl_NewObj());
    }
    return sqlite3changeset_finalize(change);
}

/* What the statement before says of its failure. The session extension can have
 * run another one since. */
static const char *
reason_of(sqlite3 *db, const char *otherwise)
{
    return sqlite3_errcode(db) == SQLITE_OK ? otherwise : sqlite3_errmsg(db);
}

/* RAISE(ROLLBACK) in a trigger, and a constraint declared ON CONFLICT ROLLBACK,
 * end the whole transaction, and what was applied goes with it. */
static int
rolled_back(Application *application)
{
    if (!sqlite3_get_autocommit(application->db)) return 0;
    if (application->problem == NULL) {
        application->problem = Tcl_ObjPrintf("the transaction was rolled back: %s",
            reason_of(application->db, "a trigger or a constraint did so"));
    }
    return 1;
}

/* SQLite goes on without the transaction, and would then commit each change that
 * is left by itself. */
static int
refuse_commit(void *context)
{
    (void)context;
    return 1;
}

/* SQLite asks this for each change to a table that the database has in the
 * same form. It passes over the others with no more than a line in its log. */
static int
on_change(void *context, sqlite3_changeset_iter *change)
{
    Application *application = context;
    const char *table;
    int columns, operation;
    sqlite3changeset_op(change, &table, &columns, &operation, NULL);
    Tcl_Obj *key = Tcl_NewStringObj(table, -1);
    Tcl_IncrRefCount(key);
    Tcl_DictObjRemove(NULL, application->tables, key);
    Tcl_DecrRefCount(key);
    return !rolled_back(application);
}

static int
on_conflict(void *context, int kind, sqlite3_changeset_iter *change)
{
    Application *application = context;
    if (rolled_back(application)) return SQLITE_CHANGESET_ABORT;
    /* Foreign keys are looked at last, for all changes together. Accepting
     * would leave rows that refer to nothing. */
    if (kind == SQLITE_CHANGESET_FOREIGN_KEY) {
        if (application->obstructed && !application->refused) return SQLITE_CHANGESET_OMIT;
        application->problem = Tcl_NewStringObj("the changes would break foreign keys", -1);
        return SQLITE_CHANGESET_ABORT;
    }
    const char *table;
    int columns, operation;
    sqlite3changeset_op(change, &table, &columns, &operation, NULL);
    if (kind == SQLITE_CHANGESET_CONSTRAINT) {
        if (sqlite3_extended_errcode(application->db) == SQLITE_CONSTRAINT_TRIGGER) {
            application->refused = 1;
        } else if (operation == SQLITE_UPDATE && !application->exchanging) {
            application->obstructed++;
            return SQLITE_CHANGESET_OMIT;
        }
    }
    /* To replace a row SQLite deletes it first. When the new one then meets a
     * constraint, leaving that out would lose the row. */
    if (application->policy == POLICY_ABORT
        || (application->policy == POLICY_REPLACE && kind == SQLITE_CHANGESET_CONSTRAINT)) {
        const char *verb = operation == SQLITE_INSERT ? "insert into" : operation == SQLITE_DELETE ? "delete from" : "update";
        const char *reason = kind == SQLITE_CHANGESET_DATA ? "the row has other values"
            : kind == SQLITE_CHANGESET_NOTFOUND ? "there is no such row"
            : kind == SQLITE_CHANGESET_CONFLICT ? "a row with this key exists"
            : reason_of(application->db, "a constraint or a trigger forbids it");
        application->problem = Tcl_ObjPrintf("cannot %s %s: %s", verb, table, reason);
        return SQLITE_CHANGESET_ABORT;
    }
    application->conflicts++;
    /* Only these two have a row that the change can take the place of. */
    return application->policy == POLICY_REPLACE
        && (kind == SQLITE_CHANGESET_DATA || kind == SQLITE_CHANGESET_CONFLICT)
        ? SQLITE_CHANGESET_REPLACE : SQLITE_CHANGESET_OMIT;
}

/* A changeset holds the changes that foreign keys made by cascade, so they must
 * not cascade again. */
static int
attempt(Application *application, int length, void *bytes)
{
    return sqlite3changeset_apply_v3(application->db, length, bytes, on_change, on_conflict, application, NULL, NULL,
        SQLITE_CHANGESETAPPLY_NOSAVEPOINT | SQLITE_CHANGESETAPPLY_FKNOACTION
        | (application->exchanging ? 0 : SQLITE_CHANGESETAPPLY_NOUPDATELOOP));
}

/* What the binding keeps for a connection. */
typedef struct {
    int (*commit_hook)(void *);   /* what it gives SQLite for a script's commit hook */
    int *unchecked;               /* above 0 the script's authorizer is not asked */
    const char **unfinished;      /* SQL that it must run before its next command */
} Binding;

/* A statement that keeps the changes together. No script wrote it, so its
 * authorizer is not asked, as for "db transaction". */
static int
run_own(sqlite3 *db, const Binding *binding, const char *sql)
{
    ++*binding->unchecked;
    int rc = sqlite3_exec(db, sql, NULL, NULL, NULL);
    --*binding->unchecked;
    return rc;
}

/* An interrupt stops every new statement as long as another one of this
 * connection runs, ROLLBACK included. The binding then tries again before its
 * next command, so that nothing can be added to what is taken back. */
static void
take_back(sqlite3 *db, const Binding *binding, int outermost)
{
    const char *sql = outermost ? "ROLLBACK" : "ROLLBACK TO machteld_changeset; RELEASE machteld_changeset";
    if (!sqlite3_get_autocommit(db) && run_own(db, binding, sql) == SQLITE_INTERRUPT) *binding->unfinished = sql;
}

static int
apply(Tcl_Interp *interp, sqlite3 *db, const Binding *binding, int policy, Tcl_Obj *changes)
{
    Tcl_Obj *input = private_copy(interp, changes);
    if (input == NULL) return TCL_ERROR;
    Tcl_Size length;
    void *bytes = Tcl_GetBytesFromObj(NULL, input, &length);
    Application application = {.db = db, .policy = policy, .tables = Tcl_NewDictObj()};
    Tcl_IncrRefCount(application.tables);
    int status = TCL_ERROR;
    int rc = named_tables(application.tables, (int)length, bytes);
    if (rc != SQLITE_OK) {
        damaged(interp, rc);
        goto done;
    }

    /* A savepoint of our own, since a table that is not there shows only after
     * the changes to others. */
    int outermost = sqlite3_get_autocommit(db);
    rc = run_own(db, binding, "SAVEPOINT machteld_changeset");
    if (rc != SQLITE_OK) {
        application.problem = Tcl_NewStringObj(sqlite3_errmsg(db), -1);
        /* A progress callback can interrupt a statement that has done its work. */
        if (outermost) take_back(db, binding, outermost);
        changeset_error(interp, "changeset", application.problem);
        goto done;
    }
    /* Where two rows exchange a unique value, each stands in the way of the
     * other. For such an update SQLite can delete the row and insert it as it
     * is to be. It would do that as well where a trigger refused the update, and
     * so pass the trigger by. Hence a first attempt without it, and a second
     * one with it only if no trigger refused anything. */
    void *script = sqlite3_commit_hook(db, refuse_commit, NULL);
    rc = attempt(&application, (int)length, bytes);
    if (rc == SQLITE_OK && application.obstructed && !application.refused && !rolled_back(&application)) {
        rc = run_own(db, binding, "ROLLBACK TO machteld_changeset");
        application.exchanging = 1;
        application.obstructed = application.conflicts = 0;
        if (rc == SQLITE_OK) rc = attempt(&application, (int)length, bytes);
    }
    sqlite3_commit_hook(db, script ? binding->commit_hook : NULL, script);

    Tcl_Size missing = 0;
    Tcl_DictObjSize(NULL, application.tables, &missing);
    const char *code = "conflict";
    if (rc != SQLITE_OK && application.problem == NULL) {
        application.problem = Tcl_NewStringObj(sqlite3_errmsg(db), -1);
        if ((rc & 0xff) != SQLITE_CONSTRAINT) code = "changeset";
    } else if (!rolled_back(&application) && rc == SQLITE_OK && missing > 0) {
        Tcl_DictSearch search;
        Tcl_Obj *table;
        int finished;
        Tcl_DictObjFirst(NULL, application.tables, &search, &table, NULL, &finished);
        application.problem = Tcl_ObjPrintf(
            "table \"%s\" of the changeset is not in main or has other columns", Tcl_GetString(table));
        Tcl_DictObjDone(&search);
        code = "table";
    }
    if (application.problem == NULL) {
        /* The end of the outermost transaction commits, and that can fail. And
         * a progress callback can interrupt it when it has done its work. Then
         * no transaction is open, or a second try finds no such savepoint. */
        const char *end = outermost ? "COMMIT" : "RELEASE machteld_changeset";
        rc = run_own(db, binding, end);
        if (rc == SQLITE_INTERRUPT) {
            if (!outermost) rc = run_own(db, binding, end);
            if (outermost ? sqlite3_get_autocommit(db) : rc == SQLITE_ERROR) rc = SQLITE_OK;
        }
        if (rc == SQLITE_OK) {
            Tcl_SetObjResult(interp, Tcl_NewWideIntObj(application.conflicts + application.obstructed));
            status = TCL_OK;
            goto done;
        }
        application.problem = Tcl_NewStringObj(sqlite3_errmsg(db), -1);
        code = "changeset";
    }
    take_back(db, binding, outermost);
    changeset_error(interp, code, application.problem);
done:
    Tcl_DecrRefCount(application.tables);
    Tcl_DecrRefCount(input);
    return status;
}

/* "recordings" counts the recordings that run on this connection, and "hooked"
 * says that a script has the preupdate hook. SQLite has one such hook for a
 * connection, and the session extension takes what it finds there for its own. */
int
MachteldSqlChangeset(Tcl_Interp *interp, sqlite3 *db, int (*commit_hook)(void *), int *unchecked,
                     const char **unfinished, int *recordings, int hooked, int objc, Tcl_Obj *const objv[])
{
    static const char *const actions[] = {"apply", "invert", "record", NULL};
    static const char *const policies[] = {"abort", "omit", "replace", NULL};
    enum { APPLY, INVERT, RECORD };
    int action, policy = POLICY_ABORT;
    if (objc < 3) {
        Tcl_WrongNumArgs(interp, 2, objv, "apply|invert|record ...");
        return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[2], actions, "action", 0, &action) != TCL_OK) return TCL_ERROR;
    switch (action) {
    case APPLY:
        if (objc != 4 && objc != 6) {
            Tcl_WrongNumArgs(interp, 3, objv, "?-conflict abort|omit|replace? changeset");
            return TCL_ERROR;
        }
        if (objc == 6) {
            static const char *const options[] = {"-conflict", NULL};
            int option;
            if (Tcl_GetIndexFromObj(interp, objv[3], options, "option", 0, &option) != TCL_OK ||
                Tcl_GetIndexFromObj(interp, objv[4], policies, "conflict policy", 0, &policy) != TCL_OK)
                return TCL_ERROR;
        }
        return apply(interp, db, &(Binding){commit_hook, unchecked, unfinished}, policy, objv[objc - 1]);
    case INVERT:
        if (objc != 4) {
            Tcl_WrongNumArgs(interp, 3, objv, "changeset");
            return TCL_ERROR;
        }
        return invert(interp, objv[3]);
    default: {
        if (objc != 5) {
            Tcl_WrongNumArgs(interp, 3, objv, "tables script");
            return TCL_ERROR;
        }
        if (hooked) {
            return changeset_error(interp, "changeset",
                Tcl_NewStringObj("remove the preupdate hook first: recording needs it", -1));
        }
        ++*recordings;
        int status = record(interp, db, objv[3], objv[4]);
        --*recordings;
        return status;
    }
    }
}
