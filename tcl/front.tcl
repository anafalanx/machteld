# front.tcl -- ::machteld::front: machteld as the front door to a workspace.
#
#   front roots                ;# where the workspace is, and how it was found
#   front which rg             ;# the executable a name resolves to
#   front env rg               ;# exe, args, env, cwd -- everything, as a dict
#   front env rg -json         ;# the same, on the wire
#   front tools ?pattern?      ;# what the workspace curates
#   front run ?-inherit? rg -n TODO .     ;# resolve, then actually run it
#
# THE FRONT DOOR'S ONE JOB is to turn a name into something runnable under a
# controlled environment: an executable, its arguments, the variables it should
# see, and the directory it should start in. Everything else a workspace director
# does is built on that, and it is precisely what `run` and `child` were written
# for -- which is why this is a page of Tcl rather than a program.
#
# RESOLUTION IS THE MANIFEST'S, NOT THIS FILE'S. `.workspace/manifest.json` already
# describes 273 curated tools, each with a `exeFromRoot`, the directories it needs
# on PATH, and its own environment overlay. That file is maintained by the
# workspace, so this reads it rather than keeping a second inventory: while both
# front doors exist they must not be able to disagree, and the cheapest way to
# guarantee that is to have one source.
#
# NO SYSTEM-PATH FALLBACK, EVER. A name that the workspace does not curate does
# not resolve. That is the property that makes the workspace portable -- what runs
# is what was vendored, not what happens to be installed on the machine -- and it
# is the one rule here worth breaking a caller over.
#
# Resolution is checked against the live `workspace.exe` for agreement on every curated tool
# (`test/front_agree.tcl`) -- 273 of 273 -- so what this runs is what the
# workspace would have run.
#
# LOADED LAST in the prelude, after the derived manifest: a builtin is "a verb the
# manifest knows", so the dispatcher at the foot of this file cannot resolve
# anything until that exists.

namespace eval ::machteld {
    variable FRONT_ROOT ""      ;# MT_ROOT -- the workspace, where the exe lives
    variable FRONT_HOME ""      ;# MT_HOME -- its private system directory
    variable FRONT_DIR  ""      ;# which one was found: .mt, or .workspace during the change
    variable FRONT_MAN  ""      ;# the parsed manifest, read once

    # The workspace's private directory is `.mt`. `.workspace` is the one the Go front
    # door still owns, and it is searched second so this can read the LIVE
    # workspace and be checked against `workspace.exe` for agreement before anything depends
    # on it. When `.mt` exists it wins, and the day `.workspace` is gone this list loses
    # its second entry rather than growing a flag.
    variable FRONT_DIRS {.mt .workspace}

    # A directory is a PROJECT if it carries one of these. Same transition
    # order: machteld's own file wins, the Go front door's is still honoured.
    variable FRONT_PROJFILES {mt.json workspace.json}

    variable FRONT_SHIPPED ""   ;# "" untried, a zipfs dir, or "none"
    variable FRONT_JOURNAL ""   ;# "" untried, "on" open, "off" unavailable
    variable FRONT_SESSION ""   ;# this front door invocation
}

# THE JOURNAL IS A SERVICE, NOT A PRECONDITION. It is opened lazily, once, and
# every failure to do so is final and silent: no workspace, an unwritable
# directory, a database from a newer build -- none of those are reasons a tool
# should refuse to run. Same bargain `log` makes, for the same reason. A command
# must never fail because bookkeeping did.
proc ::machteld::FrontJournal {} {
    variable FRONT_JOURNAL ; variable FRONT_HOME ; variable FRONT_SESSION
    if {$FRONT_JOURNAL ne ""} { return [expr {$FRONT_JOURNAL eq "on"}] }
    set FRONT_JOURNAL off
    if {[catch {FrontRoots}]} { return 0 }
    if {[catch {journal open [file join $FRONT_HOME mt.db]}]} { return 0 }
    # One id per front-door invocation, so the rows of one command can be told
    # from another's even though every `mt <name>` is a separate process.
    set FRONT_SESSION "[pid]-[clock milliseconds]"
    set FRONT_JOURNAL on
    return 1
}

