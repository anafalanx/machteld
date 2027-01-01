/* Extensions called from the pinned SQLite Tcl binding. */
#include "tcl.h"
#include "sqlite3.h"
#include <math.h>
#include <limits.h>
#include <string.h>

static int
parameter_error(Tcl_Interp *interp, int slot, const char *detail)
{
    Tcl_SetObjResult(interp, Tcl_ObjPrintf("SQLite parameter ?%d: %s", slot, detail));
    Tcl_SetErrorCode(interp, "MACHTELD", "SQLITE", "parameter", NULL);
    return TCL_ERROR;
}

/* True for bytes that Tcl can take as a string as they are: valid UTF-8 in
 * which a NUL is written C0 80. Tcl writes it so, and so does the binding for
 * a named variable. */
static int
plain_utf8(const char *text, Tcl_Size length)
{
    const unsigned char *p = (const unsigned char *)text, *end = p + length;
    while (p < end) {
        unsigned char c = *p++;
        if (c >= 0x01 && c < 0x80) continue;
        if (c == 0xC0) {
            if (p == end || *p++ != 0x80) return 0;
            continue;
        }
        /* The second byte rules out overlong forms, surrogates and what lies
         * beyond U+10FFFF. */
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        unsigned char low = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80;
        unsigned char high = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
        if (c < 0xC2 || c > 0xF4 || end - p < more || *p < low || *p > high) return 0;
        for (p++; --more > 0; p++) {
            if ((*p & 0xC0) != 0x80) return 0;
        }
    }
    return 1;
}

/* Bind a list as one value that the table-valued function carray() reads.
 * SQLite takes copies, so nothing here outlives the call. */
static int
bind_array(Tcl_Interp *interp, sqlite3_stmt *statement, int slot, int type, Tcl_Obj *list)
{
    /* The layout that SQLite calls struct iovec. */
    union element { sqlite3_int64 integer; double real; const char *text;
        struct { const void *bytes; size_t length; } blob; };
    Tcl_Size count, length;
    Tcl_Obj **items;
    if (Tcl_ListObjGetElements(interp, list, &count, &items) != TCL_OK || count > INT_MAX)
        return parameter_error(interp, slot, "expected a list");
    int rc = SQLITE_OK;
    /* SQLite asks for a copy of no bytes as of any other, and finds no memory. */
    if (count == 0) {
        rc = sqlite3_carray_bind(statement, slot, (void *)"", 0, type, SQLITE_STATIC);
        return rc == SQLITE_OK ? TCL_OK : parameter_error(interp, slot, sqlite3_errstr(rc));
    }
    size_t size = type == SQLITE_CARRAY_BLOB ? sizeof(union element) : sizeof(sqlite3_int64);
    char *array = Tcl_AttemptAlloc((size_t)count * size);
    const char *problem = array == NULL ? sqlite3_errstr(SQLITE_NOMEM) : NULL;
    for (Tcl_Size i = 0; i < count && problem == NULL; i++) {
        union element value = {.integer = 0};
        void *number;
        int kind;
        switch (type) {
        case SQLITE_CARRAY_INT64:
            if (Tcl_GetNumberFromObj(NULL, items[i], &number, &kind) != TCL_OK || kind != TCL_NUMBER_INT)
                problem = "expected a list of signed 64-bit integers";
            else value.integer = *(Tcl_WideInt *)number;
            break;
        case SQLITE_CARRAY_DOUBLE:
            if (Tcl_GetDoubleFromObj(NULL, items[i], &value.real) != TCL_OK || isnan(value.real))
                problem = "expected a list of numbers representable as SQLite REAL";
            break;
        case SQLITE_CARRAY_TEXT:
            /* A C string ends at its first NUL. Tcl writes a NUL as C0 80 and
             * a lone surrogate as ED A0-BF xx, which are not UTF-8. */
            value.text = Tcl_GetStringFromObj(items[i], &length);
            if (!plain_utf8(value.text, length) || strstr(value.text, "\xC0\x80") != NULL)
                problem = "expected a list of valid Unicode texts without NUL";
            break;
        default:
            value.blob.bytes = Tcl_GetBytesFromObj(NULL, items[i], &length);
            value.blob.length = (size_t)length;
            if (value.blob.bytes == NULL) problem = "expected a list of byte strings";
        }
        memcpy(array + (size_t)i * size, &value, size);
    }
    if (problem == NULL) {
        rc = sqlite3_carray_bind(statement, slot, array, (int)count, type, SQLITE_TRANSIENT);
        if (rc != SQLITE_OK) problem = sqlite3_errstr(rc);
    }
    Tcl_Free(array);
    return problem == NULL ? TCL_OK : parameter_error(interp, slot, problem);
}

