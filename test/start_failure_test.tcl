package require machteld

# test/start_failure_test.tcl -- a start that fails and a process that cannot
# go on say so where somebody can read it: on the error stream, otherwise in
# the log, and in one message box only where a person started the program and
# would see nothing. Also the exit codes, and Windows' own error windows off.
#
#     machteld.exe test/start_failure_test.tcl START_FIXTURE
#
# The fixture starts each program on a private desktop, as Explorer, a service
# or another program would, and tells which windows appeared there.

proc check {label condition {detail ""}} {
    if {!$condition} {error "FAIL $label $detail"}
    puts "ok   $label"
}
proc writeText {path text} {
    file mkdir [file dirname $path]
    set f [open $path w]
    try {
        fconfigure $f -encoding utf-8 -translation lf
        puts $f $text
    } finally {close $f}
}
proc readText {path} {
    if {![file exists $path]} {return ""}
    set f [open $path r]
    try {
        fconfigure $f -encoding utf-8
        return [read $f]
    } finally {close $f}
}
proc text {bytes} {
    string map {\r\n \n} [encoding convertfrom -profile replace utf-8 $bytes]
}

if {[llength $argv] != 1 || ![file isfile [lindex $argv 0]]} {
    puts stderr "usage: start_failure_test.tcl START_FIXTURE"
    exit 2
}
set fixture [file normalize [lindex $argv 0]]
set exe [file nativename [info nameofexecutable]]
set work [file tempdir]
set log [file join $work profile Machteld errors.log]
set environment [list LOCALAPPDATA [file nativename [file join $work profile]]]
file mkdir [file join $work profile]

# Starts a program in one of the fixture's ways. Returns the windows it showed
# as {class title text}, its exit code and what it left in the log.
proc started {how args} {
    file delete $::log
    set result [run -timeout 90s -dir $::work -env $::environment -- $::fixture start $how {*}$args]
    set windows {}
    set exit ""
    foreach line [split [text [dict get $result out]] \n] {
        if {[regexp {^window ([^|]*)\|([^|]*)\|(.*)$} $line -> class title shown]} {
            lappend windows [list $class $title [string map {\\n \n} $shown]]
        }
        regexp {^exit (-?\d+)$} $line -> exit
    }
    dict create windows $windows exit $exit log [readText $::log]
}
# Runs a program the way programs run programs, and returns what it said.
proc ran {options args} {
    file delete $::log
    set result [run -timeout 90s -dir $::work -env $::environment {*}$options -- {*}$args]
    dict create exit [dict get $result exit] out [text [dict get $result out]] err [text [dict get $result err]] \
        log [readText $::log]
}
# Where the session of the test has no screen, nobody could see a box. There
# must be none then, and the log holds the message.
proc oneBox {seen title begin} {
    set windows [dict get $seen windows]
    if {!$::screen} {return [expr {![llength $windows] && [string first "\n$begin" [dict get $seen log]] > 0}]}
    set end "\n\nThis message is in [file nativename $::log]"
    expr {[llength $windows] == 1 && [lindex $windows 0 0] eq "#32770" && [lindex $windows 0 1] eq $title &&
        [string first $begin [lindex $windows 0 2]] == 0 &&
        [string range [lindex $windows 0 2] end-[expr {[string length $end] - 1}] end] eq $end}
}

