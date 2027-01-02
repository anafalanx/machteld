---
id: machteld/application/host
type: application
title: Running and packaging Tcl applications
summary: Run Tcl scripts and application archives, build a verified archive or branded Windows executable, and read why a start failed.
commands: machteld.exe, machteld pack, machteld wrap, machteld --help, machteld --version, machteld --docs, machteld --check, machteld --manifest
---

# Running and packaging Tcl applications

## Host commands

```text
machteld.exe --help
machteld.exe --version
machteld.exe --docs status --json
machteld.exe --check program.machteld --json
machteld.exe --manifest command child wait --json
machteld.exe program.tcl argument ...
machteld.exe program.machteld argument ...
machteld.exe pack source -o program.machteld
machteld.exe wrap app.dict -o Program.exe --gui
```

The first word is a verb or the program to run. The verbs are `check`, `docs`,
`help`, `manifest`, `pack`, `version` and `wrap`, each with or without two
leading dashes. `-h`, `-?` and `/?` stand for `help`. Any other word that begins
with a dash is an error. `project` belonged to the X language, which left
Machteld with version 31; 0.51 is the last version with it.

A verb is always the verb, also when the current folder holds a file of that
name. Start such a file by its path: `./pack`.

`--version` prints the version number on one line: `31` in Machteld 31. It is the
number that `package require machteld` returns and Windows shows in the file
properties. The option takes no argument.

The program receives the arguments after its name in Tcl's `argv` list. For batch work, pass a UTF-8 program file. The first command is a literal `package require machteld`, optionally with a literal version requirement or `-exact`. Without any word the host starts a prompt, which needs a console. It does not read programs from standard input. A direct application controls its own command-line options.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | The program reached its end, or the verb did its work. |
| 1 | The program could not start, its first script ended with an error, or the verb failed. |
| 2 | The command line is wrong: a word is unknown, missing or one too many. One line on the error stream names it. |
| 70 | Tcl could not go on, for example because memory ran out. |

A program that calls `exit` chooses its own code. A fault in native code ends
the process with the number that Windows gives it, such as `0xC0000005`.

## When something goes wrong

Messages go to the error stream. They name the program and the reason.

When nobody can read that stream, the message goes to
`%LOCALAPPDATA%\Machteld\errors.log` instead, or to the same place in `%TEMP%`
when that folder cannot be written. That is so for a program started from
Explorer or a shortcut, whose error stream does not exist, and for one that
writes to the null device. A log of more than 1 MiB is kept as `errors.log.old`
and a new one begins.

When a person started the program, a message box shows the beginning of the
message and the place of the log for at most five minutes. There is no box:

- when another program chose the streams, also when it chose the null device.
  `run`, `child`, `exec` and `pool` always choose them. `cmd.exe` and scripts
  hand their own on to what they start in turn;
- when there is a console, or when the program that started this one has a
  console without a window;
- where Windows has no screen, as for services.

Use one of these for an unattended start. Without them it looks as if a person
had started the program. `start` in `cmd.exe` and `Start-Process` in PowerShell
start a program as Explorer does, without streams. With `/b` and `-NoNewWindow`
they hand their own on.

When Tcl itself cannot go on it calls this a panic. So does Machteld when a C
library gives up with a failed assertion or `abort()`. The host then writes the
message and, where it can still be read, the Tcl stack to the error stream and
to the log and ends at once. It runs no exit handler.

For a fault in native code it writes the number and the place, without a Tcl
stack. `0xC0000005` means that the code reached for memory that is not there.
That can also be how a program ends that has used up all its memory.
`0xC0000374` means that it damaged the heap, for example by freeing a block
twice or by writing past its end. Windows notices that only later, so the place
does not tell who did it.

Windows' own error windows are off for the host and for everything it starts,
unless a child turns them on again. Windows then keeps no record of a crash, and
the log is the only one. A fail-fast leaves nothing but its exit code,
`0xC0000409` or `0xC0000602`. Windows then ends the process past every handler:
when a library asks for it, when the stack is damaged, and now and then for a
damaged heap.

Machteld needs Windows 11 24H2 or Windows Server 2025, both build 26100, or
newer. On an older Windows it says so and ends with code 1.

## Where packages come from

Tcl's and Tk's script libraries, packages, modules and encodings come from the
executable alone, in the main interpreter and in those of `interp create`. The
variables `TCL_LIBRARY`, `TK_LIBRARY`, `TCLLIBPATH` and `TCL9_0_TM_PATH`, a `lib`
folder beside the one that holds the executable, and the current folder have no
effect. A program adds its own folders:

