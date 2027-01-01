---
type: reference
title: Command palette
description: The public commands in Machteld 31 and how to use them together.
tags: [machteld, api, tcl, windows]
---

# Command palette

All commands are in `::machteld`. The palette supplies short names at top
level. Use the qualified name `::machteld::clipboard owned` to query Windows
clipboard ownership. Tk supplies its global `clipboard` command when loaded.
This page is a composition tour. The [complete reference](reference/machteld/index.md)
has the exact command pages; `[manifest]` describes the running build and `docs`
queries the embedded Machteld, Tcl, Tk and cffi manuals.

This describes Machteld 31. Use the selected executable's live `manifest`,
artifact identity and embedded reference to check its capabilities.

Use `intervals gaps lower upper endpoints` to find missing coverage in a
closed range. The endpoints can come directly from a two-column SQLite
query. [Interval operations](reference/machteld/command/intervals.md)

## Process control

```tcl
set r [run -timeout 30s -dir C:/work -env {MODE test} -- tool.exe arg]
puts [dict get $r out]

set c [child start -channels -- worker.exe]
child info $c
child wait $c -timeout 5s
child kill $c
child close $c

wait -any $a $b
scope { child start -- server.exe; run -- client.exe }
detach -dir C:/service -- daemon.exe
```

| Command | Contract |
|---|---|
| `run` | Launch and wait. Captures stdout/stderr by default; `-inherit` gives the child the terminal, `-onout/-onerr` stream lines, and `-stdin` supplies input. Supports `-arg0`, `-cpu`, `-mem`, `-dir`, `-env`, and `-timeout`. `-wait root` ends with the program instead of everything it started, and `-desktop private` keeps its windows off the screen. |
| `child` | `start`, `wait`, `kill`, `info`, `list`, and `close` manage supervised process trees. `start -channels` exposes stdin/stdout/stderr channels through `child info`. For an attended GUI, use `start -window normal`, then `present` to check window readiness or request attention. For one that nobody should see, use `start -desktop private`, then `photo` to see it as a PNG file. |
| `wait` | Wait for child or filesystem-watch handles; `-any` returns when the first is ready. |
| `scope` | Evaluate a Tcl body and close every child and pool that it created, even when the body errors. |
| `detach` | Launch an independent daemon on a console of its own and return its PID. Where the surrounding job ends its members and lets none leave, it raises `{MACHTELD DETACH launch}`; a Machteld parent allows it with `-breakaway allow`. |

Every supervised process launch is born into the host-owned root Job Object and
a narrower per-command job before user code can run. The host owns the root job
without joining it; `detach` joins neither job. Closing or killing a supervised
handle terminates the whole child tree. Use `--` before the child command when
its arguments can look like Machteld options.

Supervision is not a sandbox. Children retain the user's permissions. `-dir`
sets a working directory, not a filesystem boundary; `-env` overlays inherited
variables and does not remove credentials from the environment. Use only trusted
programs and explicitly authorized operations.

