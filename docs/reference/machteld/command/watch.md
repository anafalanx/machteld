---
id: machteld/command/watch
type: command
title: watch
summary: Observe bounded, disclosed Windows directory-change streams through opaque handles.
commands: watch, watch start, watch read, watch info, watch list, watch close
---

# watch

## Synopsis

```tcl
watch start directory ?-recursive?
watch read token ?-timeout duration? ?-raw?
watch info token
watch list
watch close token
```

## Arguments and options

`start -recursive` includes descendants; otherwise only the named directory is
watched. `read -timeout` waits for the first available state and defaults to an
immediate poll. By default `read` sums up what has happened since the last read:
one row for each path. `read -raw` gives every change, in the order in which
Windows told it.

## Results

`start` returns `watch#...`. `read` returns event dicts containing `path` and
`action`, optional rename `from`, or an `overflow` row with `count`. `info`
returns `token`, `directory`, `recursive`, `armed`, `pending`, `dropped`,
`failed`, and `win32`. `list` returns tokens. `close` returns empty.

The action of a path says what became of it, whatever happened in between:

| `action` | Meaning |
| --- | --- |
| `added` | It was not there before, and is there now. |
| `modified` | It was there before, and is there now: changed, or deleted and made again, as many programs save. |
| `removed` | It is not there any more. So is a file that was made and deleted in the meantime. |
| `renamed` | It is there under a new name. `from` is the name it had before. |

A rename to a name that was in use, or whose old name is in use again, gives a
row for each of the two names instead. So does a move to another folder: Windows
tells only that a file is gone there and that one is new here.

With `-raw` the actions are `added`, `modified`, `removed`, `renamed-old` and
`renamed-new`.

## Errors

Raised codes are `WATCH badvalue`, `WATCH denied`, `WATCH nohandle`,
`WATCH notfound`, `WATCH oserror`, and `WATCH usage`. A watch that fails later,
because its directory is deleted for example, first gives what it still knew.
Every further read raises `WATCH oserror`. `info` shows the state without
consuming anything.

## Lifetime and timeouts

`start` does not return until the first OS read is armed, closing the race in
which an immediate change could otherwise be missed. A read timeout bounds only
the call. The watch remains owned until `close` or interpreter shutdown.

## Examples

```tcl
set w [watch start C:/src -recursive]
try {
    foreach event [watch read $w -timeout 2s] {
        puts "[dict get $event action] [dict get $event path]"
    }
} finally {
    watch close $w
}
```

## Constraints

A watch on a local disk can take in more than ten thousand changes at once
(Windows collects them in a buffer of 1 MiB), one on a file server about a
thousand (64 KiB). Each watch has two such buffers, 2 MiB of memory on a local disk.
The changes wait for `read`, up to 32 MiB for each watch. Nothing is
lost without notice: when there was no more room, or when a name is not valid
Unicode, `read` starts with a row whose `action` is `overflow`, and the watch goes
on. Then look at the directory itself to have a complete view. The `count` in
that row says how often something was lost, not how many changes: one full
buffer can hide many.

Paths are relative to the watched directory. That directory may have a path of
more than 260 characters. Windows can report changes in another order or as one;
this is notification, not a transaction log.

## Subcommands

<a id="start"></a>
### start

#### Synopsis

`watch start directory ?-recursive?`

#### Arguments and options

The directory must be openable for change notification. `-recursive` includes
the subtree and defaults off.

#### Results

Returns a token only after successful arming.

#### Errors

A directory that does not exist reports `notfound`, one that you may not read
`denied`, and a file `badvalue`. Other failures report `oserror`, also when Windows
has no change notification for that volume.

#### Lifetime and timeouts

Starts a background watcher owned by the token; arming itself is bounded by an
internal five-second safety wait.

#### Examples

`set w [watch start C:/work -recursive]`

#### Constraints

The directory path is retained for diagnostics; moving or deleting it can fail
the active watch.

#### See also

`machteld/command/dirs`.

<a id="read"></a>
### read

#### Synopsis

`watch read token ?-timeout duration? ?-raw?`

#### Arguments and options

`-timeout` defaults to zero/poll. `-raw` defaults false. Duplicate options are
rejected.

#### Results

Consumes and returns what has happened since the last read, one row for each
path in the order of their first changes, or every single change with `-raw`. The
table under Results above explains the actions.

#### Errors

Bad options/durations, stale handles, wait failure, and asynchronous watch
failure use the documented `WATCH` codes.

#### Lifetime and timeouts

Timeout returns an empty list and leaves the handle live.

#### Examples

`set batch [watch read $w -timeout 500ms]`

#### Constraints

An overflow row means the batch is incomplete.
Rescan the watched tree and reconcile current state; replaying the surviving
notifications alone cannot reconstruct the missing changes. A timed read blocks
the calling thread and does not pump Tcl's event loop. Windows tells of a rename in
two steps. When only the first has come, `read` waits up to 250 milliseconds more
for the second.

#### See also

`machteld/command/wait`.

<a id="info"></a>
### info

#### Synopsis

`watch info token`

#### Arguments and options

Takes one token and no options.

#### Results

Returns the fixed state dict without consuming events.

#### Errors

A stale token reports `WATCH nohandle`.

#### Lifetime and timeouts

Immediate observation only.

#### Examples

`if {[dict get [watch info $w] dropped]} { set rescan 1 }`

#### Constraints

State may change immediately after return.

#### See also

`machteld/command/watch#read`.

<a id="list"></a>
### list

#### Synopsis

`watch list`

#### Arguments and options

No arguments.

#### Results

Returns owned watch tokens.

#### Errors

Only wrong arity is expected.

#### Lifetime and timeouts

Does not change handles.

#### Examples

`foreach w [watch list] { puts [watch info $w] }`

#### Constraints

Ordering is unspecified.

#### See also

`machteld/command/watch#close`.

<a id="close"></a>
### close

#### Synopsis

`watch close token`

#### Arguments and options

Takes one live watch token.

#### Results

Returns empty.

#### Errors

Teardown failure reports `WATCH oserror`; stale tokens report `nohandle`.

#### Lifetime and timeouts

Cancels pending I/O, stops the watcher, drops queued events, and invalidates the
token.

#### Examples

`try { ... } finally { watch close $w }`

#### Constraints

Unread events do not survive close.

#### See also

`machteld/command/watch#start`.

## See also

`machteld/command/wait`, `machteld/command/dirs`.
