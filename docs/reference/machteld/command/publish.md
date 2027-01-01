---
id: machteld/command/publish
type: command
title: publish
summary: Create or replace a file in one step, so that a reader gets the old version or the new one, and a crash leaves one of them.
commands: publish, publish file, publish bytes
---

# publish

## Synopsis

```tcl
publish file path stagedFile ?-flush?
publish bytes path value ?-flush?
```

## Arguments and options

`path` is the file to create or replace. Its folder must exist. An existing
`path` must be an ordinary file: a folder, a device or a symbolic link is
refused, and so is a file marked read-only.

`-flush` puts the new bytes on the disk before the old file goes, and then the
change of name as well. Without it Windows writes both in its own time: after a
power failure the name can then stand for contents that never reached the disk.

## Results

Returns `path` as supplied. The new file takes the name, and the old one goes, in
one step. Before it every reader gets the old file, after it the new one. A
program that stops halfway, for whatever reason, leaves the old file or the new
one, whole. Of two programs that publish to one path at the same time, the last
one wins.

The new file keeps what belonged to the name: the access rights, the creation
time, and the hidden, system, not-indexed, compressed and "keep on this device"
attributes. The owner is the user who publishes. Alternate data streams are not
kept, and other hard links to the old file keep the old content. On a drive where
Windows makes short names (`LONGNA~1.TXT`), the file that `publish bytes` makes
has none.

## Errors

| Code | Meaning |
| --- | --- |
| `PUBLISH usage` | Wrong arguments or an unknown option. |
| `PUBLISH badvalue` | `path` or `stagedFile` is no path of a Windows file, is not an ordinary file, or both are the same file. The staged file is on another volume. `path` is encrypted and the staged file is not. |
| `PUBLISH notfound` | The folder of `path` or the staged file does not exist. |
| `PUBLISH denied` | Windows gives no right to replace the file, to add one to its folder, or to give the new file the access rights of the old one. Or the file is marked read-only. |
| `PUBLISH busy` | Another program has the file open and does not let it be replaced, or still writes the staged file. |
| `PUBLISH unconfirmed` | Only with `-flush`: the new file is in place, and Windows could not confirm that the switch is on the disk. |
| `PUBLISH oserror` | Any other answer of Windows, for instance a full disk. |

The message names the file and gives Windows' own reason. After every code but
`unconfirmed` the old file is untouched. A staged file is still there as well,
with possibly the access rights and attributes of `path` already on it.

Many shares let a user change files and not say who else may. Such a user can
replace a file there that has the rights its folder gives, which is the usual
case. A file with rights of its own stays as it is, and the call fails with
`denied`: the new file would be open to other people than the old one was.

## Lifetime and timeouts

The call is synchronous. A file in use is asked for again during half a second,
because a virus scanner or a reader usually lets go within moments. Then the
call fails with `busy`.

`publish bytes` writes beside `path`, in a file named `.machteld-save-*.tmp`. On
NTFS that name belongs to the program: Windows takes it away when the program
ends, however it ends. Only a PC that loses power can leave it behind.

Where the filesystem cannot do that, as on a share or on a FAT or exFAT volume,
the program has to give the protection up just before the switch. One that is ended
at that very moment leaves the file, which can be deleted. Of a program that did
nothing but publish through a share, about one in seven kills hit that moment.

## Examples

```tcl
set settings [file join $directory settings.json]
publish bytes $settings [json encode -dict [dict create title "Résumé"]] -flush
publish bytes [file join $directory token.bin] [binary decode hex 00ff80]
publish file [file join $directory report.csv] $completedReport
```

## Constraints

A program that has `path` open decides whether it can be replaced. Programs that
share their file for deletion do not stand in the way: they go on reading the
old file, and everyone who opens the name afterwards gets the new one. Tcl's own
channels do not share it, so close them first. An executable that is running
cannot be replaced either.

The file is always there, but Windows can give another program a wrong answer
while it changes hands. Ask again: the next answer is right.

- A program that opens `path` without sharing it for deletion, as Tcl's `open`
  does, can be refused. In Tcl that is `permission denied`.
- Very rarely `file exists` answers `0`, or `open` finds no file. While one program
  published without a pause, `file exists` was wrong twice in a million and a half
  times. With two such programs on one path it was wrong about once in five
  thousand times. Other files that come and go in the same folder at that moment
  raise the number too.

On NTFS the switch follows POSIX rules and is one transaction. A file server and
a FAT or exFAT volume do not know that form. There an older replacing rename is
used. It is also one operation, carried out by the server's own filesystem, with
two differences: any program that has `path` open on any PC makes it `busy`, and
FAT keeps no journal, so a power failure during the rename can damage the name.

What survives a power failure depends on `-flush`, the filesystem and the
storage device.

## Subcommands

<a id="file"></a>
### file

#### Synopsis

`publish file path stagedFile ?-flush?`

#### Arguments and options

`stagedFile` is a finished file on the same volume as `path`. Close it first.

#### Results

Moves the staged file to `path` and returns `path`.

#### Errors

As above.

#### Lifetime and timeouts

The caller owns the staged file until the call succeeds.

#### Examples

`publish file final.csv completed.tmp`

#### Constraints

For large or streamed data, write a staged file and publish that. Finish and
check its contents first.

#### See also

`machteld/command/publish#bytes`.

<a id="bytes"></a>
### bytes

#### Synopsis

`publish bytes path value ?-flush?`

#### Arguments and options

A Tcl bytearray contributes its exact bytes. Any other value contributes its
UTF-8 text, without a BOM, a changed line ending or a terminator. A NUL character
in text becomes one zero byte.

#### Results

Writes the value and returns `path`. A new file gets the access rights that its
folder gives.

#### Errors

As above.

#### Lifetime and timeouts

Nothing stays behind after a failure.

#### Examples

`publish bytes settings.txt "language=nl\n"`

#### Constraints

The complete value is in memory. For another text encoding, pass the bytearray
that `encoding convertto` returns.

#### See also

`machteld/command/publish#file`.

## See also

`machteld/command/lock`, `machteld/command/hash`, `machteld/command/store`,
`machteld/guide/contract`.
