# Focused process-supervision regression suite.
#
# Invoke through the host, not tclsh:
#   out/machteld.exe test/process_test.tcl out/test/process_fixture.exe

package require machteld

if {[llength $argv] != 1} {
    puts stderr "usage: process_test.tcl process_fixture.exe"
    exit 2
}

set MT [info nameofexecutable]
set HERE [file dirname [file normalize [info script]]]
set FIXTURE [file normalize [lindex $argv 0]]
if {![file executable $FIXTURE]} {
    puts stderr "process fixture is not executable: $FIXTURE"
    exit 2
}

set WORK [file join $env(TEMP) machteld-process-test-[pid]]
file delete -force $WORK
file mkdir $WORK

set fails 0
proc check {name condition} {
    if {$condition} {
        puts "ok   $name"
    } else {
        incr ::fails
        puts "FAIL $name"
    }
}
proc errcode_of {script} {
    if {[catch {uplevel 1 $script} message options] == 0} { return {} }
    return [dict get $options -errorcode]
}
proc slurp {path} {
    set channel [open $path rb]
    set value [read $channel]
    close $channel
    return $value
}
proc wait_for_file {path {milliseconds 4000}} {
    set deadline [expr {[clock milliseconds] + $milliseconds}]
    while {[clock milliseconds] < $deadline} {
        if {[file exists $path] && [file size $path] > 0} { return 1 }
        after 25
    }
    return 0
}
proc wait_for_dead {process_id {milliseconds 4000}} {
    set deadline [expr {[clock milliseconds] + $milliseconds}]
    while {[clock milliseconds] < $deadline} {
        if {[catch {mtps info $process_id}]} { return 1 }
        after 25
    }
    return 0
}
proc own_handle_count {} {
    set result [run -- $::FIXTURE handle-count [pid]]
    set value [string trim [dict get $result out]]
    if {[dict get $result status] ne "ok" ||
            ![string is integer -strict $value]} {
        return -1
    }
    return $value
}

# Tcl completion crosses scope's procedure frame after its child cleanup.
proc scope_return_case {fixture} {
    scope {
        child start -- $fixture hang 60000
        scope {return early}
    }
    return fell-through
}
set priorChild [child start -- $FIXTURE hang 60000]
try {
    set before [child list]
    check "nested scope returns from its caller and closes its child" [expr {
        [scope_return_case $FIXTURE] eq "early" && [child list] eq $before}]

    foreach {control expectedVisits} {break first continue {first second}} {
        set visits {}
        set rc [catch {
            foreach item {first second} {
                lappend visits $item
                scope {
                    child start -- $FIXTURE hang 60000
                    $control
                }
                lappend visits fell-through
            }
        }]
        check "scope forwards $control to its caller's loop and closes each child" [expr {
            $rc == 0 && $visits eq $expectedVisits && [child list] eq $before}]
    }

    set rc [catch {scope {
        child start -- $FIXTURE hang 60000
        error "body error" {} {SCOPE FIXTURE}
    }} message options]
    check "scope preserves the body's error and closes its child" [expr {
        $rc == 1 && $message eq "body error" &&
        [dict get $options -errorcode] eq {SCOPE FIXTURE} && [child list] eq $before}]

    set rc [catch {scope {return -level 0 -code 7 -detail custom value}} value options]
    check "scope preserves a custom completion code and option" [expr {
        $rc == 7 && $value eq "value" && [dict get $options -detail] eq "custom"}]
} finally {
    child close $priorChild
}

