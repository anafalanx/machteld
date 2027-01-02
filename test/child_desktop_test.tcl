package require machteld

# Programs with windows on a desktop of their own, and photographs of what they
# show there. Also what a scope closes while a menu or a dialog is open. The gate
# runs this through desktop_runner.exe, so that nothing of it is on the screen.
if {[llength $argv] != 1 || ![exec [lindex $argv 0] --private-test-desktop]} {
    error "usage: desktop_runner.exe machteld.exe child_desktop_test.tcl window_fixture.exe"
}
package require Tk
package require cffi
wm withdraw .
set fixture [file normalize [lindex $argv 0]]
set work [file tempdir]
set tokens {}
set checks 0

proc check {label value {picture {}}} {
    if {!$value} {
        if {$picture ne {}} {
            # Keep it beside the fixture: it says more than any message.
            set path [file join [file dirname $::fixture] child-desktop-failed.png]
            set channel [open $path wb]
            puts -nonewline $channel $picture
            close $channel
            set colors [dict remove [seen $picture] size]
            append label "; see $path, most of it is [lrange [lsort -stride 2 -index 1 -integer -decreasing $colors] 0 7]"
        }
        error "FAIL $label"
    }
    incr ::checks
    puts "ok   $label"
}
proc code {script} {
    if {![catch {uplevel 1 $script} message options]} { return {} }
    return [dict get $options -errorcode]
}

