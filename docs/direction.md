---
type: decision-record
title: Direction
description: What Machteld is, what it is not, and how a new feature is admitted.
tags: [machteld, direction, scope]
---

# Direction

The product sentence is the decision filter:

> Machteld is a compact Windows runtime for Tcl/Tk 9 programs: one signed
> executable that installs nothing. It is made first for large desktop
> applications written in Tcl/Tk, and for the tools beside them.

It is Vincent Vercauteren's own runtime. Other users are welcome, but growth in
adoption is not the acceptance criterion for a feature. The repository is
public.

Current decisions, of 2027-01-01 unless another document gives an earlier date:

- **Tcl is the program language and Tk the interface.** Versions 0.50 and 0.51
  also compiled a typed language, X. It has left Machteld.
- **The Tcl core is upstream's.** A correction that upstream has accepted may be
  applied ahead of its release. Machteld makes no changes of its own to the
  interpreter.
- **Calculations get an engine.** It follows the release after this one: plain
  Lua 5.5 with general building blocks in C, on a thread in the same process. A
  calculation receives data and returns results. It opens no files, no network
  and no processes, and draws nothing; Tcl keeps control. A new calculation is
  then a new Lua file of the application and needs no new runtime. An earlier
  engine (0.11 to 0.15) was removed in 0.20 because no program used it. This one
  starts from a program that does. [Roadmap](roadmap.md)
- **An application is source.** It runs from a folder or from one `.machteld`
  file on the signed executable, and a new version of it is new source. Machteld
  will fetch such versions from a shared folder to each PC itself. `wrap` can
  still make a standalone executable.
- **One number, and no freeze.** Product, Windows file and Tcl package carry one
  natural number, raised with every release. A release may change or remove a
  command when that makes the runtime better. A program names the lowest number
  it was tested with.
- **Everything that ships is cared for.** Sound, drawing, network time, desktop
  and browser services are held to the same standard as processes and files. A
  service whose Windows libraries most programs do not need loads them on first
  use.
- **Windows 11 24H2 is the floor.**
- **A release is signed when its checks pass.** What the checks do not cover is
  written down with the release.

Standing decisions:

- Programs begin with a parsed `package require machteld`. The full host runs
  direct Tcl files and the selected entry of a verified application archive.
- Documentation is a runtime interface: offline, versioned, machine-readable,
  provenance-bearing, and equally discoverable by people and agents.
- Native and Tcl manifest facts are explicit metadata, never inferred from
  implementation bodies.
- Linear blocking operations remain the default; concurrency is explicit.
  Job Objects and lexical scope govern owned lifetimes. Deadlines, buffering,
  and resource limits exist where the particular command documents them; they
  are not a universal time bound or a sandbox.
- Environment-specific project selection, command catalogues/resolvers,
  activity recording, and directory caching live outside this runtime.
  Launching still supports Machteld's deterministic `PATH`-only lookup for a
  bare command.
- When Machteld itself requires more, the implementation belongs in Tcl or in
  a narrow native command in C or C++, vendored, pinned, bounded, and gated like
  SQLite and yyjson.
- A user may bring their own Tcl packages and DLLs in a folder beside a built
  tool, loaded by ordinary Tcl mechanics. Selected script packages can be
  embedded as application assets; binary extensions are deployed separately on
  disk. Machteld does not discover or resolve either dependency set. A tool with
  adjacent DLLs is deliberately no longer a single file.
- External software is commanded through `run`, `child`, and `scope`. It is an
  ordinary supervised process, not a privileged extension architecture.
- Parallel work uses threads inside carefully bounded native commands or Tcl
  worker processes through `pmap`. New long-running native operations must
  provide cancellation points or an explicit bounded contract.

Admission questions, in order:

1. Which program needs this, and what can it not do today?
2. Can ordinary Tcl already express it clearly and safely?
3. Does it preserve deterministic values, structured errors, and bounded life?
4. Can its runtime behavior be included identically for loose Tcl scripts and archived applications?
5. Can the exact surface be stated in `manifest` without inference?
6. Who keeps it correct, and which check would notice when it breaks?

These are admission questions, not a certification of arbitrary application
code. A working directory is not confinement, and an environment overlay does
not remove inherited credentials. The opt-in entry and ordinary workers run
trusted code with the user's permissions.

A "no" does not mean the idea is bad; it means the idea belongs in a program or
another project rather than in the runtime.

## Placement: Tcl, Lua or native

Where a new capability lives is decided by these questions, in order:

1. Can ordinary Tcl express it clearly and within the required bounds? Keep it
   in Tcl.
2. Is it graphical application structure or ordinary desktop UI? Use Tk and
   Tcl.
3. Is it one synchronous call into a Windows DLL with no lifetime beyond
   the call? Declare the function through cffi in the application.
4. Is it a calculation over many rows, with rules of its own? Once the engine is
   there, write it in Lua, in the application.
5. Does it require a Windows API, a bundled native library, or measured native
   performance? Expose the smallest useful Tcl-shaped command implemented in C
   or C++.
6. Is it an independently useful executable? Launch and supervise it with the
   existing process commands and define its data protocol in the program.
7. Can a native operation run indefinitely or block inside foreign code? Give
   it cancellation points or place the operation in an ordinary supervised
   process; do not make the host event loop hostage to it.
