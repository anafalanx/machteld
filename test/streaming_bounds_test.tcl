# Focused native streaming regressions. No compiler or build is invoked here.
# machteld.exe test/streaming_bounds_test.tcl process_fixture.exe
package require machteld
if {[llength $argv] != 1} {error {usage: streaming_bounds_test.tcl process_fixture.exe}}
set fixture [file normalize [lindex $argv 0]]
set failures 0
set checks 0
proc check {name value} {
    incr ::checks
    if {$value} {puts "ok   $name"} else {puts "FAIL $name"; incr ::failures}
}
proc count_line {stream line} {
    incr ::counts($stream)
    set ::lengths($stream) [string length $line]
}
foreach stream {out err} {
    foreach ending {lf eof} {
        set counts($stream) 0
        set result [run -timeout 20s -on$stream [list count_line $stream] -- \
            $fixture stream-line 16777216 $ending $stream]
        check "exact 16 MiB $stream line at $ending stays one callback" [expr {
            [dict get $result status] eq "ok" && $counts($stream) == 1 &&
            $lengths($stream) == 16777216}]
        set counts($stream) 0
        set caught [catch {run -timeout 20s -on$stream [list count_line $stream] -- \
            $fixture stream-line 16777217 $ending $stream} message options]
        check "oversized $stream line at $ending fails without partial callback" [expr {
            $caught && [dict get $options -errorcode] eq {MACHTELD RUN limit} &&
            $counts($stream) == 0}]
    }
}
set counts(out) 0
set result [run -timeout 20s -onout {count_line out} -- $fixture stream-line 16777215 crlf out]
check "CR counts toward the byte bound but is stripped from callback" [expr {
    [dict get $result status] eq "ok" && $counts(out) == 1 && $lengths(out) == 16777215}]
set counts(out) 0
set caught [catch {run -timeout 20s -onout {count_line out} -- \
    $fixture stream-line 16777216 crlf out} message options]
check "CR exceeding the bound fails before delivery" [expr {
    $caught && [dict get $options -errorcode] eq {MACHTELD RUN limit} && $counts(out) == 0}]
set lines {}
run -onout {lappend ::lines} -- $fixture stream-split
check "split UTF-8, CRLF and trailing EOF keep line semantics" [expr {
    $lines eq [list "hë世😀" tail]}]
set caught [catch {run -onout {lappend ::lines} -- $fixture stream-invalid} message options]
check "incomplete UTF-8 at EOF is explicit failure" [expr {
    $caught && [dict get $options -errorcode] eq {MACHTELD RUN badvalue}}]

set lines {}
run -onout {lappend ::lines} -- $fixture stream-empty-writes
set captured [dict get [run -- $fixture stream-empty-writes] out]
check "a write of no bytes does not end a stream" [expr {
    $lines eq {part part part} && $captured eq "part\npart\npart\n"}]
set lines {}
run -onout {lappend ::lines} -- $fixture stream-nul
check "a NUL in a line arrives as that character" [expr {$lines eq [list a\0b] && [string length [lindex $lines 0]] == 3}]

# A callback is a command prefix. One that is none is refused before the program
# starts, or its output would run as commands here.
set started_file [file join $::env(TEMP) machteld-callback-[pid]]
foreach stream {out err} {
    foreach {kind prefix} [list "an empty" {} "a malformed" "lappend \{lines"] {
        set caught [catch {run -env [list MACHTELD_TEST_PIDFILE $started_file] -on$stream $prefix -- \
            $fixture stream-split} message options]
        check "$kind prefix for $stream is refused before the start" [expr {
            $caught && [dict get $options -errorcode] eq {MACHTELD RUN badvalue} &&
            [string match "bad -on$stream \"$prefix\": *" $message] && ![file exists $started_file]}]
        file delete $started_file
    }
}
# A script that is written out in the call is one object for all lines. So Tcl
# compiles it once, and a callback takes two microseconds instead of forty.
set scripts {}
run -onout {apply {{line} { lappend ::scripts [lindex [info level 0] 1] }}} -- $fixture stream-numbers 100 20 one
check "a callback written out in the call is made once, not for each line" [expr {
    [llength $scripts] == 100 && [llength [lsort -unique [lmap script $scripts {
        regexp -inline {object pointer at \S+} [::tcl::unsupported::representation $script]}]]] == 1}]