# WHERE THE WORKSPACE IS. Found from the EXECUTABLE, not the working directory: a
# front door is wherever it was installed, and `cd` must not be able to move the
# workspace out from under a running command. An inherited WORKSPACE_ROOT/WORKSPACE_HOME wins, so
# a tool that re-enters the front door lands in the same workspace rather than
# rediscovering one.
proc ::machteld::FrontRoots {} {
    variable FRONT_ROOT ; variable FRONT_HOME
    if {$FRONT_ROOT ne ""} { return }
    variable FRONT_DIR ; variable FRONT_DIRS
    foreach {rv hv} {MT_ROOT MT_HOME WORKSPACE_ROOT WORKSPACE_HOME} {
        if {[info exists ::env($rv)] && [info exists ::env($hv)]
            && [file isdirectory $::env($hv)]} {
            set FRONT_ROOT [file normalize $::env($rv)]
            set FRONT_HOME [file normalize $::env($hv)]
            set FRONT_DIR  [file tail $FRONT_HOME]
            return
        }
    }
    set d [file dirname [file normalize [info nameofexecutable]]]
    while {1} {
        foreach cand $FRONT_DIRS {
            if {[file isdirectory [file join $d $cand]]} {
                set FRONT_ROOT $d
                set FRONT_HOME [file join $d $cand]
                set FRONT_DIR  $cand
                return
            }
        }
        set up [file dirname $d]
        if {$up eq $d} { break }
        set d $up
    }
    Fail FRONT noroot "no workspace: no [join $FRONT_DIRS { or }] directory at or above [file dirname [info nameofexecutable]]"
}

proc ::machteld::FrontManifest {} {
    variable FRONT_MAN ; variable FRONT_HOME
    if {$FRONT_MAN ne ""} { return $FRONT_MAN }
    FrontRoots
    set p [file join $FRONT_HOME manifest.json]
    if {![file exists $p]} { Fail FRONT manifest "no manifest at $p" }
    set fh [open $p r]
    fconfigure $fh -encoding utf-8
    set text [read $fh]
    close $fh
    if {[catch {json decode $text} m]} { Fail FRONT manifest "manifest is not valid JSON: $m" }
    set FRONT_MAN $m
    return $m
}

# THE THREE BRACKETED FORMS, AND ONLY THOSE. `${WORKSPACE_ROOT}`, `$(WORKSPACE_ROOT)` and
# `%WORKSPACE_ROOT%`, likewise for WORKSPACE_HOME -- which is exactly what the workspace's own
# resolver expands. The first version of this also mapped the BARE words
# `WORKSPACE_ROOT` and `WORKSPACE_HOME`, which is not expansion but corruption: any argument
# that merely contains those letters would have had a path spliced into the
# middle of it. Written from the workspace resolver rather than from the names,
# because a token syntax is not guessable.
proc ::machteld::FrontExpand {s} {
    variable FRONT_ROOT ; variable FRONT_HOME
    set root [file nativename $FRONT_ROOT]
    set home [file nativename $FRONT_HOME]
    set out [string map [list {${MT_ROOT}} $root {$(MT_ROOT)} $root %MT_ROOT% $root \
                              {${MT_HOME}} $home {$(MT_HOME)} $home %MT_HOME% $home \
                              {${WORKSPACE_ROOT}}  $root {$(WORKSPACE_ROOT)}  $root %WORKSPACE_ROOT%  $root \
                              {${WORKSPACE_HOME}}  $home {$(WORKSPACE_HOME)}  $home %WORKSPACE_HOME%  $home] $s]
    # AND IF IT EXPANDED TO A PATH INSIDE THE WORKSPACE, NORMALISE THE WHOLE
    # THING. Substituting the root leaves the tail spelled however the manifest
    # wrote it, so `${WORKSPACE_HOME}/cache/glow/config.yml` came out half native and
    # half not -- `C:\src\.workspace/cache/glow/config.yml`. The workspace's resolver
    # cleans the result whenever expansion put it under root or home, and that
    # single tool was the only one of 273 that noticed.
    if {$out ne $s && ([string equal -nocase -length [string length $root] $out $root]
                       || [string equal -nocase -length [string length $home] $out $home])} {
        return [file nativename [file normalize $out]]
    }
    return $out
}

