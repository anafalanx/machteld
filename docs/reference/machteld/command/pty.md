---
id: machteld/command/pty
type: command
title: pty
summary: Drive interactive Windows console programs through a supervised ConPTY.
commands: pty, pty spawn, pty send, pty read, pty expect, pty strip, pty resize, pty info, pty list, pty close
---

# pty

## Synopsis

```tcl
pty spawn ?launch options? ?--? command ?arg ...?
pty send token bytes
pty read token ?-timeout duration?
pty expect token ?-timeout duration? {pattern body ... ?timeout body?}
pty strip text
pty resize token {columns rows}
pty info token
pty list
pty close token
```

## Arguments and options

`spawn` accepts `-arg0`, `-breakaway`, `-cpu`, `-dir`, `-env`, `-mem`, and
`-winsize`. `read` polls by default and accepts `-timeout`. `expect` defaults to
`10s` and accepts `-timeout`.

The size of a terminal is a list of columns and rows, as `chan configure -winsize`
gives it for a console in Tcl. Programs wrap their lines and draw their screens to
it. `spawn -winsize` sets it at the start, `{80 25}` otherwise, and `resize`
changes it later.

## Results

`spawn` returns a `pty#...` token. `read` takes up to 8192 bytes from the terminal
stream and exposes them as a Tcl string, not a bytearray, or returns empty on
timeout/EOF. `expect` returns the selected body's result. `strip`
returns text with common CSI, OSC, and escape sequences removed. `info` returns
`token`, `pid`, `running`, `exit`, `winsize`, and the total pending-byte count
`pending`; `list` returns tokens. Mutating operations return empty.

## Errors

Raised codes are `PTY badvalue`, `PTY launch`, `PTY limit`, `PTY nohandle`, `PTY
notfound`, `PTY oserror`, `PTY timeout`, and `PTY usage`. A custom `timeout` body
can choose a different completion for `expect`.

## Lifetime and timeouts

Each PTY owns a supervised process tree in the host root job and a narrower
per-PTY job. `read -timeout` and `expect -timeout` bound observation only; there
is no PTY lifetime deadline. `close` terminates the tree and invalidates the
token. Interpreter shutdown closes remaining PTYs.

## Examples

```tcl
set p [pty spawn -- cmd.exe]
try {
    pty send $p "echo hello\r"
    pty expect $p -timeout 5s {
        {*hello*} { puts matched }
        timeout   { error "prompt did not answer" }
    }
} finally {
    pty close $p
}
```

Collect what a program writes to a wide terminal, and its exit code. The last of
the output can arrive a moment after the program has ended:

```tcl
set p [pty spawn -winsize {132 43} -- cmd.exe /c dir]
try {
    set output {}
    while {[dict get [pty info $p] running]} { append output [pty read $p -timeout 200ms] }
    while {[set more [pty read $p -timeout 200ms]] ne {}} { append output $more }
    puts "exit [dict get [pty info $p] exit]: [string length [pty strip $output]] characters"
} finally {
    pty close $p
}
```

## Constraints

ConPTY's API minimum is Windows 10 version 1809; Machteld's supported platform
policy is narrower (see the runtime contract). This is a terminal interface,
not a binary-safe transport or a line protocol. What `read` returns can end
within a line or a screen control, but never within a character. `strip` is a
pragmatic escape remover, not a full terminal emulator. Strip what you have
collected, not every piece by itself.
Use `child start -channels` for binary data or a strictly decoded protocol.

## Subcommands

<a id="spawn"></a>
### spawn

#### Synopsis

`pty spawn ?-arg0 word? ?-breakaway deny|allow? ?-cpu d? ?-dir path? ?-env dict?
?-mem size? ?-winsize {columns rows}? ?--? command ?arg ...?`

#### Arguments and options

Launch options follow the corresponding `run` options; there is no `-timeout`.
`-winsize` sets the size of the terminal: two integers from 1 to 32767, `{80 25}`
when it is not given.

#### Results

Returns a new PTY token after born-in-job launch.

#### Errors

Reports resolution, launch, option, and OS failures in the `PTY` domain.

#### Lifetime and timeouts

The process remains owned until `close` or interpreter shutdown.

#### Examples

`set p [pty spawn -dir C:/work -- powershell.exe -NoLogo]`

#### Constraints

The terminal keeps its size until `resize` changes it. It does not follow the
size of a window or console of the calling program.

#### See also

`machteld/command/child#start`.

<a id="send"></a>
### send

#### Synopsis

`pty send token bytes`

#### Arguments and options

Writes Tcl's internal string representation to the terminal input pipe. Unlike
`run -stdin`, this does not implement the bytearray/external-UTF-8 rule:
bytearrays are coerced to strings and embedded NUL uses Tcl's modified UTF-8.
Use ordinary terminal text; do not use this call to transfer arbitrary bytes.

#### Results

Returns empty after all bytes have been written. Terminal output produced while
the synchronous write is in progress is retained in order for later `read`
calls; this prevents bidirectional pipe backpressure from deadlocking a large
send.

#### Errors

Rejects stale tokens, reports pipe-write failures, and raises `PTY limit` if
retaining further output would exceed the 8 MiB per-PTY send queue. Already
retained bytes remain available to `read` after that error.

#### Lifetime and timeouts

The write is synchronous and has no timeout.

#### Examples

`pty send $p "dir\r"`

#### Constraints

