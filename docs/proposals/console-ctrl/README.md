---
type: proposal
title: Console control ownership
description: A console verb that lets an inherited child own Ctrl-C.
tags: [machteld, process, console, windows]
---

# Console control ownership

A gap in the execution model about the console that a launch shares. Written up
here with working code so the slice can be taken whole into a release; it is not
committed to a version yet. A second gap described here, the window that flashed
for a console program under a host without a console, is closed: see
`-console` on the `run` and `child` pages.

## The Ctrl-C gap

`run -inherit` hands the child the host's own console, which is the point:
the child reads and writes the terminal directly. Windows then delivers
`CTRL_C_EVENT` to every process attached to that console. The host's
default handler exits the host, and because supervised children are born
into the host's kill-on-close root job, the child tree dies with it. The
child never gets to decide what Ctrl-C means, so an editor, a REPL, or a
build that traps interrupts cannot be run through a machteld program the
way it can be run from a shell.

A front door that dispatches to arbitrary tools needs the opposite
contract: the parent ignores console interrupts, the console-sharing child
receives them and decides, and the parent then reports whatever exit code
the child produced. That is what Go's `signal.Ignore(os.Interrupt)` gives a
program of the same shape.

Proposed surface, deliberately a plain switch with a readable state and no
callback machinery:

```tcl
console ctrl ignore     ;# SetConsoleCtrlHandler(NULL, TRUE)
console ctrl default    ;# SetConsoleCtrlHandler(NULL, FALSE)
console ctrl            ;# the mode in force
```

Only `CTRL_C_EVENT` is affected; Ctrl-Break and window-close keep their
default handling, which matches the narrow behaviour being replaced.

## What is here

- `console.c.txt` — the verb, built and gated in a since-abandoned
  experiment where the namespace was `::mt`. Port the namespace back to
  `::machteld` and the error root to `MACHTELD`.
- `reference-page-draft.md.txt` — the command page, same namespace caveat,
  with the eight mandatory sections and the `ctrl` subcommand anchor.
- `integration.diff` — the appinit registration, the `manifest_spec.tcl`
  entry, the index mention, and the process-lane tests from that
  experiment. Its last hunk also fixes a test that called the process
  fixture's `ok` mode without its required payload argument.
- `upstream-attempt.diff` — an unfinished, ungated attempt in this repository.
  Its `CREATE_NO_WINDOW` part is superseded. A sketch, not reviewed code.

## Why it is written down rather than done

The consumer is a front door that wraps machteld and dispatches a
workspace's tools. It already calls `console ctrl` when the running runtime
provides it and documents the gap when it does not, so it gains the
behaviour the day a release carries the verb, with no coordination.
