package require machteld

# test/replace_running_test.tcl -- a machteld.exe that runs can be renamed and
# replaced, on a local disk and on a share, and goes on with its own libraries,
# packages and manual. The share is this PC's own administrative one. Without
# it only the local half runs, and the last line says so.

proc check {label condition {detail ""}} {
    if {!$condition} {error "FAIL $label $detail"}
    puts "ok   $label"
}
proc answer {channel} {
    if {[gets $channel line] < 0} {error "the running copy ended too early"}
    return $line
}

set work [file normalize [file tempdir]]
set share "//localhost/[string index $work 0]$[string range $work 2 end]"
set skipped {}
try {
    set program [file join $work program.tcl]
    set f [open $program w]
    puts $f {package require machteld
fconfigure stdout -translation lf -encoding utf-8 -buffering line
puts [info nameofexecutable]
gets stdin
puts [list [package require http] [clock format 0 -gmt 1 -format %A -locale nl] \
    [dict get [docs get machteld/command/app] id] [package require tcltest] [hash sum sha256 [docs get tcl/command/clock -all 1]]]
exit 0}
    close $f
    foreach {place folder} [list "a local disk" $work "a share" $share] {
        if {$folder eq $share && ![file isdirectory $share]} {
            lappend skipped "replacing a copy on a share: $share cannot be opened"
            continue
        }
        set name [expr {$folder eq $share ? "shared.exe" : "local.exe"}]
        file copy -- [info nameofexecutable] [file join $work $name]
        set child [child start -timeout 60s -channels -- [file join $folder $name] $program]
        try {
            set channels [child info $child]
            set in [dict get $channels stdin]
            set out [dict get $channels stdout]
            fconfigure $out -encoding utf-8 -translation lf
            check "the copy runs from $place" [expr {[answer $out] eq [file join $folder $name]}]
            # What an administrator does where the file lies.
            file rename [file join $work $name] [file join $work old-$name]
            set f [open [file join $work $name] w]
            puts $f "the next version"
            close $f
            check "the file of a copy that runs from $place can be renamed and replaced" \
                [expr {[file size [file join $work $name]] < 100 && [file size [file join $work old-$name]] > 1000000}]
            if {$folder eq $share} {
                file delete [file join $work old-$name]
                check "the renamed file on a share can be deleted at once" [expr {![file exists [file join $work old-$name]]}]
            }
            puts $in go
            flush $in
            set expected [list [package require http] donderdag machteld/command/app [package require tcltest] \
                [hash sum sha256 [docs get tcl/command/clock -all 1]]]
            set found [answer $out]
            check "the copy from $place still loads its packages, libraries and manual" [expr {$found eq $expected}] $found
            check "the copy from $place ends as usual" [expr {[dict get [child wait $child -timeout 30s] exit] == 0}]
        } finally {child close $child}
    }
} finally {
    # Windows lets go of an image a moment after its process has ended.
    for {set i 0} {$i < 100 && [catch {file delete -force -- $work}]} {incr i} {after 50}
}
foreach reason $skipped {puts "SKIP $reason"}
puts "ALL REPLACEMENT CHECKS PASSED[expr {[llength $skipped] ? " ([llength $skipped] skipped)" : ""}]"
exit
