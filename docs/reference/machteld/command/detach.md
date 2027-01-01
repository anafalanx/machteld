---
id: machteld/command/detach
type: command
title: detach
summary: Launch a program that outlives this one and return its PID.
commands: detach
---

# detach

## Synopsis

```tcl
detach ?-dir path? ?-env dict? ?-arg0 word? ?--? command ?arg ...?
```

## Arguments and options

`command` resolution, `-dir`, `-env`, `-arg0`, and `--` have the same meanings
as for `run`. The child's standard streams are connected to `NUL`. There are no
capture, callback, resource-limit, or deadline options.

The program does not share the console of the one that starts it. It gets a
console of its own without a window, and the console programs that it starts use
that one too. It is also in a process group of its own. So closing the terminal,
or pressing Ctrl+C in it, does not reach the detached program.

## Results

Returns the new process ID.

## Errors

Raised codes are `DETACH badvalue`, `DETACH launch`, `DETACH notfound`,
`DETACH oserror`, and `DETACH usage`. `DETACH launch` is also the answer when
the new program could not outlive this one: nothing is started then.

## Lifetime and timeouts

Machteld relinquishes its process handle immediately after successful launch.
The detached process and its descendants can outlive the host. There is no
timeout and no later Machteld handle with which to observe or terminate it.

A program that Machteld started with `run`, `child start` or `pty spawn` is in a
Windows job that ends everything in it and lets nothing leave, so `detach` in
it raises `DETACH launch`. Whoever starts that program allows it with
`-breakaway allow`; then `detach` works there. The same holds for the jobs that
other programs make, such as a build server or an editor: what counts is whether
the job around this program ends its members and lets none leave.

## Examples

```tcl
set pid [detach -dir C:/service -env {MODE production} -- daemon.exe]
puts "daemon started as $pid"
```

## Constraints

This is the one API that deliberately breaks Machteld's bounded-lifetime law.
Use it only for an intentionally independent service. A returned PID is not a
stable lifetime identity and can later be reused by Windows.

Current Windows keeps every process of a session in a job of its own, which does
not end its members early. Being in some job therefore says nothing about a
detached program. A job further out than the one around this program stays
invisible: when a Machteld program in a closed job starts another with
`-breakaway allow`, what that one detaches outlives both, yet ends with the
closed job.

As with every program in a new process group, Windows has Ctrl+C switched off in
the detached program and in what it starts. A program that opens a console for
its user can switch it on with `SetConsoleCtrlHandler(NULL, FALSE)`.

## See also

`machteld/command/run`, `machteld/command/child`,
`machteld/guide/execution-model`.