int
MachteldSqlBind(Tcl_Interp *interp, sqlite3_stmt *statement, int slot,
                Tcl_Obj *parameters, int required)
{
    static const char *const types[] = {"null", "integer", "real", "text", "blob",
        "integers", "reals", "texts", "blobs", NULL};
    enum { SQL_NULL, SQL_INTEGER, SQL_REAL, SQL_TEXT, SQL_BLOB,
        SQL_INTEGERS, SQL_REALS, SQL_TEXTS, SQL_BLOBS };
    Tcl_Obj *key = Tcl_NewIntObj(slot);
    Tcl_IncrRefCount(key);
    Tcl_Obj *entry = NULL;
    int status = Tcl_DictObjGet(interp, parameters, key, &entry);
    Tcl_DecrRefCount(key);
    if (status != TCL_OK) return TCL_ERROR;
    if (entry == NULL) {
        if (required) return parameter_error(interp, slot, "missing binding");
        /* SQLite reports the same NULL name for a bare ? and an unused gap.
         * Clear any value left by an earlier use of this cached statement. */
        int rc = sqlite3_bind_null(statement, slot);
        if (rc != SQLITE_OK) return parameter_error(interp, slot, sqlite3_errstr(rc));
        return TCL_OK;
    }
    Tcl_Size length;
    Tcl_Obj **parts;
    int type;
    if (Tcl_ListObjGetElements(interp, entry, &length, &parts) != TCL_OK ||
        length < 1 || Tcl_GetIndexFromObj(interp, parts[0], types, "type", TCL_EXACT, &type) != TCL_OK ||
        length != (type == SQL_NULL ? 1 : 2)) {
        return parameter_error(interp, slot,
            "expected {null}, {integer|real|text|blob value} or {integers|reals|texts|blobs list}");
    }
    int rc;
    switch (type) {
    case SQL_INTEGER: {
        void *number;
        int kind;
        if (Tcl_GetNumberFromObj(interp, parts[1], &number, &kind) != TCL_OK || kind != TCL_NUMBER_INT)
            return parameter_error(interp, slot, "expected a signed 64-bit integer");
        rc = sqlite3_bind_int64(statement, slot, *(Tcl_WideInt *)number);
        break;
    }
    case SQL_REAL: {
        double number;
        if (Tcl_GetDoubleFromObj(interp, parts[1], &number) != TCL_OK || isnan(number))
            return parameter_error(interp, slot, "expected a number representable as SQLite REAL");
        rc = sqlite3_bind_double(statement, slot, number);
        break;
    }
    case SQL_TEXT: {
        const char *input = Tcl_GetStringFromObj(parts[1], &length);
        Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
        Tcl_DString bytes;
        status = Tcl_UtfToExternalDStringEx(interp, utf8, input, length, TCL_ENCODING_PROFILE_STRICT, &bytes, NULL);
        Tcl_FreeEncoding(utf8);
        if (status != TCL_OK) {
            Tcl_DStringFree(&bytes);
            return parameter_error(interp, slot, "text must be valid Unicode");
        }
        rc = sqlite3_bind_text64(statement, slot, Tcl_DStringValue(&bytes),
                (sqlite3_uint64)Tcl_DStringLength(&bytes), SQLITE_TRANSIENT, SQLITE_UTF8);
        Tcl_DStringFree(&bytes);
        break;
    }
    case SQL_BLOB: {
        const unsigned char *bytes = Tcl_GetBytesFromObj(interp, parts[1], &length);
        if (bytes == NULL) return parameter_error(interp, slot, "expected bytes");
        rc = sqlite3_bind_blob64(statement, slot, bytes, (sqlite3_uint64)length, SQLITE_TRANSIENT);
        break;
    }
    case SQL_INTEGERS: return bind_array(interp, statement, slot, SQLITE_CARRAY_INT64, parts[1]);
    case SQL_REALS: return bind_array(interp, statement, slot, SQLITE_CARRAY_DOUBLE, parts[1]);
    case SQL_TEXTS: return bind_array(interp, statement, slot, SQLITE_CARRAY_TEXT, parts[1]);
    case SQL_BLOBS: return bind_array(interp, statement, slot, SQLITE_CARRAY_BLOB, parts[1]);
    default:
        rc = sqlite3_bind_null(statement, slot);
    }
    if (rc != SQLITE_OK) return parameter_error(interp, slot, sqlite3_errstr(rc));
    return TCL_OK;
}

