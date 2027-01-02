---
id: machteld/command/child
type: command
title: child
summary: Own and supervise asynchronous process trees through opaque handles.
commands: child, child start, child present, child photo, child wait, child shutdown, child kill, child info, child list, child close
---

# child

`child` separates launch, observation, termination, and release while preserving
the same Job Object supervision used by `run`.

## Synopsis

```tcl
child start ?launch options? ?--? command ?arg ...?
child present token ?-class name?
child photo token ?-class name? ?-title pattern? \
    ?-source screen|program? ?-timeout duration?
child wait token ?-timeout duration?
child shutdown token
child kill token ?exitCode?
child info token
child list
child close token
```

## Arguments and options

Launch options are `-timeout`, `-mem`, `-cpu`, `-dir`, `-env`, `-arg0`,
`-stdin`, `-channels`, `-onexit commandPrefix`, `-console default|none`,
`-window default|visible|hidden|normal`, `-desktop default|private`, and
`-breakaway deny|allow`. The
start-time `-timeout` is an
autonomous lifetime deadline. `-channels` exposes all three pipes. `-channels`
and `-stdin` are mutually exclusive. Observation timeout belongs only to
`child wait`.

## Results

`start` returns an opaque `child#...` token. `wait` returns the standard process
result dict. `info` returns at least `token`, `pid`, and `running`, plus `exit`
after reap and `stdin`, `stdout`, and `stderr` channel names in channel mode.
`list` returns owned tokens. `kill` and `close` return the empty value.
`present` returns a snapshot of a window owned by the child or one of its
supervised descendants. `photo` returns a picture of one, as the bytes of a PNG
file.

## Errors

Raised codes are `CHILD badvalue`, `CHILD hung`, `CHILD launch`, `CHILD nohandle`,
`CHILD notfound`, `CHILD oserror`, `CHILD timeout`, and `CHILD usage`. Tcl may
additionally report wrong arity or value conversion. A wait deadline is a result
state, not an exception; `hung` and `timeout` come from `child photo`.

## Lifetime and timeouts

Every token owns a complete process tree. A start-time `-timeout` is enforced by
a monitor even if the script never waits. A wait-time `-timeout` bounds only
that call and leaves a running child alive. `close` is the release operation and
terminates the tree if needed. Interpreter shutdown also closes owned children.

## Examples

```tcl
set c [child start -timeout 2m -- compiler.exe input.c]
try {
    set result [child wait $c]
} finally {
    child close $c
}
```

For a complete evented channel-mode example, see
`examples/project-inspector/model.tcl` in the repository. Do not copy a pattern
that sends a request and then blocks in `child wait` without draining its pipes.

## Constraints

Channel mode transfers pipe-draining responsibility to the script. Undrained
stdout or stderr can fill and block a child. Close stdin when an EOF-driven
protocol has received its final request. The exposed channels start in binary,
blocking mode; explicitly set `-blocking 0` before evented I/O and drain both
streams in bounded callbacks. `child wait` blocks the calling thread and does
not pump channel events, so do not wait indefinitely for a child whose output
still needs those callbacks. A token is valid only in its creating interpreter
and until `close`. Channel names can be reused after a channel is closed; do
not cache them as permanent identities or use an old name after closing it.

As for `run`, the memory cap is per-process committed memory, the CPU cap is
per-process user-mode CPU time, and neither is a total-tree budget or a
permissions sandbox. Observation timeout does not cancel work. Kill, lifetime
timeout, and close do not roll back side effects.

## Subcommands

<a id="start"></a>
### start

#### Synopsis

`child start ?-timeout d? ?-mem size? ?-cpu d? ?-dir path? ?-env dict?
?-arg0 word? ?-stdin bytes? ?-channels? ?-console default|none?
?-window default|visible|hidden|normal? ?-desktop default|private?
?-breakaway deny|allow? ?-onexit commandPrefix? ?--? command ?arg ...?`

#### Arguments and options

The process options match `run`; defaults are inherited directory/environment,
no deadline or resource cap, captured output, and stdin connected to `NUL`.
`-channels` creates binary Tcl channels; otherwise output capture is bounded to
1 MiB per stream.

The captured output is that of the tree: it is complete when the last process of
the tree has ended. A program outside it that still holds the pipe is not waited
for.

