---
type: release-notes
title: Release notes
description: What changes in Machteld 31, and what changed in 0.51.
tags: [machteld, release]
---

# Machteld 31

In preparation.

Lines that begin with **Changed** can stop a program that ran on 0.51 or 0.21.

## The runtime as a whole

- **Changed: the X language is gone.** `machteld.exe project`, `--project`, the package
  `application-compiler` and its manual are in no release after 0.51. A program
  that 0.51 packed from X sources carries generated Tcl and keeps running. To
  change its sources, use 0.51.
- **Changed: one number.** The product, the Windows file properties and the Tcl
  package all say 31. `version -product` and `machteld.exe --version --api` are gone;
  `version` and `machteld.exe --version` give the number. A program whose
  first line asks for `30-` runs; one that asks for exactly 30, or for 0.21 as the
  pages of 0.21 said, has to be changed.
- **Changed: Windows 11 24H2 or Windows Server 2025 is the oldest Windows.** On an
  older one Machteld says in one line what it needs.
- **The Tcl core is upstream's again.** 0.51 carried two private changes to
  Tcl's bytecode engine for the code that X generated. They are gone. `dict set`
  and `lappend` were always fast and remain so.

## Starting a program

- **Changed: an unknown option is an error** with exit code 2 and one line that
  names it. It used to start a prompt, or to end in silence. `-h`, `-?` and `/?`
  show the help.
- **Changed: `pack`, `wrap`, `docs`, `check`, `manifest`, `version` and `help` are
  always the verbs**, with or without two dashes. Start a file of that name by
  its path, such as `./pack`.
- **Changed: packages, modules and libraries come from the executable alone**, in
  child interpreters as well. `TCL_LIBRARY`, `TCLLIBPATH`, `TCL9_0_TM_PATH` and a
  `lib` folder beside the one that holds the executable have no effect any more.
  Add your own folders to `auto_path` or with `::tcl::tm::path add`.
- **`package require registry` and `package require dde` work.**
- **A program that cannot start says why.** When nobody can read its error
  stream, the message goes to `%LOCALAPPDATA%\Machteld\errors.log`, and a message
  box shows it when a person started the program from Explorer. No box appears in
  an unattended run.
- **A crash leaves a trace.** When memory runs out or a C library gives up,
  Machteld says what happened, shows the Tcl stack and ends with exit code 70. A
  fault in native code, which can also follow when memory runs out, is written to
  the error stream and to the log with its number and place. Windows opens no error
  windows for Machteld and the programs it starts.
- **A `machteld.exe` that runs from a shared folder can be renamed and
  replaced.**
- **Windows are drawn for the scaling of the main display**, so letters are sharp
  at 175 percent, and message boxes and scrollbars look like Windows 11. A size
  in pixels stays that number of pixels: give sizes in points where a window must
  keep its proportions. `machteld.exe` has an icon, and wrapped programs without
  one of their own have it too.

## Tcl and Tk 9.0.5

Built from upstream's archives without a patch. 0.51 had 9.0.4 with two
corrections, which 9.0.5 contains.

- **A short wait no longer lasts up to 72 minutes.** That could happen on Windows
  in rare cases.
- **Changed: `regexp -all` and `regsub -all` give other results in a few
  cases.** A pattern that can match nothing now also matches at the end of the
  text: `regexp -all -inline {\w*} {ab cd}` gives `ab {} cd {}`, where 9.0.4 gave
  `ab {} cd`. And `\A`, `\m`, `\y` and `\Y` now look at the text before the place
  where the search goes on: `regsub -all {\m} {ab cd} |` gives `|ab |cd`, not
  `|a|b |c|d`.
- **Changed: write `--` before a pattern that comes from a variable.** `regexp
  $pattern $text` now takes a pattern that starts with `-` for an option. `regexp
  -- $pattern $text` is always right.
- **Changed: `clock scan` reads IST and NST with their half hours.** Times given
  with these zones move by 30 minutes.
