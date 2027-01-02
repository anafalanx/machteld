---
type: contract
title: Runtime contract
description: Entry, value, option, time, error, handle, and metadata conventions.
tags: [machteld, contract, api, errors]
---

# Runtime contract

This file states the cross-command rules. Command-specific vocabulary is in the
[palette](palette.md); the live authority is `manifest`.

This contract describes Machteld 31. Consult the selected executable's embedded
reference and artifact identity for the commands it actually provides.
[Roadmap](roadmap.md)

## Platform

Machteld targets x64 Windows 11 24H2 and Windows Server 2025, both build 26100,
or newer. Windows 10, older Windows 11 and Server 2022/2019 are below
the contracted floor, and ARM64 is not a target. These are the platform policy,
not a claim of acceptance on every listed OS. The baseline was tested on the
Windows 11 build PC and in hosted Windows Server 2025 CI. Record fresh
acceptance results for every release on both target families.
On an older Windows the host says what it needs and ends before it does
anything else. Windows itself refuses the executable before Windows 10 1809.

## Entry and package

A program begins with one of these literal commands in its readable UTF-8 entry
file. A `.machteld` archive uses the entry named in its verified inventory.

```tcl
package require machteld             ;# any release
package require machteld 31-         ;# 31 and every later release
package require machteld 31-40       ;# 31 through 39
```

Machteld has one version, a natural number. The Tcl package, the `version`
command, `machteld.exe --version` and the Windows file properties all give it.
Every release raises it, and a release may change or remove commands.
[Release notes](release-notes.md)

Name the lowest number your program was tested with, followed by a hyphen. Add
an upper bound for a program that must be reviewed before it runs on a later
release. Tcl excludes the bound itself. Tcl treats each whole number as a major
version, so a number without the hyphen accepts that release alone. So does
`package require -exact machteld` with a number.

In 0.50 and 0.51 the Tcl package had a number of its own, `30`. A program that
names `30-` also passes this check on every release from 31. One that names `30`
without the hyphen does not.

The words must be simple literals; substitutions are not an opt-in. A UTF-8 BOM
is accepted. The host parses this boundary before evaluating the file. A missing
file fails with `{MACHTELD ENTRY notfound}` and a file without the opt-in fails
with `{MACHTELD ENTRY optin}`. A missing or damaged embedded prelude fails with
`{MACHTELD ENTRY payload}`. These startup failures exit before the program can
be evaluated. Programs from stdin are not accepted.

The host's own verbs, its exit codes and the places where a failed start
leaves its message are on the page `machteld/application/host`.

Packages, modules, script libraries and encodings come from the executable
alone, in every interpreter of the process. No environment variable and no
folder beside the executable adds a place to search. A program adds the folders
it needs to `auto_path` or with `::tcl::tm::path add`.

When the full host runs an application archive, `argv0` identifies the archive
by its absolute native path, `info script` identifies the mounted entry, and
`argv` holds the program arguments. The caller's working directory is preserved.
[Packaging guide](packaging.md)

Once loaded, `package require machteld` returns the version. All palette commands
have fully qualified names in `::machteld`. At top level, use their short
names or the qualified-only `::machteld::clipboard`. A nested namespace can
add `namespace path ::machteld::palette` to use the same short names.

## Values

- Commands return Tcl values; they do not print as a side effect unless output
  is their stated purpose (`log`, `worker serve`, or an inherited child).
- Records are dicts, collections are lists, and flags are `0` or `1`. Commands
  with a binary result contract return bytearrays. `pty` is a terminal-string
  interface, not a binary channel; see its reference before processing bytes.
  JSON container identity is preserved by `json`, subject to Tcl shimmering;
  use typed JSON when scalar distinctions must survive composition.
- Where a command consumes bytes (`hash`, `store put`, the bodies and header
  values of `http`, `run` and `child start -stdin`), a bytearray is used
  byte-for-byte and any other value as UTF-8, the bytes
  `encoding convertto utf-8` produces. The rule is type-based: a string that
  merely looks binary is still text.
- Filesystem results use normalized Tcl paths. A returned path is data, not a
  shell command line.