`-console default` (the default) lets a console program share the console of
this one. Where this one has none, as a program that only has windows, the child
gets a console without a window, which the console programs it starts share:
nothing flashes on the screen. Windows runs a small process for that console. It
belongs to the job and ends with the last program that uses it.

`-console none` starts the target without any console.
Windows calls this creation mode `DETACHED_PROCESS`. It is the lighter choice
for a helper that only uses its standard streams. Input, captured output, channel
mode, and ownership of the process tree work as usual. A console program that
such a helper starts itself can open a window, unless the helper is a Machteld
program or asks Windows for none.

`-window visible` requests a normal initial window and enables `child present`
for this token. `normal` is an alias for `visible`. Use `-window hidden` for
a helper that should start with its first window hidden. The default,
`-window default`, leaves the initial show state to the application. All
settings work with either console setting. Under a host without a console,
`-window visible` also leaves a console program the window of its console.
Windows passes the request to the
launched process. The application controls later window changes and the
initial state of processes it launches itself.

`-desktop private` puts the windows of the program, and of what it starts, on a
desktop that is on no screen: nobody sees them, and they never take the
keyboard. The page of `run` tells, under "A private desktop", what this does and
does not keep from the user. It cannot be combined with `-window visible`.

`-breakaway allow` lets the program, and what it starts, start processes that
leave the job, as for `run`. Such a process no longer belongs to this child:
`wait`, `kill` and `close` do not see it. The default is `deny`.

With `-onexit`, the owning interpreter's event loop invokes
`{*}$commandPrefix $token $result` once when the whole job exits and native
capture has drained. The prefix must be a nonempty Tcl list. A normal
completion supplies the same result as `child wait`. A native supervision or
I/O failure supplies `status oserror` and a diagnostic in `message`.
Callback errors go to Tcl's background error handler. A channel-mode caller
continues to drain stdout and stderr through EOF, including bytes buffered in
Tcl when the completion event arrived.

An explicit wait leaves the notification queued. Closing the token or deleting
its interpreter cancels a pending notification. The callback can close its own
token. Run the normal Tcl or Tk event loop to receive notifications.

#### Results

Returns the new child token after successful born-in-job launch.

#### Errors

Reports invalid options/values, command resolution, launch, or channel setup in
the `CHILD` domain.

#### Lifetime and timeouts

The token owns the tree immediately. `-timeout` starts at launch and kills the
whole tree when elapsed.

#### Examples

`set c [child start -timeout 30s -- compiler.exe input.c]`

#### Constraints

`-channels` cannot be combined with `-stdin`; use the returned stdin channel.

#### See also

`machteld/command/run`, `machteld/command/scope`.

<a id="present"></a>
### present

#### Synopsis

`child present token ?-class name?`

#### Arguments and options

Pass a token returned by `child start -window visible` (or `normal`). The optional Windows
window class name is an exact, case-insensitive match. It accepts 1 to 255
UTF-16 code units and excludes embedded NUL.

#### Results

The result contains `status` (`pending` or `ready`) and five booleans.

| Key | Meaning |
|---|---|
| `visible` | Windows marks the selected window visible. |
| `iconic` | The window is minimized. |
| `cloaked` | The desktop compositor has cloaked the window. |
| `onScreen` | At least 32 by 24 pixels intersect a monitor's work area. |
| `foreground` | The selected window is the foreground window. |

A visible, restored, uncloaked window with usable on-screen geometry is
`ready`. It can be ready while another application has foreground focus.
When no eligible window is found, the result is `pending` with all five flags
false. This also covers a supervised tree whose windows have all exited.

#### Errors

A closed or foreign token reports `CHILD nohandle`. A token started without
`-window visible` or `normal`, or an invalid class value, reports `CHILD badvalue`.
Malformed options report `CHILD usage`. Windows query errors can report
`CHILD oserror`.

#### Lifetime and timeouts

Each call checks the current input desktop once. For an eligible, uncloaked
window, presentation may request a restore, move an off-screen window onto
its nearest monitor, and request foreground attention. A GUI can poll from an
`after` callback while the application creates its first window. Once a
presentation attempt is complete, later calls on that token observe the
window, respecting any subsequent action by the user.

#### Examples

