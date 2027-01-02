# Machteld

Machteld is a compact Windows runtime for Tcl/Tk 9 programs: one signed
executable that installs nothing. It adds what a desktop application needs and
Tcl/Tk does not carry: supervised processes and terminals, files, SQLite,
JSON, HTTP, hashes, calls into Windows, sound and drawing, and a manual that
ships inside.

It is Vincent Vercauteren's own runtime. It is made first for large desktop
applications written in Tcl/Tk, and for the tools beside them. Others are
welcome to use it, but wider adoption is not the design target.

Programs are written in Tcl. Inside the runtime, C and C++ do what Tcl cannot;
no program needs a compiler. An engine for calculations written in Lua is
planned for the release after this one. [Roadmap](docs/roadmap.md)

## Machteld 31

The next release is 31, and this source prepares it. One number now names the
product, the Windows file and the Tcl package: `machteld.exe --version` and
`package present machteld` both answer `31`. Until it is out, the newest
download is [0.21](https://github.com/anafalanx/machteld/releases/tag/v0.21).
0.51, the release before 31, is no longer offered here.

Release 31 removes the X language and repairs the runtime. The X compiler is
in no later release than 0.51; programs that 0.51 packed from X sources carry
their generated Tcl and keep running. [Release notes](docs/release-notes.md)

The executable runs Tcl scripts and launches `.machteld` application archives.
`machteld.exe wrap app.dict -o MyApp.exe --gui` makes a standalone Windows
program with its own icon and file properties. Run `machteld.exe --help` for
the entry points, `machteld.exe --docs search FTS5` to find a topic, or
`machteld.exe --docs extract DIRECTORY` to export the pages of the manual and
their full-text index in a single SQLite database.

## Scope and trust

Programs and extensions are **trusted local code**, with the launching user's
permissions. Job Objects supervise process lifetime and resource limits; they
are not a security sandbox. `-dir` is a working directory, not filesystem
confinement. An environment overlay does not isolate credentials. Archived
applications retain full runtime authority. Entry opt-in is a dependency
declaration, not an authorization boundary.

Machteld supports x64 Windows 11 24H2 (build 26100) and Windows Server 2025
(build 26100), or newer. Windows 10, older Windows 11, Server 2022/2019 and
ARM64 are not targets.

Use `store` for key/value data and `package require sqlite3` for SQL queries,
transactions and backups. Both use the same embedded SQLite engine, including
in packaged applications. Database calls are synchronous. External extensions are
provisioned manually. See [database access](docs/contract.md),
[execution](docs/execution-model.md), and [external libraries](docs/extensions.md).

## A first program

Save this UTF-8 file as `app.tcl`. Its first executable command explicitly
opts into Machteld; the `.tcl` extension is conventional, not required.

<!-- machteld-example: app -->
```tcl
package require machteld 31-
puts "Hello, [lindex $argv 0]!"
```

<!-- machteld-example: direct -->
```text
machteld.exe app.tcl world
```

This prints `Hello, world!`. The entry parser accepts `package require
machteld`, an optional literal version, or `package require -exact machteld
<version>`. Generic Tcl scripts without that declaration are refused.

Tcl treats each whole-number runtime version as a major version, and a later
Machteld may change or remove a command. Name the lowest version you tested
with, such as `31-`. A program that must be looked at again before it runs on a
later one adds an upper bound, which Tcl excludes: `31-32` accepts only 31.

For a supervised child, save the following as `supervise.tcl` beside `app.tcl`
and run it with the distribution executable. This is a direct-script example:
an archived controller can start the same application generation using
`app launch`, as demonstrated by the
[project inspector](examples/project-inspector/README.md).

<!-- machteld-example: supervise -->
```tcl
package require machteld 31-
set result [run -timeout 5s -- [info nameofexecutable] \
    [file join [file dirname [info script]] app.tcl] world]
if {[dict get $result status] ne "ok" || [dict get $result exit] != 0} {
    error "child did not succeed: $result"
}
# This particular child emits UTF-8. Other programs may use another encoding.
puts -nonewline [encoding convertfrom -profile strict utf-8 [dict get $result out]]
```

<!-- machteld-example: supervised -->
```text
machteld.exe supervise.tcl
```

`run` returns captured **bytes**, not already-decoded text. A deadline expiring
is a normal `status timeout` result; launch/option errors raise structured
Tcl error codes. Check both status and exit code. Durations carry units, such
as `500ms`, `30s`, `5m`, or `2h`. Captured output is bounded and reports drops, or
fails with `-truncate error`; use explicitly drained channels or files for larger
transfers, not an ever-growing Tcl result. `run` and other synchronous calls block Tk callbacks;
use event-driven `child -channels` composition for responsive tools.

## The palette and its reference

- Process control: supervised `run`, `child`, `wait`, and `scope`; independent
  `detach`. `-desktop private` keeps the windows of a program off the screen, and
  `child photo` takes a picture of them (with `-source program` also on a busy PC).
- Interactive programs: `pty spawn/send/read/expect/resize/strip/close` over
  ConPTY.
- Machine observation: `watch`, `mtps`, `dirs`, `links`, and `canon`.
- Data and network: `store`, `json`, `hash`, `http`, and `intervals`.
- Desktop, sound and drawing: `desktop`, `clipboard`, `browser`, `audio`,
  `hls`, `surface`, and `graphviz`.
- Tool support: `cli`, `log`, `worker`, `pool`, and `pmap`.
- Application support: `app launch` for workers, `publish` for file
  replacement, and `lock` for exclusive use of a resource across processes.
- Runtime support: `version`, `manifest`, `docs`, and `help`.

Packages add the upstream `sqlite3` binding and `cffi`, and Machteld's own
`job`, `httpd`, `files`, `encoding`, `network`, `browser` and `sqlite`.

Commands live in `::machteld::palette`; the prelude adds it to the global
command path. `manifest` describes the running executable's verbs, options,
fixed result shapes, and errors. `docs` reads its embedded Machteld, Tcl, Tk
and cffi corpus:

<!-- machteld-example: docs -->
```text
machteld.exe --docs status --json
machteld.exe --docs get tcl/command/dict --json
machteld.exe --docs search "channel binary encoding" --limit 10 --json
```

The executable carries its documentation in one SQLite database. Each page
has a Markdown body, and `docs search` uses its FTS5 index. `docs extract`
writes `reference.db` into a new directory for use with a SQLite reader.
Use `help` for a quick lookup.

When a program does not start, the reason is on its error stream, or in
`%LOCALAPPDATA%\Machteld\errors.log` when nobody can read that stream. Exit codes
of Machteld itself: 1 for a program or file that failed, 2 for a wrong command
line, 70 when Tcl could not go on.

Plain JSON uses Tcl representations and cannot preserve every JSON distinction;
use typed JSON when string/number, boolean, null, and container identity matter.
The [palette](docs/palette.md) and [exact reference](docs/reference/machteld/index.md)
describe composition and limits, including retries and cancellation.

Agents and people who work with Machteld can write what they met in
[commentary.md](commentary.md): a fault, a surprise, something that is missing.

## Application archives

To distribute an application to someone who already has a runtime of version 31
or later, put its opted-in `main.tcl` and assets in a staging directory. The
full host can pack that tree into a plain ZIP and run it with the usual program
arguments.

<!-- machteld-example: archive -->
```text
machteld.exe pack myapp -o myapp.machteld
machteld.exe myapp.machteld world
```

The archive carries the application files. The host supplies Tcl/Tk and the
runtime. A single-file program can be packed directly with
`machteld.exe pack app.tcl -o app.machteld`. [Packaging guide](docs/packaging.md)

For a project with a named entry and selected files, use
`machteld.exe pack app.dict -o app.machteld`. The runtime verifies the file list,
lengths and hashes before running the entry. The packaged examples demonstrate
worker roles and the adjacent DLL layout. [Project inspector](examples/project-inspector/README.md) ·
[External extension](examples/external-extension/README.md)

The offline manual stays in the full host. Standalone applications can include
their own help files and use their own Windows identity.
[Standalone packaging](docs/reference/machteld/command/wrap.md)

## Building and testing

Every build and test tool is a Tcl program that runs on the build runtime,
`dist/0.21/machteld.exe`, the signed 0.21 release, and finds MSYS2 through
`--msys` (which the development loop does not take), `MSYS2_ROOT`, or
`C:\msys64`. `tools/bootstrap.tcl` provisions the pinned build dependencies;
`tools/dev.tcl build` writes the incremental executable to
`out/dev/machteld.exe`. A standalone clean build with `tools/release.tcl`
defaults to `out/candidate/machteld.exe`. The release gate,
`tools/gate.tcl`, builds `out/machteld.exe` and runs every test group on it;
`--skip-build` tests the executable as it is. `--group fast`,
`integration`, `packaging`, `native-validation`, or `reference-generator`,
repeatable, runs just those groups and never builds; `fast` needs no MSYS2.
With `--skip-build` or `--group`, `--runtime <path>` tests another executable
than `out/machteld.exe`, as it is; the gate refuses `--runtime` when it would
build, because its build would replace that file. A run that tests an
executable names it by version and SHA-256 and fails if it changes.
[Build guide](BUILDING.md)

`reference-generator` checks two independent cold conversions byte for byte.
`native-validation` adds bounded lifetime and worker-scaling tests, the native
drivers built with undefined-behavior traps, after their negative controls,
and the full analysis of `tools/native-analysis.tcl`, GCC's analyzer and the
sanitizer probes among it; [its guide](docs/native-validation.md) records
coverage gaps. Off by default, each behind its own option: public TLS and
interactive console checks (`--public-tls`, `--interactive-pty`), and the real
Tk windows of `--interactive-gui`. The integration group always tests the
MP3, AAC and HLS fixtures. A separate `--group audio-device` run plays silence
through the Windows endpoint and requires a working output device. For a new
Tcl, Tk or toolchain, `--group upstream-tests` runs Tcl's and Tk's own test suites
on the libraries of the dependency cache, in about ten minutes; Tk's half opens
hundreds of hidden windows, which can hold up the screen of somebody who works at
the PC. A gate run
signs nothing and publishes no release; its build goes to `out/machteld.exe`
only.

Unchanged development builds reuse each reference generation by content; a
documentation edit generates the reference again, in about a minute, and Tcl
implementation-only edits repackage. Cache hits verify content and
inventories, not timestamps. The version check rejects recognizable stale
current-runtime claims and malformed historical annotations; genuine release
history keeps its original numbers. It is a guardrail, not a substitute for
reviewing prose against behavior. The fast and packaging groups execute the
marked README examples themselves.

Unsigned candidates can run on the build PC and in a hosted Windows CI job,
where they stay inside the job. The owner signs a release when its checks pass:
two clean builds, one on the build PC and one in hosted CI, give the same
unsigned bytes, and the whole gate passes on them and again on the signed file.
The record of each release says what its checks do not cover.

## Parts and licences

The bundled Tcl and Tk are 9.0.5, built from upstream's archives without a
patch. Dependency versions, source hashes, and the identity of every patch are
recorded in [the lock](tools/dependencies.lock.json). The author, publisher, and
copyright holder in the Windows file properties are Vincent Vercauteren. Build
paths are scrubbed from the packaged runtime.

Start with [the documentation index](docs/index.md) or the
[agent bootstrap](docs/reference/machteld/agent.md).

Machteld's own code is licensed under the [Apache License 2.0](LICENSE).
Bundled material retains its own terms; every notice is in `licenses/`:

- [Tcl](licenses/Tcl-9.0.5.txt), [Tk](licenses/Tk-9.0.5.txt),
  [zlib](licenses/zlib-1.4.txt), [LibTomMath](licenses/LibTomMath-1.3.0.txt),
  [yyjson](licenses/yyjson-0.12.0.txt) and [xxHash](licenses/xxHash-0.8.3.txt).
  The SQLite amalgamation is public domain.
- The foreign-function interface includes [cffi](licenses/cffi-2.0.3.txt),
  [Tclh](licenses/tclh-6afd306.txt) and [libffi](licenses/libffi-3.5.2.txt).
- Diagram layout is [Graphviz](licenses/graphviz-16.1.2.txt), under the
  Eclipse Public License, with its [ellipse code](licenses/graphviz-ellipse.txt)
  and [Expat](licenses/expat-2.8.1.txt).
- Sound uses [minimp3](licenses/minimp3.txt) and
  [adapted decoding and output code](licenses/rae.txt).
- The encoding detector adapts code from [Els](licenses/Els-MIT.txt). The
  Windows application catalog and icon conversion adapt code from
  [Ann](licenses/Ann-MIT.txt). Windows network diagnostics adapt code from
  [Airwave](licenses/Airwave-MIT.txt). UDP address parsing, NTS wire codecs,
  AES-SIV test vectors and Direct2D rendering adapt code from
  [Lunar](licenses/Lunar-MIT.txt).
- JSONTestSuite is test-only and retains
  [its own license](test/jsontestsuite/LICENSE).