- `interp create` leaves `encoding system` alone, and a child interpreter can
  load Tk. A regular expression with thousands of nested parentheses is an error
  where it used to end the process.
- A window with hundreds of text widgets finishes working out their line heights.
  With 900 of them 9.0.4 never did.

## Values

- **Empty text stays text.** `json encode` wrote an empty string as `[]` or `{}`
  in some cases. It writes `""`. A plain-mode empty array or object that was
  decoded also comes back as `""`; use typed JSON where that matters.
- **Results and names stay as they are.** `pmap` no longer turns a result such
  as `007` into `7`, and `pack` no longer renames such a file.

## Processes

- **Changed: a program name is looked up as `cmd` does it**, with the `PATH` and
  `PATHEXT` that the child gets. `tool1.2` finds `tool1.2.exe`. In one folder
  after another the first match wins, so a script in an earlier folder comes
  before an `.exe` in a later one. A name with a slash is a path, relative to the
  folder where the child runs, and is never searched for.
- **Changed: `scope` closes only what its own body started**, also through the
  coroutines that it calls, and the pools that the body made. A child that an event
  handler starts while the body waits belongs to the handler.
- **Changed: lock files of 31 and of earlier versions do not see each other's
  locks.** Programs that share a lock file must all run 31 or later. Everybody can
  read a file while it is locked.
- **Changed: `watch read` says what became of each path.** A file that was deleted
  and made again is `modified`, not `removed`. Changes that Windows lost are
  reported with an `overflow` row, and the watch goes on. When files in several
  folders are renamed at the same time, each gets its own old name.
- **Changed: an empty `-dir`, and a name that appears twice in `-env`, are
  errors.**
- `run` no longer fails when a program does not read all of its input.
- Output callbacks of `run` are called as soon as a line is there: more than
  300 MB a second for long lines, where it was 1 to 2. A callback that is empty or
  malformed is refused before the program starts.
- `run -wait root` returns when the program itself has ended, and ends what it
  left running. A deadline then counts for the program itself. Use it for compilers
  and build tools that leave a server behind.
- `run -truncate error` raises `{MACHTELD RUN limit}` when captured output does
  not fit, instead of returning only the beginning.
- Under a program without a console, a console program no longer flashes a window,
  and `run -console none` starts it without any console.
- `run -desktop private` and `child start -desktop private` keep all windows of a
  program off the screen and away from the keyboard.
- `child photo` returns a picture of a program's window as a PNG file, also when
  nobody can see it. Its error says whether the program hangs or Windows is too
  busy to draw. With `-source program` the program draws its window itself, which
  takes some milliseconds on a busy PC too; what DirectX draws is then missing.
- `detach` works on current Windows. The program goes on when the terminal is
  closed. Nothing leaves the job of a child unless you start it with `-breakaway
  allow`; a Machteld program that is to use `detach` has to be started that way.
- `pty spawn -winsize {columns rows}` and `pty resize` set the size of a terminal,
  `pty info` gives the exit code, and `pty read` no longer tears characters apart.
- `child kill` after the end of a program leaves its result as it was. `mtps kill
  -tree` compares the age of processes and no longer ends a stranger that got a
  used process number.
- Tokens of `child`, `pty`, `watch`, `hash` and `pool` are unique in the whole
  process, and a token of another interpreter is refused.
- An environment given with `-env` can have any size, and errors about it never
  show a value.
- When a program cannot be started, the error names the program, the folder and
  Windows' reason in full.

## Files, logs and archives

- **`publish` replaces a file in one step.** A program that is ended halfway
  leaves the old file or the new one, whole, and on NTFS no other file. The new
  file keeps the access rights, creation time and attributes, also on a share. It
  says `busy` for a file in use and `denied` when you may not give the new file
  the rights of the old one.
- **Any number of programs can write to one file with `log configure -file`**, on
  one PC or on several through a share. Every record arrives whole, at the end.
