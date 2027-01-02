---
id: machteld/command/log
type: command
title: log
summary: Write timestamped diagnostic records without letting sink failures interrupt the program.
commands: log, log configure, log debug, log info, log warn, log error
---

# log

## Synopsis

```tcl
log configure ?-level level? ?-channel channel|-file path?
log debug message ?key value ...?
log info message ?key value ...?
log warn message ?key value ...?
log error message ?key value ...?
```

## Arguments and options

Levels in increasing severity are `debug`, `info`, `warn`, and `error`; `off`
disables all records. Default threshold is `info`. The default sink resolves to
`stderr` at write time. `-channel` selects an existing open channel. `-file`
appends to a file, in UTF-8 with LF line ends, and creates it when needed. The
last sink option in one call wins.

## Results

`configure` without options returns `level`, active `channel`, `file`, and
`dropped`. Configuration with options returns empty. A log write returns `1`
when emitted and `0` when filtered or dropped. Records contain local timestamp,
uppercase level, message, and quoted `key=value` fields.

## Errors

Configuration raises `LOG usage`, `LOG badvalue`, `LOG notfound` for a file in a
missing folder, `LOG denied` without access to it, `LOG busy` for one that another
program keeps to itself, and `LOG oserror`. A write failure deliberately never
raises; it increments `dropped`. An odd trailing nonempty field is rendered as
`key=?` rather than losing the diagnostic. A character that UTF-8 cannot hold is
written to a file as U+FFFD.

## Lifetime and timeouts

Configuration is interpreter-global. A file channel opened by `log` remains
open until another sink replaces it or interpreter shutdown. There are no
timeouts; writes and flushes are synchronous.

## Examples

```tcl
log configure -level debug -file C:/logs/tool.log
log info "scan complete" files 42 elapsed 850ms
if {[dict get [log configure] dropped]} { puts stderr "logs were lost" }
```

## Constraints

Several programs can log to one file with `-file`, also on a share and from
several PCs. Each record goes to the end of the file in one write, however long it
is. None is lost or broken by another, and the records of one program keep their
order. The programs take turns, with a lock that readers do not notice, so a call
can wait while another program writes. This holds among programs that use `log
-file` of Machteld 31 or later. One that writes to the same file by other means,
through a channel of its own for instance, can lose its records and damage those
of others.

Logging is best-effort diagnostics, not a durable transaction journal. File or
channel blockage can block the caller. An application launched from Explorer may
have no usable `stderr`. Use `-file` if it needs to keep a diagnostic log.
Messages and field names are not sanitized, and embedded newlines can span
physical lines. This is not a JSON-lines protocol, secret-redaction layer, or
safe way to insert arbitrary peer text into a machine-parsed audit trail.

## Subcommands

<a id="configure"></a>
### configure

#### Synopsis

`log configure ?-level level? ?-channel channel|-file path?`

#### Arguments and options

All requested changes validate before any are committed. Setting a new owned
file/channel closes the prior file that `log` opened.

#### Results

No options returns the settings dict; options return empty.

#### Errors

An unknown channel, a folder and a path that is no Windows file report
`badvalue`. A file that cannot be opened reports `notfound`, `denied`, `busy` or
`oserror`, and the message gives Windows' own reason. The sink of before stays. A
known but non-writable channel is accepted and its later writes increment
`dropped`.

#### Lifetime and timeouts

Changes persist for the interpreter lifetime.

#### Examples

`log configure -level warn -channel stderr`

#### Constraints

The command does not reset the cumulative `dropped` counter.

#### See also

`machteld/command/log#info`.

<a id="debug"></a>
### debug

#### Synopsis

`log debug message ?key value ...?`

#### Arguments and options

Writes at the least severe/most verbose level.

#### Results

Returns emitted boolean.

#### Errors

Missing message is `LOG usage`; sink failures are counted, not raised.

#### Lifetime and timeouts

One synchronous record.

#### Examples

`log debug "request" id $id`

#### Constraints

Filtered at the default `info` threshold.

#### See also

`machteld/command/log#configure`.

<a id="info"></a>
### info

#### Synopsis

`log info message ?key value ...?`

#### Arguments and options

Writes a normal operational record.

#### Results

Returns emitted boolean.

#### Errors

Missing message is `usage`; sink failure is nonthrowing.

#### Lifetime and timeouts

One synchronous record.

#### Examples

`log info "started" pid [pid]`

#### Constraints

Enabled at the default threshold.

#### See also

`machteld/command/log#configure`.

<a id="warn"></a>
### warn

#### Synopsis

`log warn message ?key value ...?`

#### Arguments and options

Writes a warning record.

#### Results

Returns emitted boolean.

#### Errors

Missing message is `usage`; sink failure is nonthrowing.

#### Lifetime and timeouts

One synchronous record.

#### Examples

`log warn "queue near capacity" depth $n`

#### Constraints

No automatic retry or rotation.

#### See also

`machteld/command/log#configure`.

<a id="error"></a>
### error

#### Synopsis

`log error message ?key value ...?`

#### Arguments and options

Writes the highest-severity record; it does not raise a Tcl error.

#### Results

Returns emitted boolean.

#### Errors

Missing message is `usage`; sink failure remains nonthrowing.

#### Lifetime and timeouts

One synchronous record.

#### Examples

`log error "cannot process" path $path`

#### Constraints

Use Tcl `error` separately when control flow must fail.

#### See also

`machteld/command/log#configure`.

## See also

`machteld/command/cli`, `machteld/command/worker`.
