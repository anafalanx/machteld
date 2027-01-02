# Several programs write to one log file. Every record is there, whole, and the
# records of one program are in the order it wrote them.
package require machteld

if {[lindex $argv 0] eq "writer"} {
    lassign $argv role file id count start
    log configure -file $file
    close [open $start.$id {WRONLY CREAT EXCL}]
    while {![file exists $start]} { after 5 }
    for {set i 0} {$i < $count} {incr i} {
        # Now and then a record that no buffer of a channel holds.
        set length [expr {$i % 40 == 7 ? 20000 : 120}]
        if {![log info "writer $id record $i" text [string repeat é$id $length] end yes]} { exit 2 }
    }
    exit 0
}
# Writes a record for every line it is told, and then says so.
if {[lindex $argv 0] eq "turns"} {
    log configure -file [lindex $argv 1]
    chan configure stdout -buffering line
    puts ready
    while {[gets stdin line] >= 0} { puts [log info $line] }
    exit 0
}

set checks 0
proc check {label condition} {
    if {![uplevel 1 [list expr $condition]]} { error "FAIL log: $label" }
    puts "ok   log: $label"
    incr ::checks
}
proc code {script} {
    if {![catch {uplevel 1 $script} message options]} { return {} }
    return [dict get $options -errorcode]
}
proc content {path} {
    set channel [open $path rb]
    try { return [read $channel] } finally { close $channel }
}
proc lines {path {profile strict}} {
    return [split [string trimright [encoding convertfrom -profile $profile utf-8 [content $path]] \n] \n]
}

# One program for each path, all of them names of one file. They start together
# and write as fast as they can.
proc together {what shared paths count} {
    set start $shared.start
    set writers [llength $paths]
    set children {}
    set id -1
    foreach path $paths {
        lappend children [child start -timeout 60s -- [info nameofexecutable] $::script writer $path [incr id] $count $start]
    }
    try {
        for {set id 0} {$id < $writers} {incr id} {
            set deadline [expr {[clock milliseconds] + 30000}]
            while {![file exists $start.$id]} {
                if {[clock milliseconds] > $deadline} { error "writer $id did not start" }
                after 10
            }
        }
        close [open $start {WRONLY CREAT EXCL}]
        foreach writer $children {
            set result [child wait $writer]
            if {[dict get $result status] ne "ok"} { error "a writer failed: $result" }
        }
    } finally {
        foreach writer $children { child close $writer }
    }
    set seen [lines $shared replace]
    set damaged 0; set disorder 0
    set next [lrepeat $writers 0]
    foreach line $seen {
        if {![regexp {^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} INFO  writer (\d) record (\d+) text=(\S+) end=yes$} \
                $line -> id record text] ||
                $text ne [string repeat é$id [expr {$record % 40 == 7 ? 20000 : 120}]]} {
            incr damaged
            continue
        }
        if {$record != [lindex $next $id]} { incr disorder }
        lset next $id [expr {$record + 1}]
    }
    puts "     $what: [llength $seen] of [expr {$writers * $count}] records, $damaged damaged, $disorder out of order"
    check "$what: no record is lost" { [llength $seen] == $writers * $count }
    check "$what: no record is damaged" { $damaged == 0 }
    check "$what: the records of each program keep their order" { $disorder == 0 }
}

