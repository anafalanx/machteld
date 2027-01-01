---
type: release-notes
title: Release notes
description: What changes in Machteld 31, and what changed in 0.51.
tags: [machteld, release]
---

# Machteld 31

In preparation.

## What changes for programs

- **The X language is gone.** `machteld.exe project`, `--project`, the package
  `application-compiler` and its manual are in no release after 0.51. A program
  that 0.51 packed from X sources carries generated Tcl and keeps running. To
  change its sources, use 0.51.
- **One number.** The product, the Windows file properties and the Tcl package
  all say 31. `version -product` and `machteld.exe --version --api` are gone;
  `version` and `machteld.exe --version` give the number. A program whose
  first line asks for `30-` runs; one that asks for exactly 30 has to be
  changed.
- **The Tcl core is upstream's again.** 0.51 carried two private changes to
  Tcl's bytecode engine for the code that X generated. They are gone. `dict set`
  and `lappend` were always fast and remain so.
- **Empty text stays text.** `json encode` wrote an empty string as `[]` or `{}`
  in some cases. It writes `""`. A plain-mode empty array or object that was
  decoded also comes back as `""`; use typed JSON where that matters.
- **Results and names stay as they are.** `pmap` no longer turns a result such
  as `007` into `7`, and `pack` no longer renames such a file.
- **Archives are checked completely.** An archive with a file that its
  inventory does not list is refused.

The repairs still to come in this release are in the [roadmap](roadmap.md).

<!-- machteld-version-history: begin -->

# Machteld 0.51

Released on 2026-11-28. The only public release with the X language, which is
not described here any more.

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
