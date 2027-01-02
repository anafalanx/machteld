---
type: guide
title: Native validation
description: Native safety regressions, analysis coverage, instrumentation limits, and measured worker costs.
---

# Native validation

Native validation is a set of repeatable, headless checks at the native
boundaries. These are development checks, not a claim of memory safety or
a release approval. The measurements below record earlier stabilization runs.
Run fresh native validation for every release.

The recorded stabilization runs used Windows 11 Pro x64, version 10.0.26200
(build 26200). Windows Server 2025 remains an intended target, not a separately
verified environment in these receipts. Platform policy and measured acceptance
are different claims; see the [contract](contract.md).

## Running it

Build deliberately with `tools/dev.tcl build`, then run, on the build runtime:

```powershell
.\dist\0.21\machteld.exe tools\gate.tcl --group native-validation --runtime out/dev/machteld.exe
```

Use `--runtime`, `--cache`, and `--msys` to select existing artifacts. The
group never rebuilds the runtime or regenerates documentation. It compiles
small isolated fixtures, tests the selected executable's native lifetimes and
bounded worker scaling, compiles and runs the undefined-behavior-trapped
drivers after their trap canary, and ends with the full harness,
`tools/native-analysis.tcl`, which also runs alone and retains its compiler
invocations, exit codes, logs, source hashes and capability results under a
fresh `out/native-analysis-*/report.json`. The scaling lane's checks gate:
every child stays live and closes, each pool width delivers 128 ordered
replies, and the host's handle count returns near its baseline; its timings
are recorded, not gated. `fast` includes the inexpensive JSON and filesystem
adversarial regressions. A gate run without `--group` includes all groups;
public-network and visible-GUI acceptance remain separate opt-ins.

## Coverage and its limits

| Boundary | Repeatable check | What it does not prove |
| --- | --- | --- |
| Wrapped application resources | The trapped driver stamps disposable copies, validates Windows version fields and icon images, and checks malformed inputs. The packaging tests also read the resources from finished executables. | Visual appearance on the owner's desktop |
| Authored native code | GCC `-fanalyzer`, warnings as errors, required use-after-free diagnostic canary | Complete path coverage or absence of defects |
| Command-line construction | Golden vectors, allocation-failure injection, Unicode/CRT round trips, malformed argument checks | Every third-party application's private argument parser |
| Hash contexts | Two interpreters in one process, lengths beyond what the providers take, and teardown with live contexts, under undefined-behavior traps | Every provider and every length |
| `mtps kill -tree` | Made-up processes with reused numbers, unknown ages and refused access, under undefined-behavior traps | Processes that start others faster than a snapshot is taken |
| Directory watch | Made-up changes in every order, lost ones, a full queue, failures and broken records, under undefined-behavior traps | What a file server or a filter driver reports |
| JSON | Existing JSONTestSuite plus fixed-seed malformed-byte mutations, NUL/Unicode keys and strings, depth composition, retained child values and repeated error paths | Unbounded fuzzing or heap-safety instrumentation |
| Filesystem/publication | Malformed path refusal preserves candidate/destination, exact Unicode filenames, synthetic final-path capacity boundary, checked allocation arithmetic; publication with each Windows call failing, and with the process ended after each step | A transaction against hostile concurrent namespace changes; a power failure |
| Store/HTTP ownership | Injected SQLite step/finalization errors and repeated-header key destruction; where a redirect may lead, decided on URLs of both schemes; a whole Windows sign-in, with request bodies of one piece and of several | Instrumented SQLite internals or general database functionality |
| Process ownership | Reused/closed/transferred channels, bounded mixed operations, active-interpreter deletion, ConPTY lifetimes, child termination and handle/private-memory observations | All scheduler interleavings or interactive terminal behavior |
| Scaling | Idle children and pools at widths 1, 8 and 32; host handles, threads, private bytes, CPU time and cycle deltas | A portable performance threshold or total child memory |

In the recorded run, the pinned Windows GCC 16.1 toolchain could not link its
ASan or UBSan runtime libraries. `tools/native-analysis.tcl` probes these
capabilities each time it runs and records unavailable ones as
**unsupported**. The toolchain does support undefined-behavior trap
instrumentation: a clean canary must succeed, while signed-overflow and
array-bounds negative canaries must trap. Every native-validation run checks
that canary and then runs, under those traps, the command-line/Unicode tests,
JSON plus yyjson, the included hash/process-tree/watch/directory/store/HTTP boundary code. GCC's analyzer, the
sanitizer probes, and the Tk and Unicode-path checks below run in the full
analysis, the group's last step. Tcl/Tk and SQLite dependencies are not
instrumented. No address-sanitizer, leak-sanitizer, or thread-sanitizer
coverage is claimed. Process counters and explicit ownership assertions
complement, but do not replace, those missing tools.

## The test suites of Tcl and Tk

Tcl and Tk bring their own tests. They run on the static libraries of the
dependency cache, the same files that every Machteld executable links:

```powershell
.\dist\0.21\machteld.exe tools\gate.tcl --group upstream-tests
```

The group is for a new Tcl, Tk, toolchain or build recipe. It takes about ten
minutes on the build PC, of which three make the shells for a new cache, so it
is no part of a release run. It needs MSYS2 and the cache but no runtime.

