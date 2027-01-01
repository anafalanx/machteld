# What publish leaves behind when a Windows call fails, or when the process
# ends in the middle. test/fixtures/publish_driver.c runs this script.
#
#   fault CALL COUNT ERROR ?SKIP?   the next COUNT such calls fail
#   die CALL NTH                    the process ends right after the call
#   share BOOLEAN                   files tell of their rights as a server does
#   scanner BOOLEAN                 a scanner opens the next new file, or lets go
#   calls                           {calls made} milliseconds-slept handles-open
#
# The number after link, posix and classic is how many files were open then.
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
    set got [catch {uplevel 1 $command} ::message options]
    lassign [calls] made ::slept open
    if {$got} {set got [lindex [dict get $options -errorcode] 2]} else {set got ok}
    equal "$label: outcome ($::message)" $got $code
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
proc rights {path} {
    return [regsub -all {\s+} [string map [list [file nativename $path] {}] [exec icacls.exe [file nativename $path]]] { }]
}

# What the kernel answers to the link: an unknown request, one that is not
# supported, one that this device does not take, no access, and a file in use.
set unknown {0xc000000d 0xc00000bb 0xc0000010 0xc0000022}
set used 0xc0000043

# The second role: end in the middle of a publication.
if {[llength $argv] > 1} {
    lassign $argv script path call nth flush older
    if {$older ne {}} {fault link 1 [lindex $unknown 0]}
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
    expect "bytes" $bytes ok {look create write basics link:2 drop} new staged
    again
    expect "bytes -flush writes the new bytes before the switch" {::machteld::PublishBytes $dest new -flush} ok \
        {look create write flush basics link:2 drop flush} new staged
    again
    expect "file" $file ok {look basics posix:2} new {}
    again
    expect "file -flush" {::machteld::Publish $staged $dest -flush} ok {look flush basics posix:2 flush} new {}
    again
    expect "create only leaves an existing file" {::machteld::Publish $staged $dest -createonly} exists \
        {posix:1} old staged
    file delete $dest
    expect "create only" {::machteld::Publish $staged $dest -createonly} ok {posix:1} new {}
    file delete $dest
    expect "a first publication" $bytes ok {look create write link:1 drop} new {}

    # A virus scanner opens a new file as soon as it is there. It can keep it open
    # for longer than publish does, and no name but the published one may stay.
    foreach error [list {} [lindex $unknown 0]] {
        again
        if {$error ne {}} {fault link 1 $error}
        scanner 1
        eval $bytes
        equal "the folder while a scanner has the new file open, link fault <$error>" [names] {dest staged}
        equal "the file it scans, link fault <$error>" [content $dest] new
        scanner 0
        equal "the folder after it, link fault <$error>" [names] {dest staged}
    }

    # Without links a rename does it, which a share and a FAT volume know in its
    # older form only. That one is refused while this program has the old file open.
    foreach error $unknown {
        again
        fault link 1 $error
        expect "status $error selects the rename" $bytes ok \
            {look create write basics link:2 reopen unmark posix:2} new staged
    }
    foreach error {87 50 1} {
        again
        fault posix 9 $error
        expect "error $error selects the older rename" $file ok {look basics posix:2 classic:1} new {}
        again
        fault link 1 [lindex $unknown 0]
        fault posix 9 $error
        expect "error $error creates with the older rename" $bytes ok \
            {look create write basics link:2 reopen unmark posix:2 classic:1} new staged
    }
    again
    fault posix 9 87
    expect "the older rename also leaves an existing file" {::machteld::Publish $staged $dest -createonly} exists \
        {posix:1 classic:1} old staged

    # In use for a moment, and in use for good.
    again
    fault link 3 $used
    expect "a file in use for a moment" $bytes ok \
        {look create write basics link:2 sleep link:2 sleep link:2 sleep link:2 drop} new staged
    equal "short waits" $slept 7
    again
    fault link 99 $used
    expect "a file that stays in use" $bytes busy \
        [string trim "look create write basics [string repeat {link:2 sleep } 9]link:2"] old staged
    equal "half a second in all" $slept 511
    # 5 is what Windows says of a file that is open on a server, and of a program
    # that runs; this one may be replaced all the same.
    foreach error {32 5} {
        again
        fault link 1 [lindex $unknown 0]
        fault posix 3 $error
        expect "error $error passes" $bytes ok \
            {look create write basics link:2 reopen unmark posix:2 mark sleep unmark posix:2 mark sleep unmark posix:2 mark sleep unmark posix:2} \
            new staged
        equal "short waits after error $error" $slept 7
        again
        fault posix 99 $error
        expect "error $error stays" $file busy \
            [string trim "look basics [string repeat {posix:2 sleep } 9]posix:2"] old staged
        equal "half a second in all after error $error" $slept 511
        again
        fault link 1 [lindex $unknown 0]
        fault posix 99 $error
        expect "error $error stays, and the staging file goes" $bytes busy \
            [string trim "look create write basics link:2 reopen unmark posix:2 mark [string repeat {sleep unmark posix:2 mark } 9]"] old staged
    }

    # While another program replaces the file, Windows can refuse whoever looks,
    # and can even say that there is none. The second would cost the file its
    # rights and attributes: a new file without a predecessor gets the folder's.
    again
    fault look 1 5
    expect "a refusal that does not last" $bytes ok {look sleep look create write basics link:2 drop} new staged
    again
    fault look 99 5
    expect "a refusal that lasts" $bytes denied [string trim "[string repeat {look sleep } 5]look"] old staged
    again
    file attributes $dest -hidden 1
    fault look 1 2
    expect "a file that seems absent" $bytes ok {look create write link:1 sleep look basics link:2 drop} new staged
    equal "it keeps its attributes" [file attributes $dest -hidden] 1
    file attributes $dest -hidden 0
    again
    fault look 99 2
    expect "a name that is there and cannot be looked at" $bytes busy \
        [string trim "look create write [string repeat {link:1 sleep look } 9]link:1"] old staged

    # Rights of its own stay with the name, also where a server tells of them in
    # its own way. Who may not give them to the new file leaves the old one.
    foreach shared {0 1} {
        again
        exec icacls.exe [file nativename $dest] /inheritance:d /grant {*S-1-5-32-546:(R)}
        set before [rights $dest]
        share $shared
        expect "rights, share $shared" $bytes ok {look create write rights basics link:2 drop} new staged
        equal "the file keeps its rights, share $shared" [rights $dest] $before
        fault rights 1 5
        expect "rights that cannot be given, share $shared" {::machteld::PublishBytes $dest newer} denied \
            {look create write rights} new staged
        equal "the message says so, share $shared" \
            [string match "cannot give the new file the access rights and attributes of \"$dest\": *" $message] 1
        share 0
        exec icacls.exe [file nativename $dest] /reset
    }

    # Nothing has happened to the old file when one of these fails.
    again
    fault create 1 5
    expect "a folder that takes no new file" $bytes denied {look create} old staged
    again
    fault write 1 112
    expect "a full disk" $bytes oserror {look create write} old staged
    again
    fault basics 1 5
    expect "attributes refused" $bytes denied {look create write basics} old staged
    again
    fault flush 1 1117
    expect "the new bytes did not reach the disk" {::machteld::PublishBytes $dest new -flush} oserror \
        {look create write flush} old staged
    again
    fault flush 1 1117
    expect "the staged bytes did not reach the disk" {::machteld::Publish $staged $dest -flush} oserror \
        {look flush} old staged
    again
    fault flush 1 1117 1
    expect "replaced, but the switch was not confirmed" {::machteld::PublishBytes $dest new -flush} unconfirmed \
        {look create write flush basics link:2 drop flush} new staged
    again
    fault link 1 [lindex $unknown 0]
    fault reopen 1 1450
    expect "no second handle" $bytes oserror {look create write basics link:2 reopen} old staged
    again
    fault encrypted 1 0
    expect "no clear text in the place of an encrypted file" $file badvalue look old staged
    again
    fault look 1 2
    fault encrypted 1 0
    expect "nor of one that seemed absent" $bytes oserror {look create write link:1 sleep look} old staged

    # The process ends. Windows closes its handles, and with them goes every name
    # but the one that was published. With the rename there is one instant in
    # which that does not hold: the mark is off and the new name not yet given.
    file delete $staged
    foreach {call nth flush older contents} {
        create 1 {} {} old  write 1 {} {} old  basics 1 {} {} old  flush 1 -flush {} old
        link 1 {} {} new  drop 1 {} {} new  flush 2 -flush {} new
        create 1 {} older old  write 1 {} older old  reopen 1 {} older old  unmark 1 {} older old
        posix 1 {} older new  flush 2 -flush older new
    } {
        put $dest old
        set label "$call $nth"
        if {$older ne {}} {append label " without links"}
        set status [catch {exec [info nameofexecutable] $script $dest $call $nth $flush $older} message options]
        equal "the process ended after $label" [lindex [dict get $options -errorcode] 2] 99
        if {$contents eq "new"} {set contents [string repeat n 100000]}
        equal "after $label the file is whole" [content $dest] $contents
        if {$call eq "unmark"} {
            foreach name [names] {if {[string match .machteld-save-*.tmp $name]} {file delete [file join $dir $name]}}
        }
        equal "after $label nothing else is left" [names] dest
    }
} finally {file delete -force -- $dir}
puts "publication with faults: $checks checks passed"
