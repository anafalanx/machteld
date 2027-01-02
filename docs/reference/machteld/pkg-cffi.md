---
id: machteld/package/cffi
type: package
title: Synchronous Windows DLL calls
summary: Call Windows functions from trusted Tcl using the statically linked cffi 2.0.3 and libffi backend.
commands: cffi, package require cffi, ::cffi::Wrapper, cffi::Wrapper, ::cffi::Struct, cffi::Struct
---

# Synchronous Windows DLL calls

## Usage

`package require -exact cffi 2.0.3` loads the upstream `::cffi` commands in a trusted interpreter. Pass a bare system DLL name to search System32, or an absolute path to the application's DLL. For an absolute path, dependent DLLs are resolved from its directory and System32. Relative paths, the current directory and PATH cannot supply a private dependency.

```tcl
package require -exact cffi 2.0.3
set dll [cffi::Wrapper new kernel32.dll]
try {
    $dll function GetCurrentProcessId uint {}
    try {puts [GetCurrentProcessId]} finally {rename GetCurrentProcessId {}}
} finally {$dll destroy}
```

The bound command returns the native value converted according to the declaration. A bound command keeps its module loaded even if the wrapper is destroyed. Removing the last owner permits the module to unload.

## Structures

`cffi::Struct create name {field type ...}` declares a structure. Then `struct.name` is a type for parameters, results, fields and arrays, and a Tcl dictionary is its value.

```tcl
package require -exact cffi 2.0.3
cffi::Struct create POINT {x int y int}
cffi::Struct create RECT {left int top int right int bottom int}
set user32 [cffi::Wrapper new user32.dll]
$user32 function PtInRect int {rect {struct.RECT byref} point struct.POINT}
$user32 function OffsetRect {int nonzero} {rect {struct.RECT inout} dx int dy int}
set rect {left 10 top 10 right 20 bottom 20}
OffsetRect rect 5 0
puts [PtInRect $rect {x 24 y 15}]
# 1
```

| Declaration | The function receives |
| --- | --- |
| `point struct.POINT` | The structure by value |
| `rect {struct.RECT byref}` | The address of a copy that it reads |
| `rect {struct.RECT inout}`, `rect {struct.RECT out}` | The address of a structure that it changes or fills. The argument is the name of a variable. |
| `points {struct.POINT[n] inout} n int` | The address of `n` structures. The value is a list of dictionaries. |

A field may itself be a structure, an array of structures or a character array. A field `{uint structsize}` gets the size of the structure when the value leaves it out. Windows' structures need no option, since cffi aligns fields as the compiler does. `-pack` is for the few that Windows packs. A structure or an array is at most 2 GB.

Some structures pass by reference only: unions, packed ones, and those with an array, a character array or a UUID in them or in a structure inside. cffi refuses a union or a packed structure by value in the declaration, and the others at the first call.

The last field may have as many elements as another field says: `{count int values int[count]}`. Such a structure passes `byref` or `inout`. When the function puts a number into `count` that is larger than the structure has room for, as functions of Windows do to ask for a larger one, the result has that number in `count` and in `values` the elements that there was room for. A negative number there is an error.

An `out` structure is zero before the call, so a function that fails and leaves it alone gives zeros and empty strings.

## Types, errors and lifetime

Match the exported function's exact calling convention, argument directions, integer widths, structure layout and return type. For Windows text choose the wide `W` API and UTF-16 types. Invalid UTF-16 text raises an error. Keep binary values as bytes. Follow the native API's buffer, handle and allocator ownership rules.

A declaration that is wrong in itself raises a Tcl error. One that does not fit the function cannot be noticed: the call can give wrong values or end the process, and so can an address made up by hand or a read past the end of a block. cffi ends the process itself when a function wrote past the end of a buffer, since the memory behind it is damaged by then.

The caller waits for the function. A supervised process can isolate a slow or failing call and apply a deadline. A worker requires the package and declares its own functions. The bundled build supports synchronous native calls. Native-to-Tcl callbacks, the upstream debugging sandbox, and loading the package in a safe interpreter are unavailable. Errors from cffi keep their upstream error codes.

## Offline manuals

Use `docs get cffi/manual/intro` to start, `docs get cffi/manual/commands` for declarations and command syntax, `docs get cffi/manual/concepts` for ownership and types, and `docs get cffi/manual/cookbook` for examples. `docs get cffi/license` retrieves the package license.

Use a qualified name for one declaration. These lookups return just its signature, parameters and upstream explanation.

```tcl
docs get {cffi::pointer address}
docs get {cffi::Wrapper function}
docs get {cffi::Struct new}
docs get {STRUCTOBJ new}
```

`cffi::Struct new` constructs a type. The `new` method on a resulting struct object allocates a native value. Use the object spelling from the manual (such as `STRUCTOBJ new`) to retrieve an instance method.
