# Native path rejection must precede any open, creation or publication.
package require machteld
set checks 0
set failures 0
proc check {name condition} {
    incr ::checks
    if {$condition} {puts "ok   $name"} else {puts "FAIL $name"; incr ::failures}
}
proc code {script} {
    if {[catch {uplevel 1 $script} message options]} {return [dict get $options -errorcode]}
    return {}
}
proc writebytes {path bytes} {
    set channel [open $path wb]
    try {puts -nonewline $channel $bytes} finally {close $channel}
}
proc readbytes {path} {
    if {![file exists $path]} {return MISSING}
    set channel [open $path rb]
    try {return [read $channel]} finally {close $channel}
}

# Exercise Tcl's Windows tree deletion on the candidate. Targets are siblings
# of the tree being removed. Directory links and junctions have distinct tags.
proc testDeleteLinks {scratch} {
    set tree [file join $scratch {tree with links}]
    set target [file join $scratch {outside target}]
    file mkdir $tree $target
    set sentinel [file join $target sentinel]
    writebytes $sentinel original
    file link -symbolic [file join $tree junction] $target

    package require cffi
    set kernel [cffi::Wrapper new kernel32.dll]
    $kernel function CreateSymbolicLinkW {uchar saveerrors} {link winstring target winstring flags uint}
    try {
        # Flag 2 also permits an unprivileged link on a Developer Mode PC.
        set live [file nativename [file join $tree live]]
        if {[CreateSymbolicLinkW $live [file nativename $sentinel] 2]} {
            foreach {name dest flags} [list directory $target 3 dangling [file join $target absent] 2] {
                if {![CreateSymbolicLinkW [file nativename [file join $tree $name]] [file nativename $dest] $flags]} {
                    error "could not create $name symbolic link: Windows error [lindex [cffi::savederrors] 1]"
                }
            }
            puts "testing recursive deletion with file, directory and dangling symbolic links"
        } else {
            set winerror [lindex [cffi::savederrors] 1]
            if {$winerror != 1314 || [info exists ::env(GITHUB_ACTIONS)]} {
                error "could not create file symbolic link: Windows error $winerror"
            }
            puts "SKIP Windows symbolic links (privilege unavailable); testing the junction"
        }
        file delete -force -- $tree
        check "recursive deletion removes the link tree" [expr {![file exists $tree]}]
        check "recursive deletion preserves the target and its bytes" [expr {[readbytes $sentinel] eq "original"}]
    } finally {
        rename CreateSymbolicLinkW {}
        $kernel destroy
    }
}

# Windows stops at 260 characters unless a name has its long form. SQLite also
# opens names it derives from the given one, "-journal" and "-wal", so the
# lengths just below the limit matter as much as the ones above it.
proc testLongPaths {scratch} {
    package require sqlite3
    set folder [file join $scratch long]
    while {[string length $folder] < 180} {set folder [file join $folder [string repeat d 40]]}
    file mkdir $folder
    foreach length {246 250 251 252 255 258 259 260 261 300 409} {
        set name $folder
        while {$length - [string length $name] > 250} {
            set name [file join $name [string repeat e 100]]
            file mkdir $name
        }
        set name [file join $name [string repeat x [expr {$length - [string length $name] - 4}]].db]
        if {[string length $name] != $length} {error "bad fixture: [string length $name], not $length"}
        check "store works at $length characters" [expr {[catch {
            store open $name
            store put key value
            store close
            store open $name
            set seen [encoding convertfrom utf-8 [store get key]]
            store close
            if {$seen ne "value" || ![file isfile $name]} {error "got $seen"}
        } message] == 0}]
        check "sqlite3 works at $length characters, in both journal modes" [expr {[catch {
            sqlite3 longdb $name
            try {
                # A transaction over two files has one more journal of its own.
                set other $name.other
                longdb eval {CREATE TABLE t(a); ATTACH $other AS other; CREATE TABLE other.u(a)}
                longdb transaction {longdb eval {INSERT INTO t VALUES(1); INSERT INTO other.u VALUES(1)}}
                if {[longdb onecolumn {PRAGMA main.journal_mode=WAL}] ne "wal"} {error "no WAL"}
                longdb eval {INSERT INTO t VALUES(2); INSERT INTO other.u SELECT a FROM t}
                if {[longdb onecolumn {SELECT count(*) FROM other.u}] != 3} {error "attached file lost rows"}
            } finally {longdb close}
            sqlite3 longdb $name -readonly 1 -create 0
            try {
                if {[longdb onecolumn {SELECT sum(a) FROM t}] != 3} {error "rows lost"}
            } finally {longdb close}
        } message] == 0}]
        check "the file has its own name at $length characters" [expr {
            [file isfile $name] && [file isfile $name.other]}]
        # "file delete -force" passes over what is this deep, and does not say so.
        foreach suffix {{} -wal -shm -journal} {file delete $name$suffix $name.other$suffix}
        while {[set name [file dirname $name]] ne $folder} {file delete $name}
    }
}