```tcl
set c [child start -window normal -- editor.exe document.txt]
set view [child present $c]
if {[dict get $view status] eq "pending"} {
    puts "Waiting for the editor window"
}
```

#### Constraints

Selection is limited to ordinary top-level application windows in this
token's Windows Job Object. By default the window must already be visible.
An explicit class can also select a hidden application window. A cloaked
window is reported as observed on the current desktop. Windows controls
foreground activation and may signal attention through the taskbar.

#### See also

`machteld/command/child#start`, `machteld/command/child#info`.

<a id="photo"></a>
### photo

#### Synopsis

`child photo token ?-class name? ?-title pattern? ?-source screen|program?
?-timeout duration?`

#### Arguments and options

Without options the window in front is taken, of those that the program and what it
started have open; tooltips and the like are passed over. `-class` selects by the
whole name of the window class, in any case. `-title` selects by the title, with a
pattern for `string match`. With either one every visible window counts, also a
tooltip or a menu (its class is `#32768`).

`-source` says who makes the picture.

| `-source` | The picture |
| --- | --- |
| `screen` | The window as Windows shows it on the screen. This is the default. |
| `program` | What the program draws itself. The content is the same, dot for dot, as long as the program draws in the ordinary way, as Tk and the controls of Windows do. What it draws with DirectX is missing, and that place is black or white: video, web pages, `surface`. The title bar has the look of older versions of Windows. |

`-timeout` is the longest time that the call may take, two minutes by default.

#### Results

Returns the bytes of a PNG file. It shows the window with its title bar and in the
window's own pixels. Other windows in front of it do not matter, nor does
`-desktop private`.

#### Errors

| Code | Meaning |
| --- | --- |
| `CHILD notfound` | There is no such window: not yet, or not any more. A minimized window does not count. |
| `CHILD hung` | The program has not answered in the time that `-timeout` gives. |
| `CHILD timeout` | The program answers, but Windows has not drawn its window in that time. |
| `CHILD oserror` | Windows cannot draw the window. |

A bad class name, source or duration reports `CHILD badvalue`.

#### Lifetime and timeouts

A picture takes some hundredths of a second. For the source `screen` it can also take
half a minute or more, and the program is not to blame for it. One part of Windows,
the window manager, draws the screen and these pictures, for all programs, one after
the other. A program that shows hundreds of windows or widgets at once holds it up,
also on a private desktop. The screen stands still then, too. The source `program`
does without it. So take that one for a test that only looks at the content, and give
the others a long `-timeout`.

When the time is up the call returns, and a picture that comes later is thrown away.
For a picture Windows has the program paint its window once more. Nothing else
changes in the program.

#### Examples

```tcl
set c [child start -desktop private -- editor.exe document.txt]
set limit [expr {[clock seconds] + 20}]
while {[catch {child photo $c -title "document.txt*"} picture options]} {
    if {[dict get $options -errorcode] ne {MACHTELD CHILD notfound} || [clock seconds] > $limit} {
        return -options $options $picture
    }
    after 50
}
publish bytes editor.png $picture
child close $c
```

#### Constraints

A window can be there before the program has drawn all of it. Have a program of your
own say when it is ready. What a program protects from being recorded is black.

#### See also

`machteld/command/child#start`, `machteld/command/child#shutdown`.

<a id="wait"></a>
### wait

#### Synopsis

`child wait token ?-timeout duration?`

#### Arguments and options

`-timeout` defaults to an unbounded observation wait and does not alter the
start-time lifetime deadline.

#### Results

Returns `status`, `exit`, `pid`, `out`, `err`, and `truncated`. If the
observation deadline expires first, `status` is `running` and the token remains
live.

#### Errors

Rejects stale tokens, malformed duration values, and wait failures.

#### Lifetime and timeouts

A completed child is reaped once; later waits return its retained result.

#### Examples

`if {[dict get [child wait $c -timeout 1s] status] eq "running"} { ... }`

#### Constraints

Waiting does not close the token.

#### See also

`machteld/command/wait`.

<a id="shutdown"></a>
### shutdown

#### Synopsis

`child shutdown token`

#### Arguments and options

Pass the token for a supervised child.

#### Results

Returns a dict. `windows` counts the ordinary top-level windows, on the
caller's desktop or the private one of this child, to which Machteld posted
`WM_CLOSE`. They must belong to
the token's job, including its descendants. `stdin` is true if Machteld
closed the token's open channel-mode stdin. Closing follows Tcl's normal
flushing rules. The stdout and stderr channels remain available.