/* A text for "db eval" and its kin, which make the best of invalid bytes. */
Tcl_Obj *
MachteldSqlColumnText(sqlite3_stmt *statement, int column)
{
    const unsigned char *text = sqlite3_column_text(statement, column);
    if (text == NULL) return Tcl_NewObj();
    int length = sqlite3_column_bytes(statement, column);
    if (plain_utf8((const char *)text, length)) return Tcl_NewStringObj((const char *)text, length);
    Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
    Tcl_DString value;
    Tcl_ExternalToUtfDString(utf8, (const char *)text, length, &value);
    Tcl_FreeEncoding(utf8);
    return Tcl_DStringToObj(&value);
}

/* Decode a SQLite UTF-8 value without silently replacing invalid bytes. */
static Tcl_Obj *
decode_utf8(Tcl_Interp *interp, Tcl_Encoding encoding, const char *bytes, Tcl_Size length)
{
    Tcl_DString result;
    if (Tcl_ExternalToUtfDStringEx(interp, encoding, bytes, length,
            TCL_ENCODING_PROFILE_STRICT, &result, NULL) != TCL_OK) {
        Tcl_DStringFree(&result);
        Tcl_SetErrorCode(interp, "MACHTELD", "SQLITE", "text", NULL);
        return NULL;
    }
    return Tcl_DStringToObj(&result);
}

static int
sql_error(Tcl_Interp *interp, const char *operation, const char *message)
{
    Tcl_SetObjResult(interp, Tcl_NewStringObj(message, -1));
    Tcl_SetErrorCode(interp, "MACHTELD", "SQLITE", operation, NULL);
    return TCL_ERROR;
}

int
MachteldSqlInspect(Tcl_Interp *interp, sqlite3 *db, Tcl_Obj *sql)
{
    Tcl_Size length;
    const char *input = Tcl_GetStringFromObj(sql, &length);
    Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
    Tcl_DString encoded;
    sqlite3_stmt *statement = NULL;
    Tcl_Obj *result = Tcl_NewDictObj();
    Tcl_IncrRefCount(result);
    int status = TCL_ERROR;
    if (Tcl_UtfToExternalDStringEx(interp, utf8, input, length,
            TCL_ENCODING_PROFILE_STRICT, &encoded, NULL) != TCL_OK) {
        sql_error(interp, "inspect", "SQL must be valid Unicode");
        goto done;
    }
    const char *bytes = Tcl_DStringValue(&encoded);
    length = Tcl_DStringLength(&encoded);
    if (length > INT_MAX || memchr(bytes, 0, (size_t)length) != NULL) {
        sql_error(interp, "inspect", "SQL exceeds the prepare limit or contains NUL");
        goto done;
    }
    const char *tail = NULL;
    if (sqlite3_prepare_v3(db, bytes, (int)length, 0, &statement, &tail) != SQLITE_OK) {
        sql_error(interp, "inspect", sqlite3_errmsg(db));
        goto done;
    }
    Tcl_Obj *suffix = decode_utf8(interp, utf8, tail, length - (tail - bytes));
    if (suffix == NULL) goto done;
    Tcl_Obj *columns = Tcl_NewListObj(0, NULL);
    Tcl_Obj *origins = Tcl_NewListObj(0, NULL);
    Tcl_Obj *parameters = Tcl_NewListObj(0, NULL);
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("tail", -1), suffix);
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("columns", -1), columns);
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("origins", -1), origins);
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("parameters", -1), parameters);
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("statement", -1), Tcl_NewBooleanObj(statement != NULL));
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("readonly", -1),
            Tcl_NewBooleanObj(statement && sqlite3_stmt_readonly(statement)));
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("explain", -1),
            Tcl_NewIntObj(statement ? sqlite3_stmt_isexplain(statement) : 0));
    if (statement) {
        for (int i = 0; i < sqlite3_column_count(statement); i++) {
            const char *name = sqlite3_column_name(statement, i);
            if (name == NULL) {
                sql_error(interp, "inspect", sqlite3_errstr(SQLITE_NOMEM));
                goto done;
            }
            Tcl_Obj *column = decode_utf8(interp, utf8, name, -1);
            if (column == NULL) goto done;
            Tcl_ListObjAppendElement(NULL, columns, column);
            /* Without a name it is an expression and comes from no column. */
            const char *parts[] = {sqlite3_column_database_name(statement, i),
                sqlite3_column_table_name(statement, i), sqlite3_column_origin_name(statement, i)};
            Tcl_Obj *origin = Tcl_NewListObj(0, NULL);
            Tcl_ListObjAppendElement(NULL, origins, origin);
            for (int part = 0; part < 3 && parts[2] != NULL; part++) {
                Tcl_Obj *text = decode_utf8(interp, utf8, parts[part], -1);
                if (text == NULL) goto done;
                Tcl_ListObjAppendElement(NULL, origin, text);
            }
        }
        int count = sqlite3_bind_parameter_count(statement);
        for (int slot = 1; slot <= count; slot++) {
            const char *name = sqlite3_bind_parameter_name(statement, slot);
            Tcl_Obj *parameter = name ? decode_utf8(interp, utf8, name, -1) : Tcl_NewObj();
            if (parameter == NULL) goto done;
            Tcl_ListObjAppendElement(NULL, parameters, parameter);
        }
    }
    Tcl_SetObjResult(interp, result);
    status = TCL_OK;