# A missing folder, a folder without access and a locked file are different.
proc testStoreRefusals {scratch} {
    set closed [file join $scratch closed]
    file mkdir $closed
    exec icacls.exe [file nativename $closed] /inheritance:r /grant:r {*S-1-5-18:(OI)(CI)(F)}
    try {
        check "store says that a folder is not there" [expr {
            [code {store open [file join $scratch absent x.db]}] eq {MACHTELD STORE notfound}}]
        check "store says that it has no access" [expr {
            [code {store open [file join $closed x.db]}] eq {MACHTELD STORE denied}}]
        check "store names the file and the reason" [expr {
            [catch {store open [file join $closed x.db]} message] &&
            [string match "*[file join $closed x.db]*Windows error 5*" $message]}]
        set folder [file join $scratch folder.db]
        file mkdir $folder
        check "a folder is no database" [expr {[code {store open $folder}] eq {MACHTELD STORE badvalue}}]
        set text [file join $scratch text.db]
        writebytes $text [string repeat "no database " 100]
        check "a file that is no database stays an SQLite error" [expr {
            [code {store open $text}] eq {MACHTELD STORE sqlite} && [readbytes $text] eq [string repeat "no database " 100]}]
    } finally {exec icacls.exe [file nativename $closed] /reset}
}

set scratch [file tempfile marker machteld-native-filesystem-]
close $scratch
file delete $marker
file mkdir $marker
try {
    set candidate [file join $marker candidate]
    set destination [file join $marker destination]
    foreach suffix [list "\0suffix" "\ud800" "\udfff"] {
        foreach side {candidate destination} {
            writebytes $candidate new
            writebytes $destination original
            set source $candidate
            set target $destination
            if {$side eq "candidate"} {append source $suffix} else {append target $suffix}
            check "publication rejects malformed $side U+[format %04X [scan $suffix %c]]" \
                [expr {[code {::machteld::Publish $source $target}] eq {MACHTELD PUBLISH badvalue}}]
            check "rejected publication retains candidate" [expr {[readbytes $candidate] eq "new"}]
            check "rejected publication retains destination" [expr {[readbytes $destination] eq "original"}]
        }
        store open
        store put sentinel retained
        set before [lsort [glob -nocomplain -tails -directory $marker *]]
        check "store rejects malformed path" [expr {
            [code {store open "[file join $marker data.db]$suffix"}] eq {MACHTELD STORE badvalue}}]
        check "rejected open retains current store" [expr {
            ![catch {store get sentinel} value] && $value eq "retained"}]
        check "rejected open creates no alternate file" [expr {
            [lsort [glob -nocomplain -tails -directory $marker *]] eq $before}]
        store close
    }
    set unicode [file join $marker "caf\u00e9-\U0001f600.db"]
    store open $unicode
    store put unicode exact
    store close
    check "store creates exact non-BMP filename" [file exists $unicode]
    store open $unicode
    check "Unicode store persists" [expr {[store get unicode] eq "exact"}]
    store close
    set target [file join $marker "published-\U0001f600"]
    writebytes $candidate content
    ::machteld::Publish $candidate $target
    check "valid Unicode publication remains supported" [expr {[readbytes $target] eq "content"}]
    testDeleteLinks $marker
    testLongPaths $marker
    testStoreRefusals $marker
} finally {
    catch {store close}
    file delete -force $marker
}
check "the test leaves nothing behind" [expr {![file exists $marker]}]
puts "native filesystem: $checks checks, $failures failures"
if {$failures} {exit 1}