#### Errors

A released or foreign token reports `CHILD nohandle`. Windows enumeration
or message-delivery failures can report `CHILD oserror`. A channel transform
can return its own error while closing stdin.

#### Lifetime and timeouts

Shutdown requests a cooperative exit. A GUI may ask the user to save or
decline. A worker can finish its current request on stdin EOF. The token
remains live for completion notification, wait and close. Repeated calls
return the recorded request. If neither endpoint existed, a later call
can retry after the application creates its window.

#### Examples

```tcl
set request [child shutdown $c]
if {[dict get [child wait $c -timeout 2s] status] eq "running"} {
    child kill $c
}
```

#### Constraints

An existing start-time deadline still applies. An application with its own
shutdown protocol can write its final request before closing stdin. Use
`-onexit` and an `after` timer when a Tk application needs to remain
responsive while waiting.

#### See also

`machteld/command/child#wait`, `machteld/command/child#kill`.

<a id="kill"></a>
### kill

#### Synopsis

`child kill token ?exitCode?`

#### Arguments and options

`exitCode` is an optional integer job-termination code and defaults to `1`.

#### Results

Returns empty after requesting termination of the complete job. Where everything
in the job has already ended, it does nothing: the result stays what it was.

#### Errors

Rejects stale handles, invalid exit codes, or OS termination failure.

#### Lifetime and timeouts

The token remains owned; use `wait` to observe and `close` to release it.

#### Examples

`child kill $c`

#### Constraints

This kills descendants by Job Object identity, unlike PID-snapshot tree kill.

#### See also

`machteld/command/mtps#kill`.

<a id="info"></a>
### info

#### Synopsis

`child info token`

#### Arguments and options

Takes exactly one live child token and no options.

#### Results

Returns non-consuming state and channel names as described above.

#### Errors

A stale or foreign token reports `CHILD nohandle`.

#### Lifetime and timeouts

The query neither waits nor changes ownership. In channel mode, fields retain
the original channel names even after the script closes one. A name can later
be reused for an unrelated channel; it is not proof that the child still owns
that channel. Child cleanup tracks channel identity and does not close a
replacement merely because its name matches.

#### Examples

`if {[dict get [child info $c] running]} { puts still-running }`

#### Constraints

`exit` is present only after reap; channel keys only after `-channels` start.

#### See also

`machteld/command/child#wait`.

<a id="list"></a>
### list

#### Synopsis

`child list`

#### Arguments and options

Takes no arguments or options.

#### Results

Returns all child tokens owned by this interpreter.

#### Errors

Only wrong arity is expected.

#### Lifetime and timeouts

Listing neither waits nor consumes handles.

#### Examples

`foreach c [child list] { puts [child info $c] }`

#### Constraints

The order is not a scheduling guarantee. The workers of a pool are in the list
too, but they are the pool's: leave them to it.

#### See also

`machteld/command/scope`.

<a id="close"></a>
### close

#### Synopsis

`child close token`

#### Arguments and options

Takes exactly one live child token.

#### Results

Returns empty.

#### Errors

A stale token reports `CHILD nohandle`. Once a live token is accepted, `close`
performs best-effort teardown and returns empty; it does not surface low-level
teardown failures as `CHILD oserror`.

#### Lifetime and timeouts

Closes exposed channels first, then attempts to kill a still-running tree and
release its native resources. The token becomes invalid even if low-level
teardown encounters an error. `close` waits until the processes are gone. Windows
cannot end a process that is stuck in a driver, one that waits for a lost network
drive for example. After ten seconds `close` gives up on such a process and returns.

#### Examples

`try { ... } finally { child close $c }`

#### Constraints

Do not use a token or its channel names after close.

The owning Tcl interpreter also owns the supervised jobs. Deleting that
interpreter terminates its remaining trees even when the host process continues
running. Process exit provides the same cleanup backstop. Neither path proves
that an interrupted child performed no side effects; reconcile externally
visible state before deciding to replay work.

#### See also

`machteld/command/scope`.

## See also

`machteld/command/run`, `machteld/command/wait`,
`machteld/command/scope`, `machteld/guide/execution-model`.