```tcl
lappend auto_path [file join [file dirname [info script]] lib]
::tcl::tm::path add [file join [file dirname [info script]] modules]
```

`package require registry` and `package require dde` load Tcl's two Windows
packages.

## Check an application without running it

`machteld.exe --check TARGET --json` accepts a UTF-8 script, a directory with
`main.tcl`, a project dictionary, or a `.machteld` archive. Relative paths
resolve from the caller's current directory. For directories and projects the
host computes the same selected-file inventory as `pack`. For archives it
verifies every member against the embedded sizes and hashes. It checks the
entry's literal declaration and version requirement against this executable,
then parses the entry's top-level Tcl command boundaries without evaluating it.
Braced procedure bodies and other scripts constructed or sourced at runtime
still require application tests.

On success the host writes one JSON object to stdout and exits 0. The
`result` contains `schema` (1), `kind`, absolute `path`, relative `entry`,
selected application file count `files`, `executed` (false) and `doc`. On
failure it writes `{"ok":false,"error":{...}}` to stderr and exits 1, or 2 when
the command line is wrong.
Diagnostics carry `domain`, stable `code`, `message`, and `doc`. A file
diagnostic includes its `path`, plus a one-based `line` when the parser can
locate the error. Archive member diagnostics use `archive.machteld!/entry.tcl`.
Omit `--json` for a Tcl dict on success and a plain message on failure.

## Archive inputs and results

`pack` accepts a single program file, an application directory with `main.tcl`, or a project dictionary declaring `schema 1`, a relative `entry` and the exact list of `files` to include. Each archive includes a checked inventory of member sizes and SHA-256 hashes. The output is published after verification. Open an archive by passing its path to the same runtime. Its mounted files are read-only. `app launch` produces a Tcl list that relaunches the same loaded generation.

```tcl
schema 1 entry ui/start.tcl files {ui/start.tcl ui/views.tcl assets/title.txt}
```

The same files give the same archive, byte for byte, on any day and in any time zone. Every member carries the time 2000-01-01 12:00 instead of its file's own. The names, the contents and the Machteld version that packs decide the bytes.

A renamed copy such as `notes.exe` runs an opted-in `notes.tcl` next to it when present. The executable selects the sibling independently of the current directory and passes its arguments to that script, also those that look like a verb. A renamed host without a companion retains the usual host command line.

## Standalone executables

Use `machteld.exe wrap app.dict -o FieldNotes.exe --gui` for a standalone Windows app. The executable always runs its own verified entry, even if a matching `.tcl` file is beside it. Arguments such as `--help` and `--docs` reach that entry. `app launch` adds an internal generation check when starting another instance. The full host carries the searchable offline manual. Wrapped executables carry their licenses and the app's selected assets. Everything above about messages, exit codes, packages and the Windows version holds for them too.

## Display scaling and the look of windows

The host and wrapped programs draw for the scaling of the main display
themselves, as the stock `wish` does. Letters are sharp, and Tk counts points
in real dots: at 175 percent `tk scaling` is 2.33. A size in pixels stays that
number of pixels while letters and points grow. Give sizes in points, such as
`150p`, and a window keeps its proportions on every display. On a second
display with another scaling Windows resizes the finished picture.

Message boxes, scrollbars and other controls that Windows draws have the look
of the Windows they run on.

Libraries inside the process, such as SQLite, accept paths of more than 260
characters where Windows allows them: the value `LongPathsEnabled` under
`HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Control\FileSystem` is 1. Tcl's
own file commands accept them always.

## Replacing a copy that runs

A running `machteld.exe` can be renamed, and a new one can take its name, on a
local disk and on a shared folder. Programs that run go on with the copy they
started from; workers that they start with `app launch` run on the new one.
Windows does not let a running executable be overwritten or, on a local disk,
deleted. Rename it first and delete it when it has ended. On a shared folder the
renamed file can be deleted at once.

The executable reads its libraries from its own file when they are needed. A
program that runs from a shared folder therefore needs that folder for as long
as it runs.

A wrapped program cannot be renamed or replaced while it runs, because its
workers must start from the same bytes.

## Errors and lifetime

Entry validation happens before evaluation. A missing or inconsistent archive inventory raises `MACHTELD ENTRY inventory`. File, encoding, entry declaration and version failures prevent startup. An archive remains pinned while one of its processes holds the generation. An ordinary new launch can open an updated archive while the old application finishes. The application owns the source files, per-user data paths and update policy. An inventory detects content changes and provides no publisher authentication.

Use `machteld/guide/packaging` for project and inventory limits, `machteld/command/app` for relaunch semantics, and `machteld/command/docs` for host JSON and extraction.