# Case-insensitive dedup that keeps the first spelling, for PATH: Windows does
# not distinguish the case, and a directory listed twice is a longer PATH for no
# reason.
proc ::machteld::FrontDedup {items} {
    set out {} ; set seen {}
    foreach i $items {
        set k [string tolower $i]
        if {$k in $seen} continue
        lappend seen $k
        lappend out $i
    }
    return $out
}

# WHICH PROJECT WE ARE STANDING IN, if any. A project is a directory directly
# under the workspace root; being anywhere inside one makes it active. Decided
# from the working directory on purpose -- the project is where you are, while the
# workspace is where the front door is.
proc ::machteld::FrontProject {{dir ""}} {
    variable FRONT_PROJFILES
    FrontRoots
    if {$dir eq ""} { set dir [pwd] }
    set dir [file normalize $dir]
    while {1} {
        foreach f $FRONT_PROJFILES {
            if {[file exists [file join $dir $f]]} {
                set name [file tail $dir]
                if {[string index $name 0] eq "_" && [string length $name] > 1} {
                    set name [string range $name 1 end]
                }
                return [dict create name $name root $dir]
            }
        }
        set up [file dirname $dir]
        if {$up eq $dir} { return {} }
        set dir $up
    }
}

# The environment every spawned command receives. WORKSPACE_ROOT and WORKSPACE_HOME always; the
# project pair only when one is active, because an absent variable and an empty
# one are different answers and a script can tell them apart.
proc ::machteld::FrontBaseEnv {} {
    variable FRONT_ROOT ; variable FRONT_HOME ; variable FRONT_DIR
    FrontRoots
    # NATIVE SEPARATORS. These land in a child process's environment on Windows,
    # where `C:\src` is the spelling everything else uses; Tcl's internal forward
    # slashes are an implementation detail that must not leak into what a child
    # sees. Caught by diffing against the front door being replaced.
    set e [dict create MT_ROOT [file nativename $FRONT_ROOT] \
                       MT_HOME [file nativename $FRONT_HOME]]
    set p [FrontProject]
    if {[dict size $p]} {
        dict set e MT_PROJECT_NAME [dict get $p name]
        dict set e MT_PROJECT_ROOT [file nativename [dict get $p root]]
    }
    # BOTH SPELLINGS WHILE BOTH FRONT DOORS EXIST. Every project script in the
    # workspace was written against WORKSPACE_*, and they have to keep working the day
    # this starts spawning things. Transitional on purpose, and with a removal
    # CONDITION rather than a vague intention: once the workspace's private
    # directory is `.mt`, the WORKSPACE_ names are not emitted at all.
    if {$FRONT_DIR eq ".workspace"} {
        foreach {mt other} {MT_ROOT WORKSPACE_ROOT MT_HOME WORKSPACE_HOME
                        MT_PROJECT_NAME WORKSPACE_PROJECT_NAME MT_PROJECT_ROOT WORKSPACE_PROJECT_ROOT} {
            if {[dict exists $e $mt]} { dict set e $other [dict get $e $mt] }
        }
    }
    return $e
}

# NAME -> SOMETHING RUNNABLE. Resolution order is the workspace's: a builtin
# first, then a curated tool. `workspace:name` restricts to the front door's own, the way
# `workspace.exe` qualifies a collision.
# The tools this exe ships, at //zipfs:/app/tool/<name>/main.tcl. Found by
# looking for the mount that has them rather than by naming `//zipfs:/app`,
# which is a mount point the host chooses and not a constant.
#
# THE NAME IS CHECKED BEFORE IT IS JOINED. Everything else the front door
# resolves is a key in a dict the workspace wrote; this one is joined onto a
# path, and the string comes from argv. `mt ../../../etc/x` must not become a
# file lookup, so a shipped tool's name is letters and digits, or it is not one.
proc ::machteld::FrontShippedRoot {} {
    variable FRONT_SHIPPED
    if {$FRONT_SHIPPED eq ""} {
        set FRONT_SHIPPED none
        foreach m [dict keys [zipfs mount]] {
            if {[file isdirectory [file join $m tool]]} {
                set FRONT_SHIPPED [file join $m tool]
                break
            }
        }
    }
    return [expr {$FRONT_SHIPPED eq "none" ? "" : $FRONT_SHIPPED}]
}
proc ::machteld::FrontShipped {name} {
    set root [FrontShippedRoot]
    if {$root eq ""} { return "" }
    if {![regexp {^[a-z][a-z0-9]*$} $name]} { return "" }
    set p [file join $root $name main.tcl]
    if {[file exists $p]} { return $p }
    return ""
}