A program is found as `cmd` finds it: in the folders of `PATH` in order, and in one
folder by the endings in the order of `PATHEXT`. Both are those of the child. The
current directory is not searched. A name with a path is taken as given,
relative to the folder where the child will run.
[Finding the program](reference/machteld/command/run.md#finding-the-program)

The two child timeouts deliberately mean different things. `child start
-timeout` is a lifetime deadline: Machteld kills the process tree when it
expires. `child wait TOKEN -timeout` bounds only that observation; it returns
`status running` and leaves the child alive when the wait expires.

Channel mode transfers pipe ownership to the caller. Drain stdout/stderr while
the child runs, and close the exposed stdin channel after the final request;
`child wait` observes completion and does not manufacture EOF by closing it.
Capture and streaming modes have their own byte/line limits; inspect the exact
`run` and `child` pages rather than assuming an unlimited result buffer.

## Interactive processes

```tcl
set p [pty spawn -- cmd.exe]
pty send $p "echo hello\r"
set answer [pty expect $p -timeout 5s {
    {*hello*} {return matched}
    timeout   {return late}
}]
set raw [pty read $p -timeout 100ms]
puts [pty strip $raw]
pty info $p
pty close $p
```

`pty` wraps ConPTY. Native subcommands are `spawn`, `send`, `read`, `resize`,
`close`, `list`, and `info`, which also tells the exit code; Tcl adds `expect` and
`strip`. `expect` glob-matches an
accumulating VT-stripped buffer and evaluates the selected body in the caller's
scope. `strip` removes CSI, OSC, and common escape sequences without needing a
live terminal. `read` returns immediately by default and waits only when given
`-timeout`.

## Files, links, and events

```tcl
set w [watch start C:/work -recursive]
set events [watch read $w -timeout 2s]
watch info $w
watch close $w

set d [dirs C:/work -depth 3 -prune {.git node_modules}]
set l [links C:/work -hardlinks -depth 3]
canon C:/work/a-junction
```

| Command | Contract |
|---|---|
| `watch` | Live directory events through `start`, `read`, `info`, `list`, and `close`. `read` returns immediately unless given `-timeout`; `-raw` gives every change, while the default says once for each path what became of it. `info` reports token, directory, recursive/armed state, pending/dropped/failed counts, and `win32` (zero unless the watch failed) without consuming events. |
| `dirs` | Deterministic depth-first directory walk. `-depth` bounds descent and `-prune` accepts case-insensitive glob names. Returns counts, ordered paths, link decisions, errors, and completeness facts. |
| `links` | Walk reparse points without following name surrogates; `-hardlinks` also reports files with shared storage. It uses the same depth/prune policy as `dirs`. |
| `canon` | Resolve a path through reparse points to its canonical target. Metadata access can suffice even when file reads or directory listings are denied. A dangling target raises a structured error. |

For one-pass metadata from the immediate children, load `machteld::files`
and call `::machteld::files::entries $directory`. A callback can consume
rows as they arrive. `::machteld::files::openlocal $path` returns a binary
channel for locally available data. [File metadata and cloud-aware reads](reference/machteld/command/dirs.md#single-directory-entries-and-local-only-reads)

For text input, `package require machteld::encoding` makes
`::machteld::encoding::detect $bytes` available. The result carries an ICU
label and confidence estimate, or an explicit no-match or unavailable status.
[Encoding detection](reference/machteld/index.md)

Load `machteld::network` to query the connected Wi-Fi network, signal
quality and negotiated rates for each wireless adapter, or to send a
single source-selected IPv4 echo.
[Windows network diagnostics](reference/machteld/index.md#windows-network-diagnostics)

The same package supplies IPv4 and IPv6 UDP sockets. Each receive returns
one datagram and its sender. A readable callback runs in the Tcl or Tk
event loop. [UDP sockets](reference/machteld/index.md#udp-sockets)

`::machteld::network::nts sample $hostname` returns an authenticated UTC
sample over TLS 1.3 and UDP. Use `nts start` for a cancellable background
request. [Authenticated network time](reference/machteld/index.md#authenticated-network-time)

## Machine processes

```tcl
mtps list
mtps info 4812
set report [mtps kill 4812 -tree]
# report: {killed {4812 9004 ...} failed {{pid 9010 code denied} ...}}
```

`mtps list` returns process dicts for the machine and `info` returns one. `kill`
has exact arity and accepts only optional `-tree`. Tree kill returns a disclosure
dict: every terminated PID is in `killed`, and each descendant that could not be
terminated appears in `failed` with stable code `denied` or `notfound`. A
non-tree failure to open or terminate the single target raises instead of being
hidden in a report. Tree mode is a best-effort snapshot of machine processes;
descendants born afterward and PID reuse can race it. Use `child kill` for a
tree launched and owned by Machteld, where the Job Object provides the stronger
lifetime boundary.

## Saving files and coordinating writers

For a settings file, `publish bytes $path $value` stages and replaces the
file in one operation. For larger output, write and close a temporary file
beside the target, then call `publish file $path $staged`. Applications that
perform a read-modify-write operation can also coordinate across processes.

```tcl
set token [lock try [file join $directory settings.lock]]
if {$token eq ""} { return busy }
try {
    # Read the latest settings and compute the new value under this lock.
    set updated [updateSettings $path]
    publish bytes $path [encoding convertto utf-8 $updated]
} finally {
    lock release $token
}
```

Participants use the same coordination file and leave it in place. Windows
releases the lock if the holder exits. [File publication](reference/machteld/command/publish.md) · [File locks](reference/machteld/command/lock.md)

## HTTP, JSON, hashes, and storage

```tcl
set r [http get https://example.com -timeout 10s -maxbody 8M]
set body [dict get $r body]                 ;# bytearray
http post $url [json encode -dict $doc] -type application/json

set doc [json decode {{"name":"x","n":42}}]
json encode -dict $doc

hash sum sha256 $bytes
hash file sha256 C:/large.iso
hash hmac sha256 $key $bytes
hash random 32

store open state.sqlite
store put image $bytes
set sameBytes [store get image]
set names [store keys]
store del image
store close
```

`http` uses WinHTTP for HTTPS, system trust, redirects, proxy discovery, and
transport decoding. `get` and `post` return `status`, cooked lower-case `headers`,
`rawheaders`, bytearray `body`, and `bytes`. Options include `-headers`,
`-timeout`, `-agent`, `-type`, `-maxbody`, and `-redirect`. The size limit
refuses an oversized body; it never returns a plausible truncation. A URL
fragment is client-side and is not sent. HTTPS-to-HTTP redirects are refused.
There is no insecure TLS option.

`-redirect` takes exactly `none`: the first 3xx response returns normally -
`status`, `headers` with its `location`, `body` - and **no second request is
issued to anyone**, so nothing the caller supplied (an Authorization header, a
Cookie) is forwarded anywhere. There is deliberately no follow-with-header-
stripping mode: zero requests needs no guessing about which headers are
sensitive. An authenticated request carrying manual credential headers should
always say `-redirect none`. Omitting the option keeps the documented follow
behavior exactly as before.

`-timeout` uses the exact duration grammar and refuses zero. WinHTTP applies the
value separately to each network phase; it is not a single wall-clock deadline
for the complete redirect/request/body operation. `-maxbody` uses the shared
binary size grammar. When omitted, `-timeout` defaults to 30 seconds per phase
and `-maxbody` to 64 MiB. On `post`, a caller-supplied `Content-Type` header is
kept unless `-type` is explicitly supplied, in which case `-type` wins.

`json` has two modes. PLAIN is the compatibility mapping: `decode` builds Tcl
dict/list/scalar values and keeps number text exact; JSON `null` maps to the
empty Tcl string and booleans to integers, so those three values do not
round-trip as distinct JSON types; duplicate object keys keep the last value;
an escaped unpaired UTF-16 surrogate is a parse error - machteld does not
manufacture replacement characters from broken input. `encode` emits empty
Tcl text as `""` and otherwise follows the object's internal dict/list
representation. Use `-dict` or `-list` for an empty outer container, or
`json value object {}` and `json value array {}` for nested empty containers.
A scalar string that is exactly a JSON number
literal encodes as a number. Use `--` when an option-like scalar must be
data: `json encode -- -dict` encodes the string `"-dict"`. The reader stands
on the pinned yyjson core; the emitter's byte choices (lowercase `\u00xx`
control escapes, the seven short escapes, unescaped solidus, raw UTF-8) are
contract behavior.

Decode treats bytearrays as exact wire bytes and ordinary Tcl strings as UTF-8
text. Malformed UTF-8 refuses rather than being repaired. NUL values and object
keys survive through JSON escaping; unpaired surrogates in encoded Tcl strings
or keys refuse as well. The 512-level nesting cap applies to the complete value,
including typed subtrees embedded in newly constructed containers.

TYPED is for programs that need real JSON identity - a wire that requires a
literal `true`, a session id that must stay a string, a null that is not an
empty string:

```tcl
json value string TEXT | number LITERAL | boolean BOOL | null
json value array LIST | object DICT
json decode -typed ?-maxbytes N? TEXT
json type VALUE      ;# string|number|boolean|null|array|object
json unwrap VALUE    ;# the plain-mode mapping of the subtree
json get VALUE ?key|index ...?   ;# a typed child; absent refuses by name
json exists VALUE key|index ...
json children VALUE
```

`json children` visits the immediate members of a typed container in order.
For arrays it returns a Tcl list of typed values. For objects it returns
a Tcl dictionary of keys and typed values. Each child retains the document.

Typed values are opaque, document-backed handles. The laws: `json value
number` validates the exact JSON number grammar fail-closed (a leading zero,
`Inf`, or an injection string refuses - the one position where caller bytes
reach the wire unquoted is the most guarded); constructors accept typed
values and nested plain dict/list CONTAINERS, and refuse plain SCALARS by
name - every leaf is explicit, which is what makes the guarantee decidable;
`decode -typed` is strict (duplicate object members refuse at every nesting
level; a documented 16 MiB default and 64 MiB hard byte cap, and `-maxbytes`
may set any positive limit through that cap); number spelling survives verbatim, `-0` and 40-digit
integers included; `encode` recognizes typed values at every nesting level.

The shimmer caveat, stated plainly: Tcl converts representations on demand,
and a string operation can replace a handle's typed representation. A value
reconstructed from its JSON text is plain until explicitly decoded with
`-typed`; text alone carries no type authority. Under a
typed container nothing can shimmer (the subtree is document-backed); the
exposed routes are the handle itself and typed leaves parked in plain
containers. Build wire-bound trees as typed containers end to end, construct
late, hold the typed value, and avoid operations that replace its representation.
A leaf that arrives at a
constructor already stripped refuses by name - loud, not lucky. Typed values
are for the program's own boundary work: reconstruction from text, `store`
retrieval, and plain-only worker transport do not preserve typed identity.

`hash` supports `md5`, `sha1`, `sha256`, `sha384`, and `sha512` through Windows
CNG. `sum`, `file`, and `hmac` return hex unless `-binary` applies. `start`,
`update`, `final`, and `list` expose incremental hashing; `algorithms` lists the
closed set. `random` returns cryptographic bytes.

`store` is a binary-safe key/value layer over static SQLite. A bytearray is
stored byte-for-byte; another Tcl value uses its real UTF-8 encoding, not Tcl's
internal modified UTF-8 representation.
`get` always returns a bytearray and raises `STORE notfound` for absence; `del` returns 0/1. `open`
without a path creates an in-memory store; `open path` creates or opens a durable
database. Both use a five-second busy timeout. `version` reports the SQLite version. See the
[contract](contract.md) for the cross-host guarantee. For SQL, use the
built-in [`sqlite3` Tcl package](contract.md).

These commands are synchronous. HTTP's phase timeouts and SQLite's busy timeout
are not general cancellation or total GUI-response guarantees. Directory walks,
large hashes, database operations, and packaging can also block. Put slow work
in an owned child when a Tk callback must stay responsive.

## Program support

```tcl
set spec {
    --format {type string default text choices {text json} help "output format"}
    --jobs   {type int default 4 min 1 max 64 help "parallel workers"}
    --all    {type flag help "include hidden items"}
    path     {type string required 1 help "input path"}
}
set options [cli parse $argv $spec]
if {[dict get $options help]} { puts [cli usage $spec mytool]; exit }

log configure -level info -file mytool.log
log info "started" path [dict get $options path]
```

`cli parse` returns a dict and never prints or exits. Program options begin with
`--`; positionals follow declaration order. Attribute keys are `type`, `default`,
`min`, `max`, `choices`, `help`, and `required`; types are `flag`, `int`, and
`string`. `--help` is always returned as `help 1`. User mistakes raise `CLI
usage` with generated usage; invalid specifications raise `CLI badvalue`.
`cli duration` exposes the runtime duration parser.

`log` has levels `debug`, `info`, `warn`, `error`, and `off`. Configure a
`-channel` or append-only `-file`. Fields after the message are key/value pairs.
A write failure never interrupts the program; it increments `dropped`, reported
by `log configure`.

## Persistent workers

```tcl
# worker entry mode
worker on digest {path {alg sha256}} { hash file $alg $path }
worker serve

# director
set requests {{op digest path a.iso} {op digest path b.iso}}
set p [pool create -width 8 -- worker.exe]
pool submit $p $requests
set replies [pool wait $p -timeout 1m]
pool info $p
pool close $p

set results [pmap $requests -width 8 -- worker.exe]
```

`worker` implements a JSON-object-per-line protocol. `on` defines a compiled
handler whose argument list is its schema, `ops` describes registered handlers,
and `serve` reads stdin until EOF. Stdout is reserved for replies; diagnostics
belong in `log`/stderr.

`pool` maintains supervised `child -channels` workers with one in-flight item per
worker. Each pool accepts one submitted batch; create another pool for later
work. Results are ordered by submission ID; stderr is continuously drained and
capped for `info`. `create` accepts `-width`, `-maxtries`, and child launch
options `-arg0`, `-cpu`, `-dir`, `-env`, `-mem`, and `-timeout`. `wait` has its
own observation-only `-timeout`. One attempt (`-maxtries 1`) is the default:
a lost reply does not prove an operation had no side effects. Explicitly raise
maxtries only for replay-safe work; exhausted attempts return a `POOL poison`
reply. Reported handler failures are never retried.

Worker and pool frames default to a 16 MiB UTF-8 byte bound (`-maxframe`). Pool
and pmap additionally bound batch count (`-maxitems`, 10000), request bytes
(`-maxbatch`, 64 MiB), and retained reply bytes (`-maxresults`, 64 MiB).
Read/event budgets and bounded stdin queues keep a chatty peer from growing
transport buffers without limit or monopolizing the event loop. These limits
are separate from child process memory limits and handler-created data.

`pmap` always closes its pool. It returns result values, or `-raw` replies. A
handler's structured error is re-raised unchanged; an unstructured handler error
becomes `PMAP failed`. See [parallel work](parallel.md).

## Packaging and introspection

```tcl
version
manifest
docs status
docs get machteld/command/run
docs search {process lifetime timeout} -scope machteld -limit 10
dict get [manifest] run options
help
help contract

```

`version` and `package require machteld` return the same number, which
`machteld.exe --version` prints. Use `manifest` to inspect the live commands,
`docs` to read the embedded manuals, and `help` for a short human-readable
answer. To select a project entry and its assets, use
`machteld.exe pack app.dict -o app.machteld`. [Packaging](packaging.md)

## Complete verb list

`app`, `canon`, `child`, `cli`, `detach`, `dirs`, `docs`, `hash`, `help`, `http`, `json`,
`links`, `lock`, `log`, `manifest`, `mtps`, `pmap`, `pool`, `pty`, `publish`, `run`,
`scope`, `store`, `version`, `wait`, `watch`, and `worker`.
