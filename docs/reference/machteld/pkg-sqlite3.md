---
id: machteld/package/sqlite3
type: package
title: SQLite connections, inspection, typed queries, changesets and FTS5
summary: Inspect statements, bind parameters and lists, read all rows at once or storage-class-tagged values, record and undo changes, and use every capability of the shared SQLite engine.
commands: sqlite3, package require sqlite3, sqlite3 eval, sqlite3 eval -parameters, sqlite3 eval -typed, sqlite3 rows, sqlite3 rows -typed, sqlite3 inspect, sqlite3 readonly, sqlite3 changeset, sqlite3 preupdate, carray, FTS5, FTS4, rtree, geopoly, percentile, trigram, ::sqlite3
---

# SQLite connections, inspection, typed queries, changesets and FTS5

## Open a database

`package require sqlite3` loads the SQLite 3.53.4 Tcl binding. `sqlite3 db filename ?option value ...?` creates the Tcl command `db`. Use `:memory:` for an in-memory database and `db close` to release it. Choose a fresh command name. Each connection owns its transaction, busy handler and prepared statements. Workers open their own connections.

A filename may be longer than 260 characters, here as in `ATTACH` and `backup`, and SQLite's journals beside it too. For such a file `PRAGMA database_list` shows the long form of Windows, which begins with `\\?\`. With `-vfs win32` the old limit holds.

| Open option | Purpose |
| --- | --- |
| `-readonly boolean`, `-create boolean` | Control file access and creation. Use `-readonly 1 -create 0` to open an existing database for reading. |
| `-foreignkeys boolean`, `-defensive boolean` | Request foreign-key enforcement and SQLite defensive mode individually. The binding applies each specified setting and reads it back before it publishes the command. Omitting them retains the engine defaults. |
| `-uri boolean`, `-nofollow boolean`, `-vfs name` | Enable URI filenames, reject following symbolic links at open, or choose a registered SQLite virtual filesystem. |
| `-nomutex boolean`, `-fullmutex boolean` | Select SQLite's per-connection mutex policy. Keep the Tcl command on its interpreter thread. |

`sqlite3 -version` and `sqlite3 -sourceid` identify the engine. `sqlite3 -has-codec` returns 0. `db config enable_fkey` and `db config defensive` report the effective safeguards.

`db readonly ?schema?` reports whether SQLite opened that database read-only. It defaults to `main` and accepts attached schema names. An unknown schema raises `MACHTELD SQLITE schema`. The result describes SQLite's open mode. A transaction, lock, authorizer or filesystem error can still prevent a write.

The host registers `sqlite3` in the initialized script or archive interpreter
and in each supervised worker. A plain `interp create` child starts without
this registration. Run database work in an initialized interpreter and open
its connection there.

## Inspect one statement

`db inspect sql` prepares the first statement on this connection, collects its metadata and finalizes it without stepping it. SQLite parses SQL under the connection's schema and authorizer, including quoted delimiters, comments and trigger bodies. The result is a Tcl dictionary.

| Key | Value |
| --- | --- |
| `statement` | Boolean. Empty input, comments and empty statements alone produce 0. |
| `tail` | Exact unprepared SQL after the statement. This can contain whitespace, comments or additional statements. Pass the tail back to inspect to check for a second statement. |
| `readonly` | SQLite's statement-level read-only flag. This describes direct database writes. Functions and virtual tables may have additional effects. |
| `explain` | 0 for ordinary SQL, 1 for EXPLAIN, 2 for EXPLAIN QUERY PLAN. |
| `columns` | Result column labels from left to right, including duplicates. |
| `origins` | One element for each of these columns: a list of the schema, the table and the column that the value comes from, or an empty list for an expression. |
| `parameters` | One list element per slot, through the largest slot number. Element zero describes slot 1. SQLite supplies names such as `?3`, `:name`, `@name` or `$name`. Empty entries can represent either a bare `?` or a gap before a numbered slot. Repeated names share a slot. |

When `statement` is 0, the two flags are 0 and the lists are empty. Invalid SQL, a NUL in SQL or a denied prepare raises `MACHTELD SQLITE inspect`. Some PRAGMAs take effect during preparation. Apply the connection authorizer **before** inspecting SQL that is subject to application policy. Inspection leaves parameter values unbound. A later execution prepares or reuses its own statement and can fail if the database has changed.