proc ::machteld::FrontResolve {name} {
    variable FRONT_HOME
    FrontRoots
    set only ""
    if {[regexp {^([a-z]+):(.+)$} $name -> scope rest]} {
        if {$scope ni {workspace project}} { Fail FRONT usage "unknown qualifier \"$scope:\": use workspace: or project:" }
        set only $scope
        set name $rest
    }

    if {$only in {"" workspace}} {
        # A builtin is a verb this exe already has: no process, no path.
        if {[dict exists [manifest] $name]} {
            return [dict create kind builtin name $name exe [info nameofexecutable] \
                        args [list $name] env [FrontBaseEnv] cwd [pwd]]
        }
        # A SHIPPED TOOL is a program machteld carries -- Tcl, inside this exe's
        # own zipfs, with no file on disk and no entry in anyone's manifest.
        # Above curated tools on purpose: these are the front door's own, the
        # way a builtin verb is, and none of the five collides with any of the
        # 273 the workspace curates.
        set script [FrontShipped $name]
        if {$script ne ""} {
            return [dict create kind script name $name exe [info nameofexecutable] \
                        script $script pre [list $script] args {} \
                        env [FrontBaseEnv] cwd [file nativename [pwd]]]
        }
    }

    if {$only eq ""} {
        set m [FrontManifest]
        if {[dict exists $m tools $name]} {
            set t [dict get $m tools $name]
            # THE EXE, CHOSEN THE WAY THE WORKSPACE CHOOSES IT -- and the order
            # is the opposite of the obvious one. The `t/` directory scan comes
            # FIRST, and there `exe` is a FILENAME INSIDE t/<name>/, not a path;
            # `exeFromRoot` is the fallback, joined at MT_HOME. Both are taken
            # only if the file is really there, so a tool that is catalogued but
            # not installed does not resolve at all rather than resolving to a
            # path that is not on disk. Every one of those four facts was read
            # out of the workspace's resolver; three of them are the opposite of
            # what the key names suggest.
            set exe ""
            set tdir [file join $FRONT_HOME t $name]
            if {[file isdirectory $tdir]} {
                set rel [expr {[dict exists $t exe] ? [dict get $t exe] : "$name.exe"}]
                set cand [file join $tdir $rel]
                if {[file exists $cand] && ![file isdirectory $cand]} { set exe $cand }
            }
            if {$exe eq "" && [dict exists $t exeFromRoot]} {
                set cand [file join $FRONT_HOME [dict get $t exeFromRoot]]
                if {[file exists $cand] && ![file isdirectory $cand]} { set exe $cand }
            }
            if {$exe eq ""} {
                Fail FRONT notfound "\"$name\" is catalogued but its executable is not installed"
            }

            # Arguments prepended before the caller's: the MT_HOME-relative ones
            # first, then the literal ones with their tokens expanded. An
            # interpreter that runs a script, most often.
            set pre {}
            if {[dict exists $t preFromRoot]} {
                foreach rel [dict get $t preFromRoot] {
                    if {$rel ne ""} { lappend pre [file nativename [file join $FRONT_HOME $rel]] }
                }
            }
            if {[dict exists $t pre]} {
                foreach a [dict get $t pre] { lappend pre [FrontExpand $a] }
            }

            set env [FrontBaseEnv]
            # `envFromRoot` values are MT_HOME-relative PATHS; `env` values are
            # literal and are NOT token-expanded -- the workspace expands tokens
            # in `pre` only, and matching that matters more than being uniform.
            if {[dict exists $t envFromRoot]} {
                dict for {k v} [dict get $t envFromRoot] {
                    if {$k ne ""} { dict set env $k [file nativename [file join $FRONT_HOME $v]] }
                }
            }
            if {[dict exists $t env]} {
                dict for {k v} [dict get $t env] { if {$k ne ""} { dict set env $k $v } }
            }
            # PATH: only directories that EXIST, deduped, ahead of the inherited
            # one so a vendored tool wins over whatever the machine has.
            if {[dict exists $t path]} {
                set dirs {}
                foreach rel [dict get $t path] {
                    if {$rel eq ""} continue
                    set p [file join $FRONT_HOME $rel]
                    if {[file isdirectory $p]} { lappend dirs [file nativename $p] }
                }
                set dirs [FrontDedup $dirs]
                if {[llength $dirs]} {
                    set inherited [expr {[info exists ::env(PATH)] ? $::env(PATH) : ""}]
                    dict set env PATH [join [concat $dirs [list $inherited]] ";"]
                }
            }

            set r [dict create kind tool name $name exe [file nativename $exe] \
                       pre $pre args {} env $env cwd [file nativename [pwd]]]
            if {[dict exists $t arg0]} { dict set r arg0 [dict get $t arg0] }
            return $r
        }
    }

    Fail FRONT notfound "\"$name\" is not a builtin, a shipped tool or a curated tool\
                         -- there is no PATH fallback"
}