Supply carriage return when the interactive program expects Enter. A failed
synchronous send may already have written a prefix of the supplied bytes; drain
or close the PTY rather than blindly retrying the entire payload. The 8 MiB
per-PTY limit applies to output retained by Machteld while sending, not the small
amount that may additionally remain in the Windows output pipe.

#### See also

`machteld/command/pty#read`.

<a id="read"></a>
### read

#### Synopsis

`pty read token ?-timeout duration?`

#### Arguments and options

Without `-timeout`, performs an immediate poll. A zero duration is also a poll.

#### Results

Returns a Tcl string built from at most 8192 currently available terminal bytes;
empty means no bytes arrived before the bound or the output pipe reached EOF.
Bytes retained during `send` are returned before newer bytes in the output pipe.
The limit counts incoming bytes, not Tcl characters. The start of a character
whose rest has not arrived yet is kept for the next call.

#### Errors

Rejects bad durations/options and stale handles.

#### Lifetime and timeouts

Reading consumes bytes but never closes the PTY.

#### Examples

`append transcript [pty read $p -timeout 100ms]`

#### Constraints

Empty does not distinguish timeout from EOF; consult `pty info` when needed.

#### See also

`machteld/command/pty#expect`.

<a id="expect"></a>
### expect

#### Synopsis

`pty expect token ?-timeout duration? {glob body ... ?timeout body?}`

#### Arguments and options

Patterns use Tcl `string match` against an accumulating VT-stripped buffer.
The default timeout is 10 seconds. Bodies execute in the caller's scope.

#### Results

Returns the first matching body's result. The default timeout body raises
`PTY timeout`; an explicit `timeout` pattern supplies the alternate body.

#### Errors

Rejects odd pattern/body lists, unknown options, and stale handles. Body errors
propagate normally.

#### Lifetime and timeouts

It reads in bounded slices until a match or the deadline and leaves the PTY live.

#### Examples

`pty expect $p {{*Password:*} {pty send $p "$secret\r"}}`

#### Constraints

Matching sees stripped accumulated output, not a terminal screen model.
The transcript accumulated during one `expect` call has no byte or character
cap. A time limit is not a memory limit under sustained output. Keep exchanges
short or implement a bounded matching buffer over `pty read`; use channel-mode
children where strict framing or arbitrary binary output matters. Reads block
the calling thread rather than servicing unrelated Tcl events.

#### See also

`machteld/command/pty#strip`.

<a id="strip"></a>
### strip

#### Synopsis

`pty strip text`

#### Arguments and options

Takes text and no options; it does not require a PTY token.

#### Results

Returns text without common CSI, OSC, charset, keypad, cursor, and related
escape sequences.

#### Errors

Only Tcl wrong arity is expected.

#### Lifetime and timeouts

Pure transformation with no handle or timeout.

#### Examples

`puts [pty strip $raw]`

#### Constraints

Not a complete ECMA-48 parser or screen renderer.

#### See also

`machteld/command/pty#read`.

<a id="resize"></a>
### resize

#### Synopsis

`pty resize token {columns rows}`

#### Arguments and options

Takes a token and the new size: two integers from 1 to 32767.

#### Results

Returns empty. The program is told of the new size as it is when a user changes
the size of a terminal window, and Windows sends the screen again.

#### Errors

A size that is none reports `PTY badvalue` and changes nothing. A stale token
reports `PTY nohandle`.

#### Lifetime and timeouts

Returns at once. The program reacts in its own time.

#### Examples

`pty resize $p {132 43}`

#### Constraints

Many programs look at the size only when they start.

#### See also

`machteld/command/pty#spawn`.

<a id="info"></a>
### info

#### Synopsis

`pty info token`

#### Arguments and options

Takes one token and no options.

#### Results

Returns a dict:

| Key | Meaning |
| --- | --- |
| `token`, `pid` | The handle, and the process ID of the program itself. |
| `running` | 1 while the program, or anything it started, still runs. |
| `exit` | The 32-bit exit code of the program itself. Empty while it runs. |
| `winsize` | The size of the terminal: columns and rows. |
| `pending` | Bytes of output that `read` can take now, including those retained during a `send`. |

#### Errors

Rejects stale handles; job-state query can report `PTY oserror`.

#### Lifetime and timeouts

Does not read or alter the handle.

#### Examples

`dict get [pty info $p] pending`

#### Constraints

`pending` is a raw byte count, not a terminal character or line count.

#### See also

`machteld/command/pty#read`.

<a id="list"></a>
### list

#### Synopsis

`pty list`

#### Arguments and options

Takes no arguments.

#### Results

Returns live PTY tokens owned by the interpreter.

#### Errors

Only wrong arity is expected.

#### Lifetime and timeouts

Does not change ownership.

#### Examples

`foreach p [pty list] { puts [pty info $p] }`

#### Constraints

Ordering is not a scheduling contract.

#### See also

`machteld/command/pty#close`.

<a id="close"></a>
### close

#### Synopsis

`pty close token`

#### Arguments and options

Takes one live token.

#### Results

Returns empty.

#### Errors

Rejects stale tokens and reports teardown failure as `PTY oserror`.

#### Lifetime and timeouts

Terminates the complete PTY job, drains final output during ConPTY teardown,
and invalidates the token.

#### Examples

`try { ... } finally { pty close $p }`

#### Constraints

Do not use the token after close.

#### See also

`machteld/command/child#close`.

## See also

`machteld/command/run`, `machteld/command/child`,
`machteld/guide/execution-model`.
