package require machteld 0.21

# test/version_resource_test.tcl -- every host carries exact VERSIONINFO derived
# from the one canonical version, names its publisher, has the icon that
# tools/draw-icon.tcl draws, and carries no path of the machine that built it.
# Windows reads its manifest as meant.
#
#     machteld.exe test/version_resource_test.tcl RUNTIME ?--cache DIR?
#
# Read RT_MANIFEST and RT_VERSION directly from the runtime PE image.

source -encoding utf-8 [file join [file dirname [file normalize [info script]]] pe_resources.tcl]

namespace eval ::vr {
    namespace path {::machteld ::pe}
    variable root [file dirname [file dirname [file normalize [info script]]]]
    variable failures 0
}

proc ::vr::check {name condition {detail ""}} {
    variable failures
    if {$condition} {
        puts "ok   $name"
    } else {
        incr failures
        puts "FAIL $name $detail"
    }
}

proc ::vr::checkResource {label path description internalName originalFilename version numeric} {
    if {![file isfile $path]} {
        check "$label exists" 0 $path
        return
    }
    # Not checked: whether the file is marked FILE_ATTRIBUTE_TEMPORARY. Neither
    # Tcl nor the runtime can read that attribute (commentary.md, its entry of
    # 2026-10-28 on porting the runtime's tests).
    set data [bytes $path]
    set manifest [resource $data 24 1]
    variable root
    set peHeader [::pe::u32 $data 0x3c]
    check "$label keeps the Windows console subsystem" \
        [expr {[::pe::u16 $data [expr {$peHeader + 24 + 68}]] == 3}]
    check "$label embeds the authored detached-console manifest" \
        [expr {$manifest eq [bytes [file join $root src machteld.manifest]] &&
            [string match {*consoleAllocationPolicy*2024/WindowsSettings">detached</consoleAllocationPolicy>*} $manifest]}]
    if {[catch {parse [resource $data 16]} info]} {
        check "$label carries a VERSIONINFO resource" 0 $info
        return
    }
    check "$label string versions are exact" \
        [expr {[field $info FileVersion] eq $version && [field $info ProductVersion] eq $version}] \
        "file={[field $info FileVersion]} product={[field $info ProductVersion]}"
    set actual [numbers $info]
    check "$label numeric versions are padded deterministically" \
        [expr {$actual eq [concat $numeric $numeric]}] "file and product=$actual"
    check "$label publisher identity is present" \
        [expr {[field $info CompanyName] eq "Vincent Vercauteren" &&
               [field $info LegalCopyright] eq "Copyright 2026 Vincent Vercauteren" &&
               [field $info ProductName] eq "Machteld"}] \
        "company={[field $info CompanyName]} copyright={[field $info LegalCopyright]} product={[field $info ProductName]}"
    check "$label custom author identity is present" \
        [expr {[field $info Author] eq "Vincent Vercauteren"}] "author={[field $info Author]}"
    check "$label host identity is present" \
        [expr {[field $info FileDescription] eq $description && [field $info InternalName] eq $internalName &&
               [field $info OriginalFilename] eq $originalFilename}] \
        "description={[field $info FileDescription]} internal={[field $info InternalName]} original={[field $info OriginalFilename]}"
    # VS_FF_DEBUG, PRERELEASE, PATCHED, PRIVATEBUILD, SPECIALBUILD.
    check "$label carries no debug, prerelease or private-build flag" \
        [expr {([dict get $info flags] & [dict get $info flagsMask] & 0x2f) == 0}] "flags=[dict get $info flags]"
}

# The icon's directory as an executable holds it: the entry of each image, with
# the number of a resource in place of the offset in the file.
proc ::vr::checkIcon {label data icon} {
    set group [resource $data 14]
    set count [u16 $icon 4]
    set same [expr {[llength [names $data 14]] == 1 && [string equal -nocase [lindex [names $data 14] 0] tk] &&
        [string range $group 0 5] eq [string range $icon 0 5] && [llength [names $data 3]] == $count}]
    for {set i 0} {$same && $i < $count} {incr i} {
        set entry [expr {6 + 16 * $i}]
        set placed [expr {6 + 14 * $i}]
        set from [u32 $icon [expr {$entry + 12}]]
        set same [expr {[string range $group $placed [expr {$placed + 11}]] eq [string range $icon $entry [expr {$entry + 11}]] &&
            [resource $data 3 [u16 $group [expr {$placed + 12}]]] eq
                [string range $icon $from [expr {$from + [u32 $icon [expr {$entry + 8}]] - 1}]]}]
    }
    check "$label has every size of the tracked icon, under the name that Tk uses" $same
}

proc ::vr::checkIcons {runtime cache} {
    variable root
    set icon [bytes [file join $root src machteld.ico]]
    set drawn [file tempfile path]
    close $drawn
    try {
        run -timeout 1m -- [file join $cache prefix bin tclsh90s.exe] [file join $root tools draw-icon.tcl] $path
        check "the tracked icon is what tools/draw-icon.tcl draws" [expr {[bytes $path] eq $icon}]
    } finally {file delete $path}
    checkIcon "full executable" [bytes $runtime] $icon
    zipfs mount $runtime iconCheck
    try {checkIcon "template of wrapped programs" [bytes //zipfs:/iconCheck/basekit/app.exe] $icon} finally {zipfs unmount iconCheck}
}

# Windows ignores what it does not understand in a manifest. So a process of the
# host tells what Windows made of it: 1 is awareness of the system's scaling.
proc ::vr::checkManifestEffect {runtime} {
    set script [file tempfile path .tcl]
    puts $script {package require machteld
package require cffi
package require registry
cffi::Wrapper create user user32.dll
cffi::Wrapper create kernel kernel32.dll
cffi::Wrapper create native ntdll.dll
cffi::Wrapper create controls comctl32.dll
user function GetThreadDpiAwarenessContext {pointer unsafe nullok} {}
user function GetAwarenessFromDpiAwarenessContext int {context {pointer unsafe nullok}}
kernel function GetModuleHandleW {pointer unsafe} {name winstring}
kernel function GetModuleFileNameW uint {module {pointer unsafe} path {winchars[size] out} size uint}
native function RtlAreLongPathsEnabled uchar {}
GetModuleFileNameW [GetModuleHandleW comctl32.dll] path 2000
set allowed 0
catch {set allowed [registry get {HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Control\FileSystem} LongPathsEnabled]}
puts [list [GetAwarenessFromDpiAwarenessContext [GetThreadDpiAwarenessContext]] $path [RtlAreLongPathsEnabled] $allowed]}
    close $script
    try {
        set result [run -timeout 1m -- $runtime $path]
        set told [encoding convertfrom -profile replace utf-8 [dict get $result out][dict get $result err]]
    } finally {file delete $path}
    lassign [expr {[dict get $result exit] == 0 ? $told : ""}] awareness controls long allowed
    check "the host draws for the scaling of the system" [expr {$awareness eq "1"}] $told
    check "the host uses version 6 of the Windows controls" \
        [string match -nocase {*common-controls_6595b64144ccf1df_6.*} $controls] $told
    check "the host takes long paths where Windows allows them" [expr {$long ne "" && $long eq $allowed}] $told
}

proc ::vr::embeddedBuildPaths {path cache} {
    variable root
    set needles {}
    foreach dir [list $root $cache] {
        if {$dir eq ""} {
            continue
        }
        set native [string trimright [file nativename [file normalize $dir]] \\]
        lappend needles $native [string map {\\ /} $native]
    }
    lappend needles /.cache/ \\.cache\\
    set channel [open $path rb]
    set bytes [read $channel]
    close $channel
    set views [list [string tolower [encoding convertfrom iso8859-1 $bytes]] \
        [string tolower [encoding convertfrom -profile replace utf-16le $bytes]] \
        [string tolower [encoding convertfrom -profile replace utf-16le [string range $bytes 1 end]]]]
    set found {}
    foreach needle $needles {
        foreach view $views {
            if {[string first [string tolower $needle] $view] >= 0} {
                lappend found $needle
                break
            }
        }
    }
    lsort -unique $found
}

proc ::vr::main {argv} {
    variable root
    variable failures
    set runtime ""
    set cache ""
    while {[llength $argv]} {
        set argv [lassign $argv word]
        switch -- $word {
            --cache {set argv [lassign $argv cache]}
            default {set runtime [file normalize $word]}
        }
    }
    set header [open [file join $root src machteld.h] r]
    set text [read $header]
    close $header
    # The version is one natural number. Windows' fixed version pads it with
    # three zeros (31 is 31.0.0.0), and the string versions are exact.
    if {![regexp {(?n)^#define\s+MACHTELD_VERSION\s+"([1-9][0-9]*)"\s*$} $text -> version]} {
        error "src/machteld.h has no canonical MACHTELD_VERSION"
    }
    set numeric [list $version 0 0 0]

    checkResource "full executable" $runtime "machteld runtime" machteld machteld.exe $version $numeric
    checkIcons $runtime [expr {$cache eq "" ? [file join $root .cache deps] : $cache}]
    checkManifestEffect $runtime
    set paths [embeddedBuildPaths $runtime $cache]
    check "full executable carries no repository or dependency-cache path" [expr {[llength $paths] == 0}] [join $paths {, }]
    if {$failures} {
        puts stderr "$failures VERSIONINFO test(s) failed"
        exit 1
    }
    puts "ALL VERSIONINFO TESTS PASSED"
}

::vr::main $argv
