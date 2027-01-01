package require machteld

# Run on the candidate executable. The --tk lane needs an interactive desktop.
# All applications and malformed archives are built inside a fresh temp folder.
proc check {label pass} {
    if {!$pass} { error "FAIL $label" }
    puts "ok   $label"
}
proc writeBytes {path bytes} {
    file mkdir [file dirname $path]
    set f [open $path wb]
    try { puts -nonewline $f $bytes } finally { close $f }
}
proc writeScript {path script} { writeBytes $path [encoding convertto utf-8 $script] }
proc host {directory exitCode args} {
    set r [run -dir $directory -timeout 30s -- [info nameofexecutable] {*}$args]
    set out [encoding convertfrom -profile strict utf-8 [dict get $r out]]
    set err [encoding convertfrom -profile replace utf-8 [dict get $r err]]
    set status [dict get $r status]
    set code [dict get $r exit]
    if {$status ni {ok error} || ($exitCode eq "failure" ? $code == 0 : $code != $exitCode)} {
        error "command [list {*}$args] returned $status (exit $code), expected $exitCode\n$out\n$err"
    }
    return [string trimright $out "\r\n"]
}
proc samePath {actual expected} {
    set left [canon $actual]
    set right [canon $expected]
    expr {[dict get $left volume] eq [dict get $right volume] && [dict get $left file] eq [dict get $right file]}
}

proc tkArchive {work} {
    set program [file join $work view.tcl]
    writeScript $program {package require machteld
package require Tk
label .sample -text "archive window"
pack .sample
after idle {
    puts [winfo manager .sample]
    destroy .
}
}
    host $work 0 pack view.tcl -o widget.machteld
    file delete $program
    set result [host $work 0 widget.machteld]
    check "an archived Tk app enters its event loop and uses the Tk pack geometry manager" \
        [expr {$result eq "pack"}]
}

