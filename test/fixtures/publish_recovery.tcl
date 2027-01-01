# What publish leaves behind when a Windows call fails, or when the process
# ends in the middle. test/fixtures/publish_driver.c runs this script.
#
#   fault CALL COUNT ERROR ?SKIP?   the next COUNT such calls fail
#   die CALL NTH                    the process ends right after the call
#   calls                           {calls made} milliseconds-slept handles-open
#
# The number after posix and classic is how many files were open at the rename.
proc put {path bytes} {
    set ch [open $path {WRONLY CREAT TRUNC BINARY}]
    try {puts -nonewline $ch $bytes} finally {close $ch}
}
proc content {path} {
    if {![file exists $path]} {return absent}
    set ch [open $path rb]
    try {return [read $ch]} finally {close $ch}
}
proc equal {label got want} {
    if {$got ne $want} {error "$label: expected [list $want], got [list $got]"}
    incr ::checks
}
proc names {} {
    lsort [concat [glob -nocomplain -tails -directory $::dir *] \
        [glob -nocomplain -tails -types hidden -directory $::dir *] [glob -nocomplain -tails -directory $::dir .mach*]]
}
# Runs one publication over `old`, with the plan made before it, and compares
# the error code, the calls, what has the name afterwards and every other name.
proc expect {label command code wanted content others} {
    set got [catch {uplevel 1 $command} message options]
    lassign [calls] made ::slept open
    if {$got} {set got [lindex [dict get $options -errorcode] 2]} else {set got ok}
    equal "$label: outcome ($message)" $got $code
    equal "$label: calls" [string trim $made] $wanted
    equal "$label: contents" [content $::dest] $content
    equal "$label: names" [names] [lsort [list dest {*}$others]]
    equal "$label: open handles" $open 0
}
proc again {} {
    put $::dest old
    put $::staged new
    calls
}

# The second role: end in the middle of a publication.
if {[llength $argv] > 1} {
    lassign $argv script path call nth flush
    die $call $nth
    ::machteld::PublishBytes $path [string repeat n 100000] {*}$flush
    exit 3
}

set checks 0
set script [lindex $argv 0]
set dir [file tempdir]
set dest [file join $dir dest]
set staged [file join $dir staged]
set bytes {::machteld::PublishBytes $dest new}
set file {::machteld::Publish $staged $dest}
try {
    again
    expect "bytes" $bytes ok {mark write basics unmark posix:1} new staged
    again
    expect "bytes -flush writes the new bytes before the rename" {::machteld::PublishBytes $dest new -flush} ok \
        {mark write basics flush unmark posix:1 flush} new staged
    again
    expect "file" $file ok {basics posix:1} new {}
    again
    expect "file -flush" {::machteld::Publish $staged $dest -flush} ok {basics flush posix:1 flush} new {}
    again
    expect "create only leaves an existing file" {::machteld::Publish $staged $dest -createonly} exists \
        {posix:1} old staged
    file delete $dest
    expect "create only" {::machteld::Publish $staged $dest -createonly} ok {posix:1} new {}
    file delete $dest
    expect "a first publication" $bytes ok {mark write unmark posix:1} new {}

    # A share or a FAT volume does not know the newer rename.
    foreach error {87 50 1} {
        again
        fault posix 9 $error
        expect "error $error selects the older rename" $file ok {basics posix:1 classic:1} new {}
        again
        fault posix 9 $error
        expect "error $error creates with the older rename" $bytes ok {mark write basics unmark posix:1 classic:1} new staged
    }
    again
    fault posix 9 87
    expect "the older rename also leaves an existing file" {::machteld::Publish $staged $dest -createonly} exists \
        {posix:1 classic:1} old staged

    # In use for a moment, and in use for good. 5 is what Windows says of a
    # file that is open on a server; this one may be replaced all the same.
    foreach error {32 5} {
        again
        fault posix 3 $error
        expect "error $error passes" $bytes ok \
            {mark write basics unmark posix:1 mark sleep unmark posix:1 mark sleep unmark posix:1 mark sleep unmark posix:1} \
            new staged
        equal "short waits" $slept 7
        again
        fault posix 99 $error
        expect "error $error stays" $file busy \
            [string trim "basics [string repeat {posix:1 sleep } 9]posix:1"] old staged
        equal "half a second in all" $slept 511
        again
        fault posix 99 $error
        expect "error $error stays, and the staging file goes" $bytes busy \
            [string trim "mark write basics unmark posix:1 mark [string repeat {sleep unmark posix:1 mark } 9]"] old staged
    }

    # Nothing has happened to the old file when one of these fails.
    again
    fault write 1 112
    expect "a full disk" $bytes oserror {mark write} old staged
    again
    fault basics 1 5
    expect "attributes refused" $bytes denied {mark write basics} old staged
    again
    fault flush 1 1117
    expect "the new bytes did not reach the disk" {::machteld::PublishBytes $dest new -flush} oserror \
        {mark write basics flush} old staged
    again
    fault flush 1 1117
    expect "the staged bytes did not reach the disk" {::machteld::Publish $staged $dest -flush} oserror \
        {basics flush} old staged
    again
    fault flush 1 1117 1
    expect "replaced, but the rename was not confirmed" {::machteld::PublishBytes $dest new -flush} unconfirmed \
        {mark write basics flush unmark posix:1 flush} new staged
    again
    fault encrypted 1 0
    expect "no clear text in the place of an encrypted file" $file badvalue {} old staged

    # The process ends. Windows closes its handles, and with the last one goes
    # a file that carries the delete mark.
    file delete $staged
    foreach {call nth flush contents} {mark 1 {} old  write 1 {} old  basics 1 {} old  flush 1 -flush old
                                       posix 1 {} new  flush 2 -flush new} {
        put $dest old
        set status [catch {exec [info nameofexecutable] $script $dest $call $nth $flush} message options]
        equal "the process ended after $call $nth" [lindex [dict get $options -errorcode] 2] 99
        if {$contents eq "new"} {set contents [string repeat n 100000]}
        equal "after $call $nth the file is whole" [content $dest] $contents
        equal "after $call $nth nothing is left" [names] dest
    }
} finally {file delete -force -- $dir}
puts "publication with faults: $checks checks passed"
