package require machteld 0.21

# tools/upstream-tests.tcl -- Tcl's and Tk's own test suites, run on the static
# libraries that every Machteld executable links.
#
#     machteld.exe tools/upstream-tests.tcl ?--cache DIR? ?--msys DIR? ?--jobs N?
#         ?--suite tcl|tk|ttk? ?--file PATTERN?
#
# The static test shells tcltests.exe and tktests.exe are made once for a
# dependency cache, below .cache/upstream-tests: the sources from the pinned
# archives, configured and compiled as tools/bootstrap.tcl does it, and linked
# with libtcl90.a and libtcl9tk90.a as they are in the cache. In front of them
# comes test/fixtures/upstream_guard.c, which keeps the tests from the network,
# the loudspeaker, the clipboard, the keyboard, the notification area and the
# person's registry.
#
# Each test file runs in a process of its own, on a private desktop of its own
# (test/fixtures/desktop_runner.c) and with a deadline. Run it when nobody works
# at the PC: the windows are hidden, and still hold up the one window manager.
# tools/upstream-tests.list says which files and tests are left out and which
# fail on this kind of PC, each with its reason. The run fails when another test
# fails, when a file does not come to its end, and when a listed test passes: a
# list that has grown old hides the next failure. Some tests count milliseconds,
# which a busy PC does not give them. So a file that differs from the list runs
# once more, alone, and the run says what failed only the first time.
#
# --suite and --file run a part. Then the list is not held against what did not
# run.

namespace eval ::upstream {
    namespace path ::machteld
    variable root [file dirname [file dirname [file normalize [info script]]]]
}
if {[info commands ::boot::main] eq ""} {
    source -encoding utf-8 [file join $::upstream::root tools bootstrap.tcl]
}

proc ::upstream::fail {message} {
    return -code error -errorcode {UPSTREAM fail} "upstream-tests: $message"
}

proc ::upstream::say {line} {
    puts $line
    flush stdout
}

# The list: lines of the form "outcome suite name reason". The outcome is
# "out" (a file, or a pattern of test names, that is not run), "fails" or
# "varies" (passes or fails). A name is a pattern for string match.
proc ::upstream::readList {path} {
    set entries {}
    set channel [open $path]
    fconfigure $channel -encoding utf-8
    try {
        while {[gets $channel line] >= 0} {
            if {[string trim $line] eq "" || [string match "#*" $line]} continue
            if {[catch {llength $line} count] || $count != 4} {
                fail "expected \"outcome suite name reason\" in [file tail $path]: $line"
            }
            lassign $line outcome suite name reason
            if {$outcome ni {out fails varies} || $suite ni {tcl tk ttk} || $name eq "" || [string length $reason] < 10} {
                fail "no such outcome or suite, or no name or reason, in [file tail $path]: $line"
            }
            lappend entries [dict create outcome $outcome suite $suite name $name reason $reason]
        }
    } finally {
        close $channel
    }
    return $entries
}

proc ::upstream::entriesFor {entries outcome suite} {
    lmap entry $entries {
        if {[dict get $entry outcome] ne $outcome || [dict get $entry suite] ne $suite} continue
        set entry
    }
}

proc ::upstream::firstMatch {entries name} {
    foreach entry $entries {
        if {[string match [dict get $entry name] $name]} {return $entry}
    }
    return {}
}