- Process capture returns a dict containing `status`, `exit`, `pid`, `out`,
  `err`, and `truncated`. `status` distinguishes normal exit, timeout, and other
  termination outcomes; consult the value rather than parsing prose. Buffered
  capture retains the first 1 MiB of each stream. `truncated` lists `out`
  and/or `err` when that limit was exceeded. Use `run -onout/-onerr`, `child
  start -channels`, or inherited output when a stream can be larger. Callback
  lines have a separate 16 MiB incoming-byte bound (LF excluded, CR included);
  exceeding it raises `RUN limit` and terminates the tree, never silently
  converting lines into chunks. `exit` is
  the root process's exit code; `status` describes the supervised tree. A root
  can therefore exit `0` before its surviving descendant reaches a lifetime
  deadline, producing `status timeout` with `exit 0`.

## Options, commands, and durations

Palette options use a single leading dash. Program arguments after a launcher
are separated with `--` whenever an option-shaped argument would be ambiguous:

```tcl
run -timeout 30s -dir C:/work -- tool.exe -its-own-option
```

Durations are exactly one or more decimal digits followed by `ms`, `s`, `m`, or
`h`: no sign, decimal point, whitespace, or bare number. Thus `500ms` and `2h`
are valid while `0.5s`, `+5s`, and `100` are not. The network commands (`http`,
`nts` and `ping`) also refuse zero, which Windows would take for "no limit".
Finite process/observation timeouts and `cli duration` are bounded to
`4294967294ms`; `http` accepts up to `2147483647ms`. CPU-time limits use a
separate 100-nanosecond Job Object counter, not the finite-wait range. For `http`,
`-timeout` is the longest silence of the network and `-deadline` the limit on the
complete operation. The
[execution model](execution-model.md) distinguishes observation from lifetime
deadlines and explains event-loop behavior.

Sizes are a non-negative decimal integer followed by an optional binary suffix
`B`, `K`, `KB`, `M`, `MB`, `G`, or `GB`, case-insensitively. No decimal point,
sign, or whitespace is accepted. `8M` and `8388608` therefore name the same
size. The grammar is shared by byte/body and memory limits. A process memory cap
may be zero to mean "no cap"; HTTP `-maxbody` must be positive.

Unknown options, missing values, and wrong public arity are errors. Subcommand
options are not silently accepted by another branch.

## Errors

A domain failure defined by Machteld has a three-part Tcl `-errorcode`:

```text
MACHTELD DOMAIN code
```

The domain identifies the command family, not the internal helper. The lowercase
code is stable enough to trap; the message is a diagnostic for a person and may
contain operating-system or SQLite text.

Tcl itself can reject a call before a Machteld domain failure is appropriate.
Wrong arity, a failed ensemble/subcommand lookup, or Tcl value conversion may
therefore retain core codes such as `TCL WRONGARGS`, `TCL LOOKUP`, or `TCL VALUE`.
Manifest `codes` is the closed set of `{MACHTELD DOMAIN code}` failures for that
command, not a claim to replace Tcl's own language-level errors.

```tcl
store open
try {
    store get missing
} trap {MACHTELD STORE notfound} {message options} {
    # expected absence
} finally {
    store close
}
```

`publish`, `wrap`, `dirs`, `links`, `canon`, `store`, `log` and the files package use
the same words for the same answers of Windows. `notfound` says that a name does not
exist, `denied` that there is no access to it, and `busy` that another program
keeps the file to itself. A server that does not answer is `oserror`. So only
`notfound` tells a program that something is gone.

The current domains are `ENTRY`, `RUN`, `CHILD`, `WAIT`, `DETACH`, `PTY`,
`WATCH`, `MTPS`, `DIRS`, `HTTP`, `HASH`, `JSON`, `STORE`, `CLI`, `LOG`,
`WORKER`, `POOL`, `PMAP`, `DOCS`, `HELP`, and `PACK`. Common codes include `usage`,
`badvalue`, `notfound`, `nohandle`, `timeout`, `launch`, and `oserror`; each
manifest entry lists its closed set of Machteld-domain codes.