proc ::machteld::front {args} {
    set subs {roots which env tools run journal}
    # THE DECLARED TABLE IS THE MANIFEST'S ANSWER, so an option missing here is
    # an option the palette denies having. `-inherit` was missing: `front run
    # -inherit` worked, the manifest said `front` took only -json, and the docs
    # gate called the working example a typo.
    set opts {-inherit -json}
    if {![llength $args]} {
        Fail FRONT usage "usage: front roots | front which name | front env name ?-json?\
                          | front tools ?pattern? | front run ?-inherit? ?--? name ?arg ...?\
                          | front journal"
    }
    set sub [lindex $args 0]
    if {$sub ni $subs} {
        Fail FRONT usage "front: unknown subcommand \"$sub\": must be [join $subs {, }]"
    }

    if {$sub eq "roots"} {
        if {[llength $args] != 1} { Fail FRONT usage "usage: front roots" }
        variable FRONT_ROOT ; variable FRONT_HOME ; variable FRONT_DIR
        FrontRoots
        set d [dict create root $FRONT_ROOT home $FRONT_HOME dir $FRONT_DIR]
        set p [FrontProject]
        if {[dict size $p]} { dict set d project [dict get $p name] ; dict set d projectroot [dict get $p root] }
        return $d
    }

    if {$sub eq "tools"} {
        if {[llength $args] > 2} { Fail FRONT usage "usage: front tools ?pattern?" }
        set pat [expr {[llength $args] == 2 ? [lindex $args 1] : "*"}]
        # THE SHIPPED TOOLS ARE LISTED TOO. `front tools` answers "what can I
        # run"; a name that resolves and is not in that answer is a name nobody
        # can discover. They come first because that is the order resolution
        # takes them in.
        set names {}
        set sroot [FrontShippedRoot]
        if {$sroot ne ""} {
            foreach d [glob -nocomplain -types d -directory $sroot *] {
                if {[file exists [file join $d main.tcl]]} { lappend names [file tail $d] }
            }
        }
        set m [FrontManifest]
        if {[dict exists $m tools]} { lappend names {*}[dict keys [dict get $m tools]] }
        return [lsearch -all -inline -glob [lsort -unique $names] $pat]
    }

    # ONE PLACE KNOWS THE FILENAME. `front run` opens the journal lazily and a
    # reader could not: it would have to spell `[file join ... mt.db]` itself,
    # which is a second authority on where the record lives and the first thing
    # that goes stale. This opens the same file the recorder writes and hands
    # back the path -- and, unlike the recorder, it does NOT swallow failure: a
    # script asking for the journal wants to be told there isn't one.
    if {$sub eq "journal"} {
        if {[llength $args] != 1} { Fail FRONT usage "usage: front journal" }
        variable FRONT_HOME ; variable FRONT_SESSION ; variable FRONT_JOURNAL
        FrontRoots
        set db [file join $FRONT_HOME mt.db]
        journal open $db
        if {$FRONT_SESSION eq ""} { set FRONT_SESSION "[pid]-[clock milliseconds]" }
        set FRONT_JOURNAL on
        return $db
    }

    if {$sub eq "run"} {
        # `--` ENDS FRONT'S OPTIONS -- the same guard `run`, `child start`,
        # `pty spawn` and `detach` all take. The parser never needed it (only
        # the word right after `run` is read as an option), but a reader does:
        # in `front run rg -n TODO .` nothing on the line says whose flag `-n`
        # is. It stays optional, because the everyday path is `mt rg -n TODO .`,
        # where the tool name is argv0 and there is nothing to disambiguate.
        set inherit 0 ; set i 1
        if {[lindex $args $i] eq "-inherit"} { set inherit 1 ; incr i }
        if {[lindex $args $i] eq "--"} { incr i }
        if {[llength $args] <= $i} { Fail FRONT usage "usage: front run ?-inherit? ?--? name ?arg ...?" }
        return [FrontExec [FrontResolve [lindex $args $i]] $inherit [lrange $args [expr {$i + 1}] end]]
    }

    if {[llength $args] < 2} { Fail FRONT usage "usage: front $sub name" }
    set r [FrontResolve [lindex $args 1]]
    if {$sub eq "which"} {
        if {[llength $args] != 2} { Fail FRONT usage "usage: front which name" }
        # A SHIPPED TOOL IS ITS SCRIPT, not the exe that sources it. `which`
        # answers "what will run", and for these the exe is the interpreter --
        # `which changes` and `which life` would both say machteld.exe, which
        # is true and tells you nothing.
        if {[dict exists $r script]} { return [dict get $r script] }
        return [dict get $r exe]
    }
    # env
    set asjson 0
    foreach a [lrange $args 2 end] {
        if {$a eq "-json"} { set asjson 1 ; continue }
        Fail FRONT usage "front env: unknown option \"$a\""
    }
    if {$asjson} { return [json encode $r] }
    return $r
}

