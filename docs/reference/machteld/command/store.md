---
id: machteld/command/store
type: command
title: store
summary: Use a binary-safe key/value store backed by the statically linked SQLite library.
commands: store, store open, store put, store get, store keys, store del, store close, store version
---

# store

## Synopsis

```tcl
store open ?path?
store put key value
store get key
store keys
store del key
store close
store version
```

## Arguments and options

`open` without `path` uses an in-memory database; a nonempty path creates or
opens a durable database. Keys are Tcl text. A bytearray value is stored exactly;
other values use their UTF-8 string representation. There are no options.

## Results

`get` always returns a bytearray. `keys` returns all keys in SQLite text order.
`del` returns `1` if it removed a row and `0` otherwise. `version` returns the
linked SQLite version. `open`, `put`, and `close` return empty.

## Errors

Raised codes are `STORE badvalue`, `STORE notfound`, `STORE denied`,
`STORE busy`, `STORE notopen`, `STORE oserror`, and `STORE sqlite`, plus Tcl
wrong-arity errors. For `get`, `notfound` is a missing key; for `open`, a missing
folder. Operations before open report `notopen`.

## Lifetime and timeouts

One store connection exists per interpreter. A later `open` closes the previous
connection first. Both in-memory and file stores configure a five-second SQLite
busy timeout. `close` is idempotent; interpreter teardown closes any connection.

## Examples

```tcl
store open C:/state/tool.sqlite
try {
    store put checkpoint $bytes
    set restored [store get checkpoint]
} finally {
    store close
}
```

## Constraints

For SQL queries and transactions, use `package require sqlite3` and open a
separate connection. The same engine includes FTS5 and the trigram tokenizer.
SQL connections accept `-foreignkeys` and `-defensive` at open time and
`db eval -parameters $bindings $sql` for typed numbered parameters.
`package require machteld::sqlite` provides `::machteld::sqlite::backup db path`
for a verified snapshot at a new destination. Machteld owns a table named
`kv(key TEXT PRIMARY KEY, value BLOB) WITHOUT ROWID`; do not treat the database
schema as an extension API. Independent processes can share a file subject to
normal SQLite locking.
The API exposes no SQL execution, multi-operation transactions, pagination,
incremental BLOB I/O, or cancellation. Values and the complete `keys` list are
materialized in memory without a Machteld byte cap. The busy timeout bounds
lock waiting, not total operation time; these synchronous calls do not service
the Tcl event loop. File durability relies on SQLite and the filesystem, not
an application-level guarantee that a sequence of separate calls is atomic.

## Subcommands

<a id="open"></a>
### open

#### Synopsis

`store open ?path?`

#### Arguments and options

No path means `:memory:`. A path must be nonempty, contain valid Unicode,
and contain no NUL. Invalid text is rejected before replacing the current
connection or creating a file. The path may be longer than 260 characters, on
every PC and without a setting of Windows.

#### Results

Returns empty after opening and ensuring the key/value table exists.

#### Errors

An invalid path or a folder reports `badvalue`, a missing folder `notfound`, a
file or folder without access `denied`, and a file that another program keeps to
itself `busy`. The message names the path and gives Windows' own reason. What
SQLite finds wrong with the contents reports `sqlite`.

#### Lifetime and timeouts

Replaces any existing connection and installs a five-second busy timeout.

#### Examples

`store open state.sqlite`

#### Constraints

Opening another database discards an in-memory store and closes the old file.

#### See also

`machteld/command/store#close`.

<a id="put"></a>
### put

#### Synopsis

`store put key value`

#### Arguments and options

Creates or replaces one key. Bytearrays preserve exact bytes.

#### Results

Returns empty.

#### Errors

Requires an open store; SQLite binding/write failures report `sqlite`.

#### Lifetime and timeouts

One autocommit statement, subject to the connection busy timeout.

#### Examples

`store put image $binaryImage`

#### Constraints

The API has no multi-operation transaction surface.

#### See also

`machteld/command/store#get`.

<a id="get"></a>
### get

#### Synopsis

`store get key`

#### Arguments and options

Takes one text key.

#### Results

Returns the stored bytes as a bytearray.

#### Errors

Missing key reports `STORE notfound`; no connection reports `notopen`.

#### Lifetime and timeouts

One read statement; no retained cursor.

#### Examples

`binary encode base64 [store get image]`

#### Constraints

Text originally put is returned as bytes; decode it according to the program's
own format.

#### See also

`machteld/command/store#put`.

<a id="keys"></a>
### keys

#### Synopsis

`store keys`

#### Arguments and options

No arguments.

#### Results

Returns every key ordered by SQLite's text ordering.

#### Errors

Requires an open store and can report `STORE sqlite`.

#### Lifetime and timeouts

Materializes the complete key list before return.

#### Examples

`foreach key [store keys] { puts $key }`

#### Constraints

There is no prefix/range pagination; large keyspaces are returned in full.

#### See also

`machteld/command/store#get`.

<a id="del"></a>
### del

#### Synopsis

`store del key`

#### Arguments and options

Takes one text key.

#### Results

Returns `1` when removed and `0` when absent.

#### Errors

Requires an open store and can report `STORE sqlite`.

#### Lifetime and timeouts

One autocommit delete statement.

#### Examples

`if {[store del obsolete]} { puts removed }`

#### Constraints

Absence is not an error for deletion.

#### See also

`machteld/command/store#get`.

<a id="close"></a>
### close

#### Synopsis

`store close`

#### Arguments and options

No arguments.

#### Results

Returns empty, including when no store is open.

#### Errors

SQLite close failure reports `STORE sqlite`.

#### Lifetime and timeouts

Releases the connection; subsequent data operations report `notopen`.

#### Examples

`try { ... } finally { store close }`

#### Constraints

An in-memory database cannot be recovered after close.

#### See also

`machteld/command/store#open`.

<a id="version"></a>
### version

#### Synopsis

`store version`

#### Arguments and options

No arguments; a store need not be open.

#### Results

Returns `sqlite3_libversion()` text for the statically linked SQLite library.

#### Errors

Only wrong arity is expected.

#### Lifetime and timeouts

Pure constant query.

#### Examples

`puts "SQLite [store version]"`

#### Constraints

This identifies the library, not a database file format revision.

#### See also

`machteld/command/version`.

## See also

`machteld/command/json`, `machteld/guide/contract`.
