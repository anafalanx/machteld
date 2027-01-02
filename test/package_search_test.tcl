package require machteld

# test/package_search_test.tcl -- packages, modules, script libraries and
# encodings come from the executable alone: in the main interpreter, in those
# of `interp create`, in safe ones and in the process `app launch` starts, for
# a script, an archive and a wrapped program. The environment and the folders
# around the executable have no say. Folders that a program adds itself do.
#
# A decoy stands in every place where Tcl has ever looked. One that Tcl
# evaluates writes its own path into a file, so a failure names the place.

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
    try {return [read $f]} finally {close $f}
}

set work [file tempdir]
set marks [file join $work evaluated.txt]
# Deep enough for the grandparents that Tcl has searched as well.
set top [file join $work one two three]
set bin [file join $top bin]
set exe [file join $bin machteld.exe]
set patch [info patchlevel]

# A file that tells when Tcl evaluates it, and then does what `more` says.
proc decoy {path {more ""}} {
    writeText $path [join [list \
        "set decoyFile \[open [list $::marks] a\]" \
        "puts \$decoyFile [list [string range $path [string length $::work/] end]]" \
        {close $decoyFile; unset decoyFile} $more] \n]
}
proc plantPackages {directory} {
    decoy [file join $directory pkgIndex.tcl] {package ifneeded decoypackage 1.0 {package provide decoypackage 1.0}}
    decoy [file join $directory inner pkgIndex.tcl] {package ifneeded http 2.99 {package provide http 2.99}}
    writeText [file join $directory tclIndex] "# Tcl autoload index file, version 2.0\nset auto_index(decoycommand) {source [list [file join $directory command.tcl]]}"
    decoy [file join $directory command.tcl] {proc decoycommand {} {return decoy}}
}
proc plantModules {directory} {
    foreach module {msgcat-1.99 http-2.99 decoymodule-1.0} {
        decoy [file join $directory $module.tm] "package provide [split $module -]"
    }
}
proc plantLibrary {directory} {
    foreach name {init.tcl tk.tcl tm.tcl auto.tcl clock.tcl} {decoy [file join $directory $name]}
    plantPackages $directory
    writeText [file join $directory encoding decoy.enc] "# Encoding file: decoy, single-byte\nS\n003F 0 0"
}

set libraries [list [file join $top lib tcl9.0] [file join $top lib tk9.0] [file join $top library] \
    [file join $work one two lib tcl9.0] [file join $work one two library] \
    [file join $work one two tcl9.0 library] [file join $work one two tcl$patch library] \
    [file join $work one tcl$patch library] \
    [file join $work environment tcl8.6] [file join $work environment tcl9.0] [file join $work environment tk]]
set home [file join $work home]
set here [file join $work {working folder}]
set environment [dict create \
    TCL_LIBRARY [file nativename [file join $work environment tcl8.6]] \
    TK_LIBRARY [file nativename [file join $work environment tk]] \
    TCLLIBPATH [list [file join $work environment packages] [file join $work environment {more packages}]] \
    TCL9.0_TM_PATH "[file join $work environment modules];[file join $work environment modules inner]" \
    TCL9_0_TM_PATH [file nativename [file join $work environment modules9]] \
    HOME $home USERPROFILE [file nativename $home]]

# What a program sees: the search paths, and what searches find.
set probe {
    foreach missing {decoypackage decoymodule nosuchpackage} {
        if {![catch {package require $missing}]} {error "$missing was found"}
    }
    foreach missing {decoycommand nosuchcommand} {
        if {![catch {$missing}]} {error "$missing was found"}
    }
    set day [clock format 0 -gmt 1 -format %A -locale nl]
    dict create day $day http [package require http] msgcat [package require msgcat] \
        packages $::auto_path modules [::tcl::tm::path list] encodings [encoding dirs] \
        decoyEncoding [expr {"decoy" in [encoding names]}] library $::tcl_library tk $::tk_library
}
set program [string map [list @@PROBE@@ [list $probe]] {package require machteld
set probe @@PROBE@@
fconfigure stdout -encoding utf-8 -translation lf
if {$argv eq "again"} {
    puts [dict create again [eval $probe]]
    exit
}
set seen [dict create main [eval $probe]]
set child [interp create]
dict set seen child [interp eval $child $probe]
dict set seen grandchild [interp eval $child [list interp eval [interp eval $child {interp create}] $probe]]
auto_reset
dict set seen {after auto_reset} [eval $probe]
# A safe interpreter gets its folders from its master.
set safe [::safe::interpCreate]
foreach name {decoypackage decoymodule} {
    if {![catch {interp eval $safe [list package require $name]}]} {error "$name was found in a safe interpreter"}
}
if {[interp eval $safe {package require http}] eq "2.99"} {error "a safe interpreter loaded a decoy"}
# Tk loads its library into each interpreter on its own. No window appears:
# the root window is withdrawn before any event is handled.
package require Tk
wm withdraw .
load {} Tk $child
interp eval $child {wm withdraw .}
dict set seen tk [list $tk_library [interp eval $child {set tk_library}]]
set again [run -timeout 60s -- {*}[app launch] again]
if {[dict get $again exit] != 0} {error [encoding convertfrom -profile replace utf-8 [dict get $again err]]}
puts [dict merge $seen [encoding convertfrom -profile strict utf-8 [dict get $again out]]]
exit
}]

