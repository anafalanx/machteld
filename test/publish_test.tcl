package require machteld

# One file takes the place of another in one step. The instants a test cannot
# hit from outside -- a crash between two Windows calls, a flush that fails --
# are in test/fixtures/publish_recovery.tcl, which runs this code with a fault in it.

# The other writer of the race runs in an instance of its own.
if {[lindex $argv 0] eq "writer"} {
    lassign $argv role target count
    for {set i 0} {$i < $count} {incr i} {
        # A reader of this test can be in the way for longer than publish waits.
        while {[catch {publish bytes $target [string repeat [expr {$i % 10}] 40000]} message options]} {
            if {[dict get $options -errorcode] ne {MACHTELD PUBLISH busy}} {
                puts stderr $message
                exit 1
            }
        }
    }
    exit 0
}

namespace eval ::publishTest {
    namespace path ::machteld::palette
    variable script [file normalize [info script]]
    proc check {label condition} {
        if {![uplevel 1 [list expr $condition]]} { error "FAIL publish: $label" }
        puts "ok   publish: $label"
    }
    proc bytes {path} {
        set channel [open $path rb]
        try { read $channel } finally { close $channel }
    }
    proc code {script} {
        if {![catch {uplevel 1 $script} message options]} { return {} }
        return [dict get $options -errorcode]
    }
    # Every name in a directory, hidden ones too.
    proc names {directory} {
        lsort [lmap row [::machteld::files::entries $directory] {dict get $row name}]
    }
    proc entry {path} {
        foreach row [::machteld::files::entries [file dirname $path]] {
            if {[dict get $row name] eq [file tail $path]} {return $row}
        }
    }
    proc tool {args} {
        set result [::machteld::run -timeout 30s -- {*}$args]
        if {[dict get $result exit] != 0} {
            error "$args: [encoding convertfrom -profile replace utf-8 [dict get $result out][dict get $result err]]"
        }
        return [encoding convertfrom -profile replace utf-8 [dict get $result out]]
    }
    proc system32 {name} {file join $::env(SystemRoot) System32 $name}

    # The access rights of a file, without its name.
    proc rights {path} {
        set text [tool [system32 icacls.exe] [file nativename $path]]
        return [regsub -all {\s+} [string map [list [file nativename $path] {}] $text] { }]
    }

    proc values {home} {
        set dest [file join $home {résultat and 雪.txt}]
        set staged [file join $home ready.tmp]
        set text "résumé\0雪\r\n"
        check "creates a UTF-8 file without newline conversion" {
            [publish bytes $dest $text] eq $dest &&
            [bytes $dest] eq [encoding convertto utf-8 $text]}
        set binary [binary decode hex 0080ff0d0a00]
        check "replaces text with exact binary bytes" {
            [publish bytes $dest $binary] eq $dest && [bytes $dest] eq $binary}
        check "empty content replaces an existing file" {
            [publish bytes $dest {}] eq $dest && [file size $dest] == 0}
        publish bytes $staged $binary
        check "moves a completed file to its destination" {
            [publish file $dest $staged] eq $dest && ![file exists $staged] && [bytes $dest] eq $binary}
        foreach path [list $dest $staged] {
            check "-flush creates and replaces [file tail $path]" {
                [publish bytes $path one -flush] eq $path && [bytes $path] eq "one" &&
                [publish bytes $path $text -flush] eq $path && [bytes $path] eq [encoding convertto utf-8 $text]}
        }
        check "-flush publishes a staged file" {
            [publish file $dest $staged -flush] eq $dest && ![file exists $staged] &&
            [bytes $dest] eq [encoding convertto utf-8 $text]}
        check "nothing is left beside the file" {[names $home] eq [list [file tail $dest]]}
        # Windows drops a dot or a space from the end of a name, and so has to
        # do the file that takes it.
        publish bytes "$home/dotted. " first
        check "a name ends where Windows ends it" {
            [publish bytes "$home/dotted. " second] ne {} && [bytes [file join $home dotted]] eq "second" &&
            [names $home] eq [lsort [list [file tail $dest] dotted]]}
        file delete [file join $home dotted]
        set long $home
        while {[string length $long] < 330} {set long [file join $long [string repeat d 60]]}
        file mkdir $long
        set deep [file join $long deep.txt]
        check "a path over 260 characters is an ordinary path" {
            [publish bytes $deep one] eq $deep && [publish bytes $deep two -flush] eq $deep &&
            [bytes $deep] eq "two" && [names $long] eq {deep.txt}}
        # "file delete -force" passes over what is this deep, and does not say so.
        file delete $deep
        while {$long ne $home} {
            file delete $long
            set long [file dirname $long]
        }
        set other [file join $home other]
        file mkdir $other
        set junction [file join $home junction]
        file link -symbolic $junction $other
        check "a junction leads to the folder behind it" {
            [publish bytes [file join $junction there.txt] here] ne {} &&
            [bytes [file join $other there.txt]] eq "here" && [names $other] eq {there.txt}}
    }