# The two test shells, made unless this very pair is there already.
proc ::upstream::buildShells {cache msys jobs work lock} {
    variable root
    set ready [file join $work ready]
    if {[file exists $ready]} return
    file delete -force $work
    file mkdir $work
    set home [file join $work home]
    file mkdir $home
    foreach entry [dict get $lock archives] {
        if {[dict get $entry id] in {tcltk tk}} {
            set archive [file join $cache downloads [dict get $entry file]]
            ::boot::assertHash $archive [dict get $entry sha256] [dict get $entry file]
            ::boot::unpack $archive $work
            set version [dict get $entry version]
        }
    }
    set prefix [file join $cache prefix]
    set tclWin [file join $work tcl$version win]
    set tkWin [file join $work tk$version win]
    set gcc [file join $msys ucrt64 bin gcc.exe]
    set guard [file join $work upstream_guard.o]
    set strict {-std=c23 -O2 -Wall -Wextra -Werror}
    foreach {source output extra} [list \
            upstream_guard.c $guard -c \
            desktop_runner.c [file join $work desktop_runner.exe] {-municode -luser32}] {
        set result [run -env [::boot::msysEnvironment $msys $home] -- $gcc {*}$strict \
            [file join $root test fixtures $source] {*}$extra -o $output]
        if {[dict get $result status] ne "ok"} {
            fail "$source: [encoding convertfrom -profile replace utf-8 [dict get $result err]]"
        }
    }
    # The libraries of the cache go where make expects its own, and -o tells
    # make not to remake them. Made once as upstream links it, each shell is
    # then linked again with the guard in front. So is the DLL that holds Tk's
    # test commands, since it has import pointers of its own. The rule of
    # tcltests.exe needs tclsh.res.o without saying so.
    set optimize [::boot::optimizeTclTk $msys $work $version]
    set guarded [::boot::shq "CC=gcc \"[::boot::mixedPath $msys $guard]\""]
    ::boot::configureTcl $msys $home $work $prefix $version
    foreach library {libtcl90.a libtclstub.a} {
        file copy -force [file join $prefix lib $library] $tclWin
    }
    set make "mingw32-make -j $jobs -o libtcl90.a -o libtclstub.a $optimize"
    ::boot::msysRun $msys $home $tclWin "$make tclsh.res.o tcltests.exe && rm tcltests.exe && $make $guarded tcltests.exe"
    ::boot::configureTk $msys $home $work $prefix $version
    foreach library {libtcl9tk90.a libtkstub.a} {
        file copy -force [file join $prefix lib $library] $tkWin
    }
    set make "mingw32-make -j $jobs -o libtcl9tk90.a -o libtkstub.a $optimize"
    ::boot::msysRun $msys $home $tkWin "$make tktests.exe && rm tktests.exe tktest*.dll && $make $guarded tktests.exe"
    foreach {library directory} [list libtcl90.a $tclWin libtclstub.a $tclWin libtcl9tk90.a $tkWin libtkstub.a $tkWin] {
        if {[hash file sha256 [file join $directory $library]] ne [hash file sha256 [file join $prefix lib $library]]} {
            fail "make replaced $library, so the shells would not hold the libraries under test"
        }
    }
    close [open $ready w]
}