A failure raised by a worker handler crosses the JSON-lines boundary as data.
`pmap` re-raises a handler's meaningful error code unchanged. Protocol failures
use `WORKER parse/notfound/usage/failed/limit`; an item whose permitted attempts
end without a valid reply is returned with code `{MACHTELD POOL poison}`.
This does not prove the item caused the worker's death or had no side effect;
the default is one attempt, with no automatic replay. Manifest
`replycodes` records these data-level protocol codes separately from raised
`codes`; handler-defined reply codes are necessarily open-ended.

## Handles and lifetime

`child`, `pty`, `watch`, `hash start`, and `pool create` return opaque tokens.
Only their owning command accepts them, in the interpreter that got them; stale or
foreign tokens fail instead of being guessed. No token is given twice in a
process. `info` observes a handle without consuming it. `close` is the
explicit release operation except for incremental hashes, where `hash final`
returns the digest and consumes the token.

The host owns, but does not belong to, its root kill-on-close Job Object. All
supervised child and PTY trees are born into that root job and a per-command job.
`scope` closes the children and pools that its body creates on every exit path. Nothing leaves
these jobs by itself. `run`, `child start` and `pty spawn` with `-breakaway allow`
start a program that may start others outside them; such a program is in its own
job only. `detach` joins no job: the new process outlives its caller.
Within Machteld's process palette, it is the explicit route outside
that lifetime. Ordinary Tcl `exec` and pipe channels remain available, but are
not covered by Machteld's supervision contract. If the Windows job around the
caller ends its members and lets none leave, `detach` starts nothing and fails
with `{MACHTELD DETACH launch}`.

Supervision is lifetime ownership, not an authority sandbox. Children run with
the launching user's access token and permissions. `-dir` sets a working
directory, not a filesystem boundary; `-env` overlays the inherited environment,
not a clean or credential-isolated environment. Trusted Tcl and native
extensions likewise run with the host's authority.

`-mem` is a per-process committed-memory limit implemented by
`JOB_OBJECT_LIMIT_PROCESS_MEMORY`, not a working-set/RSS limit or a combined
tree budget. An allocation beyond it may fail; it is not a promise of a distinct
Machteld "out of memory" status. `-cpu` uses
`JOB_OBJECT_LIMIT_PROCESS_TIME`: cumulative user-mode CPU time per process, not
wall time, a CPU percentage, or a combined tree budget. Descendants are subject
to the same per-process limits. A pool multiplies the possible resource use by
its workers and any descendants; neither cap bounds the director's Tcl heap.
Only the explicit process-tree lifetime timeout is reported as `status timeout`.
Cancellation and resource-limit termination do not roll back side effects.

## SQLite

`package require sqlite3` loads SQLite’s upstream Tcl binding in scripts and archived applications. The package and `store` use the
same statically linked engine. Each `sqlite3` connection has its own Tcl command,
transaction state and busy timeout. Programs can open an existing SQLite file or
create one without deploying a driver or DLL.

```tcl
package require machteld 31-
package require sqlite3
sqlite3 db :memory:
try {
    db eval {CREATE TABLE shop(code TEXT PRIMARY KEY, name TEXT)}
    set code {007}
    set name {Garden Tools}
    db transaction {
        db eval {INSERT INTO shop(code, name) VALUES ($code, $name)}
    }
    puts [db onecolumn {SELECT name FROM shop WHERE code = $code}]
} finally {
    db close
}
```