    proc refusals {home} {
        set dest [file join $home kept.txt]
        set staged [file join $home ready.tmp]
        publish bytes $dest old
        check "the same file is no replacement for itself" {
            [code {publish file $dest $dest}] eq {MACHTELD PUBLISH badvalue} && [bytes $dest] eq "old"}
        check "a missing staged file is not found" {
            [code {publish file $dest $staged}] eq {MACHTELD PUBLISH notfound} && [bytes $dest] eq "old"}
        check "a missing folder is not found" {
            [code {publish bytes [file join $home absent leaf.txt] x}] eq {MACHTELD PUBLISH notfound}}
        check "the error names the file" {
            [catch {publish bytes [file join $home absent leaf.txt] x} message] &&
            [string match "*[file join $home absent leaf.txt]*" $message]}
        set directory [file join $home subdir]
        file mkdir $directory
        check "a folder is not a file to replace" {
            [code {publish bytes $directory x}] eq {MACHTELD PUBLISH badvalue} &&
            [code {publish file $dest $directory}] eq {MACHTELD PUBLISH badvalue} && [file isdirectory $directory]}
        check "arguments are checked" {
            [code {publish bytes $dest}] eq {MACHTELD PUBLISH usage} &&
            [code {publish append $dest more}] eq {MACHTELD PUBLISH usage} &&
            [code {publish bytes $dest lost -other}] eq {MACHTELD PUBLISH usage} &&
            [code {publish bytes $dest lost -flush -flush}] eq {MACHTELD PUBLISH usage} &&
            [code {publish bytes {} value}] eq {MACHTELD PUBLISH badvalue} &&
            [code {publish bytes //zipfs:/app/x value}] eq {MACHTELD PUBLISH badvalue} &&
            [code {publish bytes "${dest}\0suffix" value}] eq {MACHTELD PUBLISH badvalue}}

        publish bytes $staged new
        # A Tcl channel does not share its file for deletion.
        set reader [open $dest rb]
        try {
            check "a file that stays in use is busy, and both files stay" {
                [code {publish bytes $dest lost}] eq {MACHTELD PUBLISH busy} &&
                [code {publish bytes $dest lost -flush}] eq {MACHTELD PUBLISH busy} &&
                [code {publish file $dest $staged}] eq {MACHTELD PUBLISH busy} &&
                [read $reader] eq "old" && [bytes $staged] eq "new"}
        } finally { close $reader }
        set writer [open $staged ab]
        try {
            check "a staged file that is still being written is busy" {
                [code {publish file $dest $staged}] eq {MACHTELD PUBLISH busy} && [bytes $dest] eq "old"}
        } finally { close $writer }

        file attributes $dest -readonly 1
        check "the read-only mark protects a file" {
            [code {publish bytes $dest lost}] eq {MACHTELD PUBLISH denied} &&
            [code {publish file $dest $staged}] eq {MACHTELD PUBLISH denied} &&
            [bytes $dest] eq "old" && [bytes $staged] eq "new"}
        file attributes $dest -readonly 0
        file attributes $staged -readonly 1
        check "a staged file that cannot be flushed changes nothing" {
            [code {publish file $dest $staged -flush}] eq {MACHTELD PUBLISH denied} &&
            [bytes $dest] eq "old" && [bytes $staged] eq "new"}
        file attributes $staged -readonly 0

        # Deny this folder new files, as on a share one may only read.
        set closed [file join $home closed]
        file mkdir $closed
        publish bytes [file join $closed kept.txt] old
        tool [system32 icacls.exe] [file nativename $closed] /deny {*S-1-1-0:(WD)}
        try {
            check "a folder that takes no new files denies" {
                [code {publish bytes [file join $closed new.txt] x}] eq {MACHTELD PUBLISH denied} &&
                [code {publish bytes [file join $closed kept.txt] x}] eq {MACHTELD PUBLISH denied} &&
                [code {publish file [file join $closed new.txt] $staged}] eq {MACHTELD PUBLISH denied} &&
                [names $closed] eq {kept.txt} && [bytes [file join $closed kept.txt]] eq "old"}
        } finally {tool [system32 icacls.exe] [file nativename $closed] /remove:d *S-1-1-0}
        set program [file join $home program.exe]
        file copy [system32 waitfor.exe] $program
        set child [::machteld::child start -timeout 60s -- $program /t 50 machteldTestSignal[pid]]
        try {
            check "a running program is busy, not denied" {
                [code {publish bytes $program x}] eq {MACHTELD PUBLISH busy} && [file size $program] > 1}
        } finally {::machteld::child close $child}
        check "refusals leave nothing beside the files" {
            [names $home] eq [lsort {kept.txt ready.tmp subdir closed program.exe}]}
    }

    proc kept {home} {
        set dest [file join $home shared.cfg]
        set staged [file join $home ready.tmp]
        publish bytes $dest old
        file attributes $dest -hidden 1
        tool [system32 icacls.exe] [file nativename $dest] /inheritance:d /grant {*S-1-5-32-546:(R)}
        tool [system32 compact.exe] /c [file nativename $dest]
        set rights [rights $dest]
        set before [entry $dest]
        file stat $dest created
        # Long enough for a new creation time to differ.
        after 20
        # A server answers questions about rights in its own way.
        set folders [list $home]
        set share "//localhost/[string map {: $} $home]"
        if {[file isdirectory $share]} {
            lappend folders $share
        } else {
            puts "SKIP publication through a share: $share cannot be reached"
        }
        foreach folder $folders where {{} { on a share}} {
            if {$folder eq {}} continue
            set path [file join $folder shared.cfg]
            foreach how {bytes {bytes -flush} file} {
                set options [lassign $how mode]
                set value $how$where
                if {$mode eq "file"} {
                    publish bytes $staged $value
                    set value [file join $folder ready.tmp]
                }
                publish $mode $path $value {*}$options
                set after [entry $dest]
                file stat $dest now
                check "publish $how$where keeps access rights" {[bytes $dest] eq "$how$where" && [rights $dest] eq $rights}
                check "publish $how$where keeps attributes" {[dict get $after attributes] == [dict get $before attributes]}
                check "publish $how$where keeps the creation time" {$now(ctime) == $created(ctime)}
            }
        }
        check "the new file has no rights of the staged one" {![string match "*ready.tmp*" [rights $dest]]}
        check "nothing stays beside it" {[names $home] eq {shared.cfg}}

        # Here one may change a file, and not say who else may: as on many shares.
        # A file with rights of its own then stays as it is.
        set closed [file join $home closed]
        set own [file join $closed own.cfg]
        set plain [file join $closed plain.cfg]
        set me $::env(USERDOMAIN)\\$::env(USERNAME)
        file mkdir $closed
        publish bytes $own old
        tool [system32 icacls.exe] [file nativename $own] /inheritance:d /grant {*S-1-5-32-546:(R)}
        tool [system32 icacls.exe] [file nativename $closed] /grant $me:(WDAC)
        tool [system32 icacls.exe] [file nativename $closed] /inheritance:r /grant $me:(OI)(CI)(M) {*S-1-3-4:(OI)(CI)(M)}
        try {
            publish bytes $plain old
            set rights [rights $own]
            set code [code {publish bytes $own new}]
            check "rights that one may not give are a reason to refuse" {
                $code eq {MACHTELD PUBLISH denied} && [bytes $own] eq "old" && [rights $own] eq $rights}
            check "the message says that it is about the rights" {
                [catch {publish bytes $own new} message] && [string match "*access rights*$own*" $message]}
            check "a file with the rights of its folder is replaced there" {
                [publish bytes $plain new] ne {} && [bytes $plain] eq "new"}
        } finally {tool [system32 icacls.exe] [file nativename $closed] /reset}
    }

    # Whether a file is missing. At the instant in which a file changes hands,
    # Windows says so of one that is there, about once in thirty thousand
    # publications. A file that is really gone is so at the next look as well.
    proc missing {path} {
        return [expr {![file exists $path] && ![file exists $path]}]
    }

    # One process replaces the file as fast as it can, while this one looks.
    proc race {home} {
        variable script
        set target [file join $home raced.txt]
        publish bytes $target [string repeat 0 40000]
        set writer [::machteld::child start -timeout 60s -- [info nameofexecutable] $script writer $target 250]
        set looks 0; set missing 0; set torn 0; set whole 0
        try {
            while {[dict get [::machteld::child info $writer] running]} {
                for {set i 0} {$i < 20} {incr i} {
                    incr looks
                    incr missing [missing $target]
                }
                # While the file changes hands Windows can also refuse a reader
                # that does not share it for deletion.
                if {[catch {bytes $target} seen options]} {
                    if {[lindex [dict get $options -errorcode] 1] eq "ENOENT"} {incr missing [missing $target]}
                } elseif {[string length $seen] == 40000 && [string trim $seen [string index $seen 0]] eq {}} {
                    incr whole
                } else {
                    incr torn
                }
            }
            set result [::machteld::child wait $writer]
        } finally {::machteld::child close $writer}
        puts "     $looks questions, $whole whole reads during 250 replacements"
        puts "     missing $missing times, torn $torn times"
        check "no reader ever finds the file missing or torn" {$looks > 0 && $missing == 0 && $torn == 0}
        check "the writer finished" {[dict get $result status] eq "ok"}
        check "the last version stays, alone" {[bytes $target] eq [string repeat 9 40000] && [names $home] eq {raced.txt}}
    }

    # Killed at any moment, a writer leaves the old version or the new one, and
    # no other file. Most of these kills come in the middle of a publication.
    proc killed {home} {
        variable script
        set target [file join $home killed.txt]
        set broken {}
        set strays {}
        for {set i 0} {$i < 12} {incr i} {
            publish bytes $target -
            set writer [::machteld::child start -timeout 60s -- [info nameofexecutable] $script writer $target 100000]
            set limit [expr {[clock milliseconds] + 30000}]
            while {[file size $target] == 1 && [clock milliseconds] < $limit} {after 2}
            after [expr {3 * $i}]
            ::machteld::child close $writer
            # A scanner that has the file open keeps its name for a moment.
            set limit [expr {[clock milliseconds] + 5000}]
            while {[names $home] ne {killed.txt} && [clock milliseconds] < $limit} {after 20}
            set seen {}
            if {[file exists $target]} {set seen [bytes $target]}
            if {[string length $seen] != 40000 || [string trim $seen [string index $seen 0]] ne {}} {lappend broken [string length $seen]}
            foreach name [names $home] {
                if {$name ne "killed.txt"} {lappend strays $name; file delete [file join $home $name]}
            }
        }
        check "a killed writer leaves one whole version ($broken)" {$broken eq {}}
        check "a killed writer leaves nothing else ($strays)" {$strays eq {}}
    }

    proc run {parts} {
        package require machteld::files
        if {![llength $parts]} {set parts {values refusals kept race killed}}
        foreach part $parts {
            set home [file normalize [file tempdir]]
            try {
                $part $home
            } finally {
                foreach path [glob -nocomplain -directory $home *] {catch {file attributes $path -readonly 0}}
                file delete -force -- $home
            }
            if {[file exists $home]} { error "FAIL publish: $part left $home behind" }
        }
    }
}
::publishTest::run $argv