```tcl
set info [db inspect {SELECT title FROM books WHERE id=?3; -- lookup}]
set fields [dict get $info columns]
set more [db inspect [dict get $info tail]]
if {[dict get $more statement]} {error "expected one SQL statement"}
```

## Query and bind

`db eval ?-typed? ?-parameters bindings? ?-asdict? ?-withoutnulls? sql ?rowName? ?script?` returns a flat Tcl list in row and column order when there is no script. A row script runs in its caller's context. Give a name for a row array, or combine a row name with `-asdict` for a dictionary. `-withoutnulls` omits SQL NULL fields in a named row array or dictionary. `db onecolumn sql` returns the first column of the first row. `db exists sql` reports whether SQL produced a row.

A binding maps the positive decimal slot number to a typed Tcl list. Write `?1`, `?3` and so on in braced SQL. Each explicit numbered slot needs an entry when using `-parameters`. A bare `?` takes the next slot and defaults to SQL NULL if omitted. Gaps need no binding, and repeated uses of a slot read the same value. SQLite identifies the placeholders during preparation, including when the text contains comments or quoted question marks. Named SQLite placeholders keep their upstream variable binding.

| Binding | SQLite value |
| --- | --- |
| `{null}` | SQL NULL |
| `{integer value}` | Signed 64-bit integer |
| `{real value}` | Floating-point number, excluding NaN |
| `{text value}` | Valid Unicode encoded as UTF-8, preserving embedded NUL |
| `{blob bytes}` | Binary data, including an empty bytearray |
| `{integers list}`, `{reals list}`, `{texts list}`, `{blobs list}` | An array for the table-valued function `carray`. Each element must be of the kind, and a text in an array cannot contain NUL. |

`-typed` returns every result cell in the same tagged form. SQLite supplies its actual storage class for each row and column. The result of `db eval -typed {SELECT NULL, '', X'', 7, 7.0}` is the list `null {text {}} {blob {}} {integer 7} {real 7.0}`. The cell `null` is a one-element Tcl list. An integer is a signed 64-bit Tcl integer, a real is a Tcl double, text is valid UTF-8 decoded to Tcl (including embedded NUL) and a blob is a Tcl bytearray. The connection's `nullvalue` setting affects ordinary evaluation. Typed callbacks receive these tagged cells in the usual row variables. To retain duplicate column labels by position, use the flat result and the `columns` list from inspection.

An array binding gives a whole list to a query: `db rows -parameters {1 {integers {3 5 8}}} {SELECT name FROM item WHERE id IN carray(?1)}`. Outside `carray` such a value is SQL NULL.

With `-typed`, malformed UTF-8 in a SQLite TEXT value raises `MACHTELD SQLITE text` before that row's callback. Ordinary evaluation makes the best of such bytes. To retrieve its original bytes, select `CAST(column AS BLOB)`. A conversion error can occur after earlier rows have run their callbacks. Use an explicit transaction when writes must roll back together.

```tcl
package require sqlite3
sqlite3 catalog :memory: -foreignkeys 1 -defensive 1
try {
    catalog eval {CREATE VIRTUAL TABLE books USING fts5(title, tokenize='trigram')}
    catalog eval -parameters {3 {text Kitchen-Garden}} {INSERT INTO books(title) VALUES(?3)}
    set bindings [dict create 8 [list text itch]]
    puts [catalog eval -parameters $bindings {SELECT title FROM books WHERE books MATCH ?8}]
} finally {catalog close}
```

FTS5 can index its own content or share row IDs with application tables through an external-content index. The application maintains or rebuilds an external-content index when rows change. The file, SQLite engine and FTS5 implementation are shared with `store`. Each API uses a separate connection.

## All rows at once

`db rows ?-parameters bindings? ?-typed? sql` runs SQL and returns all rows as a list of lists. It is the fast way to bring a result into Tcl. Values stand in column order, so that equal column names do no harm, and `db inspect` gives the names. Bindings and named variables work as in `db eval`. Without `-typed` a row holds plain values, with SQL NULL as the connection's `nullvalue`. With `-typed` each value is a tagged cell. Several statements run one after the other and add their rows to the one list.

The command returns every row or raises an error. When a statement fails, a value is no valid UTF-8, or `interrupt` or a progress callback stops the query, no row is returned. What statements before the error have changed stays changed, as with `db eval`. Use a transaction where that matters.