# --- running what was resolved ------------------------------------------------

# ONE RESOLUTION, TWO WAYS TO RUN IT, because the front door has two audiences.
#
# A person at a prompt wants the terminal handed over: `rg` in colour, a pager
# that pages, Ctrl-C reaching the right process. An AGENT writing a Tcl script
# wants the output back as data to parse. Those are opposite requirements, so
# `-inherit` selects between them rather than one of them being wrong: capture is
# the default because a script is the case that needs a value returned, and the
# argv dispatcher passes -inherit because a terminal is the case that needs the
# terminal.
#
# Either way the child is supervised: born in the job object, tree-killable, and
# dying with this process. That is the whole reason the front door spawns through
# the palette instead of exec'ing.
proc ::machteld::FrontExec {r inherit cargs} {
    set kind [dict get $r kind]

    # A builtin runs HERE. Re-spawning ourselves to reach a verb this exe already
    # has would pay 44 ms of process start to call a command that is already
    # loaded, and would hand the answer back through a pipe as text.
    if {$kind eq "builtin"} {
        return [uplevel #0 [list [dict get $r name] {*}$cargs]]
    }

    if {[dict exists $r arg0]} {
        # The one tool in the workspace that asks for it (`make`). Refused rather
        # than run without it: the program would see a different argv[0] than the
        # workspace intends, which is a silent difference, and this file's whole
        # standard is that a wrong answer is worse than a refusal.
        Fail FRONT unsupported "\"[dict get $r name]\" needs arg0, which the front door cannot set yet"
    }

    set argv [list [dict get $r exe]]
    if {[dict exists $r pre]} { lappend argv {*}[dict get $r pre] }
    lappend argv {*}$cargs

    # Recorded around the run, and every journal call is caught: see FrontJournal.
    variable FRONT_SESSION
    set jid ""
    if {[FrontJournal]} {
        catch {
            set jid [journal add [dict create                 session $FRONT_SESSION parent "" pid ""                 name [dict get $r name] kind [dict get $r kind]                 exe [dict get $r exe] argv [json encode $argv -list]                 cwd [dict get $r cwd]                 project [expr {[dict exists $r env MT_PROJECT_NAME]
                               ? [dict get $r env MT_PROJECT_NAME] : ""}]]]
        }
    }

    if {$inherit} {
        set res [run -inherit -dir [dict get $r cwd] -env [dict get $r env] -- {*}$argv]
    } else {
        set res [run -dir [dict get $r cwd] -env [dict get $r env] -- {*}$argv]
    }
    if {$jid ne ""} {
        catch {journal done $jid [dict get $res status] [dict get $res exit]}
    }
    return $res
}

# A shipped tool run in-process still belongs in the record, but closing its row
# is a different problem from closing a child's: there is no `wait` to come back
# from, because the tool IS this process. `exit` is the hook -- it is where a
# program ends and Tcl lets it be traced.
#
# WHAT THIS DOES NOT CATCH, said plainly: a tool that ends by falling off the end
# of its script exits through Tcl_Main's own C path, which never runs the Tcl
# `exit` command, so its row stays `running`. That is the same reconciliation gap
# [the journal](journal.md) already names for a child whose front door died, and
# the same `mtps` sweep closes both.
proc ::machteld::FrontShippedRecord {r cargs} {
    variable FRONT_SESSION
    if {![FrontJournal]} return
    set jid ""
    catch {
        set jid [journal add [dict create \
            session $FRONT_SESSION parent "" pid [pid] \
            name [dict get $r name] kind [dict get $r kind] \
            exe [dict get $r script] argv [json encode $cargs -list] \
            cwd [dict get $r cwd] \
            project [expr {[dict exists $r env MT_PROJECT_NAME]
                           ? [dict get $r env MT_PROJECT_NAME] : ""}]]]
    }
    if {$jid ne ""} {
        catch {trace add execution ::exit enter [list ::machteld::FrontShippedDone $jid]}
    }
}
proc ::machteld::FrontShippedDone {jid cmd op} {
    set code [expr {[llength $cmd] > 1 ? [lindex $cmd 1] : 0}]
    if {![string is integer -strict $code]} { set code 1 }
    catch {journal done $jid [expr {$code == 0 ? "ok" : "error"}] $code}
}

# BECOME A SCRIPT. The process stops being a front door and starts being that
# program: its `argv0`, its `argv`, its event loop, its exit code. Used by the
# `tcl` verb and by every shipped tool, which is the same act named two ways.
#
# IT TAKES OVER TWO JOBS Tcl_Main WOULD HAVE DONE for a script named on the
# command line, and it has to, because Tcl_Main is no longer going to do them:
#
# 1. HANDING THE SCRIPT BACK TO Tcl_Main WOULD BE NEATER, AND DOES NOT WORK.
#    Tcl_Main reads its startup script into a local before it calls AppInit --
#    which is what sources this prelude -- so by the time the front door knows
#    what to run, the decision about what to evaluate has been taken. Setting
#    `argv0` afterwards changes the variable and nothing else: the process still
#    tries to read a file called "sums", and says so.
#
# 2. THE EVENT LOOP MUST BE REPLACED, NOT SKIPPED. Four of the five shipped
#    tools are Tk and not one calls `vwait`: under `tclsh`, `package require Tk`
#    hands Tk_MainLoop to Tcl_SetMainLoop and Tcl_Main runs it AFTER the script
#    returns. Source a windowed program with nothing after it and it builds its
#    window, returns, and the process ends before one event is dispatched.
#    `tkwait window .` is that loop here -- Tk_MainLoop runs while a main window
#    exists, and these programs have exactly the one.
#
# The error path prints `-errorinfo`, because that is what Tcl_Main prints and a
# script that fails should not become harder to debug for being named rather
# than passed as a path.
proc ::machteld::FrontBecome {script cargs {label ""}} {
    global argv argv0
    set argv0 $script
    set argv $cargs
    if {[catch {uplevel #0 [list source $script]} e opts]} {
        set who [expr {$label eq "" ? "mt" : "mt: $label"}]
        catch {puts stderr "$who: $e"}
        catch {puts stderr [dict get $opts -errorinfo]}
        exit 1
    }
    if {[info exists ::tk_version] && [llength [info commands ::winfo]]
        && [winfo exists .]} {
        catch {uplevel #0 {tkwait window .}}
    }
    exit 0
}

proc ::machteld::FrontShippedRun {r cargs} {
    FrontShippedRecord $r $cargs
    FrontBecome [dict get $r script] $cargs [dict get $r name]
}

# tcl: run a Tcl script as this process's program.
#
#   tcl <script.tcl> ?arg ...?
#
# THIS EXE IS A FRONT DOOR, NOT AN INTERPRETER YOU POINT AT A FILE. Until
# 2026-08-10 `mt app.tcl` ran app.tcl, because the dispatcher let through
# anything that LOOKED like a path -- a separator, or a `.tcl` extension -- and
# handed it to Tcl_Main. That worked, and it was a shape test: a heuristic
# deciding what kind of thing you meant. `argv0` is a NAME now, always, with no
# test of any kind, and this verb is how a script is named instead.
#
# IT DOES NOT RETURN, and that is the point rather than a limitation: the process
# BECOMES the script. To *include* a file in the program you are already
# running, that is Tcl's own `source`, and always was.
proc ::machteld::tcl {args} {
    if {![llength $args]} { Fail TCL usage "usage: tcl <script.tcl> ?arg ...?" }
    set script [lindex $args 0]
    if {![file exists $script]} { Fail TCL notfound "tcl: no such script \"$script\"" }
    FrontBecome $script [lrange $args 1 end]
}

# THE ARGV DISPATCHER. `Tcl_Main` calls AppInit -- which sources this prelude --
# before it looks at argv, so the front door can take a name over from here with
# no C at all.
#
# THE RULE IS ONE LINE LONG: the first argument is a NAME. Not a name unless it
# looks like a path; not a name unless a file of that name exists; a name.
#
# It used to be two lines. Until 2026-08-10 anything carrying a path separator or
# a `.tcl` extension was handed back to Tcl_Main as a script, so `mt app.tcl`
# ran app.tcl the way `tclsh app.tcl` does. That was never "does this file
# exist" -- which would have let a stray file change what `mt rg` means, the
# same accident as a PATH fallback -- but it was still a SHAPE TEST, a heuristic
# guessing which of two kinds of thing you meant from how the word was spelled.
# And it left one case genuinely ambiguous: a file named `changes`, no
# extension, beside a shipped tool named `changes`.
#
# A script is named now: `mt tcl app.tcl`. That costs a word at every call site
# -- 71 of them in this repo -- and buys a dispatcher with no heuristic in it at
# all, which is [the creed](creed.md)'s "determinism over cleverness" applied to
# the one place the front door was still guessing.
proc ::machteld::FrontDispatch {} {
    global argv argv0
    if {![info exists argv0]} return

    # THE NAME IS IN argv0, NOT argv[0]. By the time AppInit runs, `Tcl_Main` has
    # already taken the first argument as the script to run and left the rest in
    # `argv` -- so for `mt rg --version` the candidate is argv0="rg" with
    # argv={--version}. Reading argv[0] instead made the front door resolve the
    # first ARGUMENT of every command: `mt script.tcl a b` went looking for a
    # tool called "a". Only running it showed that.
    set name $argv0

    # No script argument at all: argv0 is this executable. That is the shell.
    if {[string equal -nocase [file normalize $name]                               [file normalize [info nameofexecutable]]]} return
    if {[string index $name 0] eq "-"} return         ;# Tcl_Main's options; `-` is stdin

    # No workspace, no front door: leave argv alone rather than failing an
    # invocation that never wanted one.
    if {[catch {FrontRoots}]} return

    if {[catch {FrontResolve $name} r]} {
        catch {puts stderr "mt: $r"}
        # THE OLD SPELLING, ANSWERED RATHER THAN MERELY REFUSED. `mt app.tcl`
        # ran a script until 2026-08-10 and now names a tool nobody curates,
        # which is an unhelpful thing to be told when you plainly typed a
        # filename. `file exists` appears HERE and only here -- in the message,
        # never in the decision -- so what `mt` runs still cannot depend on what
        # happens to be in the working directory.
        if {[string match "*/*" $name] || [string match {*\\*} $name]
            || [string tolower [file extension $name]] eq ".tcl"
            || [file exists $name]} {
            catch {puts stderr "mt: that looks like a script -- name it: mt tcl $name ..."}
        }
        exit 127                                      ;# the shell's "no such command"
    }

    if {[dict get $r kind] eq "script"} { FrontShippedRun $r $argv }

    if {[catch {FrontExec $r 1 $argv} res]} {
        catch {puts stderr "mt: $res"}
        exit 126                                      ;# found, could not run
    }
    if {[dict exists $res exit]} { exit [dict get $res exit] }
    if {$res ne ""} { catch {puts $res} }
    exit 0
}

# The front door takes over argv here, at the very foot of the prelude.
::machteld::FrontDispatch
