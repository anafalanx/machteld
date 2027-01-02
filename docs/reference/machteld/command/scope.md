---
id: machteld/command/scope
type: command
title: scope
summary: Evaluate a Tcl body and close every child and pool that it created, on every exit path.
commands: scope
---

# scope

## Synopsis

```tcl
scope body
```

## Arguments and options

`body` is evaluated one level up in the caller's scope. There are no options.

## Results

Returns the body's result with its original Tcl return code and options. A
normal result, `return`, `break`, `continue`, and error all preserve their
semantics after cleanup.

## Errors

The body's error propagates unchanged. Cleanup is best effort so a child-close
failure does not replace the body's original completion. Wrong arity is a Tcl
error.

## Lifetime and timeouts

After body completion, every child that the body started is closed, terminating a
still-running tree, and so is every pool that it created, with all its workers.
Scopes nest naturally: what a body starts belongs to the innermost scope.
`scope` adds no timeout.

What the body started is what its own commands started: in procedures that it
calls, in the callbacks of `run`, and in coroutines that it resumes. While the body
waits, Tcl calls event handlers: in `vwait`, `update` or `pool wait`, in a dialog or
an open menu, and also while another interpreter waits. A child or pool that such a
handler creates belongs to the handler, also when the body itself set that handler
up: close it there, or use `scope` in the handler.

A scope in a coroutine owns nothing of what runs while the coroutine is suspended.
It ends with the coroutine: when that is deleted, what the body has started is
closed.

## Examples

```tcl
set answer [scope {
    set server [child start -- server.exe]
    run -timeout 30s -- client.exe
}]
```

## Constraints

The boundary covers children and pools created in the same interpreter. A pool
from outside keeps its workers, also one that it starts while the body runs.
Scope does not close PTYs, watches, files, stores, or detached
processes. Use their explicit cleanup operations.

## See also

`machteld/command/child`, `machteld/command/pool`, `machteld/command/detach`,
`machteld/guide/execution-model`.