```tcl
set found [db rows -parameters {1 {text bolt} 2 {integer 10}} {
    SELECT id, name, price FROM item WHERE name=?1 ORDER BY id LIMIT ?2
}]
foreach row $found {lassign $row id name price}
```

The whole result is in memory at once. For a result without a bound use a row script or pages with `LIMIT`.

## Record, undo and apply changes

A changeset is a value that says which rows were inserted, updated and deleted. It can be kept, sent to another copy of the database, applied there, or turned around to undo.

| Command | Result |
| --- | --- |
| `db changeset record tables script` | Runs the script and returns the changeset of what this connection changed meanwhile in the named tables of `main`. Cascades and triggers count. An empty bytearray means that nothing changed. |
| `db changeset invert changeset` | The changeset that takes these changes back. |
| `db changeset apply ?-conflict abort\|omit\|replace? changeset` | Makes the changes in `main`, all of them or none, and returns the number of conflicts. |

```tcl
set step [db changeset record {item stock} {
    db eval {UPDATE item SET price=price*1.1; DELETE FROM stock WHERE n=0}
}]
db changeset apply [db changeset invert $step]   ;# undo
db changeset apply $step                         ;# redo
```

- `record` names ordinary tables. A name that is no table, a view or a virtual table raises `MACHTELD SQLITE table`. A table without a primary key is recorded by its rowid, and raises the same error when it has a column named `_rowid_`, which hides that. A row whose primary key holds NULL is passed over. When the script raises an error, that is the result, and its changes stay as the script left them.
- A conflict is a change that does not find the row as it was, or that a constraint or a trigger refuses. With `abort`, the default, it raises `MACHTELD SQLITE conflict` and nothing is changed. `omit` leaves such changes out. `replace` lets them win where a row is in the way or has other values, leaves out those whose row is not there, and raises the error for what a constraint or a trigger refuses.
- Some errors leave nothing changed under every policy. A trigger with `RAISE(ROLLBACK)`, a constraint with `ON CONFLICT ROLLBACK` and changes that would break foreign keys raise `MACHTELD SQLITE conflict`. A table that is missing or has other columns raises `MACHTELD SQLITE table`. Bytes that are no changeset, an interrupt and a commit that fails raise `MACHTELD SQLITE changeset`. As with any statement, a rollback or an interrupt can take the transaction around the command with it.
- Triggers run while changes are applied. When rows exchange the values of a unique column, all changes are taken back and applied once more, and SQLite then deletes such a row and inserts it with its new values. What the triggers wrote the first time is taken back too, but a function of the application that they call runs again. When the changeset holds what the triggers did too, turn them off meanwhile with `db config enable_trigger 0`.
- Recording uses the connection's preupdate hook, so a recording and `db preupdate hook` exclude each other.

Applying a changeset writes to the database. Take one only from where you would take the rows.

## What the engine has

| Capability | How SQL reaches it |
| --- | --- |
| Full-text search | `fts5` with its `trigram` tokenizer. `fts4` and `fts3`, with `AND`, `OR`, `NOT` and parentheses, for databases that have such tables. |
| Ranges and shapes | `rtree` and `rtree_i32` for boxes in one to five dimensions, `geopoly` for polygons. |
| Mathematics | `sin`, `exp`, `ln`, `log`, `pow`, `sqrt`, `ceil`, `floor`, `mod`, `pi` and the others of SQLite's list. |
| Statistics | `median`, `percentile`, `percentile_cont` and `percentile_disc`. |
| Lists from Tcl | `carray`, with an array binding. |
| JSON | `json_extract`, `json_each`, `jsonb` and the others. |
| Similar names | `soundex`. |
| Space and work | The tables `dbstat` (pages of each table and index) and `sqlite_stmt` (prepared statements and their counters), and the functions `bytecode(sql)`, `tables_used(sql)` and `sqlite_offset(column)`. Only SQL of the application reads these tables: a view, a trigger or a full-text index over one of them raises an error, since each can come with a file from someone else. |

These are left off:

| Left off | Why |
| --- | --- |
| Loadable extensions, `fts3_tokenizer`, `sqlite_dbpage` | SQL text could run code, hand over an address or overwrite raw pages. |
| Shared cache and with it `unlock_notify`, the deprecated interfaces | SQLite advises against them. |
| `STAT4` | After `ANALYZE` a statement's plan would depend on the values bound to it. |
| Counters for each step of a statement, comments in `EXPLAIN` | They slow down every statement. |
| Unknown functions in `EXPLAIN` | The plan of a misspelt function would pass for one. |
| `DELETE ... LIMIT`, `WITHIN GROUP` | The amalgamation's parser is generated without them. Use a subquery with `LIMIT`, and `percentile_cont(value, 0.5)`. |
| `generate_series`, `decimal`, ICU, the formatter of `db format` | They are not part of the amalgamation. A recursive query counts, and `db function` and `db collate` add what an application needs. |
| Snapshots, resumable bulk updates, normalized SQL | Only C reaches them. |

SQLite advises to open a file from someone else with `-defensive 1` and then `db config trusted_schema 0`, so that views and triggers in the file cannot call the application's own functions. An FTS5 table in it can still name one of these for its `rank`. Write `ORDER BY bm25(table)` there, and not `ORDER BY rank`.

## Connection operations

| Methods on `db` | Use |
| --- | --- |
| `transaction ?deferred\|immediate\|exclusive? script`, `interrupt` | Group work in a transaction or request cancellation of active SQL. Nested transactions use savepoints. |
| `config ?option? ?boolean?`, `busy callback`, `timeout milliseconds`, `progress n callback` | Inspect or change connection behavior, configure waiting for locks or install progress callbacks. |
| `cache flush`, `cache size n`, `complete sql`, `version` | Manage prepared-statement caching, check whether SQL text is complete or read the engine version. |
| `changes`, `total_changes`, `last_insert_rowid`, `status step\|sort\|autoindex\|vmstep`, `errorcode`, `erroroffset` | Read connection statistics and diagnostics. |
| `nullvalue ?string?`, `bind_fallback ?callback?` | Choose the Tcl rendering of SQL NULL or the callback for otherwise unresolved named parameters. |
| `copy conflict table filename ?separator? ?nullMarker?`, `incrblob ?-readonly? ?schema? table column rowid` | Import delimited rows or open an incremental BLOB channel. Close the channel after use. |
| `backup ?schema? filename`, `restore ?schema? filename` | Copy database contents into a file or into the current connection. For create-only verified publication use `machteld/package/sqlite`. |
| `serialize ?schema?`, `deserialize ?-maxsize bytes? ?-readonly boolean? ?schema? bytes` | Export or load a database image as a bytearray. |
| `collate name script`, `collation_needed script`, `function name ?options? script` | Define a collation or SQL function in Tcl. Function options include `-argcount`, `-deterministic`, `-directonly`, `-innocuous` and `-returntype`. |
| `authorizer`, `commit_hook`, `rollback_hook`, `update_hook`, `wal_hook`, `trace_v2` | Install callbacks on this connection. Use `trace_v2 ?callback? ?mask?` for statement tracing and profiling. |
| `close` | Delete the command and release the connection. |

Use `trace_v2` for trace and profile events. Legacy `trace` and `profile` may accept a callback without delivering events. The compatibility operations `-key` and `rekey` do not encrypt data. The `format` (query result formatter), `unlock_notify` and `enable_load_extension` operations report that the requested feature is unavailable in this build.

## Connection callbacks

The connection calls Tcl synchronously. Use a fully qualified command prefix when installing a callback. Pass an empty script to remove an installed hook. An update notification can precede a rollback.