done:
    sqlite3_finalize(statement);
    Tcl_DStringFree(&encoded);
    Tcl_FreeEncoding(utf8);
    Tcl_DecrRefCount(result);
    return status;
}

/* What reading a result needs besides the statement. These objects are made
 * once for all rows, and every cell that needs one shares it. */
typedef struct {
    Tcl_Interp *interp;
    Tcl_Encoding utf8;
    Tcl_Obj *null;      /* an SQL NULL as the caller sees it */
    Tcl_Obj *tags[5];   /* for typed values, by SQLITE_INTEGER to SQLITE_BLOB */
} SqlReader;

static void
open_reader(SqlReader *reader, Tcl_Interp *interp, int typed, const char *nullText)
{
    static const char *const names[] = {"null", "integer", "real", "text", "blob"};
    *reader = (SqlReader){.interp = interp, .utf8 = Tcl_GetEncoding(NULL, "utf-8")};
    if (typed) {
        for (int i = 0; i < 5; i++) {
            reader->tags[i] = Tcl_NewStringObj(names[i], -1);
            Tcl_IncrRefCount(reader->tags[i]);
        }
        reader->null = Tcl_NewListObj(1, reader->tags);
    } else {
        reader->null = Tcl_NewStringObj(nullText, -1);
    }
    Tcl_IncrRefCount(reader->null);
}

static void
close_reader(SqlReader *reader)
{
    Tcl_FreeEncoding(reader->utf8);
    Tcl_DecrRefCount(reader->null);
    for (int i = 0; i < 5 && reader->tags[i] != NULL; i++) Tcl_DecrRefCount(reader->tags[i]);
}

static Tcl_Obj *
text_value(Tcl_Interp *interp, Tcl_Encoding utf8, const unsigned char *text, int length)
{
    const char *bytes = (const char *)text;
    if (bytes == NULL) {
        sql_error(interp, "text", sqlite3_errstr(SQLITE_NOMEM));
        return NULL;
    }
    return plain_utf8(bytes, length) ? Tcl_NewStringObj(bytes, length)
        : decode_utf8(interp, utf8, bytes, length);
}

/* One cell of the row at hand. NULL leaves an error in the interpreter. */
static Tcl_Obj *
read_cell(const SqlReader *reader, sqlite3_stmt *statement, int column)
{
    Tcl_Obj *value;
    int type = sqlite3_column_type(statement, column);
    switch (type) {
    case SQLITE_INTEGER:
        value = Tcl_NewWideIntObj(sqlite3_column_int64(statement, column));
        break;
    case SQLITE_FLOAT:
        value = Tcl_NewDoubleObj(sqlite3_column_double(statement, column));
        break;
    case SQLITE_TEXT: {
        /* The length is that of the UTF-8 form, so the text is asked for first. */
        const unsigned char *text = sqlite3_column_text(statement, column);
        value = text_value(reader->interp, reader->utf8, text, sqlite3_column_bytes(statement, column));
        if (value == NULL) return NULL;
        break;
    }
    case SQLITE_BLOB: {
        const void *bytes = sqlite3_column_blob(statement, column);
        if (bytes == NULL && sqlite3_errcode(sqlite3_db_handle(statement)) == SQLITE_NOMEM) {
            sql_error(reader->interp, "blob", sqlite3_errstr(SQLITE_NOMEM));
            return NULL;
        }
        value = Tcl_NewByteArrayObj(bytes, sqlite3_column_bytes(statement, column));
        break;
    }
    default:
        return reader->null;
    }
    if (reader->tags[0] == NULL) return value;
    Tcl_Obj *parts[] = {reader->tags[type], value};
    return Tcl_NewListObj(2, parts);
}