# Lines are handed on when they arrive, not when a clock ticks. The child writes
# a line only after the one before it has been read, so a reader that sleeps for
# the shortest time Windows knows needs more than twenty seconds for these.
set lines {}
set started [clock milliseconds]
set result [run -timeout 60s -onout {lappend ::lines} -- $fixture stream-flushed 4000]
set elapsed [expr {[clock milliseconds] - $started}]
check "4000 single lines are handed on as they come ($elapsed ms)" [expr {
    [dict get $result status] eq "ok" && $lines eq [lseq 4000] && $elapsed < 12000}]

# A quarter of a gigabyte on both streams: nothing lost, nothing out of order.
proc numbered_line {stream line} {
    if {[string length $line] == 65535 && [scan $line %d] == $::expected($stream)} {
        incr ::expected($stream) 2
    } else { incr ::disorder }
}
array set expected {out 0 err 1}
set disorder 0
set started [clock milliseconds]
set result [run -timeout 60s -onout {numbered_line out} -onerr {numbered_line err} -- \
    $fixture stream-numbers 4096 65536 both]
set elapsed [expr {[clock milliseconds] - $started}]
check "256 MiB of lines arrive complete and in order on both streams ($elapsed ms)" [expr {
    [dict get $result status] eq "ok" && $disorder == 0 && $expected(out) == 4096 && $expected(err) == 4097}]

# Intentionally slow callbacks exercise pipe backpressure on both streams.
proc slow_line {stream line} {count_line $stream $line; after 1}
set counts(out) 0
set counts(err) 0
set result [run -timeout 20s -onout {slow_line out} -onerr {slow_line err} -- $fixture stream-bursts]
check "stdout and stderr bursts both drain under slow consumers" [expr {
    [dict get $result status] eq "ok" && $counts(out) == 256 && $counts(err) == 256 &&
    $lengths(out) == 4095 && $lengths(err) == 4095}]

set work [file join $::env(TEMP) machteld-stream-[pid]-[clock clicks]]
file mkdir $work
try {
    set rootfile [file join $work root.pid]
    set leaffile [file join $work leaf.pid]
    set before [child list]
    set caught [catch {run -timeout 20s -env [list MACHTELD_TEST_PIDFILE $rootfile] \
        -onout {count_line out} -onerr {count_line err} -- \
        $fixture stream-overflow-tree $leaffile} message options]
    check "overflow terminates supervised tree" [expr {
        $caught && [dict get $options -errorcode] eq {MACHTELD RUN limit}}]
    foreach path [list $rootfile $leaffile] {
        set ch [open $path r]
        try {set childpid [read $ch]} finally {close $ch}
        check "overflow leaves no process from [file tail $path]" [catch {mtps info $childpid}]
    }
    check "overflow leaves registry unchanged" [expr {[child list] eq $before}]
    proc failing_line {line} {return -code error -errorcode {TEST ORIGINAL callback} {callback sentinel}}
    set caught [catch {run -timeout 10s -onout failing_line -- $fixture stream-bursts} message options]
    check "callback failure survives cleanup unchanged" [expr {
        $caught && $message eq "callback sentinel" &&
        [dict get $options -errorcode] eq {TEST ORIGINAL callback}}]
    # A deadline holds while a callback keeps this interpreter busy.
    file delete $rootfile
    proc busy_line {line} {
        if {[incr ::busy] > 1} return
        set ch [open $::rootfile r]
        try {set childpid [read $ch]} finally {close $ch}
        set limit [expr {[clock milliseconds] + 20000}]
        while {![catch {mtps info $childpid}] && [clock milliseconds] < $limit} {after 20}
        set ::ended [catch {mtps info $childpid}]
    }
    set busy 0
    set result [run -timeout 500ms -env [list MACHTELD_TEST_PIDFILE $rootfile] -onout busy_line -- \
        $fixture stream-flushed 100000000]
    check "a deadline holds while a callback works ($busy lines)" [expr {
        [dict get $result status] eq "timeout" && $ended && $busy >= 1}]
} finally {
    file delete -force $work
}
check "runtime metadata advertises exact stream bounds" [expr {
    [dict get [manifest] run limits callback_line_bytes] == 16777216 &&
    [dict get [manifest] run limits pump_bytes_per_stream] == 65536 &&
    "limit" in [dict get [manifest] run codes]}]
puts "streaming bounds: $checks checks, $failures failures"
exit [expr {$failures != 0}]