| Registration | Arguments appended to the callback | Result |
| --- | --- | --- |
| `db authorizer prefix` | `action detail1 detail2 schema triggerOrView` at SQL preparation. For `SQLITE_READ`, the details identify the table and column. Unused fields are empty. | Return the literal `SQLITE_OK` to allow the action, `SQLITE_DENY` to reject the statement, or `SQLITE_IGNORE` for action-specific suppression. Ignoring a column read supplies SQL NULL. |
| `db commit_hook script` | None | Return integer 0 to allow the commit. A nonzero integer or Tcl error rolls the transaction back. |
| `db rollback_hook script` | None | Notification after rollback. The hook has no veto. |
| `db update_hook prefix` | `operation schema table rowid` for changes to rowid tables. The operation is `INSERT`, `UPDATE` or `DELETE`. | Notification only. SQLite omits some changes, including those to WITHOUT ROWID tables. |
| `db preupdate hook prefix` | `operation schema table oldRowid newRowid` before each change to an ordinary table. In a WITHOUT ROWID table the rowids mean nothing. | Notification only. Inside the callback `db preupdate count` gives the number of columns, `db preupdate old n` and `db preupdate new n` the values of column `n` from 0 on, and `db preupdate depth` how deep in triggers the change lies. There is no old row for an `INSERT` and no new one for a `DELETE`. The callback must not use the connection otherwise. |
| `db wal_hook prefix` | `schema frameCount` after a write commits in WAL mode. The count is the number of frames in the WAL. | Return integer 0 for success. A SQLite error code can reach the caller after the transaction has committed. |
| `db busy prefix` | `attempt`, starting at zero | Return 0 to retry the lock or a nonzero integer to give up. Installing `db timeout milliseconds` replaces this handler. |
| `db progress n script` | None, about every `n` SQLite virtual-machine instructions | Return 0 to continue. A nonzero integer or Tcl error interrupts the query. |
| `db bind_fallback prefix` | The unresolved named SQL parameter, including its prefix | Return the value to bind, or raise a Tcl error to reject the query. The usual behavior for an unresolved variable is to bind SQL NULL. |

For example, an application can record which row changed and discard those notifications if its transaction rolls back.

```tcl
sqlite3 db :memory:
try {
    db eval {CREATE TABLE notes(title TEXT)}
    set ::changes {}
    db update_hook [list lappend ::changes]
    db eval {INSERT INTO notes VALUES ('first')}
    puts $::changes
    # INSERT main notes 1
} finally {db close}
```

## SQL functions and collations

`db function name ?-argcount n? ?-deterministic? ?-directonly? ?-innocuous? ?-returntype type? prefix` appends the SQL arguments in order. Tcl receives bytearrays for BLOBs and the connection's `nullvalue` string for SQL NULL. A callback error fails the SQL expression. The default return type `any` chooses a storage class from the Tcl object's internal type. The explicit types are `integer`, `real`, `text` and `blob`. An `integer` result that cannot convert to a wide integer falls back to real and then text. A `real` result that cannot convert to a double falls back to text. A callback that completes with Tcl's break code produces SQL NULL.

For example, `db function lower_label -argcount 1 -deterministic -returntype text {string tolower}` registers a scalar function for `SELECT lower_label('North')`. Specify `-directonly` to restrict use to top-level SQL. Declare `-deterministic` only when the same inputs always produce the same result and `-innocuous` only when the function has no side effects or access to sensitive information.

`db collate name prefix` calls `prefix left right`. Return a negative integer, zero or a positive integer for the sort order. `db collation_needed prefix` calls `prefix name` when SQL requests an unknown collation, giving the application a chance to register it.

## Trace and profile events

`db trace_v2 prefix ?mask?` accepts a Tcl list with any of the four event names below, or their numerical bit values. The default is `statement`. Use `db trace_v2 {}` to stop. The callback receives the listed arguments directly. Select one event type when the argument shapes would otherwise be ambiguous.

| Mask | Callback arguments |
| --- | --- |
| `statement` (1) | An opaque statement identifier and the SQL text. Trigger execution can supply a comment in place of the top-level SQL. |
| `profile` (2) | The statement identifier and the approximate elapsed time in nanoseconds. |
| `row` (4) | The identifier of the statement that produced the row. |
| `close` (8) | The opaque database connection identifier. |

The callback result is ignored. Use the identifiers only to correlate events during the lifetime of their objects. For example, `db trace_v2 [list lappend ::timings] profile` appends a statement identifier and duration to `::timings` when a statement finishes.

## Errors and lifetime

Missing or malformed numbered values raise `MACHTELD SQLITE parameter`. An unsuccessful open reports an error before handing the caller a connection. SQLite prepare, execution, constraint and locking failures raise Tcl errors. Use `try ... finally` around a connection, and handle database errors where the application can roll back or retry. A busy timeout bounds lock waiting only. Run long synchronous queries in a worker when Tk must remain responsive.

Machteld's key/value API is documented in `machteld/command/store`. SQLite publishes additional examples for the upstream binding. [SQLite Tcl interface](https://www.sqlite.org/tclsqlite.html)