/* Append the cells of the row at hand. Their number is asked for each time: a
 * statement whose tables changed since it was prepared is prepared again. */
static int
append_cells(const SqlReader *reader, sqlite3_stmt *statement, Tcl_Obj *list)
{
    int count = sqlite3_data_count(statement);
    for (int i = 0; i < count; i++) {
        Tcl_Obj *cell = read_cell(reader, statement, i);
        if (cell == NULL) return TCL_ERROR;
        Tcl_ListObjAppendElement(NULL, list, cell);
    }
    return TCL_OK;
}

/* The eval context owns one reference until it advances or finalizes. */
int
MachteldSqlTypedRow(Tcl_Interp *interp, sqlite3_stmt *statement, Tcl_Obj **out)
{
    SqlReader reader;
    Tcl_Obj *row = Tcl_NewListObj(sqlite3_data_count(statement), NULL);
    Tcl_IncrRefCount(row);
    open_reader(&reader, interp, 1, NULL);
    int status = append_cells(&reader, statement, row);
    close_reader(&reader);
    if (status == TCL_OK) *out = row;
    else Tcl_DecrRefCount(row);
    return status;
}

/* All rows of a result at once: a list of rows, or one flat list of cells.
 * "step" gives TCL_OK with the statement at a row, TCL_BREAK after the last
 * one and TCL_ERROR otherwise. The result is set only after the last row, so
 * that an error in the middle leaves no part of the rows behind. */
int
MachteldSqlRows(Tcl_Interp *interp, int typed, int flat, const char *nullText,
                int (*step)(void *, sqlite3_stmt **), void *context)
{
    SqlReader reader;
    open_reader(&reader, interp, typed, nullText);
    Tcl_Obj *rows = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(rows);
    sqlite3_stmt *statement;
    int status;
    while ((status = step(context, &statement)) == TCL_OK) {
        Tcl_Obj *row = rows;
        if (!flat) {
            row = Tcl_NewListObj(sqlite3_data_count(statement), NULL);
            Tcl_ListObjAppendElement(NULL, rows, row);
        }
        if (append_cells(&reader, statement, row) != TCL_OK) {
            status = TCL_ERROR;
            break;
        }
    }
    if (status == TCL_BREAK) {
        Tcl_SetObjResult(interp, rows);
        status = TCL_OK;
    }
    Tcl_DecrRefCount(rows);
    close_reader(&reader);
    return status;
}

/* A value that SQLite passes to a callback, as "db eval" gives one. */
Tcl_Obj *
MachteldSqlValue(Tcl_Interp *interp, sqlite3_value *value, const char *nullText)
{
    switch (sqlite3_value_type(value)) {
    case SQLITE_INTEGER: return Tcl_NewWideIntObj(sqlite3_value_int64(value));
    case SQLITE_FLOAT: return Tcl_NewDoubleObj(sqlite3_value_double(value));
    case SQLITE_BLOB: {
        const void *bytes = sqlite3_value_blob(value);
        return Tcl_NewByteArrayObj(bytes, sqlite3_value_bytes(value));
    }
    case SQLITE_TEXT: {
        const unsigned char *text = sqlite3_value_text(value);
        Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
        Tcl_Obj *result = text_value(interp, utf8, text, sqlite3_value_bytes(value));
        Tcl_FreeEncoding(utf8);
        return result;
    }
    default: return Tcl_NewStringObj(nullText, -1);
    }
}

/* FTS3 and FTS4 come with a function that takes the address of a tokenizer
 * from a bound blob: eight bytes in a variable that SQL text names would do to
 * end the process, or worse. No tokenizer can be made in Tcl, so nothing needs
 * it, and a new connection goes without. */
int
MachteldSqlOpened(sqlite3 *db)
{
    for (int arguments = 1; arguments <= 2; arguments++) {
        int rc = sqlite3_create_function(db, "fts3_tokenizer", arguments, SQLITE_UTF8, NULL, NULL, NULL, NULL);
        if (rc != SQLITE_OK) return rc;
    }
    return SQLITE_OK;
}