Start it when nobody works at the PC. Tk's tests make hundreds of windows at a
time. They stand on hidden desktops, but Windows' window manager is busy with
them all the same, and the screen that a person sees stands still meanwhile.
`tools/upstream-tests.tcl`, which also runs alone, makes upstream's two test
shells once for a cache: the sources from the pinned archives, configured and
compiled in the way of `tools/bootstrap.tcl`, and linked with `libtcl90.a` and
`libtcl9tk90.a` as they are. Each test file then runs in a process of its own,
on a private desktop of its own, three at a time.

These are some 70,000 tests written elsewhere, and a person works at the PC. So
the shells carry a guard in front of the libraries
(`test/fixtures/upstream_guard.c`). Servers listen on loopback only, and no
connection or question about a name leaves the PC. Nothing sounds, and nothing
appears in the notification area. The clipboard of the person stays closed: its
tests run on a window station of their own. The registry is for reading, and the
tests of the `registry` command have a key of their own for a root. No keyboard
layout is loaded, since one stays in the Windows session after its program has
ended. Windows' dialog for files and folders does not open, so a change to Tk's
part in it needs a look by a person.

`tools/upstream-tests.list` says what is left out and which tests fail on this
kind of PC, each with its reason. Most of the failures move the mouse or type
keys, which Windows allows only on the desktop that the person sees. The run
fails when another test fails, when a file does not come to its end, and when a
test that the list calls failing passes. Some tests count milliseconds, which a
busy PC does not give them, so a file that differs from the list runs once more,
alone. What failed only the first time does not fail the run, but the run names
it. A new entry needs a reason that was looked into and that lies outside the
libraries.

## Findings addressed

- Child cleanup formerly looked up pipes by reusable Tcl channel names. Closing
  an older child could therefore close another child's newly assigned pipes.
  Close handlers now invalidate the borrowed channel identity; cleanup verifies
  interpreter ownership and detaches callbacks before freeing child storage.
  Tokens are removed before closing channels, so a stacked-channel finalizer
  cannot re-enter `child close` and free the same child twice.
- Tcl's modified UTF-8 was passed directly into JSON. NUL strings could produce
  invalid JSON, and decoded NUL object keys were not reliably addressable.
  Conversions now explicitly cross the real UTF-8 boundary. Bytearray decode
  also no longer reinterprets malformed wire bytes as valid Unicode characters.
- Already-typed JSON subtrees could bypass the total nesting limit during
  composition. Their descendants now count toward that same limit.
- Publication paths containing NUL could silently target the prefix filename.
  Store paths containing invalid text could create an unintended replacement-
  character filename. Both refuse invalid path text before filesystem changes.
- Canonical-path lookup now requires the returned string length to be strictly
  below the supplied capacity. A synthetic equality response tests that guard;
  it is defensive hardening, not evidence of a reproduced live path-growth
  failure. Under the [Windows API contract](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-getfinalpathnamebyhandlew), a larger required capacity
  was already refused. Directory allocation growth also checks addition and
  multiplication bounds before allocation.
- Store result objects leaked on specific SQLite step/finalization failures.
  Explicit references now cover the error paths; finalization failure no longer
  masquerades as an absent key.
- Duplicate JSON object members and repeated HTTP headers now release redundant
  temporary Tcl key objects that the destination dictionary does not retain.
- Each interpreter counted its handles for itself, so a token that strayed into
  another interpreter could name one there. Tokens are now numbered once for the
  whole process.

Malformed UTF-8 refusal is an intentional tightening of invalid-input behavior,
not a change to valid JSON. Existing implementation-defined corpus expectations
were corrected to describe the actual bytes being parsed.

## Measurements and decisions

The bounded baseline on this Windows host showed that channel-mode children
cost roughly four host threads each (one that supervises the child plus Tcl pipe
helpers), and capture-mode children one. At 32 idle children, host thread
counts were about 135 and 39 respectively; private bytes were roughly 10 MiB
and 78 MiB. These are whole-host snapshots, not per-worker allocation promises.
CPU-time counters sometimes rounded to
zero or a single 15.6 ms tick, so zero observed CPU time is not zero overhead;
the cycle counts are more telling.
The runner records fresh values on each invocation rather than enforcing a
machine-dependent timing threshold.

One thread supervises each child. It sleeps until the child writes, reads, or
ends, or its deadline comes. So 32 idle children cost the host as many cycles as
none. An earlier design with a monitor that looked every few milliseconds and
two reader threads took about two hundred times as many.

Two earlier toolchain observations now have direct checks in the full
analysis. The real linked Tk `TkTextPrintIndex` formats positions through
`INT64_MAX` correctly without creating a window; the earlier format-dialect
warning does not demonstrate a runtime truncation defect. The pinned assembler
and linker cannot create output under the tested CJK directory. ASCII build
paths, including spaces, work; a compiled executable copied to the Unicode
directory runs. Keep native build outputs on ASCII paths for this toolchain.
Unicode runtime/deployment paths are a separate, tested capability.

Release reconstruction, full target acceptance, signing, and publication gates
remain separate work. Documentation or diagnostic completion does not publish a
new artifact or replace the preserved signed release.