proc embedded {paths} {
    foreach path $paths {
        if {![string match //zipfs:/app/* $path/]} {return 0}
    }
    expr {[llength $paths] > 0}
}
proc verify {label command} {
    file delete $::marks
    set result [run -timeout 90s -dir $::here -env $::environment -- {*}$command]
    set out [encoding convertfrom -profile replace utf-8 [dict get $result out]]
    check "$label evaluates no decoy" [expr {[readText $::marks] eq ""}] [readText $::marks]
    check "$label runs to its end among the decoys" [expr {[dict get $result exit] == 0}] \
        $out[encoding convertfrom -profile replace utf-8 [dict get $result err]]
    dict for {interpreter facts} [dict remove $out tk] {
        check "$label, $interpreter: libraries, packages, modules and encodings are embedded" [expr {
            [embedded [dict get $facts packages]] && [embedded [dict get $facts modules]] &&
            [embedded [dict get $facts encodings]] && ![dict get $facts decoyEncoding] &&
            [embedded [list [dict get $facts library] [dict get $facts tk]]]}] $facts
        check "$label, $interpreter: a locale and a module of the executable load" [expr {
            [dict get $facts day] eq "donderdag" && [dict get $facts http] ne "2.99" &&
            [dict get $facts msgcat] ne "1.99"}] $facts
    }
    check "$label: Tk's library is embedded in both interpreters" [embedded [dict get $out tk]] [dict get $out tk]
}

try {
    file mkdir $bin $here $home
    file copy -- [info nameofexecutable] $exe
    foreach directory $libraries {plantLibrary $directory}
    foreach directory [list $bin $here $home [file join $top lib] [file join $work one two lib] \
            [file join $work environment packages] [file join $work environment {more packages}]] {
        plantPackages $directory
        foreach name {init.tcl .tclshrc tclshrc.tcl wishrc.tcl} {decoy [file join $directory $name]}
    }
    foreach directory [list $bin $here [file join $top lib tcl9 9.0] [file join $top lib tcl9 site-tcl] \
            [file join $work environment modules] [file join $work environment modules9]] {
        plantModules $directory
    }

    set script [file join $work program.tcl]
    writeText $script $program
    verify "a script" [list $exe $script]

    set archive [file join $work program.machteld]
    foreach {verb output} [list pack $archive wrap [file join $bin program.exe]] {
        set made [run -timeout 5m -dir $here -env $environment -- $exe $verb $script -o $output]
        check "$verb makes the program among the decoys" [expr {[dict get $made exit] == 0 && [file isfile $output]}] \
            [encoding convertfrom -profile replace utf-8 [dict get $made err]]
    }
    check "pack and wrap evaluate no decoy" [expr {[readText $marks] eq ""}] [readText $marks]
    verify "an archive" [list $exe $archive]
    verify "a wrapped program" [list [file join $bin program.exe]]

    # The program's own folders, in both kinds of interpreter.
    set own [file join $work own]
    writeText [file join $own packages pkgIndex.tcl] {package ifneeded ownpackage 1.0 {package provide ownpackage 1.0}}
    writeText [file join $own modules ownmodule-2.0.tm] {package provide ownmodule 2.0}
    writeText $script {package require machteld
foreach interpreter [list {} [interp create]] {
    puts [interp eval $interpreter [list apply {{own} {
        lappend ::auto_path [file join $own packages]
        ::tcl::tm::path add [file join $own modules]
        list [package require ownpackage] [package require ownmodule] [package require msgcat]
    }} [lindex $argv 0]]]
}}
    file delete $marks
    set result [run -timeout 60s -dir $here -env $environment -- $exe $script $own]
    set lines [split [string trim [encoding convertfrom utf-8 [dict get $result out]]] \n]
    check "a program's own package and module folders work beside the embedded ones" [expr {
        [llength $lines] == 2 && [string match {1.0 2.0 1.7.*} [lindex $lines 0]] &&
        [string match {1.0 2.0 1.7.*} [lindex $lines 1]]}] $result
    check "adding folders brings back none that the environment names" [expr {[readText $marks] eq ""}] [readText $marks]

    # Tcl's own two Windows packages are part of the executable.
    foreach interpreter [list {} [interp create]] {
        foreach {package command} {registry registry dde dde} {
            set version [interp eval $interpreter [list package require $package]]
            check "package require $package loads $version [expr {$interpreter eq {} ? {} : {in a child interpreter}}]" \
                [expr {$version ne "" && [interp eval $interpreter [list info commands $command]] eq $command}]
        }
    }
    check "registry reads a value" [expr {
        [registry get {HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion} CurrentBuildNumber] >= 26100}]
} finally {
    file delete -force -- $work
}
puts "ALL PACKAGE SEARCH CHECKS PASSED"
exit