# The guard stands in for the calls that this Tcl and Tk make. Later ones could
# make others and pass it unseen, so a few calls show each time that it still
# holds. None of them would leave the PC without it, or change the keyboard,
# since the layout that they ask for is the one in use.
proc ::upstream::proveGuard {tcltests tktests runner work environment} {
    set path [file join $work guard.tcl]
    set channel [open $path w]
    puts $channel {
        package require registry
        set key HKEY_CURRENT_USER\\Software\\MachteldGuardTry
        proc refused {code script} {
            if {![catch {uplevel #0 $script} message] || [lrange $::errorCode 0 1] ne $code} {
                puts "$script: $message ($::errorCode)"
            }
        }
        set server [socket -server {} 0]
        foreach {address name port} [fconfigure $server -sockname] {
            if {$address ni {127.0.0.1 ::1}} {puts "a server on every address: $address"}
        }
        close $server
        refused {POSIX ENETUNREACH} {socket 0.0.0.0 9}
        refused NONE {socket [info hostname] 9}
        refused {WINDOWS 5} {registry set $key name value}
        refused {WINDOWS 5} {registry delete $key}
        refused {WINDOWS 5} {registry set $key name value}
        refused {WINDOWS 53} {registry set \\\\[info hostname]\\$key name value}
    }
    close $channel
    set result [run -timeout 60s -env $environment -- $tcltests $path]
    set said [dict get $result out]
    if {[dict get $result status] eq "ok"} {
        set path [file join $work guard-tk.tcl]
        set output [file join $work guard-tk.out]
        set channel [open $path w]
        puts $channel {
            set layout [testsendinput layout]
            if {![catch {testsendinput layout $layout}]} {puts "a keyboard layout: $layout"}
            exit
        }
        close $channel
        file delete $output
        # Tk needs a desktop, and the runner writes what it says to a file.
        set result [run -timeout 90s -env $environment -- $runner --suite $output --timeout-seconds 60 $tktests $path]
        if {[file exists $output]} {append said [::boot::readText $output]}
    }
    if {[dict get $result status] ne "ok" || $said ne ""} {
        fail "the guard does not hold: [encoding convertfrom -profile replace utf-8 $said[dict get $result err]]"
    }
}

# What one test file said: the names that passed, failed and were skipped, the
# text of the failures, and whether the file came to its end.
proc ::upstream::readOutcome {path} {
    set outcome [dict create passed {} failed {} skipped {} text {} finished 0]
    if {![file exists $path]} {return $outcome}
    set channel [open $path]
    fconfigure $channel -encoding utf-8 -profile replace
    # A failure reads from "==== name description FAILED", where the description
    # can have several lines, to "==== name FAILED". Files print headings in the
    # same way, which the next result shows to be none.
    set block ""
    try {
        while {[gets $channel line] >= 0} {
            if {[regexp {^\+\+\+\+ (\S+) (PASSED$|SKIPPED: )} $line -> name kind]} {
                dict lappend outcome [expr {$kind eq "PASSED" ? "passed" : "skipped"}] $name
                set block ""
            } elseif {[regexp {^\S+:\tTotal\t\d+\tPassed\t} $line]} {
                dict set outcome finished 1
                set block ""
            } elseif {$block ne "" || [string match "==== *" $line]} {
                append block "$line\n"
                if {[regexp {^==== (\S+) FAILED$} $line -> name]} {
                    dict lappend outcome failed $name
                    dict append outcome text $block
                    set block ""
                }
            }
        }
    } finally {
        close $channel
    }
    return $outcome
}

# Starts one test file and returns its token. A file of Tcl is the script of
# the shell, as when upstream's all.tcl starts it. For one of Tk the script is
# all.tcl, which sources it: the main window takes its class from the name of
# the script, and with menu.test for a script it would be a Menu.
proc ::upstream::startFile {job} {
    dict with job {}
    file mkdir $directory
    if {$suite eq "tcl"} {
        set script [list $file -testdir [file dirname $file] -singleproc 0]
    } else {
        set script [list [file join [file dirname $file] all.tcl] -file [file tail $file]]
    }
    child start -timeout 660s -dir $directory -env [dict merge $environment [dict create TEMP $directory TMP $directory \
        HOME $directory MACHTELD_GUARD_REGISTRY [expr {[file tail $file] eq "registry.test" ? "MachteldUpstreamTests-[pid]" : ""}]]] \
        -- $runner --suite $output {*}$station --timeout-seconds 600 $shell {*}$script \
        -tmpdir $directory -verbose {pass skip error body} {*}$options
}

# Runs the files, at most $jobs at a time, the slow ones first, and calls
# $report with each job and its outcome as it ends.
proc ::upstream::runFiles {queue jobs report} {
    set running {}
    while {[llength $queue] || [dict size $running]} {
        while {[dict size $running] < $jobs && [llength $queue]} {
            set queue [lassign $queue job]
            dict set job started [clock milliseconds]
            dict set running [startFile $job] $job
        }
        after 50
        dict for {token job} $running {
            if {[dict get [child info $token] running]} continue
            set result [child wait $token -timeout 10s]
            child close $token
            dict unset running $token
            set outcome [readOutcome [dict get $job output]]
            dict set outcome seconds [expr {([clock milliseconds] - [dict get $job started]) / 1000.0}]
            dict set outcome ended [expr {[dict get $result status] eq "ok" ? "" :
                "[string trim [encoding convertfrom -profile replace utf-8 [dict get $result err]]]"}]
            {*}$report $job $outcome
        }
    }
}

# Runs all files, and once more, one by one, those that differ from the list.
# What differs then is left in problems. Returns what differed only at first.
proc ::upstream::runAndRepeat {entries queue jobs} {
    variable problems {}
    variable differing {}
    runFiles $queue $jobs [list [namespace current]::report $entries 1]
    if {![llength $differing]} {return {}}
    set first $problems
    set problems {}
    say "\nonce more, alone:"
    runFiles [lmap job $differing {
        dict set job directory [dict get $job directory]-again
        dict set job output [dict get $job directory].out
    }] 1 [list [namespace current]::report $entries 0]
    lmap problem $first {if {$problem in $problems} continue; set problem}
}

proc ::upstream::main {argv} {
    variable root
    variable totals
    variable problems {}
    set cache [expr {[info exists ::env(MACHTELD_DEPS_ROOT)] && $::env(MACHTELD_DEPS_ROOT) ne "" ?
        $::env(MACHTELD_DEPS_ROOT) : [file join $root .cache deps]}]
    set msys ""
    set jobs 3
    set suites {tcl tk ttk}
    set pattern *
    while {[llength $argv]} {
        set argv [lassign $argv option]
        if {$option ni {--cache --msys --jobs --suite --file} || ![llength $argv]} {
            fail "unknown option $option, or an option without its value"
        }
        set argv [lassign $argv value]
        switch -- $option {
            --cache {set cache $value}
            --msys {set msys $value}
            --jobs {set jobs $value}
            --suite {set suites [list $value]}
            --file {set pattern $value}
        }
    }
    if {![string is integer -strict $jobs] || $jobs < 1} {fail "expected a number of processes: $jobs"}
    if {[lindex $suites 0] ni {tcl tk ttk}} {fail "expected tcl, tk or ttk: $suites"}
    set started [clock seconds]
    set cache [file normalize $cache]
    # The libraries must be those of the lock, unchanged since they were made.
    ::boot::main [list --cache $cache --msys $msys --verify-only]
    set msys [::boot::msysRoot $msys]
    set lock [json decode [::boot::readText [file join $root tools dependencies.lock.json]]]
    set entries [readList [file join $root tools upstream-tests.list]]
    set parts [list [string trim [::boot::readText [file join $cache lock.sha256]]]]
    foreach file {tools/upstream-tests.tcl test/fixtures/upstream_guard.c test/fixtures/desktop_runner.c
            test/fixtures/quiet_start.h} {
        lappend parts [hash file sha256 [file join $root $file]]
    }
    set work [file join $root .cache upstream-tests [string range [hash sum sha256 [encoding convertto utf-8 $parts]] 0 15]]
    # Each run clears what earlier ones left.
    set busy [file join $root .cache upstream-tests.lock]
    if {[catch {::machteld::devcache::lock $busy} why]} {fail $why}
    buildShells $cache $msys $jobs $work $lock

    set tcl [lindex [glob -directory $work -type d tcl9*] 0]
    set tk [lindex [glob -directory $work -type d tk9*] 0]
    # Tests leave files that only their owner may delete. What an earlier run
    # could not clear does not stand in the way of this one.
    foreach old [concat [glob -nocomplain -directory $work run-*] \
            [lsearch -all -inline -not -exact [glob -directory [file dirname $work] *] $work]] {
        catch {file delete -force $old}
    }
    set run [file join $work run-[clock milliseconds]]
    file mkdir $run
    # Tests take rights away from a folder and count on full control of the one
    # above. The person has that in their profile, and not everywhere else.
    set result [run -- [file join $::env(SystemRoot) System32 icacls.exe] [file nativename $run] \
        /grant "$::env(USERDOMAIN)\\$::env(USERNAME):(OI)(CI)F"]
    if {[dict get $result status] ne "ok"} {
        fail "no full control of $run: [encoding convertfrom -profile replace utf-8 [dict get $result out][dict get $result err]]"
    }
    # Tk's tests expect sizes for a screen at 100 %. To a process without
    # knowledge of scaling, Windows shows one on every PC.
    set environment [dict create TCL_LIBRARY [file join $tcl library] TK_LIBRARY [file join $tk library] \
        __COMPAT_LAYER DPIUNAWARE]
    # An empty variable is not the same as none.
    foreach name {TCLLIBPATH TCLTEST_OPTIONS ERROR_ON_FAILURES TCL_TZ TZ LANG LC_ALL LC_MESSAGES CI} {
        unset -nocomplain ::env($name)
    }
    proveGuard [file join $tcl win tcltests.exe] [file join $tk win tktests.exe] [file join $work desktop_runner.exe] \
        $work $environment
    set queue {}
    set left 0
    foreach suite $suites {
        dict set totals $suite [dict create files 0 passed 0 skipped 0 known 0 varies 0]
        set directory [dict get [list tcl [file join $tcl tests] tk [file join $tk tests] ttk [file join $tk tests ttk]] $suite]
        set out [entriesFor $entries out $suite]
        foreach file [lsort [glob -directory $directory *.test]] {
            set name [file tail $file]
            if {![string match $pattern $name]} continue
            if {[dict size [firstMatch $out $name]]} {
                incr left
                continue
            }
            set base [file join $run $suite-[file rootname $name]]
            set skip [lmap entry $out {if {[string match *.test [dict get $entry name]]} continue; dict get $entry name}]
            # These two need a clipboard, and a window station of their own has
            # one. No window is ever mapped there, which they do not ask for.
            set station [expr {"$suite/$name" in {tk/clipboard.test tk/winClipboard.test} ? "--own-station" : ""}]
            lappend queue [list [file size $file] [dict create suite $suite file $file station $station \
                shell [file join [expr {$suite eq "tcl" ? "$tcl" : "$tk"}] win [expr {$suite eq "tcl" ? "tcltests.exe" : "tktests.exe"}]] \
                runner [file join $work desktop_runner.exe] environment $environment \
                directory $base output $base.out options [expr {[llength $skip] ? [list -skip $skip] : ""}]]]
        }
    }
    if {![llength $queue]} {fail "no test file matches $pattern"}
    say "[llength $queue] test files, $left left out; $jobs at a time"
    set once [runAndRepeat $entries [lmap item [lsort -integer -decreasing -index 0 $queue] {lindex $item 1}] $jobs]
    ::machteld::devcache::unlock $busy

    # With a whole suite, each entry of the list must have had its test.
    if {$pattern eq "*"} {
        variable seen
        foreach entry $entries {
            if {[dict get $entry outcome] eq "out" || [dict get $entry suite] ni $suites} continue
            if {![info exists seen([dict get $entry suite],[dict get $entry name])]} {
                lappend problems "[dict get $entry suite] [dict get $entry name]: listed, but no such test ran"
            }
        }
    }
    say ""
    dict for {suite total} $totals {
        dict with total {
            say "$suite: $files files, $passed tests passed, $skipped skipped by upstream's own conditions,\
                $known known failures, $varies that vary"
        }
    }
    if {[llength $once]} {say "different beside other files, and not alone:\n  [join $once "\n  "]"}
    say "in [expr {[clock seconds] - $started}] s"
    if {[llength $problems]} {
        fail "[llength $problems] differences from tools/upstream-tests.list\n  [join $problems "\n  "]"
    }
    say "ALL UPSTREAM TESTS AS EXPECTED"
}

# Holds the outcome of one file against the list. Only the first run counts in
# the totals.
proc ::upstream::report {entries count job outcome} {
    variable totals
    variable problems
    variable differing
    variable seen
    set suite [dict get $job suite]
    set name [file tail [dict get $job file]]
    set fails [entriesFor $entries fails $suite]
    set varies [entriesFor $entries varies $suite]
    set known 0
    set varied 0
    set mine {}
    foreach test [dict get $outcome failed] {
        if {[dict size [set entry [firstMatch $varies $test]]]} {
            incr varied
        } elseif {[dict size [set entry [firstMatch $fails $test]]]} {
            incr known
        } else {
            lappend mine "$suite $test failed"
            continue
        }
        set seen($suite,[dict get $entry name]) 1
    }
    foreach test [dict get $outcome passed] {
        if {[dict size [set entry [firstMatch $varies $test]]]} {
            set seen($suite,[dict get $entry name]) 1
        } elseif {[dict size [set entry [firstMatch $fails $test]]]} {
            set seen($suite,[dict get $entry name]) 1
            lappend mine "$suite $test passed, though the list says it fails"
        }
    }
    if {![dict get $outcome finished]} {
        lappend mine "$suite $name did not come to its end: [dict get $outcome ended]"
    } elseif {[dict get $outcome ended] ne ""} {
        lappend mine "$suite $name came to its end, and then: [dict get $outcome ended]"
    }
    foreach {what more} [list files 1 passed [llength [dict get $outcome passed]] \
            skipped [llength [dict get $outcome skipped]] known $known varies $varied] {
        if {$count} {dict set totals $suite $what [expr {[dict get $totals $suite $what] + $more}]}
    }
    say [format "%-5s %-28s %5d passed %5d skipped %3d failed %7.1f s%s" $suite $name \
        [llength [dict get $outcome passed]] [llength [dict get $outcome skipped]] \
        [llength [dict get $outcome failed]] [dict get $outcome seconds] [expr {[llength $mine] ? "  <--" : ""}]]
    if {[llength $mine]} {
        lappend problems {*}$mine
        lappend differing $job
        foreach line $mine {say "      $line"}
        say [string range [dict get $outcome text] 0 6000]
        if {![dict get $outcome finished]} {say "      its last lines are in [file nativename [dict get $job output]]"}
    }
}

# Only as the entry: test/gate_test.tcl loads these procs.
if {[file normalize [info script]] eq [file normalize $::argv0]} {
    try {
        ::upstream::main $argv
    } trap {UPSTREAM fail} {message} {
        puts stderr $message
        exit 1
    } trap {BOOTSTRAP fail} {message} {
        puts stderr $message
        exit 1
    }
}