proc consoleArchives {work} {
    set source [file join $work {source tree}]
    set caller [file join $work {caller dir}]
    set moved [file join $caller {release files}]
    file mkdir $moved
    set standalone [file join $source {résumé tool.tcl}]
    set arguments [list --help {} {two words} {a"b} "trailing slash\\" {[$5];} 世界]
    set program {package require machteld
puts [list $argc $argv $argv0 [info script] [pwd]]
if {$argv eq {finish}} {exit 37}
}
    set utf8 [encoding convertto utf-8 [string map [list \n \r\n] $program]]
    writeBytes $standalone [binary format a*a* [binary decode hex efbbbf] $utf8]
    lassign [host $caller 0 $standalone {*}$arguments] argc words argv0 script cwd
    check "a BOM/CRLF Tcl file retains arguments and its startup context" [expr {
        $argc == [llength $arguments] && $words eq $arguments && [samePath $argv0 $standalone] &&
        [samePath $script $standalone] && [samePath $cwd $caller]}]

    set zip [file join $work app.machteld]
    host $caller 0 pack $standalone -o $zip
    set f [open $zip rb]
    try { set magic [binary encode hex [read $f 4]] } finally { close $f }
    set mount [zipfs mount $zip inspect-[pid]]
    try {
        check "single-file archive contains the entry and its integrity inventory" \
            [expr {$magic eq "504b0304" && [lsort [glob -tails -directory $mount *]] eq {machteld-inventory.dict main.tcl}}]
    } finally { zipfs unmount $mount }
    file delete $standalone
    set relative [file join {release files} {réunion.MACHTELD}]
    file rename $zip [set archive [file join $caller $relative]]
    lassign [host $caller 0 $relative {*}$arguments] argc words argv0 script cwd
    check "relocated uppercase archive receives exact arguments, physical argv0, mounted script and caller cwd" [expr {
        $argc == [llength $arguments] && $words eq $arguments && [file pathtype $argv0] eq "absolute" &&
        [samePath $argv0 $archive] && [string match {//zipfs:/*/main.tcl} $script] && [samePath $cwd $caller]}]
    host $caller 37 $relative finish
    puts "ok   archive preserves an explicit exit status"

    set bytes [binary decode hex 00ff100d0a00e59bbd]
    writeBytes [file join $source assets {catalogue data.bin}] $bytes
    set alternate [file join $work alternate]
    foreach name {007 7} {
        writeScript [file join $alternate $name] "package require machteld\nputs $name\n"
    }
    set plan [::machteld::wrap $alternate --entry 007 --plan -o [file join $work alternate.exe]]
    check "a numeric-looking entry selects its exact filename" [expr {[dict get $plan entry] eq "app/007"}]
    set numericNames {007 7 1.50 003/item}
    foreach name $numericNames { writeBytes [file join $source $name] $name }
    writeScript [file join $source lib demo pkgIndex.tcl] {
package ifneeded catalogue 1 [list source [file join $dir catalogue.tcl]]
}
    writeScript [file join $source lib demo catalogue.tcl] {
proc catalogueTitle {} {return "Répertoire"}
package provide catalogue 1
}
    writeScript [file join $source main.tcl] {package require machteld
set root [file dirname [info script]]
lappend auto_path [file join $root lib]
package require catalogue 1
set path [file join $root assets {catalogue data.bin}]
set f [open $path rb]
try {set bytes [read $f]} finally {close $f}
set refused [catch {set f [open $path wb]}]
if {!$refused} {puts -nonewline $f altered; close $f}
puts [list [catalogueTitle] [binary encode hex $bytes] $refused]
}
    host $caller 0 pack $source -o $archive
    file delete -force $source
    host $caller 0 --check $archive
    set mount [zipfs mount $archive names-[pid]]
    try {
        foreach name $numericNames {
            set path [file join $mount $name]
            check "archive preserves the name and contents of $name" [expr {
                [file isfile $path] && [hash file sha256 $path] eq [hash sum sha256 $name]}]
        }
    } finally { zipfs unmount $mount }
    set digest [hash file sha256 $archive]
    set result [host $caller 0 $relative]
    check "directory archive loads its own package and reads its binary asset after source removal" \
        [expr {[lrange $result 0 1] eq [list Répertoire [binary encode hex $bytes]]}]
    check "writing to an existing archive asset is refused and leaves the distributed bytes intact" \
        [expr {[lindex $result 2] eq "1" && [hash file sha256 $archive] eq $digest}]

    # Untrusted contents are never evaluated by pack. If a refused input runs
    # at startup, its marker is left in the caller's working directory.
    set marker [file join $caller unexpected-execution]
    writeScript [file join $source note.tcl] {close [open unexpected-execution w]}
    host $caller failure pack $source -o $archive
    check "packing a directory without main.tcl preserves an existing output" \
        [expr {[hash file sha256 $archive] eq $digest}]
    file rename [file join $source note.tcl] [file join $source main.tcl]
    host $caller failure pack $source -o $archive
    host $caller failure [file join $source main.tcl]
    check "a missing opt-in prevents both direct execution and replacement of an archive" \
        [expr {![file exists $marker] && [hash file sha256 $archive] eq $digest}]
    set bad [file join $work invalid.machteld]
    zipfs mkzip $bad $source $source
    host $caller failure $bad
    check "a valid ZIP with a non-opted-in main.tcl is rejected before entry" [expr {![file exists $marker]}]
    file delete $bad
    file rename [file join $source main.tcl] [file join $source other.tcl]
    zipfs mkzip $bad $source $source
    host $caller failure $bad
    check "a valid ZIP without main.tcl is rejected" [expr {![file exists $marker]}]
    writeScript $bad "package require machteld\nclose \[open unexpected-execution w\]\n"
    host $caller failure $bad
    check "a malformed archive never falls back to evaluating its bytes as Tcl" [expr {![file exists $marker]}]

    set entry [file join $source main.tcl]
    set prefix [encoding convertto utf-8 "package require machteld\nclose \[open unexpected-execution w\]\n#"]
    writeBytes $entry [binary format a*a* $prefix [binary decode hex ff]]
    host $caller failure pack $source -o $archive
    file delete $bad
    zipfs lmkzip $bad [list $entry main.tcl]
    host $caller failure $bad
    check "invalid UTF-8 after an opt-in prevents publication and evaluation" \
        [expr {![file exists $marker] && [hash file sha256 $archive] eq $digest}]

    writeScript [file join $source main.tcl] "package require machteld\n"
    set held [open $archive rb]
    try {
        host $caller failure pack $source -o $archive
    } finally { close $held }
    check "a failed final replacement leaves the complete previous archive intact" \
        [expr {[hash file sha256 $archive] eq $digest}]
    set nested [file join $source saved.machteld]
    host $caller failure pack $source -o $nested
    check "pack refuses an output inside its own input tree" [expr {![file exists $nested]}]
}

# The same files make the same bytes, whatever the clock, the files' own times,
# the time zone and the folder they lie in.
proc sameBytes {work} {
    set made {}
    foreach {folder time zone} {first 1000000000 UTC0 {second place} 1786000000 PST8PDT} {
        set source [file join $work $folder]
        writeScript [file join $source main.tcl] "package require machteld\nputs \[clock format \[file mtime \[info script\]\]]\n"
        writeBytes [file join $source assets {data één.bin}] [binary format H* [string repeat 00ff10 500]]
        writeScript [file join $source app.dict] {schema 1 entry main.tcl files {main.tcl {assets/data één.bin}}}
        foreach path [list [file join $source main.tcl] [file join $source assets {data één.bin}] [file join $source app.dict]] {
            file mtime $path $time
            incr time 86400
        }
        foreach {form input} [list script [file join $source main.tcl] project [file join $source app.dict] folder $source] {
            set output [file join $work $folder-$form.machteld]
            set r [run -timeout 30s -env [list TZ $zone] -- [info nameofexecutable] pack $input -o $output]
            if {[dict get $r exit] != 0} {error "pack failed: $r"}
            dict lappend made $form [hash file sha256 $output]
        }
        # A DOS time has steps of two seconds.
        after 2100
    }
    dict for {form digests} $made {
        check "packing the same $form at another time, zone and place gives the same bytes" \
            [expr {[lindex $digests 0] eq [lindex $digests 1]}]
    }
    set mount [zipfs mount [file join $work first-folder.machteld] times-[pid]]
    try {
        check "every member carries the one time of packed files" [expr {
            [lsort -unique [lmap name {main.tcl machteld-inventory.dict assets/data\ één.bin} {
                clock format [file mtime [file join $mount $name]] -format %Y-%m-%dT%H:%M:%S}]] eq "2000-01-01T12:00:00"}]
    } finally {zipfs unmount $mount}
}

proc projectArchives {work} {
    set project [file join $work project]
    set moved [file join $work release]
    file mkdir $project $moved
    set body {package require machteld
close [open entered w]
set f [open [file join [file dirname [info script]] {résumé.bin}] rb]
try { puts [binary encode hex [read $f]] } finally { close $f }
}
    writeScript [file join $project ui launch.tcl] $body
    writeBytes [file join $project ui résumé.bin] [binary decode hex ff0017]
    writeScript [file join $project private.txt] "excluded\n"
    writeScript [file join $project app.dict] [dict create schema 1 entry ui/launch.tcl files {ui/launch.tcl ui/résumé.bin}]
    host $project 0 pack app.dict -o app.machteld
    set archive [file join $moved app.machteld]
    file rename [file join $project app.machteld] $archive
    check "a manifest entry can read its selected sibling after relocation" \
        [expr {[host $moved 0 $archive] eq "ff0017" && [file exists [file join $moved entered]]}]
    file delete [file join $moved entered]
    set mount [zipfs mount $archive selected-[pid]]
    set metadata [file join $project manifest-copy]
    try {
        check "the archive excludes the build manifest and unselected data" \
            [expr {![file exists [file join $mount app.dict]] && ![file exists [file join $mount private.txt]]}]
        file copy [file join $mount machteld-inventory.dict] $metadata
    } finally { zipfs unmount $mount }
    set entry [file join $project ui launch.tcl]
    set asset [file join $project ui résumé.bin]
    set counts [list $entry ui/launch.tcl $asset ui/résumé.bin $metadata machteld-inventory.dict]
    foreach mode {extra missing altered legacy} {
        set entries $counts
        switch $mode {
            extra { lappend entries [file join $project private.txt] extra.txt }
            missing { set entries [lreplace $entries 2 3] }
            altered { writeBytes $asset [binary decode hex f00017] }
            legacy { set entries [list $entry main.tcl] }
        }
        set changed [file join $moved $mode.machteld]
        zipfs lmkzip $changed $entries
        host $moved failure $changed
        check "$mode archive is rejected before application code runs" \
            [expr {![file exists [file join $moved entered]]}]
    }
}

set work [file tempdir]
try {
    switch -- $argv {
        {} { consoleArchives $work; sameBytes [file join $work same]; projectArchives $work }
        --tk { tkArchive $work }
        default { error "usage: archive_test.tcl ?--tk?" }
    }
} finally { file delete -force $work }
puts "ALL ARCHIVE CHECKS PASSED"