try {
    set name [file rootname [file tail $exe]]
    set missing {cannot start "missing.tcl": the startup program does not exist}
    set screen [string trim [dict get [ran {} $fixture screen] out]]
    if {!$screen} {puts "note this session has no screen, so no box may appear"}

    # One failed start in every way of starting.
    foreach how {shortcut detached} {
        set seen [started $how $exe missing.tcl]
        check "$how: a failed start shows one box with the message and the log" \
            [expr {[oneBox $seen $name $missing] && [dict get $seen exit] == 1}] $seen
        check "$how: the log has the message under the time, the executable and the version" [expr {
            [regexp {^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d  (.*) \(Machteld (\d+), process \d+\)\n(.*)\n\n$} \
                [dict get $seen log] -> image version message] &&
            [string equal -nocase $image $exe] && $version eq [version] && $message eq $missing}] $seen
    }
    foreach how {service hidden null output} {
        set seen [started $how $exe missing.tcl]
        check "$how: a failed start shows nothing and writes the log" [expr {
            ![llength [dict get $seen windows]] && [dict get $seen exit] == 1 &&
            [string match "*\n$missing\n*" [dict get $seen log]]}] $seen
    }
    set seen [started streams $exe missing.tcl]
    check "streams: a failed start shows nothing and leaves no log" [expr {
        ![llength [dict get $seen windows]] && [dict get $seen exit] == 1 && [dict get $seen log] eq ""}] $seen

    # A program in between, such as cmd.exe with a batch job, hands on the
    # streams that were chosen for it, but not the flag that says so.
    set cmd [file nativename [file join $env(SystemRoot) System32 cmd.exe]]
    foreach how {null output} {
        set seen [started $how $cmd /d /c $exe missing.tcl]
        check "$how, behind cmd.exe: a failed start shows nothing and writes the log" [expr {
            ![llength [dict get $seen windows]] && [dict get $seen exit] == 1 &&
            [string match "*\n$missing\n*" [dict get $seen log]]}] $seen
    }

    # Other failures, started as from a shortcut.
    foreach {arguments message code} {
        {} {no program to run: } 2
        {--bogus} {unknown option "--bogus"} 2
        {pack} {usage: pack } 2
        {--check missing.tcl} {target does not exist: missing.tcl} 1
    } {
        set seen [started shortcut $exe {*}$arguments]
        check "a box tells why \"$name $arguments\" does nothing" \
            [expr {[oneBox $seen $name $message] && [dict get $seen exit] == $code}] $seen
    }
    writeText [file join $work fails.tcl] "package require machteld\nproc open_plan {} {error {the plan is not there}}\nopen_plan"
    set seen [started shortcut $exe fails.tcl]
    check "an error in the program's first script shows its message and place" [expr {
        [oneBox $seen $name "the plan is not there\n"] && [dict get $seen exit] == 1 &&
        [string match {*(file "fails.tcl" line 3)*} [expr {$screen ? [lindex [dict get $seen windows] 0 2] : [dict get $seen log]}]]}] $seen
    writeText [file join $work long.tcl] {package require machteld
error [join [lmap i [lseq 1 200] {string cat "line $i"}] \n]}
    set seen [started shortcut $exe long.tcl]
    set shown [lindex [dict get $seen windows] 0 2]
    check "a box shows the beginning of a long message, the log all of it" [expr {
        [oneBox $seen $name "line 1\nline 2\n"] && (!$screen || [string match "*\nline 15\n...\n*" $shown]) &&
        [string match "*\nline 200\n*" [dict get $seen log]]}] $seen

    # A program that Explorer started has no console and no streams to pass on.
    # What it starts in turn must not open a box that nobody expects.
    writeText [file join $work memory.tcl] {package require machteld
proc inner {} {while 1 {append ::text [string repeat x 1000000]}}
proc outer {argument} {inner}
outer {first argument}}
    writeText [file join $work starter.tcl] {package require machteld
set exe [info nameofexecutable]
foreach script {missing.tcl fails.tcl} {
    run -- $exe $script
    run -inherit -- $exe $script
    foreach options {{} {-console none} {-channels}} {
        set child [child start {*}$options -- $exe $script]
        child wait $child
        child close $child
    }
    catch {exec $exe $script}
    catch {exec $exe $script 2>NUL}
    catch {exec cmd.exe /d /c [file nativename $exe] $script <NUL >NUL 2>NUL}
    set background [exec $exe $script &]
    while {![catch {mtps info $background}]} {after 20}
}
set result [run -mem 90M -- $exe memory.tcl]
if {[dict get $result exit] != 70} {error "panic ended with [dict get $result exit]"}
exit 7}
    set seen [started shortcut $exe starter.tcl]
    check "nothing that a program starts opens a window when it fails" \
        [expr {![llength [dict get $seen windows]] && [dict get $seen exit] == 7}] $seen

    # Tcl cannot go on: the message, the Tcl stack, a fixed exit code.
    set seen [ran {-mem 90M} $exe memory.tcl]
    set stack {    while executing
"inner"
    (procedure "::outer" line 1)
    invoked from within
"outer {first argument}"
    (file "memory.tcl" line 4)
}
    foreach where {err log} {
        check "$where: a panic tells what happened and shows the Tcl stack" [expr {
            [regexp {(?n)^panic: .*allocate} [dict get $seen $where]] && [string first $stack [dict get $seen $where]] > 0}] $seen
    }
    check "a panic ends with exit code 70" [expr {[dict get $seen exit] == 70 && [dict get $seen out] eq ""}] $seen
    # Many small values: nothing is left when the last one fails, and Tcl's own
    # allocator can be halfway a change. The stack may then be out of reach.
    # About one time in twenty the value that fails is one of Tcl's large whole
    # numbers. Tcl 9.0.5 clears that memory without looking whether it got any
    # (TclBNCalloc in tclTomMathDecls.h), and that is a fault, which is told too.
    writeText [file join $work crumbs.tcl] {package require machteld
proc fill {} {for {set i 0} {1} {incr i} {dict set ::crumbs $i [string repeat "$i " 20]}}
fill}
    set seen [ran {-mem 90M} $exe crumbs.tcl]
    lassign [expr {[dict get $seen exit] == 70 ? {70 panic} : {3221225477 {fault 0xC0000005 in native code}}}] code word
    check "a program without any memory left still says what happened" [expr {
        [dict get $seen exit] == $code && [regexp "^$word.+\n" [dict get $seen err]] &&
        [regexp "\n$word.+\n" [dict get $seen log]]}] $seen

    # A C library that gives up is a panic too, although the C runtime would
    # end the process past every handler. This one is a DLL. The text of its
    # assertion reaches the error stream only.
    writeText [file join $work abort.tcl] {package require machteld
package require cffi
cffi::Wrapper create crt ucrtbase.dll
crt function abort void {}
crt function _wassert void {condition winstring file winstring line uint}
proc give_up {how} {if {$how eq "abort"} {abort} else {_wassert "plan != NULL" plan.c 12}}
give_up [lindex $argv 0]}
    foreach {how before} {abort {} assertion "Assertion failed: plan != NULL, file plan.c, line 12\n"} {
        set seen [ran {} $exe abort.tcl $how]
        check "a C library that gives up by $how is a panic with its Tcl stack" [expr {
            [dict get $seen exit] == 70 && [string first "${before}panic: native code called abort()\n" [dict get $seen err]] == 0 &&
            [string first "\n\"give_up \[lindex \$argv 0\]\"\n    (file \"abort.tcl\" line 7)\n" [dict get $seen err]] > 0 &&
            [string first "\npanic: native code called abort()\n" [dict get $seen log]] > 0}] $seen
    }

    # Windows keeps no record of a crash when its error windows are off.
    writeText [file join $work fault.tcl] {package require machteld
package require cffi
cffi::Wrapper create kernel kernel32.dll
kernel stdcall RaiseException void {code uint flags uint count uint arguments {pointer unsafe nullok}}
RaiseException 0xC0000005 1 0 NULL}
    set seen [ran {} $exe fault.tcl]
    check "a fault in native code keeps its exit code and is told and logged with its place" [expr {
        ([dict get $seen exit] & 0xffffffff) == 0xC0000005 &&
        [regexp -nocase {^fault 0xC0000005 in native code at [A-Z]:\\.*\\KERNELBASE\.dll\+0x[0-9a-f]+\n$} [dict get $seen err]] &&
        [string first "\n[dict get $seen err]\n" [dict get $seen log]] > 0}] $seen
    # Windows ends a process with a damaged heap past the handler for all other
    # faults. A heap of its own, so that no other block takes the freed place.
    writeText [file join $work heap.tcl] {package require machteld
package require cffi
cffi::Wrapper create kernel kernel32.dll
kernel function HeapCreate {pointer unsafe} {options uint initial ulonglong maximum ulonglong}
kernel function HeapAlloc {pointer unsafe} {heap {pointer unsafe} flags uint size ulonglong}
kernel function HeapFree int {heap {pointer unsafe} flags uint block {pointer unsafe}}
set heap [HeapCreate 0 0 0]
set block [HeapAlloc $heap 0 100]
foreach time {once twice} {HeapFree $heap 0 $block}
exit 3}
    set seen [ran {} $exe heap.tcl]
    check "a block that is freed twice is told and logged like any other fault" [expr {
        ([dict get $seen exit] & 0xffffffff) == 0xC0000374 &&
        [regexp -nocase {^fault 0xC0000374 in native code at [A-Z]:\\.*\\ntdll\.dll\+0x[0-9a-f]+\n$} [dict get $seen err]] &&
        [string first "\n[dict get $seen err]\n" [dict get $seen log]] > 0}] $seen
    # Code that writes past a block can leave the host without its heap, and
    # without the environment, which Windows keeps there. This takes them away.
    writeText [file join $work bereft.tcl] {package require machteld
package require cffi
cffi::Wrapper create kernel kernel32.dll
cffi::Wrapper create nt ntdll.dll
kernel stdcall RaiseException void {code uint flags uint count uint arguments {pointer unsafe nullok}}
nt function RtlGetCurrentPeb ulonglong {}
nt function RtlFillMemory void {to ulonglong size ulonglong byte uchar}
set heapPointer [expr {[RtlGetCurrentPeb] + 0x30}]
switch [lindex $argv 0] {
    environment {unset -nocomplain env(LOCALAPPDATA) env(TEMP)}
    heap {RtlFillMemory $heapPointer 8 0}
}
RaiseException 0xC0000005 1 0 NULL}
    foreach lost {environment heap} {
        set seen [ran {} $exe bereft.tcl $lost]
        check "a fault is logged when the $lost of the process is lost" [expr {
            ([dict get $seen exit] & 0xffffffff) == 0xC0000005 && [string match "fault 0xC0000005 *\n" [dict get $seen err]] &&
            [string first "\n[dict get $seen err]\n" [dict get $seen log]] > 0}] $seen
    }
    set seen [ran {} $fixture error-mode]
    check "a child inherits that Windows shows no error windows" [expr {([string trim [dict get $seen out]] & 3) == 3}] $seen

    # An older Windows, as the compatibility layer shows it to one process.
    set environment [list {*}$environment __COMPAT_LAYER WIN8RTM]
    set older [format {Machteld %s needs Windows 11 24H2 or Windows Server 2025 (build 26100) or newer; this is Windows build 9200} [version]]
    foreach arguments {--version missing.tcl} {
        set seen [ran {} $exe $arguments]
        check "an older Windows gets one line that says what is needed, for $arguments" [expr {
            [dict get $seen exit] == 1 && [dict get $seen out] eq "" && [dict get $seen err] eq "$older\n"}] $seen
    }
    set seen [started shortcut $exe missing.tcl]
    check "an older Windows gets that line in a box" [expr {[oneBox $seen $name $older] && [dict get $seen exit] == 1}] $seen
    set environment [lrange $environment 0 1]

    # A full log moves aside, so that it never grows without end. It takes the
    # message along, and the box names that file.
    writeText $log [string repeat "an old entry\n" 90000]
    set result [run -timeout 90s -dir $work -env $environment -- $fixture start shortcut $exe missing.tcl]
    check "a log of more than one MiB makes room for a new one" [expr {
        ![file exists $log] && [string match "an old entry\n*\n$missing\n*" [readText $log.old]] &&
        (!$screen || [string match "*[string map {\\ \\\\} [file nativename $log]].old\n*" [text [dict get $result out]]])}] $result

    # A wrapped program fails in the same way, under its own name.
    set wrapped [file join $work Planner.exe]
    wrap [file join $work fails.tcl] -o $wrapped --gui
    set seen [started shortcut [file nativename $wrapped]]
    check "a wrapped program shows its own box" [expr {
        [oneBox $seen Planner "the plan is not there\n"] && [dict get $seen exit] == 1}] $seen
    set seen [started streams [file nativename $wrapped]]
    check "a wrapped program with an error stream shows none" [expr {
        ![llength [dict get $seen windows]] && [dict get $seen exit] == 1 && [dict get $seen log] eq ""}] $seen
    # Windows gives a windowed program no part of its parent's console. In the
    # hidden one of an unattended script it has no streams, like from Explorer.
    foreach how {null hidden} {
        set seen [started $how $cmd /d /c [file nativename $wrapped]]
        check "$how, behind cmd.exe: a wrapped windowed program shows nothing and writes the log" [expr {
            ![llength [dict get $seen windows]] && [dict get $seen exit] == 1 &&
            [string match "*\nthe plan is not there\n*" [dict get $seen log]]}] $seen
    }
} finally {
    file delete -force -- $work
}
puts "ALL START FAILURE CHECKS PASSED"
exit