Braces leave `$code` and `$name` for the binding to pass to SQLite as values.
Use `sqlite3 db $path -readonly 1` for read-only lookups. A query runs on its
calling thread. For a long lookup from Tk, use `machteld::job` to run a worker
process, open the connection there, and return results in bounded pages.
The embedded build disables run-time loading of SQLite extensions.
See [background jobs](execution-model.md) and the
[SQLite Tcl API](https://www.sqlite.org/tclsqlite.html).

The engine has every capability of SQLite's amalgamation that a script can reach
and that costs neither safety nor speed: full-text search, R*Tree and geopoly,
mathematics, percentiles, JSON, `carray`, changesets, the preupdate hook and the
tables that tell about pages and statements. The page
`machteld/package/sqlite3` lists them and says what is left off and why.
FTS5 has its trigram tokenizer. External-content indexes may join the
application's tables by rowid. The application creates, rebuilds and maintains
those indexes.

`sqlite3 db $path -foreignkeys 1 -defensive 1` applies both settings and
reads them back before creating the Tcl command. Either option accepts a Tcl
boolean. Each newly opened connection, including a worker's, chooses its own
settings. Omitting the options preserves the upstream defaults.

`db eval -parameters $bindings $sql` adds numbered bindings to the ordinary
eval interface, including its row callback and transaction behavior.
`bindings` is a dictionary keyed by the positive decimal slot number.
Each value is `{null}`, `{integer VALUE}`, `{real VALUE}`, `{text VALUE}`,
or `{blob BYTES}`. Integers are signed 64-bit. Text uses UTF-8 with its
explicit byte length, including embedded NUL. Blobs preserve bytes. SQLite
selects the slots while preparing each statement. A repeated `?3` uses slot 3
each time. A lone `?3` needs no entries for 1 or 2. A missing numbered value
or invalid type raises `{MACHTELD SQLITE parameter}`. Named variables keep
their upstream meaning and unnumbered question marks are SQL NULL.
`{integers LIST}`, `{reals LIST}`, `{texts LIST}` and `{blobs LIST}` bind an
array that the query reads with `carray(?3)`.

```tcl
set values [dict create 3 [list text $code] 8 [list blob $payload]]
db eval -parameters $values {INSERT INTO readings(code,payload) VALUES(?3,?8)}
```

`db rows ?-parameters $bindings? ?-typed? $sql` returns all rows of a query as a
list of lists, with `-typed` as cells that carry their storage class. It gives
every row or an error, never a part of them: an error in the middle, an
interrupt and text that is no UTF-8 leave no result.

`db changeset record $tables $script` returns what the script changed in these
tables as a value. `db changeset invert` turns it around and `db changeset apply`
makes the changes, all or none, also when a trigger rolls back or an interrupt
comes. A row that is not as it was, or that a constraint or a trigger refuses,
is a conflict and raises `{MACHTELD SQLITE conflict}`. `-conflict omit` leaves
such rows out. `-conflict replace` lets the change win over other values.

`package require machteld::sqlite` provides `::machteld::sqlite::backup db destination`.
It takes an online snapshot of the main database, converts the private copy
to a single rollback-journal database, reopens it read-only and runs
`PRAGMA integrity_check`. SQLite 3.53.4 omits CHECK expressions when it
opens a database read-only. A schema containing CHECK also gets an integrity
pass on the query-only staging connection before the read-only reopen.
Custom functions or collations needed for verification must be available
on a fresh connection. It then attempts one create-only Windows rename
on the destination volume. The operation returns the normalized path.
A prior or competing destination wins with `{MACHTELD SQLITE exists}`.
A failed integrity check reports `{MACHTELD SQLITE verify}`. SQLite lock,
file and access errors also propagate. Backup is synchronous. A worker can
open its own source connection and run it for a GUI. The application owns
backup scheduling, retention and restore decisions.

## Store

`store` provides key/value operations. Keys are text. Values are binary-safe: `put` stores the exact Tcl
bytes of a bytearray; other Tcl values are stored using their UTF-8 string
representation. `get` always returns a bytearray. A missing key raises
`{MACHTELD STORE notfound}`. `del` returns `1` when it removed a key and `0` when
the key did not exist. Operations before `open` raise `STORE notopen`.

`store open` creates an in-memory database. `store open path` creates the
key/value table when needed in a durable database. Both configure a five-second
SQLite busy timeout, allowing independent Machteld processes to wait through
ordinary writer contention. SQLite failures use `STORE sqlite`.
Direct scripts and archived applications use this same implementation. Each write stands alone. For an atomic group
of SQL statements, use a transaction on a `sqlite3` connection.

## Manifest

`manifest` returns a dict keyed by public command. An entry can contain:

- `kind`: `c` or `tcl`;
- `domain` and `codes` for structured failures;
- `replycodes` for fixed codes carried as protocol data rather than raised;
- `doc`: the stable `machteld/command/<verb>` reference identifier;
- `options` for the command as a whole;
- `subcommands`, each with its own `options`;
- `returns` for fixed-shape result dicts;
- `defaults` and `limits` where explicitly authored, not a universal model of
  each command's resource costs.

Native facts are authored in the build metadata and checked against registered C
commands. Tcl commands call an explicit metadata registry. Duplicate facts fail
the build/runtime merge unless they are the intentional Tcl extension of `pty`.
Implementation-body scanning is not part of the contract.

## The bounded-delivery covenant

Doctrine for every future network organ and for every incubated network
package at its admission gate (recorded from real WebSocket/CDP field work):

This is an admission policy, not a claim that every existing command has an
evented interface or a shared aggregate memory budget. In particular, `http get`
and `http post` are synchronous and `run` line callbacks execute on the calling
Tcl thread.

- OS, native, and channel callbacks ENQUEUE; they never evaluate application
  Tcl. Public timer and event scripts carry only opaque handles or delivery
  ids.
- Payload queues are bounded in count and bytes, per handle and in aggregate
  per interpreter; a terminal event has reserved capacity, so saturation can
  always be disclosed generically.
- Cancellation and close purge payloads and decrement every counter exactly;
  stale notifications become no-ops.
- Callback and notifier failure is caught, cleanup runs, and only fixed
  error tokens escape. Nothing reaches `bgerror` or Tk's modal error path.
- Wire payload, URL query, headers, negotiated protocol names, close
  reasons, and peer-controlled text never appear in errors, traces, info
  results, logs, manifests, or scheduled scripts; payload-bearing values are
  exposed only through an explicit receive result.
- Prefer pull: a readiness callback receives only the opaque handle, and the
  application explicitly asks for data.

## Foreign calls

Trusted Tcl programs can use `package require cffi 2.0.3` for synchronous
calls into Windows DLLs. The package is unavailable in safe interpreters.
It exposes upstream `::cffi` commands and preserves their error codes. See
`docs get cffi/manual/intro` and `docs get cffi/manual/commands` for the
upstream syntax. The following rules apply to the bundled build.

- Give a Windows system DLL's bare filename, or an absolute path to the
  application's DLL. A bare name loads from System32. For an absolute
  filename, Windows searches the DLL's directory and System32 for imports.
- Structures pass by reference, alone, nested, in arrays and with arrays
  inside. They also pass by value, except for a union, a packed structure and
  one that holds an array, text of a fixed length or a UUID. Declare them with
  `cffi::Struct create`.
- A declaration that is wrong in itself is a Tcl error. No check can compare it
  with the function: match each one to the native prototype, including the
  calling convention, integer widths, structure layout, pointer types, buffer
  sizes and direction. A call through a declaration that does not fit has
  undefined behavior and can end the process, and so can an address made up by
  hand. cffi ends the process itself when a function wrote past the end of a
  buffer, since the memory behind it is damaged by then.
- For Windows text APIs, use the wide (`W`) function and the UTF-16 type.
  Invalid UTF-16 is an error. Keep binary buffers as bytes.
- Follow the called API's ownership rules. Keep borrowed buffers and the DLL
  alive for as long as native code uses them. Release owned memory with the
  allocator specified by the API and close owned handles with the matching
  Windows function. Tcl garbage collection cannot infer either obligation.
- The calling interpreter waits until the native function returns. Run calls
  that may hang or crash in a supervised worker with a deadline. Callbacks
  from native code into Tcl and the upstream debug sandbox are unavailable
  in this build.

## Compatibility

Scripts and archived applications use the same runtime package, palette, Tcl/Tk
libraries and embedded reference. Run `machteld.exe --docs status` to identify
its corpus. Archive failure `{MACHTELD ENTRY inventory}` covers a missing or
invalid inventory and a mismatch between the mounted files and their records.
An archive from the unpublished 22 baseline has no inventory. Repack it from its
original sources.

There is no promise that a command stays as it is: every release may change or
remove one (see Entry and package). The version identifies a release, not a
build. A development build gives the number of the release it leads to. The
manifest and the reference corpus tell what the executable at hand provides.
Windows' fixed numeric version fields hold the number followed by three zeros.