# A scope closes what its body started, and nothing that an event handler started
# while the body waited. Handlers run in every event loop, whatever command began
# to wait, in this interpreter or in another one. They can have a scope of their own.
proc start_hanging {name} { set ::started($name) [child start -- $::FIXTURE hang 60000] }
proc alive_ones {} { lsort [lmap {name token} [array get ::started] {if {$token in [child list]} {set name} else continue}] }
proc close_ones {} {
    foreach {name token} [array get ::started] { catch {child close $token} }
    array unset ::started
}
proc nested_in_handler {} {
    scope { start_hanging ofNested }
    start_hanging ofHandler
    set ::handled 1
}
set other [interp create]
foreach {label when wait} {
    "vwait"                            {after 20}   {vwait ::handled}
    "update"                           {after 20}   {while {![info exists ::handled]} {update; after 5}}
    "update idletasks"                 {after idle} {update idletasks}
    "another interpreter"              {after 20}   {while {![info exists ::handled]} {interp eval $::other update; after 5}}
    "another interpreter's idle time"  {after idle} {interp eval $::other update}
} {
    unset -nocomplain ::handled
    scope {
        start_hanging ofBodyBefore
        {*}$when nested_in_handler
        eval $wait
        start_hanging ofBodyAfter
    }
    check "a scope that waits in $label closes only what its body started ([alive_ones])" [expr {
        [lsort [array names ::started]] eq {ofBodyAfter ofBodyBefore ofHandler ofNested} && [alive_ones] eq {ofHandler}}]
    close_ones
}
interp delete $other
scope {
    catch {vwait ::no::such::namespace::variable}
    proc deeper {} { uplevel #0 {start_hanging ofBodyDeep} }
    deeper
}
check "after a wait that failed the scope still knows its body ([alive_ones])" [expr {
    [info exists ::started(ofBodyDeep)] && [alive_ones] eq {}}]
close_ones
proc suspended {} {
    scope {
        start_hanging ofCoroutineBefore
        yield
        start_hanging ofCoroutineAfter
    }
    set ::handled 1
}
coroutine suspended_scope suspended
start_hanging ofMain
scope { start_hanging ofOther }
check "a suspended scope is nobody else's ([alive_ones])" [expr {[alive_ones] eq {ofCoroutineBefore ofMain}}]
suspended_scope
check "and closes its own children when it ends ([alive_ones])" [expr {[alive_ones] eq {ofMain}}]
close_ones

# A coroutine that a body calls works for that body, wherever the body itself runs.
proc generator {} { yield; start_hanging ofGenerator; yield }
proc with_generator {} {
    scope {
        coroutine body_generator generator
        body_generator
        coroutine brief_generator start_hanging ofBriefOne
    }
    rename body_generator {}
}
foreach {label call} {"at the main level" {with_generator} "in a coroutine" {coroutine body_itself with_generator}} {
    eval $call
    check "a body $label closes what its coroutines started ([alive_ones])" [expr {
        [lsort [array names ::started]] eq {ofBriefOne ofGenerator} && [alive_ones] eq {}}]
    close_ones
}

# A scope ends with its coroutine, also when that is deleted. The next coroutine
# with the same name has nothing to do with it.
coroutine same_name suspended
set asleep [alive_ones]
rename same_name {}
check "a scope ends when its coroutine is deleted ($asleep, then [alive_ones])" [expr {
    $asleep eq {ofCoroutineBefore} && [alive_ones] eq {}}]
scope { coroutine same_name start_hanging ofNamesake }
check "the next coroutine with that name works for the body that calls it ([alive_ones])" [expr {
    [info exists ::started(ofNamesake)] && [alive_ones] eq {}}]
close_ones

# A coroutine can get another name while a scope in it is open.
coroutine old_name suspended
rename old_name new_name
start_hanging ofMain
new_name
check "a scope knows its coroutine under another name ([alive_ones])" [expr {
    [lsort [array names ::started]] eq {ofCoroutineAfter ofCoroutineBefore ofMain} && [alive_ones] eq {ofMain}}]
close_ones

# A timer resumes a coroutine, and the scope in it waits too. A handler there calls
# the coroutine once more, which Tcl refuses, since it runs already.
proc waiting {} {
    yield
    scope {
        start_hanging ofWaitingBefore
        after 0 {catch {waiting_one} ::refused; start_hanging ofItsHandler; set ::handled 1}
        vwait ::handled
        start_hanging ofWaitingAfter
        set ::turned 1
        yield
        uplevel #0 {start_hanging ofWaitingLast}
    }
}
coroutine waiting_one waiting
scope {
    after 0 waiting_one
    vwait ::turned
    start_hanging ofMainAfter
    waiting_one
}
check "a scope knows its own, whoever resumes its coroutine ([alive_ones])" [expr {
    [string match {*already running} $::refused] && [alive_ones] eq {ofItsHandler} &&
    [lsort [array names ::started]] eq {ofItsHandler ofMainAfter ofWaitingAfter ofWaitingBefore ofWaitingLast}}]
close_ones

# Ordinary results, Unicode argv, full-width exit codes, and callbacks form one
# compact supervision contract.
set result [run -- $FIXTURE ok "hëllö 世界"]
check "run captures Unicode stdout bytes" [expr {
    [encoding convertfrom utf-8 [dict get $result out]] eq "hëllö 世界"}]
check "run captures Unicode stderr bytes" [expr {
    [encoding convertfrom utf-8 [dict get $result err]] eq "E:hëllö 世界"}]
check "run status is ok" [expr {[dict get $result status] eq "ok" &&
                                      [dict get $result exit] == 0}]

set result [run -- $FIXTURE fail payload]
check "nonzero exit is preserved" [expr {[dict get $result exit] == 7 &&
                                           [dict get $result status] eq "error"}]

# A program name is looked up as cmd does it: folder by folder in PATH, and in
# one folder by the endings in the order of PATHEXT. Both are the child's. The
# fixture prints its own path, and each script its own name.
set LOOKUP [file join $WORK lookup]
foreach folder {a/folder.exe b run/tools {with ; semicolon}} { file mkdir [file join $LOOKUP $folder] }
foreach name {a/tool1.2.exe a/both.exe a/name.exe.exe b/zz.exe b/plain.exe b/folder.exe b/vb.exe b/data.2.exe
        b/image.bin {with ; semicolon/quoted.exe} run/here.exe run/image.bin run/tools/gen.exe} {
    file copy $FIXTURE [file join $LOOKUP $name]
}
foreach name {a/zz.cmd a/both.cmd a/both.bat a/plain a/vb.vbs a/data.2 run/tools/plain} {
    set channel [open [file join $LOOKUP $name] w]
    puts $channel "@echo $name"
    close $channel
}
proc lookup_path {args} { join [lmap folder $args {file nativename [file join $::LOOKUP $folder]}] {;} }
proc found {name args} {
    if {[catch {run -timeout 20s {*}$args -- $name self} result options]} {
        return [lrange [dict get $options -errorcode] 1 2]
    }
    set text [string trim [encoding convertfrom utf-8 [dict get $result out]]]
    return [join [lrange [file split $text] end-1 end] /]
}
set path [lookup_path a b]
foreach {label name environment expected} [list \
    "the first folder with the program wins, script or not" zz {} a/zz.cmd \
    "a name with a dot gets an ending too" tool1.2 {} a/tool1.2.exe \
    "in one folder .exe comes before .cmd" both {} a/both.exe \
    "a name with its ending is taken as it is" both.cmd {} a/both.cmd \
    "a name with an ending can have another one" name.exe {} a/name.exe.exe \
    "a file without an ending is no program" plain {} b/plain.exe \
    "a file with another ending is no program" data.2 {} b/data.2.exe \
    "a folder is no program" folder {} b/folder.exe \
    "what needs another program to open it is passed over" vb {} b/vb.exe \
    "a program image with another ending is not looked up" image.bin {} {RUN notfound} \
    "an unknown program is not found" no-such-program {} {RUN notfound} \
    "the order is that of PATHEXT" both {PATHEXT .CMD;.EXE} a/both.cmd \
    "PATHEXT counts in any spelling" both {pathext {.Vbs;.bat;.cmd}} a/both.bat \
    "an empty PATHEXT means the usual endings" both {PATHEXT {}} a/both.exe \
    "an ending that PATHEXT leaves out is not tried" zz {PATHEXT .EXE} b/zz.exe] {
    set answer [found $name -env [list Path $path {*}$environment]]
    check "$label ($answer)" [expr {$answer eq $expected}]
}
set here [file join $LOOKUP run]
set quoted "\"[lookup_path {with ; semicolon}]\""
foreach {label name search expected} [list \
    "empty and missing folders in PATH are passed over" zz ";;[lookup_path none b];" b/zz.exe \
    "quotes keep a semicolon in a folder's name" quoted "[lookup_path b];$quoted" {with ; semicolon/quoted.exe} \
    "a relative folder in PATH starts where the child runs" gen tools tools/gen.exe \
    "the folder where the child runs is not searched" here $path {RUN notfound} \
    "it is when PATH says so" here . run/here.exe \
    "a path is relative to the folder where the child runs" tools/gen $path tools/gen.exe \
    "a path may name any program image" ./image.bin $path run/image.bin \
    "a path with a dot gets an ending too" ../a/tool1.2 $path a/tool1.2.exe \
    "a path leads to a script" {..\a\zz} $path a/zz.cmd \
    "a path with an ending is taken as it is" ../b/zz.exe $path b/zz.exe \
    "a path is never searched for" tools/here $path {RUN notfound} \
    "no PATH, no program" zz {} {RUN notfound}] {
    set answer [found $name -dir $here -env [list PATH $search]]
    check "$label ($answer)" [expr {$answer eq $expected}]
}
check "a file that is no program is a failed launch" [expr {
    [found tools/plain -dir $here] eq {RUN launch}}]
catch {run -dir $here -- tools/plain} message
check "Windows' words for it have the name of the file in them" [expr {
    [regexp {: Windows error 193, .*\mplain\M} $message] && [string first % $message] < 0}]
check "a relative path is not looked up in Windows' own folders" [expr {
    [found WindowsPowerShell/v1.0/powershell.exe -dir $here] eq {RUN notfound}}]
set missing [list PATH [file nativename $here]]
check "every launcher searches the PATH of its child" [expr {
    [errcode_of {child start -env $missing -- zz}] eq {MACHTELD CHILD notfound} &&
    [errcode_of {detach -env $missing -- zz}] eq {MACHTELD DETACH notfound} &&
    [errcode_of {pty spawn -env $missing -- zz}] eq {MACHTELD PTY notfound}}]
catch {run -- no-such-program} message
catch {run -- ./no-such-program} pathMessage
check "the message names the program and where it was looked for" [expr {
    $message eq {no program "no-such-program" in the folders of PATH} &&
    $pathMessage eq {no program "./no-such-program"}}]

# Paths beyond 260 characters: a folder to run in, and a program and a script in
# such a folder. Windows starts a process there, and cmd opens a script, only by
# a short name. A volume may keep none; then the error has to say what is wrong.
set long [file join $WORK [string repeat a 120] [string repeat b 120] [string repeat c 60]]
file mkdir $long
file copy $FIXTURE [file join $long tool.exe]
foreach {path text} [list [file join $long script.cmd] "@echo script %1" [file join $WORK touch.tcl] "package require machteld\nclose \[open here.txt w\]"] {
    set channel [open $path w]
    puts $channel $text
    close $channel
}
set has_short_names [expr {[string length [file attributes $long -shortname]] < 240}]
foreach {label script answer} {
    "a program runs in a folder with a long path"
    {run -dir $long -- $MT [file join $WORK touch.tcl]; file exists [file join $long here.txt]} 1
    "a script with a long path runs"
    {string trim [dict get [run -- [file join $long script.cmd] {a & b}] out]} {script "a & b"}
} {
    set failed [catch $script result options]
    check $label [expr {$has_short_names ? $result eq $answer : $failed &&
        [dict get $options -errorcode] eq {MACHTELD RUN launch} && [string match "*Windows error 206*" $result]}]
}
check "a program with a long path runs" [expr {[dict get [run -- [file join $long tool.exe] exit 7] exit] == 7}]
foreach folder [list [file join $WORK missing] [file join $long missing] C:/[string repeat \u4e16 400]] {
    set failed [catch {run -dir $folder -- $FIXTURE ok x} message options]
    check "a missing folder of [string length $folder] characters is named in the error" [expr {
        $failed && [dict get $options -errorcode] eq {MACHTELD RUN launch} &&
        [string first "in \"$folder\": Windows error 267" $message] > 0}]
}

# A caller-supplied Unicode environment block must preserve unrelated inherited
# entries, replace names case-insensitively, and sort the complete merged block
# in Windows' case-insensitive ordinal order. The fixture validates every entry
# in its raw GetEnvironmentStringsW block and prints these probes in block order;
# reverse option order makes a mere append implementation fail visibly.
set ::env(MACHTELD_ENV_INHERITED) inherited
set ::env(MACHTELD_ENV_REPLACED) parent
set result [run -env [list \
    ZZZ_MACHTELD_ENV end \
    machteld_env_replaced overridden \
    MMM_MACHTELD_ENV middle \
    AAA_MACHTELD_ENV begin] -- \
    $FIXTURE environment-order \
    AAA_MACHTELD_ENV MACHTELD_ENV_INHERITED MACHTELD_ENV_REPLACED \
    MMM_MACHTELD_ENV ZZZ_MACHTELD_ENV]
unset ::env(MACHTELD_ENV_INHERITED) ::env(MACHTELD_ENV_REPLACED)
check "custom environment is merged, overridden, and ordinally sorted" [expr {
    [dict get $result status] eq "ok" &&
    [split [string trim [dict get $result out]] "\n"] eq [list \
        AAA_MACHTELD_ENV=begin \
        MACHTELD_ENV_INHERITED=inherited \
        machteld_env_replaced=overridden \
        MMM_MACHTELD_ENV=middle \
        ZZZ_MACHTELD_ENV=end]
}]

# Windows limits neither a variable nor the environment as a whole. Inherited and
# set ones together are far beyond the 32768 characters of older versions here.
set ::env(MACHTELD_LARGE_A) [string repeat a 30000]
set ::env(MACHTELD_LARGE_B) [string repeat b 30000]
try {
    set many {}
    for {set index 0} {$index < 2000} {incr index} { lappend many MACHTELD_MANY_[expr {$index * 7919 % 2003}] $index }
    set result [run -env [list MACHTELD_LARGE_C [string repeat c 40000] machteld_large_a short {*}$many] -- \
        $FIXTURE environment-order MACHTELD_LARGE_A MACHTELD_LARGE_B MACHTELD_LARGE_C MACHTELD_MANY_1999]
} finally { unset ::env(MACHTELD_LARGE_A) ::env(MACHTELD_LARGE_B) }
check "an environment may have any size" [expr {
    [dict get $result status] eq "ok" &&
    [lmap line [split [string trim [dict get $result out]] \n] {string length $line}] eq {22 30017 40017 23}}]
foreach {label script code text} [list \
    "one name twice, in any case" {run -env {Path a PATH b} -- x} {RUN badvalue} {-env names "PATH" twice*} \
    "a name with an equals sign" {run -env {a=b c} -- x} {RUN badvalue} {bad name "a=..." in -env*} \
    "a name that is empty" {run -env {{} c} -- x} {RUN badvalue} {bad name "" in -env*} \
    "a name without a value" {run -env {name secret lonely} -- x} {RUN badvalue} {bad -env: expected a dictionary*} \
    "a value with NUL" {run -env [list name a\0b] -- x} {RUN badvalue} {the value of "name" in -env contains NUL} \
    "an argument with NUL" {child start -- cmd.exe a\0b} {CHILD badvalue} {word 2 of the command contains NUL} \
    "a folder with NUL" {detach -dir a\0b -- x} {DETACH badvalue} {the folder in -dir contains NUL} \
    "a folder with half a character" {run -dir C:/\ud83d -- cmd.exe} {RUN badvalue} {the folder in -dir is not valid Unicode} \
    "a program with half a character" {pty spawn -- \ud83d} {PTY badvalue} {word 1 of the command is not valid Unicode} \
    "an argument with half a character" {child start -- cmd.exe \ud83d} {CHILD badvalue} {word 2 of the command is not valid Unicode} \
    "a duration without its unit" {run -timeout 5 -- x} {RUN badvalue} {bad -timeout "5": expected a duration*} \
    "a duration that is too long" {run -timeout 2000h -- x} {RUN badvalue} {*4294967294ms} \
    "a size that is none" {child start -mem much -- x} {CHILD badvalue} {bad -mem "much": expected a size*} \
    "a word that is not in the list" {run -console maybe -- x} {RUN badvalue} {bad -console "maybe": expected default or none} \
    "an unknown option" {detach -timeout 5s -- x} {DETACH usage} {unknown option "-timeout": expected -arg0, -dir, -env, or --*} \
    "an option without its value" {run -dir} {RUN usage} {option -dir needs a value} \
    "no command" {pty spawn -mem 1M} {PTY usage} {usage: pty spawn*} \
    "a token of nobody" {child info child#x} {CHILD nohandle} {no child "child#x" in this interpreter} \
    "an unknown subcommand" {watch look} {WATCH usage} {unknown subcommand "look": expected start,*}] {
    set failed [catch {eval $script} message options]
    check "the error for $label says what was wrong" [expr {
        $failed && [dict get $options -errorcode] eq [list MACHTELD {*}$code] && [string match $text $message]}]
}

# Programs put passwords into the environment of others, and errors into logs.
foreach pairs [list {name secret lonely} {KEY=secret OTHER=secret} [list name secret\0] {name secret NAME secret}] {
    catch {run -env $pairs -- x} message
    check "no error about -env shows a value ($message)" [expr {$message ne {} && [string first secret $message] < 0}]
}

set ::callback_lines {}
set result [run -onout {lappend ::callback_lines} -- cmd /c "echo one&echo two"]
check "run stdout callback remains supported" [expr {$::callback_lines eq {one two}}]
check "callback-owned stdout is not also buffered" [expr {[dict get $result out] eq ""}]

# Default capture is deliberately bounded rather than an accidental unbounded
# allocation surface. Both readers must keep draining after their retained
# prefix fills, and the result must disclose each truncated stream.
set result [run -- $FIXTURE flood-capture]
check "run retains exactly 1 MiB of each captured stream" [expr {
    [string length [dict get $result out]] == 1048576 &&
    [string length [dict get $result err]] == 1048576}]
check "run discloses both truncated streams" [expr {
    [dict get $result truncated] eq {out err}}]
check "run retains the first bytes of truncated streams" [expr {
    [string index [dict get $result out] end] eq "O" &&
    [string index [dict get $result err] end] eq "E"}]

# A payload substantially larger than an anonymous pipe buffer exercises the
# write/read interlock and short WriteFile completions. Exact echoing also makes
# truncation or an early stdin close visible.
set input [string repeat 0123456789abcdef 24576]
set result [run -stdin $input -- $FIXTURE stdin-echo]
check "large stdin is written completely" [expr {[dict get $result out] eq $input}]
check "large stdin byte count is exact" [expr {
    [string trim [dict get $result err]] eq "BYTES:[string length $input]"}]

# -stdin follows the byte rule shared with hash, store, and http post: a
# bytearray is written exactly, any other value as UTF-8. 0.20 wrote the string
# representation, so every high byte of a bytearray went out as two UTF-8 bytes.
set stdin_bytes [binary format H* 000180ff4142007f]
set result [run -stdin $stdin_bytes -- $FIXTURE stdin-echo]
check "run -stdin writes a bytearray byte-for-byte" [expr {
    [binary encode hex [dict get $result out]] eq "000180ff4142007f"}]
set stdin_text "hëllö 世界\n"
set result [run -stdin $stdin_text -- $FIXTURE stdin-echo]
check "run -stdin writes a string as UTF-8" [expr {
    [dict get $result out] eq [encoding convertto utf-8 $stdin_text]}]
set result [run -stdin "a\0b" -- $FIXTURE stdin-echo]
check "run -stdin writes a string's NUL as one byte" [expr {
    [binary encode hex [dict get $result out]] eq "610062"}]

# A child may leave its input unread, or close it. That is no failure: its result
# counts. Up to 4096 bytes fitted in the pipe, which hid this once.
foreach size {4096 4097 70000 4194304} {
    set failed [catch {run -timeout 20s -stdin [string repeat x $size] -- $FIXTURE exit 3} result]
    check "a child that ignores $size bytes of input keeps its exit code" [expr {
        !$failed && [dict get $result status] eq "error" && [dict get $result exit] == 3}]
}
set failed [catch {run -timeout 20s -stdin "first line\n[string repeat y 4194304]" -- $FIXTURE read-line} result]
check "a child that reads one line of a large input keeps its answer" [expr {
    !$failed && [dict get $result status] eq "ok" && [dict get $result out] eq "first line"}]
set failed [catch {run -timeout 20s -stdin [string repeat x 4194304] -- $FIXTURE close-stdin} result]
check "a child that closes its input may go on" [expr {
    !$failed && [dict get $result status] eq "ok" && [dict get $result out] eq "went on"}]
set token [child start -timeout 20s -stdin [string repeat x 4194304] -- $FIXTURE exit 3]
set results [lmap round {1 2} {catch {child wait $token} result; dict getdef $result exit $result}]
child close $token
check "child start treats unread input in the same way" [expr {$results eq {3 3}}]

# Killing what has already ended changes nothing: a Stop button that comes a
# moment too late must not turn a finished build into a killed one.
foreach {mode status exit} {ok ok 0 fail error 7} {
    set token [child start -timeout 20s -- $FIXTURE $mode payload]
    wait $token
    child kill $token 99
    set result [child wait $token]
    child close $token
    check "child kill after the end leaves the result alone ($mode)" [expr {
        [dict get $result status] eq $status && [dict get $result exit] == $exit}]
}
set token [child start -timeout 20s -- $FIXTURE hang 20000]
child kill $token 99
child kill $token 98
set result [child wait $token]
child close $token
check "child kill ends a running child with the given code" [expr {
    [dict get $result status] eq "killed" && [dict get $result exit] == 99}]

# Channel mode gives EOF ownership to the caller. Closing stdin after the last
# request lets an EOF-driven child finish; wait itself deliberately does not
# close a protocol channel behind the caller's back.
set token [child start -channels -- $FIXTURE stdin-echo]
set channels [child info $token]
set channel_input [binary format H* 000180ff4142007f]
puts -nonewline [dict get $channels stdin] $channel_input
flush [dict get $channels stdin]
chan close [dict get $channels stdin]
set result [child wait $token -timeout 5s]
set channel_out [read [dict get $channels stdout]]
set channel_err [read [dict get $channels stderr]]
check "closing child channel stdin delivers EOF and permits completion" [expr {
    [dict get $result status] eq "ok"}]
check "channel-mode stdin/stdout preserve arbitrary bytes" [expr {
    [binary encode hex $channel_out] eq [binary encode hex $channel_input]}]
check "channel child reports exact input byte count" [expr {
    [string trim $channel_err] eq "BYTES:8"}]
child close $token

# The inner Machteld always starts attached to a ConPTY, including on a headless
# runner. GetConsoleCP detects an attached console even when it has no window.
set console_script [file join $WORK console-parent.tcl]
set report [file join $WORK console-report.txt]
set channel [open $console_script w]
puts $channel {package require machteld}
puts $channel {
    lassign $argv fixture report
    set states {}
    foreach options {{} {-console default} {-console none}} {
        set token [child start {*}$options -timeout 10s -- $fixture console-state]
        try { lappend states [child wait $token] } finally { child close $token }
    }
    foreach options {{} {-console default} {-console none}} {
        lappend states [run {*}$options -timeout 10s -- $fixture console-state]
    }
    set ch [open "$report.tmp" w]
    try { puts $ch $states } finally { close $ch }
    file rename "$report.tmp" $report
}
close $channel
set console_parent [pty spawn -- $MT $console_script $FIXTURE $report]
try {
    if {![wait_for_file $report 15000]} { error "console attachment probe did not finish" }
    lassign [slurp $report] omitted explicit quiet runOmitted runExplicit runQuiet
    set control [dict get $omitted out]
    set detached [dict get $quiet out]
    check "ordinary and explicit default children retain the parent's console" [expr {
        [dict get $omitted status] eq "ok" && [dict get $explicit status] eq "ok" &&
        $control eq [dict get $explicit out] && [dict get $control codepage] > 0}]
    check "console-free child has no console, stays supervised, and writes both pipes" [expr {
        [dict get $quiet status] eq "ok" && [dict get $detached codepage] == 0 &&
        ![dict get $detached window] && [dict get $detached job] &&
        [string trim [dict get $quiet err]] eq "console probe"}]
    check "run treats the console as child start does" [expr {
        [dict get $runOmitted out] eq $control && [dict get $runExplicit out] eq $control &&
        [dict get $runQuiet out] eq $detached && [dict get $runQuiet status] eq "ok"}]
} finally { pty close $console_parent }

# A host without a console, such as a program with windows only. A console
# program that it starts, and what that one starts in turn, gets a console but
# no window: nothing may flash on the screen.
set windowless [file join $WORK no-console-parent.tcl]
set channel [open $windowless w]
puts $channel {package require machteld
    lassign $argv fixture
    fconfigure stdout -translation lf -buffering none
    foreach {name command} [list \
        plain       [list run -- $fixture console-state] \
        default     [list run -console default -- $fixture console-state] \
        none        [list run -console none -- $fixture console-state] \
        grandchild  [list run -- $::env(ComSpec) /d /c $fixture console-state] \
        callback    [list run -onerr list -- $fixture console-state]] {
        puts [list $name [string trim [dict get [{*}$command] out]]]
    }
    foreach {name options} {child {} hidden {-window hidden}} {
        set token [child start {*}$options -- $fixture console-state]
        puts [list $name [string trim [dict get [child wait $token] out]]]
        child close $token
    }
    puts -nonewline "inherit "
    run -inherit -- $fixture console-state
}
close $channel
set token [child start -console none -timeout 60s -- $MT $windowless $FIXTURE]
try { set result [child wait $token] } finally { child close $token }
set states {}
foreach line [split [string trim [dict get $result out]] \n] {
    dict set states [lindex $line 0] [expr {[llength $line] == 2 ? [lindex $line 1] : [lrange $line 1 end]}]
}
foreach {name shared} {plain 1 default 1 callback 1 child 1 hidden 1 inherit 1 grandchild 2} {
    set state [dict getdef $states $name {codepage 0 window 1 shared 0}]
    check "under a host without a console a program has one without a window ($name)" [expr {
        [dict get $state codepage] > 0 && ![dict get $state window] && [dict get $state shared] == $shared}]
}
check "-console none also means none under a host without a console" [expr {
    [dict get [dict getdef $states none {codepage 1}] codepage] == 0}]

# A caller's observation timeout is not a process deadline. A short wait must
# return a running snapshot and leave the supervised job alive.
set token [child start -- $FIXTURE hang 5000]
set child_pid [dict get [child info $token] pid]
set result [child wait $token -timeout 50ms]
check "child wait timeout returns a running snapshot" [expr {
    [dict get $result status] eq "running"}]
check "child wait timeout does not kill the child" [expr {
    ![catch {mtps info $child_pid}]}]
child kill $token
child wait $token
set close_result [child close $token]
check "child close is successful best-effort teardown" [expr {
    $close_result eq "" && $token ni [child list]}]
check "child close rejects an already-released token" [expr {
    [errcode_of [list child close $token]] eq {MACHTELD CHILD nohandle}}]

# The archived run-probe failure: the direct parent exits while its descendant
# retains both capture-pipe write handles. Without a timeout, run owns the whole
# job and therefore waits for EOF and returns the descendant's output.
set descendant_pidfile [file join $WORK descendant-no-timeout.pid]
set started [clock milliseconds]
set result [run -- $FIXTURE descendant-parent 900 $descendant_pidfile]
set elapsed [expr {[clock milliseconds] - $started}]
check "run waits for descendant-held stdout/stderr" [expr {$elapsed >= 650 && $elapsed < 5000}]
check "descendant stdout reaches the result" [string match *DESCENDANT-OUT* [dict get $result out]]
check "descendant stderr reaches the result" [string match *DESCENDANT-ERR* [dict get $result err]]
check "descendant PID was reported" [wait_for_file $descendant_pidfile]
set descendant_pid [expr {[file exists $descendant_pidfile] ? [string trim [slurp $descendant_pidfile]] : ""}]
check "completed descendant is dead" [expr {$descendant_pid ne "" && [wait_for_dead $descendant_pid]}]

# With a timeout, the same held pipes must not make run wait for natural EOF.
# The timeout kills the entire job and retains output written before the kill.
# Reserve time for two Windows process starts and the parent's PID report.
# The descendant's natural exit is well beyond the maximum accepted duration.
set descendant_pidfile [file join $WORK descendant-timeout.pid]
set started [clock clicks -milliseconds]
set result [run -timeout 3s -- $FIXTURE descendant-parent 12000 $descendant_pidfile]
set elapsed [expr {[clock clicks -milliseconds] - $started}]
check "descendant-held pipes honor run timeout" [expr {$elapsed >= 2700 && $elapsed < 7000}]
check "descendant-held pipe reports timeout" [expr {[dict get $result status] eq "timeout"}]
check "tree timeout keeps the already-exited root process code" [expr {
    [dict get $result exit] == 0}]
check "pre-timeout stdout is retained" [string match *PARENT-OUT* [dict get $result out]]
check "pre-timeout stderr is retained" [string match *PARENT-ERR* [dict get $result err]]
check "timed descendant PID was reported" [wait_for_file $descendant_pidfile]
set descendant_pid [expr {[file exists $descendant_pidfile] ? [string trim [slurp $descendant_pidfile]] : ""}]
check "run timeout kills the descendant" [expr {$descendant_pid ne "" && [wait_for_dead $descendant_pid]}]

# Tools such as compilers leave a server behind. With -wait root the call ends
# with the program itself, and the server with the call. The descendant here
# would live for a minute.
foreach {label options} {
    "run -wait root" {} "run -wait root with a callback" {-onout {lappend ::callback_lines}}
} {
    set descendant_pidfile [file join $WORK "wait-root-[string length $label].pid"]
    set callback_lines {}
    set result [run -timeout 50s -wait root {*}$options -- $FIXTURE descendant-parent 60000 $descendant_pidfile]
    set descendant_pid [string trim [slurp $descendant_pidfile]]
    check "$label returns with the program itself" [expr {
        [dict get $result status] eq "ok" && [dict get $result exit] == 0 &&
        "PARENT-OUT\n" eq [expr {$callback_lines eq {} ? [dict get $result out] : "[join $callback_lines \n]\n"}] &&
        [dict get $result err] eq "PARENT-ERR\n"}]
    check "$label ends what the program left behind" [wait_for_dead $descendant_pid]
}
check "run -wait root keeps the exit code" [expr {
    [dict get [run -wait root -- $FIXTURE fail x] exit] == 7}]
check "the deadline also holds for the program itself" [expr {
    [dict get [run -timeout 300ms -wait root -- $FIXTURE hang 20000] status] eq "timeout"}]
check "-wait takes tree or root, and is for run" [expr {
    [dict get [run -wait tree -- $FIXTURE ok x] status] eq "ok" &&
    [errcode_of {run -wait all -- $FIXTURE ok x}] eq {MACHTELD RUN badvalue} &&
    [errcode_of {child start -wait root -- $FIXTURE ok x}] eq {MACHTELD CHILD usage}}]

# Output that does not fit is cut off and listed in `truncated`, or an error for
# a caller that needs all of it.
foreach {label options stream} {
    "both streams" {} "standard output"
    "the stream without a callback" {-onout {string length}} "standard error"
} {
    set failed [catch {run {*}$options -truncate error -- $FIXTURE flood-capture} message opts]
    check "cut-off output can be an error: $label" [expr {
        $failed && [dict get $opts -errorcode] eq {MACHTELD RUN limit} &&
        [string match "$stream of \"$FIXTURE\" exceeds the 1048576 bytes*" $message]}]
}
check "output that fits is no error, and keeping the first part is the default" [expr {
    [dict get [run -truncate error -- $FIXTURE ok x] out] eq "x" &&
    [dict get [run -truncate keep -- $FIXTURE flood-capture] truncated] eq {out err} &&
    [errcode_of {run -truncate never -- $FIXTURE ok x}] eq {MACHTELD RUN badvalue}}]

# A child-start deadline is autonomous. Deliberately do not call child list,
# info, wait, or the generic wait command until well after the deadline.
set child_pidfile [file join $WORK autonomous-child.pid]
set token [child start -timeout 3s -env [list MACHTELD_TEST_PIDFILE $child_pidfile] -- \
           $FIXTURE hang 15000]
check "autonomous child reports its PID" [wait_for_file $child_pidfile]
set child_pid [expr {[file exists $child_pidfile] ? [string trim [slurp $child_pidfile]] : ""}]
after 3500
check "child deadline fires without observation" [expr {$child_pid ne "" && [wait_for_dead $child_pid]}]
set result [child wait $token]
check "autonomous deadline reason survives" [expr {[dict get $result status] eq "timeout"}]
child close $token

# Exact ensemble dispatch and arity prevent accidental expansion when a new
# subcommand shares a prefix. All three ensembles use their own error domain.
foreach {name script expected} {
    "child rejects abbreviated subcommand" {child sta -- cmd /c exit 0} {MACHTELD CHILD usage}
    "child list has exact arity" {child list extra} {MACHTELD CHILD usage}
    "child info requires a token" {child info} {MACHTELD CHILD usage}
    "pty rejects abbreviated subcommand" {pty sp -- cmd /c exit 0} {MACHTELD PTY usage}
    "pty rejects unknown subcommand" {pty teleport} {MACHTELD PTY usage}
    "pty list has exact arity" {pty list extra} {MACHTELD PTY usage}
    "pty send requires token and bytes" {pty send} {MACHTELD PTY usage}
    "watch rejects abbreviated subcommand" {watch sta .} {MACHTELD WATCH usage}
    "watch list has exact arity" {watch list extra} {MACHTELD WATCH usage}
    "watch info requires a token" {watch info} {MACHTELD WATCH usage}
} {
    check $name [expr {[errcode_of $script] eq $expected}]
}

# Options outside each command's implemented contract must be errors, never
# accepted no-ops. `run` keeps callbacks; asynchronous child, detach and PTY do
# not pretend to implement them.
foreach {name script expected} [list \
    "child rejects unknown console policies" [list child start -console hidden -- $FIXTURE ok x] {MACHTELD CHILD badvalue} \
    "run rejects unknown console policies" [list run -console hidden -- $FIXTURE ok x] {MACHTELD RUN badvalue} \
    "child rejects run-only callback" [list child start -onout puts -- $FIXTURE ok x] {MACHTELD CHILD usage} \
    "detach rejects run-only timeout" [list detach -timeout 1s -- $FIXTURE ok x] {MACHTELD DETACH usage} \
    "pty rejects run-only stdin" [list pty spawn -stdin x -- $FIXTURE ok x] {MACHTELD PTY usage}] {
    check $name [expr {[errcode_of $script] eq $expected}]
}

# A desktop of our own: one for all programs of an interpreter, never the one on
# the screen, and gone with the interpreter. What programs show there, and how to
# see it, is tested in child_desktop_test.tcl.
proc desktop_of {args} { return [dict get [run {*}$args -- $::FIXTURE desktop-name] out] }
proc desktop_exists {name} { return [dict get [run -- $::FIXTURE desktop-exists $name] out] }
set ours [desktop_of]
set private [desktop_of -desktop private]
check "-desktop private is another desktop ($private)" [expr {
    $private ne $ours && $private ne {} && [desktop_of -desktop default] eq $ours}]
set token [child start -desktop private -- $FIXTURE desktop-name]
check "all programs of an interpreter share it" [expr {
    [dict get [child wait $token] out] eq $private && [desktop_exists $private]}]
child close $token
set other [interp create]
try {
    interp eval $other {load {} machteldproc}
    interp eval $other [list ::machteld::child start -desktop private -- $FIXTURE hang 60000]
    set theirs [dict get [interp eval $other [list ::machteld::run -desktop private -- $FIXTURE desktop-name]] out]
    check "another interpreter has one of its own" [expr {$theirs ni [list $ours $private] && [desktop_exists $theirs]}]
} finally { interp delete $other }
for {set round 0} {$round < 200 && [desktop_exists $theirs]} {incr round} { after 20 }
check "it is gone with its interpreter" [expr {![desktop_exists $theirs] && [desktop_exists $private]}]
set state [dict get [run -desktop private -- $FIXTURE console-state] out]
check "a console program there has a console of its own, without a window" [expr {
    [dict get $state codepage] > 0 && ![dict get $state window] && [dict get $state shared] == 1}]
check "-desktop takes default or private, and private shows nothing" [expr {
    [errcode_of {run -desktop mine -- $FIXTURE ok x}] eq {MACHTELD RUN badvalue} &&
    [errcode_of {child start -desktop private -window visible -- $FIXTURE ok x}] eq {MACHTELD CHILD usage} &&
    [errcode_of {detach -desktop private -- $FIXTURE ok x}] eq {MACHTELD DETACH usage}}]
set token [child start -- $FIXTURE hang 20000]
check "a program without a window has no photograph" [expr {
    [errcode_of {child photo $token}] eq {MACHTELD CHILD notfound} &&
    [errcode_of {child photo $token -class}] eq {MACHTELD CHILD usage} &&
    [errcode_of {child photo $token -name x}] eq {MACHTELD CHILD usage} &&
    [errcode_of {child photo $token -class {}}] eq {MACHTELD CHILD badvalue}}]
child close $token

# A token belongs to one interpreter and is unique in the process. In another
# interpreter, which has a child, a pty and a watch of its own, it names nothing:
# it must not stand for one of those.
set other [interp create]
try {
    interp eval $other {load {} machteldproc}
    set starts [list "child start -- {$FIXTURE} hang 20000" "pty spawn -- {$FIXTURE} hang 20000" "watch start {$WORK}"]
    set mine [lmap start $starts {eval $start}]
    set theirs [lmap start $starts {interp eval $other ::machteld::$start}]
    check "no token is given twice in a process" [expr {
        [llength [lsort -unique [concat $mine $theirs]]] == 6}]
    foreach {verb mineOne theirOne} [list child {*}[lmap l [list $mine $theirs] {lindex $l 0}] \
            pty {*}[lmap l [list $mine $theirs] {lindex $l 1}] watch {*}[lmap l [list $mine $theirs] {lindex $l 2}]] {
        set code [list MACHTELD [string toupper $verb] nohandle]
        check "a $verb token of another interpreter is refused" [expr {
            [errcode_of [list $verb info $theirOne]] eq $code && [errcode_of [list $verb close $theirOne]] eq $code &&
            [errcode_of [list interp eval $other ::machteld::$verb close $mineOne]] eq $code}]
    }
    check "what the tokens stand for is untouched" [expr {
        [dict get [child info [lindex $mine 0]] running] &&
        [dict get [interp eval $other ::machteld::child info [lindex $theirs 0]] running]}]
    foreach verb {child pty watch} token $mine { $verb close $token }
} finally { interp delete $other }

check "wait -any requires handles" [expr {
    [errcode_of {wait -any}] eq {MACHTELD WAIT usage}}]
check "wait rejects unknown handle" [expr {
    [errcode_of {wait -any child#999999}] eq {MACHTELD WAIT nohandle}}]

# Nothing that a child starts leaves its job, unless the child was started with
# -breakaway allow. The fixture asks Windows for a process outside its job. Such
# a process waits for a file that the test makes, so nothing here is a race.
proc go_path {name} { return [file join $::WORK $name.go] }
proc go {name} { close [open [go_path $name] w] }
proc marked_by {name pid} {
    set path [file join $::WORK $name]
    go $name
    return [expr {[wait_for_file $path 20000] && [string trim [slurp $path]] eq $pid}]
}
set result [run -timeout 20s -- $FIXTURE leave-job [file join $WORK denied] [go_path denied]]
check "a process outside the job is refused by default" [expr {
    [dict get $result status] eq "ok" && [string trim [dict get $result out]] eq "REFUSED:5"}]
foreach {options breakaway} {{} 0 {-breakaway deny} 0 {-breakaway allow} 1} {
    set limits [string trim [dict get [run {*}$options -mem 96M -cpu 20s -- $FIXTURE job-limits] out]]
    check "a job {$options} ends with us, has its caps and says whether it lets go" [expr {
        $limits eq "kill 1 breakaway $breakaway memory 100663296 cpu 200000000"}]
}
foreach {name launch} [list \
    left-run {run -timeout 20s} \
    left-child {apply {{args} {
        set token [child start -timeout 20s {*}$args]
        try { return [child wait $token] } finally { child close $token }
    }}}] {
    set result [{*}$launch -breakaway allow -- $FIXTURE leave-job [file join $WORK $name] [go_path $name]]
    set left {}
    regexp {^LEFT:([0-9]+)} [dict get $result out] -> left
    check "with -breakaway allow a process leaves, and nobody waits for it ($name)" [expr {
        [dict get $result status] eq "ok" && $left ne {} && ![catch {mtps info $left}]}]
    check "what left works on after its job is gone ($name)" [marked_by $name $left]
}
# A program that left can still hold the pipes it inherited. Its output is not the
# child's any more: neither run nor child close waits for it.
set result [run -timeout 20s -breakaway allow -- $FIXTURE leave-holding [file join $WORK holder] [go_path holder]]
set left {}
regexp {^LEFT:([0-9]+)} [dict get $result out] -> left
check "run does not wait for a pipe that a program outside the job holds" [expr {
    [dict get $result status] eq "ok" && $left ne {} && [marked_by holder $left]}]
set token [child start -timeout 20s -breakaway allow -- $FIXTURE leave-holding [file join $WORK holder2] [go_path holder2]]
set result [child wait $token]
child close $token
set left {}
regexp {^LEFT:([0-9]+)} [dict get $result out] -> left
check "neither does child start" [expr {$left ne {} && [marked_by holder2 $left]}]

# What a child has written so far can be looked at while it writes on. Every look
# has to be a beginning of the next one.
set token [child start -timeout 20s -- $FIXTURE flood-capture]
set seen {}
set grows 1
for {set look 0} {$look < 200} {incr look} {
    set result [child wait $token -timeout 0ms]
    set out [dict get $result out]
    if {![string equal -length [string length $seen] $seen $out] || [string length $out] < [string length $seen]} { set grows 0 }
    set seen $out
    if {[dict get $result status] ne "running"} break
}
set result [child wait $token]
child close $token
check "looking at a running child never shows torn output" [expr {
    $grows && [string length [dict get $result out]] == 1048576}]
check "-breakaway takes deny or allow" [expr {
    [errcode_of {run -breakaway yes -- $FIXTURE ok x}] eq {MACHTELD RUN badvalue} &&
    [errcode_of {child start -breakaway 1 -- $FIXTURE ok x}] eq {MACHTELD CHILD badvalue} &&
    [errcode_of {detach -breakaway allow -- $FIXTURE ok x}] eq {MACHTELD DETACH usage}}]

# detach inside a program that Machteld started: refused with the reason while
# that program may let nothing go, and a program of its own once it may.
set launcher [file join $WORK detach-launcher.tcl]
set channel [open $launcher w]
puts $channel {package require machteld
    lassign $argv fixture marker go
    if {[catch {detach -- $fixture await-marker $marker $go} result options]} {
        puts [list denied [dict get $options -errorcode] $result]
        exit 3
    }
    puts [list ok $result]
}
close $channel
set outer [run -timeout 30s -- $MT $launcher $FIXTURE [file join $WORK shut] [go_path shut]]
set answer [string trim [dict get $outer out]]
check "detach in a closed job is refused and names the way to allow it" [expr {
    [dict get $outer exit] == 3 && [lrange $answer 0 1] eq {denied {MACHTELD DETACH launch}} &&
    [string match {*-breakaway allow*} [lindex $answer 2]]}]
go shut
after 300
check "a refused detach starts nothing" [expr {![file exists [file join $WORK shut]]}]
set outer [run -timeout 30s -breakaway allow -- $MT $launcher $FIXTURE [file join $WORK open] [go_path open]]
lassign [string trim [dict get $outer out]] answer daemon
check "detach works in a program started with -breakaway allow" [expr {
    [dict get $outer status] eq "ok" && $answer eq "ok" && ![catch {mtps info $daemon}]}]
check "the detached program outlives the one that started it" [marked_by open $daemon]

# The same from here. The job around this test may itself let nothing go; then
# the refusal has to be exact.
if {[catch {detach -- $FIXTURE await-marker [file join $WORK direct] [go_path direct]} daemon options]} {
    check "a direct detach that is denied says so" [expr {
        [dict get $options -errorcode] eq {MACHTELD DETACH launch}}]
} else {
    check "a direct detach returns the PID of a program that runs" [marked_by direct $daemon]
}

# A detached program shares nothing with the terminal of the one that started
# it: it has a console of its own, without a window, and goes on when the
# terminal is closed. Ending the pseudo-console is closing that terminal.
set launcher [file join $WORK detach-terminal.tcl]
set channel [open $launcher w]
puts $channel {package require machteld
    lassign $argv fixture report go started
    set pid [detach -- $fixture console-marker $report $go]
    set channel [open $started w]
    puts $channel $pid
    close $channel
    after 60000
}
close $channel
set report [file join $WORK terminal]
set started [file join $WORK terminal.started]
set terminal [pty spawn -breakaway allow -- $MT $launcher $FIXTURE $report [go_path terminal] $started]
try { set launched [wait_for_file $started 20000] } finally { pty close $terminal }
go terminal
check "a detached program goes on after its terminal is closed" [expr {
    $launched && [wait_for_file $report 20000]}]
set state [expr {[file exists $report] ? [slurp $report] : {codepage 0 window 1 shared 0}}]
check "a detached program has a console of its own without a window" [expr {
    [dict get $state codepage] > 0 && ![dict get $state window] && [dict get $state shared] == 1}]
# Interactive send/read semantics get their own terminal lane below. The
# default/headless lane checks lifecycle plus the redirected-parent binding
# gate, which needs no console at all.
set pty_token [pty spawn -- $FIXTURE ok pty]
check "pty spawn returns a token" [string match pty#* $pty_token]
check "pty token is listed" [expr {$pty_token in [pty list]}]
pty close $pty_token
check "pty close releases the token" [expr {$pty_token ni [pty list]}]

# The size of the terminal, at the start and later, and the exit code.
proc pty_end {token {key running} {value 0}} {
    for {set round 0} {$round < 1000 && [dict get [pty info $token] $key] ne $value} {incr round} { after 20 }
    return [pty info $token]
}
set pty_token [pty spawn -- $FIXTURE terminal-size 1 1]
check "a terminal has 80 columns and 25 rows unless told otherwise" [expr {
    [pty expect $pty_token -timeout 20s {{*FIRST 80x25*} {expr 1} timeout {expr 0}}] &&
    [dict get [pty info $pty_token] winsize] eq {80 25}}]
check "the exit code is empty while the program runs" [expr {[dict get [pty info $pty_token] exit] eq {}}]
pty close $pty_token
set pty_token [pty spawn -winsize {100 30} -- $FIXTURE terminal-size 132 43]
check "-winsize sets the size at the start" [expr {
    [pty expect $pty_token -timeout 20s {{*FIRST 100x30*} {expr 1} timeout {expr 0}}] &&
    [dict get [pty info $pty_token] winsize] eq {100 30}}]
pty resize $pty_token {132 43}
check "pty resize changes it while the program runs" [expr {
    [pty expect $pty_token -timeout 20s {{*THEN 132x43*} {expr 1} timeout {expr 0}}] &&
    [dict get [pty info $pty_token] winsize] eq {132 43}}]
set state [pty_end $pty_token]
check "the exit code can be read when the program has ended" [expr {[dict get $state exit] == 9}]
foreach size {{} 80 {80 25 1} {0 25} {80 -1} {80 32768} {wide high}} {
    check "a terminal of size {$size} is refused" [expr {
        [errcode_of {pty resize $pty_token $size}] eq {MACHTELD PTY badvalue} &&
        [errcode_of {pty spawn -winsize $size -- $FIXTURE ok x}] eq {MACHTELD PTY badvalue}}]
}
check "a refused size changes nothing" [expr {[dict get [pty info $pty_token] winsize] eq {132 43}}]
pty close $pty_token
set pty_token [pty spawn -- $FIXTURE exit 259]
check "an exit code of 259 is not taken for a running program" [expr {[dict get [pty_end $pty_token] exit] == 259}]
pty close $pty_token
set descendant_pidfile [file join $WORK pty-descendant.pid]
set pty_token [pty spawn -- $FIXTURE descendant-parent 60000 $descendant_pidfile]
set state [pty_end $pty_token exit 0]
check "a program can end before what it started" [expr {[dict get $state exit] == 0 && [dict get $state running]}]
pty close $pty_token
check "pty close ends what the program left behind" [wait_for_dead [string trim [slurp $descendant_pidfile]]]
check "pty resize has its errors" [expr {
    [errcode_of {pty resize nope {80 25}}] eq {MACHTELD PTY nohandle} && [errcode_of {pty resize}] eq {MACHTELD PTY usage}}]

# A program that writes much at once: the pieces that read gives end anywhere in
# the output, but never within a character.
set pty_writer [file join $WORK pty-writer.tcl]
set channel [open $pty_writer w]
puts $channel {package require machteld
    chan configure stdout -buffering full -buffersize 1000000
    for {set line 0} {$line < 400} {incr line} { puts [string repeat \u2500 79] }
    flush stdout
}
close $channel
set pty_token [pty spawn -- $MT $pty_writer]
set torn 0
set whole 0
for {set ended 0} {!$ended} {} {
    set ended [expr {![dict get [pty info $pty_token] running]}]
    # After the end a moment for the rest; before it, one for the pipe to fill.
    while {[set piece [pty read $pty_token -timeout 300ms]] ne {}} {
        incr torn [regexp {[\u0080-\u00ff\ufffd]} $piece]
        incr whole [regexp -all \u2500 $piece]
        after 5
    }
}
pty close $pty_token
check "no piece of terminal output ends within a character ($torn torn, $whole whole)" [expr {$torn == 0 && $whole == 31600}]

# A pty child's stdio must bind to the pseudoconsole even when the PARENT's own
# stdio is not a console. CreateProcess duplicates a parent's non-console std
# handles into a console child even with bInheritHandles=FALSE, so a pty launch
# that leaves the std-handle fields unset sends the child's bytes into the
# parent's own pipe or file (CI, `run` capture, hidden launches) while
# `pty read` sees only VT initialization. The inner parent below runs with both
# stdio streams captured by `run` -- exactly that hostile redirection -- and
# reports only the COUNT of canary lines `pty read` collected, never the canary
# itself, so a single canary byte on either captured stream is a leak.
set pty_leaf [file join $WORK pty-redirect-leaf.tcl]
set channel [open $pty_leaf w]
puts $channel {package require machteld}
puts $channel {for {set i 0} {$i < 300} {incr i} { puts MACHTELD-PTY-CANARY }}
close $channel
set pty_parent [file join $WORK pty-redirect-parent.tcl]
set channel [open $pty_parent w]
puts $channel {package require machteld}
puts $channel {
    set token [pty spawn -- [info nameofexecutable] [lindex $argv 0]]
    set collected ""
    set deadline [expr {[clock milliseconds] + 30000}]
    while {[clock milliseconds] < $deadline} {
        append collected [pty read $token -timeout 200ms]
        if {[regexp -all {MACHTELD-PTY-CANARY} [pty strip $collected]] >= 300} break
    }
    catch {pty close $token}
    puts stderr "PTY-REDIRECT-REPORT canary-lines=[regexp -all {MACHTELD-PTY-CANARY} [pty strip $collected]]"
}
close $channel
set result [run -timeout 60s -- $MT $pty_parent $pty_leaf]
check "pty parent with redirected stdio completes" [expr {
    [dict get $result status] eq "ok"}]
check "redirected parent stdout stays byte-clean of the pty child" [expr {
    [dict get $result out] eq ""}]
set pty_lines -1
regexp {PTY-REDIRECT-REPORT canary-lines=(\d+)} [dict get $result err] -> pty_lines
check "pty read collects the child's output despite parent redirection" [expr {
    $pty_lines >= 300}]

# Each non-empty send uses a private duplicate of the PTY input handle while its
# writer is alive. Repeated small writes make failure to close that duplicate a
# large, deterministic process-handle increase without filling either pipe.
set pty_handle_probe [pty spawn -- $FIXTURE stdin-line-count]
set handles_before [own_handle_count]
for {set index 0} {$index < 128} {incr index} {
    pty send $pty_handle_probe X
}
set handles_after [own_handle_count]
pty send $pty_handle_probe "\r\n"
catch {pty close $pty_handle_probe}
check "repeated PTY sends release their private writer handles" [expr {
    $handles_before >= 0 && $handles_after >= 0 &&
    $handles_after <= $handles_before + 8}]

# A synchronous send must service ConPTY's output at the same time: cooked
# console input is echoed before the final newline reaches the child, and a
# full output pipe would otherwise stop ConHost from consuming more input. Run
# the regression under a supervised outer timeout so a future circular wait is
# a bounded failure rather than a hung test lane. The sentinels prove that bytes
# drained to break backpressure remain available to `pty read` in order. Each
# pipe holds 4 KiB, so this is ample. It is not more because ConHost draws the
# whole input line anew for every few characters: 128 KiB can take it minutes.
set pty_large [file join $WORK pty-large-send.tcl]
set channel [open $pty_large w]
puts $channel {package require machteld}
puts $channel {
    set token [pty spawn -- [lindex $argv 0] stdin-line-count]
    try {
        set payload "MACHTELD-PTY-BEGIN-"
        set markers {}
        for {set index 0} {$index < 16} {incr index} {
            set marker [format "<M%03d>" $index]
            lappend markers $marker
            append payload $marker [string repeat Q 1024]
        }
        append payload "-MACHTELD-PTY-END"
        pty send $token "$payload\r\n"
        set pending [dict get [pty info $token] pending]
        set observed ""
        set expected "PTY-BYTES:[string length $payload]"
        set deadline [expr {[clock milliseconds] + 30000}]
        while {[clock milliseconds] < $deadline &&
                ![string match *$expected* $observed]} {
            append observed [pty read $token -timeout 100ms]
        }
        set visible [pty strip $observed]
        set begin_index [string first MACHTELD-PTY-BEGIN- $visible]
        set end_index [string first -MACHTELD-PTY-END $visible]
        set summary_index [string first $expected $visible]
        set marker_index $begin_index
        set milestones [expr {$marker_index >= 0}]
        foreach marker $markers {
            set marker_index [string first $marker $visible $marker_index]
            if {$marker_index < 0} {
                set milestones 0
                break
            }
            incr marker_index [string length $marker]
        }
        puts [dict create pending $pending \
            complete [string match *$expected* $visible] \
            milestones $milestones \
            ordered [expr {$begin_index >= 0 && $end_index > $marker_index &&
                            $summary_index > $end_index}]]
    } finally {
        catch {pty close $token}
    }
}
close $channel
set result [run -timeout 90s -- $MT $pty_large $FIXTURE]
set pty_large_report [string trim [dict get $result out]]
set pty_large_valid [expr {
    [dict get $result status] eq "ok" &&
    ![catch {dict size $pty_large_report}]}]
foreach key {pending complete milestones ordered} {
    if {$pty_large_valid && ![dict exists $pty_large_report $key]} {
        set pty_large_valid 0
    }
}
check "large PTY send completes within a supervised bound" $pty_large_valid
check "large PTY send reports preserved pending output" [expr {
    $pty_large_valid && [dict get $pty_large_report pending] > 0}]
check "large PTY send reaches the child without truncation" [expr {
    $pty_large_valid && [dict get $pty_large_report complete]}]
check "large PTY send preserves drained output across the payload" [expr {
    $pty_large_valid && [dict get $pty_large_report milestones] &&
    [dict get $pty_large_report ordered]}]

if {[info exists ::env(MACHTELD_TEST_PTY_IO)] && $::env(MACHTELD_TEST_PTY_IO) eq "1"} {
    # Exercise the production retention ceiling honestly rather than through a
    # test-only knob. Cooked terminal echo means the writer cannot accept this
    # entire record without more than 8 MiB of output becoming readable.
    set pty_limit [file join $WORK pty-send-limit.tcl]
    set channel [open $pty_limit w]
    puts $channel {package require machteld}
    puts $channel {
        set token [pty spawn -- [lindex $argv 0] stdin-line-count]
        try {
            set payload [string repeat Z [expr {9 * 1024 * 1024}]]
            set caught [catch {pty send $token $payload} message options]
            unset payload
            set code [expr {$caught && [dict exists $options -errorcode]
                                ? [dict get $options -errorcode] : {}}]
            set pending [dict get [pty info $token] pending]
            set sample_length [string length [pty read $token]]
            set closed [expr {![catch {pty close $token}]}]
            if {$closed} { set token "" }
            puts [dict create caught $caught code $code pending $pending \
                sampleLength $sample_length closed $closed]
        } finally {
            if {$token ne ""} { catch {pty close $token} }
        }
    }
    close $channel
    set result [run -timeout 120s -- $MT $pty_limit $FIXTURE]
    set pty_limit_report [string trim [dict get $result out]]
    set pty_limit_valid [expr {
        [dict get $result status] eq "ok" &&
        ![catch {dict size $pty_limit_report}]}]
    foreach key {caught code pending sampleLength closed} {
        if {$pty_limit_valid && ![dict exists $pty_limit_report $key]} {
            set pty_limit_valid 0
        }
    }
    check "PTY send retention limit completes within a supervised bound" \
        $pty_limit_valid
    check "PTY send retention limit has its exact semantic error" [expr {
        $pty_limit_valid && [dict get $pty_limit_report caught] &&
        [dict get $pty_limit_report code] eq {MACHTELD PTY limit}}]
    check "PTY send retention limit preserves queued output" [expr {
        $pty_limit_valid && [dict get $pty_limit_report pending] >= 8 * 1024 * 1024 &&
        [dict get $pty_limit_report sampleLength] > 0 &&
        [dict get $pty_limit_report sampleLength] <= 8192}]
    check "PTY remains closable after its send retention limit" [expr {
        $pty_limit_valid && [dict get $pty_limit_report closed]}]

    # Redirected stdin is refused above by entry_test; a genuine terminal is
    # the one no-startup case that intentionally remains an interactive REPL.
    set repl [pty spawn -- $MT]
    pty send $repl "puts MACHTELD-REPL-OK\r\nexit\r\n"
    set observed ""
    set deadline [expr {[clock milliseconds] + 5000}]
    while {[clock milliseconds] < $deadline &&
            ![string match *MACHTELD-REPL-OK* $observed]} {
        append observed [pty read $repl -timeout 100ms]
    }
    check "console TTY without a startup file remains a REPL" [expr {
        [string match *MACHTELD-REPL-OK* $observed]}]
    catch {pty close $repl}
}

# Tcl's file delete -force leaves a tree with such long paths, and does not say so.
run -- $env(ComSpec) /d /c rd /s /q \\\\?\\[file nativename $WORK]
check "the test leaves nothing behind" [expr {![file exists $WORK]}]
if {$fails} {
    puts stderr "$fails process test(s) failed"
    exit 1
}
puts "ALL PROCESS TESTS PASSED"