- **Changed: `notfound` only means that a name does not exist.** `dirs`, `links`,
  `canon`, `store`, `log`, `publish`, `wrap` and `machteld::files` say `denied`
  for no access and `busy` for a file in use, and the message names the path.
  `dirs` on a file is `DIRS badvalue`.
- `store`, `sqlite3`, `ATTACH`, `backup`, `watch` and the commands that start
  programs take paths of more than 260 characters.
- **Changed: archives are checked completely.** An archive with a file that its
  inventory does not list is refused.
- `pack` gives the same bytes for the same files, on any day and in any time zone.

## HTTP and network

- **Changed: when a redirect leads to another origin, `http` leaves your headers
  and your body behind.** `-redirect carry` takes them along. A redirect from
  https to http is refused.
- **Changed: `http` gives the Windows sign-in only to who you name**: `-signin
  proxy` or `-signin server`. Without it you get the 401 or 407.
- **Changed: an answer that breaks off is an error**, `HTTP closed`, and no longer a
  short result. Two different lengths are the same error.
- **Changed: each cause has its code**: `refused`, `unreachable`, `unknownhost`,
  `timeout`, `closed`, `certificate`, `tls` and `redirect`. `HTTP notfound` is
  gone, and a bad certificate is no longer `HTTP tls`.
- **Changed: every call opens a connection of its own**, as Tcl's `http` package
  does by default. A connection that the server has closed can no longer make your
  next call fail. Many small https requests in a row take longer.
- `-deadline` limits the whole request. `-timeout` is the longest silence, and is
  now exact.
- `http stream` can send: `-method post` or `-method put` with `-body`. The window
  stays alive, and `cancel` works at any moment.
- Header values are sent as the bytes you give; control characters are refused.
  The results of `http get` and `http post` also hold `url`, the address that
  answered.
- **Changed: `ping` takes `-timeout 1s`** instead of a number of milliseconds, and
  `nts` takes `-timeout 5s`.
- A UDP socket keeps receiving when a peer has closed its port, and the network
  time client ignores packets that do not authenticate.

## SQLite

- **`db rows` reads a whole query result at once** as a list of rows; `-typed` adds
  the kind of each value. 20,000 rows of 8 typed columns take 47 ms; a script
  around `db eval -typed` took 102. It gives every row or an error.
- **SQLite can do more**: mathematics, `median` and percentiles, R*Tree and
  geopoly, FTS4 beside FTS5, `soundex` and `dbstat`. The page
  `machteld/package/sqlite3` lists everything, says what is left off and why, and
  how to open a file that comes from someone else.
- **`db preupdate hook` works.** It tells a script of each row before it changes,
  with the old and the new values. In 0.51 it was not built in.
- **Give a list to a query**: `db rows -parameters {1 {integers {3 5 8}}} {SELECT
  name FROM item WHERE id IN carray(?1)}`.
- `db eval` returns text behind a NUL in full, and `db inspect` also says from
  which table and column each result column comes.

## Calls into Windows

- **Structures work in `cffi`**: by reference, nested and in arrays, and by value
  except for unions, packed ones and those that hold an array or a UUID. In 0.51
  any declaration that named one ended the program. A declaration that is wrong in
  itself is now a Tcl error.

The repairs still to come in this release are in the [roadmap](roadmap.md).

<!-- machteld-version-history: begin -->

# Machteld 0.51

Released on 2026-11-28 and no longer offered. The only release with the X
language, which is not described here any more.

- `json children` lists the members of a typed container, and large strings and
  rows are encoded faster.
- `intervals gaps` sorts and merges closed integer intervals and returns their
  uncovered ranges. [Command reference](reference/machteld/command/intervals.md)
- The services that were prepared as 30 since signed 0.21 became part of a
  public release: application archives, supervised jobs, the upstream `sqlite3`
  package with typed values and verified backups, HTTP streaming, a local web
  server, UDP, network time, desktop and browser control, sound, drawing,
  Graphviz and `cffi`.

<!-- machteld-version-history: end -->