# The program: one window in two colors, and another one in front of it.
set program [file join $work shown.tcl]
set channel [open $program w]
puts $channel {package require machteld
    package require Tk
    lassign $argv ready then
    wm title . "photo behind"
    wm geometry . 300x200+40+40
    pack [canvas .c -width 300 -height 200 -highlightthickness 0 -borderwidth 0 -background #ff0000]
    .c create rectangle 150 0 300 200 -fill #0000ff -outline {}
    toplevel .front -background #00ff00
    wm title .front "photo in front"
    wm geometry .front 220x140+90+90
    wm protocol . WM_DELETE_WINDOW {exit 5}
    update
    raise .front
    update
    # A timer that goes on makes this file again, whenever somebody takes it away.
    proc beat {} { if {![file exists $::ready]} { close [open $::ready w] }; after 10 beat }
    beat
    switch $then {
        hang { after 60000 }
        busy { while 1 { update; after 1 } }
    }
    vwait forever
}
close $channel
proc show {name then args} {
    set ready [file join $::work $name]
    set token [child start -timeout 5m {*}$args -- [info nameofexecutable] $::program $ready $then]
    lappend ::tokens $token
    if {![appears $ready]} { error "the program shows nothing: [child wait $token -timeout 0ms]" }
    return $token
}
proc appears {path} {
    for {set round 0} {$round < 1500 && ![file exists $path]} {incr round} { after 20 }
    return [file exists $path]
}
# Whether the program of that name goes on. It can have its file open just now.
proc beats {name} {
    set ready [file join $::work $name]
    for {set round 0} {$round < 1500 && [catch {file delete $ready}]} {incr round} { after 5 }
    return [appears $ready]
}
# Windows draws the screen and every picture of it, one after the other. Programs
# with very many windows can hold that up for half a minute. That says nothing about
# these checks, so they wait. Most of them do with what the program draws itself.
proc photo {token args} { child photo $token -timeout 4m {*}$args }
# Size and colors of a picture, read by Tk and not by what has written it.
proc seen {png} {
    set image [image create photo -format png -data $png]
    set colors {}
    foreach row [$image data] { foreach color $row { dict incr colors $color } }
    dict set colors size [list [image width $image] [image height $image]]
    image delete $image
    return $colors
}
proc about {count colors color} {
    # Windows draws the edge of the title bar over the first row, and rounds the
    # corners off.
    set found [dict getdef $colors $color 0]
    expr {$found <= $count && $found >= $count - 400}
}
# The dots of a picture where there is neither title bar nor round corner.
proc inside {png} {
    set image [image create photo -format png -data $png]
    lassign [list [image width $image] [image height $image]] width height
    set dots [$image data -from 1 [expr {$height * 3 / 10}] [expr {$width - 1}] [expr {$height * 9 / 10}]]
    image delete $image
    return [list $width $height $dots]
}
proc titles {} { lmap window [desktop windows] { dict get $window title } }

try {
    set token [show private {} -desktop private]
    check "the windows of a program on a private desktop are not among ours" [expr {
        [lsearch -glob [titles] "photo *"] < 0}]
    set picture [photo $token -title "photo behind"]
    set colors [seen $picture]
    check "a photograph has the window's own dots, also where another one covers it" [expr {
        [about 30000 $colors #ff0000] && [about 30000 $colors #0000ff] && ![dict exists $colors #00ff00]}] $picture
    lassign [dict get $colors size] width height
    check "it is as large as what can be seen of the window: $width by $height" [expr {
        $width >= 300 && $width <= 306 && $height > 200 && $height <= 270}]
    check "it is a PNG file as bytes" [expr {
        [string range $picture 0 7] eq "\x89PNG\r\n\x1a\n" && [string range $picture end-7 end-4] eq "IEND"}]
    set front [photo $token]
    check "without a choice it is the window in front" [about 30800 [seen $front] #00ff00] $front
    set drawn [photo $token -title "photo behind" -source program]
    check "what the program draws itself is the same, dot for dot, below the title bar" [expr {
        [about 30000 [seen $drawn] #ff0000] && [inside $drawn] eq [inside $picture]}] $drawn
    check "a title is a pattern and a class is its whole name in any case" [expr {
        [about 30800 [seen [photo $token -source program -title "*front" -class TKTOPLEVEL]] #00ff00]}]
    foreach options {{-title photo} {-class TkTop} {-title "*front" -class Button}} {
        check "no window fits $options" [expr {[code {photo $token {*}$options}] eq {MACHTELD CHILD notfound}}]
    }
    foreach {options code} {{-source paper} badvalue {-timeout 5} badvalue -timeout usage {-size 3} usage} {
        check "child photo refuses $options" [expr {[code {child photo $token {*}$options}] eq [list MACHTELD CHILD $code]}]
    }

    set kernel [cffi::Wrapper new kernel32.dll]
    $kernel function GetCurrentProcess ulonglong {}
    $kernel function GetProcessHandleCount int {process ulonglong count {uint out}}
    set user [cffi::Wrapper new user32.dll]
    $user function GetGuiResources uint {process ulonglong kind uint}
    proc held {} {
        GetProcessHandleCount [GetCurrentProcess] handles
        return [list $handles [GetGuiResources [GetCurrentProcess] 0] [GetGuiResources [GetCurrentProcess] 1]]
    }
    foreach {source rounds} {program 40 screen 5} {
        photo $token -source $source
        set before [held]
        for {set round 0} {$round < $rounds} {incr round} { photo $token -source $source }
        set after [held]
        check "$rounds photographs leave nothing behind ($source: $before, $after)" [expr {
            [lindex $after 0] <= [lindex $before 0] + 4 && [lindex $after 1] <= [lindex $before 1] + 2 &&
            [lindex $after 2] <= [lindex $before 2] + 2}]
    }

    set asked [child shutdown $token]
    check "child shutdown asks the windows on the private desktop to close ($asked)" [expr {
        [dict get $asked windows] >= 1 && [dict get [child wait $token -timeout 30s] exit] == 5}]
    check "a program that has ended has no photograph" [expr {[code {child photo $token}] eq {MACHTELD CHILD notfound}}]

    # For a picture Windows has the program paint at once. That once took away the
    # message on which the program was about to wait, and it stood still from then on.
    foreach {then source rounds} {busy program 25 busy screen 3 {} program 25} {
        set name goes-on-[incr programs]
        set token [show $name $then -desktop private]
        for {set round 0} {$round < $rounds} {incr round} {
            photo $token -source $source
            if {![beats $name]} break
        }
        check "a program goes on after each of $rounds pictures ($source $then, $round)" [expr {$round == $rounds}]
        child close $token
    }

    set token [show hanging hang -desktop private]
    foreach source {screen program} {
        set failed [catch {child photo $token -source $source -timeout 2s} message options]
        check "a program that does not answer is no endless wait ($message)" [expr {
            $failed && [dict get $options -errorcode] eq {MACHTELD CHILD hung} && [string match "\"$token\" has not answered for 2 s*" $message]}]
    }
    child close $token

    set token [show ordinary {}]
    set titles [titles]
    check "the windows of a program on our own desktop are among ours ($titles)" [expr {"photo behind" in $titles}]
    set picture [photo $token -title "photo behind"]
    check "it can be photographed too" [about 30000 [seen $picture] #ff0000] $picture

    # While a menu or a dialog of Windows is open, Tcl's timers and idle handlers go
    # on. What they start is not the scope's whose body has opened it.
    $user function EndMenu int {}
    $user function FindWindowW ulonglong {class {winstring nullifempty} title {winstring nullifempty}}
    $user function PostMessageW int {window ulonglong message uint first ulonglong second longlong}
    menu .menu -tearoff 0
    .menu add command -label entry
    proc start_waiting {name} {
        set folder [file join $::work $name[incr ::folders]]
        file mkdir $folder
        set ::started($name) [child start -dir $folder -timeout 2m -- $::fixture direct MachteldScope hidden]
    }
    proc dismiss {} {
        EndMenu
        set dialog [FindWindowW #32770 {}]
        if {$dialog != 0} { PostMessageW $dialog 0x10 0 0 }
        set ::dismissal [after 50 dismiss]
    }
    foreach {label open} {
        "a menu" {.menu post 100 100}
        "the font dialog" {tk fontchooser show}
        "a message box" {tk_messageBox -message text}
    } {
        after 0 {
            start_waiting ofTimer
            after idle {start_waiting ofIdleTime; dismiss}
        }
        scope {
            start_waiting ofBody
            eval $open
        }
        after cancel $dismissal
        set alive [lsort [lmap {name token} [array get started] {if {$token in [child list]} {set name} else continue}]]
        check "a scope that has $label open closes only what its body started ($alive)" [expr {
            [array size started] == 3 && $alive eq {ofIdleTime ofTimer}}]
        foreach name $alive { child close $started($name) }
        array unset started
    }
} finally {
    foreach token $tokens { catch {child close $token} }
    file delete -force $work
}
puts "ALL $checks CHILD DESKTOP CHECKS PASSED"
exit 0