set script [file normalize [info script]]
set work [file normalize [file tempdir]]
try {
    together "four programs" [set shared [file join $work shared.log]] [lrepeat 4 $shared] 1000

    # Two names for this PC are two connections, as two PCs have them. Each keeps
    # its own idea of where a file ends.
    lassign [lmap host {localhost 127.0.0.1} {string cat //$host/ [string map {: $} $work]}] one two
    if {[file isdirectory $one] && [file isdirectory $two]} {
        set programs {}
        try {
            foreach path [list $one $two] {
                lappend programs [child start -timeout 60s -channels -- [info nameofexecutable] $script turns [file join $path turns.log]]
                gets [dict get [child info [lindex $programs end]] stdout]
            }
            set told {}
            foreach turn {0 1 0 1 0 1} {
                lappend told "record [llength $told] of program $turn[string repeat x [llength $told]]"
                set program [child info [lindex $programs $turn]]
                puts [dict get $program stdin] [lindex $told end]
                flush [dict get $program stdin]
                gets [dict get $program stdout]
            }
        } finally { foreach program $programs { child close $program } }
        check "two PCs that write in turns keep each other's records" {
            [lmap line [lines [file join $work turns.log]] {regsub {^\S+ INFO  } $line {}}] eq $told}
        together "a PC with the disk and two without" [set shared [file join $work mixed.log]] \
            [list $shared [file join $one mixed.log] [file join $two mixed.log] [file join $one mixed.log]] 250
    } else {
        puts "SKIP a log on a share: $one cannot be reached"
    }

    # The file as a program reads it: UTF-8, LF, and what was there stays.
    set file [file join $work {journal été.log}]
    set channel [open $file wb]
    puts -nonewline $channel "first\n"
    close $channel
    log configure -file $file -level debug
    check "a record is written at once" {
        [log info "Zoë 雪 🌳" key "two words"] == 1 && [llength [lines $file]] == 2 &&
        [string match {* INFO  Zoë 雪 🌳 key="two words"} [lindex [lines $file] 1]]}
    check "text that UTF-8 cannot hold is no reason to lose a record" {
        [log warn "bad \udc80 half"] == 1 && [string match "* WARN  bad \ufffd half" [lindex [lines $file] 2]]}
    check "a record can have several lines" {
        [log error "one\ntwo"] == 1 && [lrange [lines $file] 4 end] eq {two} && [string first \r [content $file]] < 0}
    check "configure names the file and its channel" {
        [dict get [log configure] file] eq $file && [dict get [log configure] channel] in [chan names] &&
        [dict get [log configure] dropped] == 0}

    set old [dict get [log configure] channel]
    set deep $work
    while {[string length $deep] < 330} { set deep [file join $deep [string repeat d 60]] }
    file mkdir $deep
    log configure -file [file join $deep deep.log]
    check "another file closes the one before, and its path may be long" {
        $old ni [chan names] && [log info deep] == 1 && [llength [lines [file join $deep deep.log]]] == 1 &&
        [llength [lines $file]] == 5}

    # Which refusal it was. The settings of before stay.
    set closed [file join $work closed]
    file mkdir $closed
    exec icacls.exe [file nativename $closed] /inheritance:r /grant:r {*S-1-5-18:(OI)(CI)(F)}
    try {
        set before [log configure]
        check "a missing folder is not found" {
            [code { log configure -file [file join $work absent x.log] }] eq {MACHTELD LOG notfound}}
        check "a folder without access is denied" {
            [code { log configure -file [file join $closed x.log] }] eq {MACHTELD LOG denied}}
        check "a folder and a file inside the executable are no log file" {
            [code { log configure -file $work }] eq {MACHTELD LOG badvalue} &&
            [code { log configure -file //zipfs:/app/x.log }] eq {MACHTELD LOG badvalue} &&
            [code { log configure -file {} }] eq {MACHTELD LOG badvalue}}
        check "the message names the file and the reason" {
            [catch { log configure -file [file join $closed x.log] } message] &&
            [string match "*[file join $closed x.log]*Windows error 5*" $message]}
        check "a refused file changes nothing" { [log configure] eq $before && [log info still] == 1 }
    } finally {
        exec icacls.exe [file nativename $closed] /reset
    }
    # A sink that goes away costs records, never the program.
    close [dict get [log configure] channel]
    check "a closed file counts what it loses" {
        [log info lost] == 0 && [dict get [log configure] dropped] == 1}
    log configure -channel stderr
    check "a channel takes over" { [dict get [log configure] channel] eq "stderr" && [dict get [log configure] file] eq {} }
} finally {
    log configure -channel stderr
    # "file delete -force" passes over what is this deep, and does not say so.
    if {[info exists deep]} {
        file delete [file join $deep deep.log]
        while {$deep ne $work} {
            file delete $deep
            set deep [file dirname $deep]
        }
    }
    file delete -force -- $work
}
check "the test leaves nothing behind" { ![file exists $work] }
puts "log files: $checks checks passed"
