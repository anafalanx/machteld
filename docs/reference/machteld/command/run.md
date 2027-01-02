---
id: machteld/command/run
type: command
title: run
summary: Launch a supervised process tree, wait for it, and return bounded output and status.
commands: run
---

# run

`run` is the linear, supervised process launcher. The new process is born into
Machteld's root Job Object and its own kill-on-close job before user code runs.

## Synopsis

```tcl
run ?-timeout duration? ?-mem size? ?-cpu duration? ?-dir path? \
    ?-env dict? ?-arg0 word? ?-stdin bytes? ?-onout commandPrefix? \
    ?-onerr commandPrefix? ?-inherit? ?-console default|none? \
    ?-desktop default|private? ?-breakaway deny|allow? \
    ?-wait tree|root? ?-truncate keep|error? \
    ?--? command ?arg ...?
```

Use `--` when `command` or one of its arguments could be read as an option.

## Arguments and options

- `command ?arg ...?` is the program and its argument vector. See
  [Finding the program](#finding-the-program).
- `-timeout duration` sets a lifetime deadline for the complete process tree.
  There is no default deadline. Durations require `ms`, `s`, `m`, or `h`.
- `-mem size` sets the per-process Job Object committed-memory limit. `0` (the
  default) means no limit. It is not a working-set/RSS cap or a combined tree
  budget. Sizes use the runtime binary-size grammar.
- `-cpu duration` sets the per-process cumulative user-mode CPU-time limit.
  Omitted or `0ms` means no limit; a bare `0` is not a duration. This is not
  elapsed time, a CPU percentage, or an aggregate tree limit.
- `-dir path` selects the working directory; the default is inherited. Windows
  starts no process in a directory whose path has more than 258 characters.
  Such a one is given to the child by its short name (`C:\LONGNA~1\...`), which
  most volumes keep. Where there is none, the call fails with
  `{MACHTELD RUN launch}`. So it does for a directory that is not there, and for an
  empty path.
- `-env dict` overlays environment names and values on the inherited
  environment. Names compare case-insensitively on Windows, so `Path` and
  `PATH` in one dictionary are an error. A value, and the environment as a whole,
  may have any size.
- `-arg0 word` changes only argument zero after executable resolution.
- `-stdin bytes` supplies the child's standard input and then closes it. A
  bytearray is written byte-for-byte; any other value is written as UTF-8.
  The child need not read all of it: when it stops reading or ends, the rest is
  dropped and its result is returned as usual.
  Without `-stdin`, captured mode connects standard input to `NUL`.
- `-onout commandPrefix` and `-onerr commandPrefix` stream complete lines to
  callbacks. The prefix is a nonempty Tcl list, a command and perhaps its first
  arguments, such as `{lappend ::lines}` or `{apply {{line} {puts $line}}}`. Any
  other value fails with `{MACHTELD RUN badvalue}` before the program starts. The
  line (without newline or a trailing carriage return) is appended as one
  argument, and the command is evaluated at global scope. Callback-mode
  output must be valid UTF-8. Each line is limited to 16 MiB of incoming bytes,
  excluding LF but including an optional trailing CR. The limit is enforced
  during reading, including for a line that never ends. The final partial line
  at EOF is delivered once, with the same validation and limit.
- `-inherit` connects the child directly to the host's standard handles and
  disables captured output. It cannot be combined with callbacks or `-stdin`.
- `-console default` (the default) lets a console program share the console of
  this one. Where this one has none, as a program that only has windows, the
  console program gets a console without a window, and so does what it starts:
  nothing flashes on the screen. `-console none` starts it without any console.
  That saves the process that Windows runs for each console, and suits a
  program that only uses its standard streams. But a console program that such a
  program starts itself can then open a window. A console without a window has the
  code page that Windows gives every new console. Some programs also use it for
  what they write to a pipe.
- `-desktop private` starts the program on a desktop of its own. See
  [A private desktop](#a-private-desktop).
- `-breakaway allow` lets the program, and what it starts, start processes that
  leave the job: a Machteld program can then `detach`, and a build tool can leave
  its server behind. Only a process that asks Windows for it leaves
  (`CREATE_BREAKAWAY_FROM_JOB`). It is no longer waited for, limited or ended
  here. The default, `deny`, keeps every process in the job.
- `-wait tree` (the default) returns when the program and everything it started
  have ended. `-wait root` returns when the program itself has ended, and ends
  what it left behind. Use it for a tool that leaves a server running, which
  `run` would otherwise wait for: compilers, build tools and `gpg` do that.
- `-truncate keep` (the default) keeps the first MiB of a captured stream and
  lists a stream that had more in `truncated`. With `-truncate error` such a
  stream makes the call fail with `{MACHTELD RUN limit}`, after the program has
  ended. Streams with a callback have no such limit.

### Finding the program

`run`, `child start`, `detach` and `pty spawn` find a program in the way `cmd`
does.

- **A name without a path**, such as `git` or `tool1.2`, is looked up in the
  folders of `PATH`, one after the other. The first folder that has the program
  wins. It is the `PATH` that the child gets: what `-env` sets counts. The folder
  where the child runs is not searched, unless `PATH` names it, with `.` for
  example. Empty entries are passed over. A relative entry starts at the folder
  where the child will run. Quotes around an entry protect a semicolon in it.
- **In one folder**, a name that ends in `.exe`, `.com`, `.bat` or `.cmd` is tried
  as it is. Then these endings are appended, in the order of the child's
  `PATHEXT`, and `.com`, `.exe`, `.bat`, `.cmd` when it has none. So `tool1.2`
  finds `tool1.2.exe`, and of `tool.exe` and `tool.cmd` in the same folder the
  first one runs. Other endings in `PATHEXT`, such as `.vbs`, are passed over:
  Windows needs another program to open those. Start that program instead.
- **A name with `/`, `\` or a drive** is a path. It is taken as given, relative to
  the folder where the child will run: that of `-dir` if there is one. It is never
  searched for. The endings are appended in the same way, and the file is
  also tried without one.

A `.bat` or `.cmd` file is run by `cmd.exe`, with every argument quoted so that
its characters stay text. An argument with a line break cannot be passed to one
and is refused. A program may have a path of any length. A batch file with one
of 260 characters or more is given to `cmd.exe` by its short name.

### A private desktop

With `-desktop private`, `run` and `child start` put the windows of a program, and
of what it starts, on a desktop that is on no screen. Nothing there is seen by
the user, takes the keyboard from another program, or moves the mouse pointer. It
is meant for tests of programs with windows, and for a tool that insists on
showing one. All programs that an interpreter starts in this way share one
desktop. It is made at the first use and is gone with the interpreter.
`child photo` shows what is on it.

A console program there gets a console of its own without a window, unless it
uses the standard streams of this program with `-inherit`.

Some things still reach the user. Sound and the clipboard are shared. A program
can hand its work to one that already runs on the user's desktop, as browsers,
Explorer and apps from the Store do. And when a program with windows starts a
console program without asking for a hidden console, Windows may show that in
Windows Terminal, on the user's desktop. A private desktop is no boundary for a
program that means harm.

## Results

Returns a dict with `status`, `exit`, `pid`, `out`, `err`, and `truncated`.
`status` is `ok`, `error`, `timeout`, or `killed`; `exit` is the root process's
32-bit exit code. Captured `out` and `err` are bytearrays containing the first
1 MiB of each stream; `truncated` lists streams that exceeded that bound. A
stream delivered to a callback is not also retained in its result field; the
other stream is still captured unless it too has a callback. In inherited mode
both output fields are empty.

A deadline is represented by `status timeout`, not raised as a Tcl error. The
root can exit before a descendant, so `exit 0` and `status timeout` can coexist.

## Errors

Raised Machteld codes are `RUN badvalue`, `RUN launch`, `RUN notfound`,
`RUN limit`, `RUN oserror`, and `RUN usage`. `RUN limit` is also the code of
cut-off output under `-truncate error`. An oversized callback line raises
`{MACHTELD RUN limit}` after terminating the supervised tree; the partial line
is not delivered. A callback failure is re-raised unchanged after
the supervised tree has been terminated. Tcl may also report wrong arity or
value-conversion errors.

## Lifetime and timeouts

The call blocks until the whole Job Object is empty, including descendants, or
until its lifetime deadline kills that tree. With `-wait root` it blocks until
the program itself has ended, and what it left behind is gone. The deadline is for
the program then: when it ends in time, the status is its own. Capture drains
concurrently to avoid pipe deadlock. Callback mode reads output on the calling thread; it does
not promise to service unrelated Tcl events. A line is handed on as soon as it
arrives. Reads of at most 65536 bytes from each stream take turns, so a
continuous stdout burst cannot prevent stderr
draining. The lines of one stream keep their order; between the two streams
there is none to rely on. Callback code itself must return promptly. For a
responsive Tk window,
use `child start -channels` and bounded channel-event callbacks instead of `run`.
The deadline can terminate the tree while a callback is running, but it cannot
interrupt that Tcl callback or bound cleanup time.

The output is that of the tree. When its last process has ended, what it wrote is
complete and the call returns, even if a program outside the tree, one that was
allowed to leave for example, still holds the pipe. What such a program writes
later is not collected.

## Examples

```tcl
set r [run -timeout 30s -dir C:/work -env {MODE test} -- tool.exe -q]
if {[dict get $r status] ne "ok"} {
    puts stderr [dict get $r err]
}

run -inherit -- git log --oneline
```

## Constraints

This is a Windows process launch, not shell evaluation: quoting and redirection
characters are ordinary arguments. Use `cmd.exe /c` explicitly when shell
syntax is intended. Capture is intentionally bounded; use callbacks or inherited
I/O for streams whose total size is unbounded (individual callback lines still
have the 16 MiB limit). Use capture or `child -channels` for arbitrary binary
output or custom framing because callback lines require UTF-8. A callback may
retain its arguments itself; that application-owned memory is not bounded by
`run`. `manifest` exposes the capture, line and per-stream read limits.

Jobs own lifetime, not authority: the child retains the user's permissions.
`-dir` is not confinement and `-env` does not remove inherited credentials.
Memory/CPU caps apply separately to every process in the job; a descendant can
consume its own allowance. Limit-triggered exits are not reported as the
explicit lifetime-timeout status, and termination does not roll back work.

## See also

`machteld/command/child`, `machteld/command/scope`,
`machteld/command/detach`, `machteld/guide/execution-model`.
