package require machteld

if {$argv eq {--worker}} {
    worker on nativePid {} {
        package require -exact cffi 2.0.3
        set dll [cffi::Wrapper new kernel32.dll]
        $dll function GetCurrentProcessId uint {}
        try {return [expr {[GetCurrentProcessId] == [pid]}]} finally {
            rename GetCurrentProcessId {}
            $dll destroy
        }
    }
    worker serve
    return
}

proc check {name expression} {
    if {![uplevel 1 [list expr $expression]]} {error "FAIL $name"}
    puts "ok   $name"
}

# Structures, in a process of their own: cffi 2.0.3 as its author released it
# checks a field that Tcl 9 leaves empty, and with its assertions compiled in
# the first declaration that names a structure ends the process.
proc windowsStructures {} {
    cffi::Struct create ::POINT {x int y int}
    cffi::Struct create ::RECT {left int top int right int bottom int}
    cffi::Struct create ::SYSTEMTIME {
        year ushort month ushort weekday ushort day ushort
        hour ushort minute ushort second ushort ms ushort
    }
    cffi::Struct create ::FILETIME {low uint high uint}
    cffi::Struct create ::TIMEZONE {
        bias int
        standardName winchars[32] standardDate struct.SYSTEMTIME standardBias int
        daylightName winchars[32] daylightDate struct.SYSTEMTIME daylightBias int
    }
    cffi::Struct create ::OSVERSION {
        size {uint structsize} major uint minor uint build uint platform uint
        servicePack winchars[128]
    }
    cffi::Struct create ::DIV {quot int rem int}
    cffi::Struct create ::LLDIV {quot longlong rem longlong}

    foreach dll {user32 kernel32 ntdll gdi32 ucrtbase} {
        set $dll [cffi::Wrapper new $dll.dll]
    }
    $user32 function PtInRect int {rect {struct.RECT byref} point struct.POINT}
    set box {left 10 top 10 right 20 bottom 20}
    check {Windows takes a structure by value and one by reference} {
        [PtInRect $box {x 15 y 11}] == 1 && [PtInRect $box {x 15 y 20}] == 0
    }
    # Eight bytes come back in a register, sixteen through a hidden pointer.
    $ucrtbase function div struct.DIV {a int b int}
    $ucrtbase function lldiv struct.LLDIV {a longlong b longlong}
    check {structures returned by value} {
        [div -17 5] eq {quot -3 rem -2} && [lldiv 10000000000001 10] eq {quot 1000000000000 rem 1}
    }
    $kernel32 function SystemTimeToFileTime {int nonzero} {from {struct.SYSTEMTIME byref} to {struct.FILETIME out}}
    $kernel32 function FileTimeToSystemTime {int nonzero} {from {struct.FILETIME byref} to {struct.SYSTEMTIME out}}
    set moment {year 2024 month 2 weekday 4 day 29 hour 12 minute 34 second 56 ms 789}
    SystemTimeToFileTime $moment stamp
    FileTimeToSystemTime $stamp back
    set ticks [expr {([clock scan {2024-02-29 12:34:56} -gmt 1] + 11644473600) * 10000000 + 7890000}]
    check {structures passed in and filled by reference} {
        [dict get $stamp high] * 4294967296 + [dict get $stamp low] == $ticks && $back eq $moment
    }
    $user32 function OffsetRect {int nonzero} {rect {struct.RECT inout} dx int dy int}
    OffsetRect box 5 -5
    check {a structure changed in place} {$box eq {left 15 top 5 right 25 bottom 15}}
    # Ninety minutes ahead of UTC, and no summer time.
    $kernel32 function SystemTimeToTzSpecificLocalTime {int nonzero} {
        zone {struct.TIMEZONE byref} universal {struct.SYSTEMTIME byref} local {struct.SYSTEMTIME out}
    }
    set never {year 0 month 0 weekday 0 day 0 hour 0 minute 0 second 0 ms 0}
    SystemTimeToTzSpecificLocalTime [dict create bias -90 standardName Here standardDate $never standardBias 0 \
        daylightName There daylightDate $never daylightBias 0] $moment local
    check {structures and text arrays inside a structure} {
        $local eq {year 2024 month 2 weekday 4 day 29 hour 14 minute 4 second 56 ms 789}
    }
    $ntdll function RtlGetVersion {int zero} {version {struct.OSVERSION inout}}
    set version {size 0 major 0 minor 0 build 0 platform 0 servicePack {}}
    dict unset version size
    RtlGetVersion version
    check {a structure that carries its own size} {
        [dict get $version major] == 10 && [dict get $version build] >= 26100 && [dict get $version servicePack] eq {}
    }
    $gdi32 stdcall CreatePolygonRgn pointer.HRGN {points struct.POINT[n] n int mode int}
    $gdi32 stdcall GetRgnBox {int nonzero} {region pointer.HRGN box {struct.RECT out}}
    $gdi32 stdcall DeleteObject {int nonzero} {object {pointer.HRGN dispose}}
    set region [CreatePolygonRgn {{x 3 y 4} {x 30 y 4} {x 30 y 40} {x 3 y 40}} 4 1]
    try {GetRgnBox $region bounds} finally {DeleteObject $region}
    check {an array of structures passed in} {$bounds eq {left 3 top 4 right 30 bottom 40}}
    $gdi32 function CreateCompatibleDC pointer.HDC {dc {pointer.HDC nullok}}
    $gdi32 function SetViewportOrgEx {int nonzero} {dc pointer.HDC x int y int old {pointer nullok}}
    $gdi32 function LPtoDP {int nonzero} {dc pointer.HDC points {struct.POINT[n] inout} n int}
    $gdi32 function DeleteDC {int nonzero} {dc {pointer.HDC dispose}}
    set dc [CreateCompatibleDC NULL]
    set points {{x 1 y 2} {x 3 y 4}}
    try {
        SetViewportOrgEx $dc 100 200 NULL
        LPtoDP $dc points 2
    } finally {DeleteDC $dc}
    check {an array of structures changed in place} {$points eq {{x 101 y 202} {x 103 y 204}}}
}

proc fixtureStructures {dll} {
    cffi::Struct create ::Byte1 {a uchar}
    cffi::Struct create ::Byte3 {a uchar b uchar c uchar}
    cffi::Struct create ::Short2 {a short b short}
    cffi::Struct create ::Float2 {a float b float}
    cffi::Struct create ::Double3 {a double b double c double}
    cffi::Struct create ::Mixed {n int x double last uchar}
    cffi::Struct create ::Nested {first struct.Short2 inner struct.Mixed pair struct.Float2}
    cffi::Struct create ::Holder {points struct.Short2[3] name chars[8] wide winchars[4]}
    cffi::Struct create ::Counted {count int values int[count]}
    cffi::Struct create ::Borrowed {text string name chars[4]}
    $dll functions {
        FixtureByte1 struct.Byte1 {v struct.Byte1}
        FixtureByte3 struct.Byte3 {v struct.Byte3}
        FixtureShort2 struct.Short2 {v struct.Short2}
        FixtureFloat2 struct.Float2 {v struct.Float2}
        FixtureDouble3 struct.Double3 {v struct.Double3 scale double}
        FixtureNested struct.Nested {before int v struct.Nested after int}
        FixtureReference int {in {struct.Nested byref} change {struct.Short2 inout} out {struct.Mixed out}}
        FixtureArray int {in struct.Short2[n] out {struct.Short2[n] out} n int}
        FixtureHolder void {h {struct.Holder inout}}
        FixtureCounted int {c {struct.Counted inout}}
    }
    check {structures of 1, 3, 4, 8 and 24 bytes pass and return by value} {
        [FixtureByte1 {a 41}] eq {a 42} && [FixtureByte3 {a 1 b 2 c 3}] eq {a 3 b 1 c 2} &&
        [FixtureShort2 {a 1 b -2}] eq {a -2 b 1} && [FixtureFloat2 {a 1.5 b -2.5}] eq {a -2.5 b 1.5} &&
        [FixtureDouble3 {a 1 b 2 c 3} 1.5] eq {a 1.5 b 3.0 c 4.5}
    }
    set nested {first {a 1 b 2} inner {n 3 x 4.5 last 6} pair {a 7.5 b 8.5}}
    check {a nested structure passes and returns by value between other arguments} {
        [FixtureNested 11 $nested 20] eq {first {a 11 b 2} inner {n 23 x 4.5 last 7} pair {a 7.5 b -8.5}}
    }
    set change {a 10 b 20}
    check {one call reads, changes and fills structures} {
        [FixtureReference $nested change filled] == 3 &&
        $change eq {a 11 b 20} && $filled eq {n -3 x 4.5 last 6}
    }
    check {arrays of structures pass in and out} {
        [FixtureArray {{a 1 b 2} {a 3 b 4} {a 5 b 6}} swapped 3] == 9 && $swapped eq {{a 2 b 1} {a 4 b 3} {a 6 b 5}}
    }
    set holder {points {{a 1 b 2} {a 3 b 4} {a 5 b 6}} name abcdefg wide xyz}
    FixtureHolder holder
    check {arrays of structures and of characters inside a structure} {
        $holder eq {points {{a 5 b 6} {a 3 b 4} {a 1 b 2}} name Bbcdefg wide Wyz}
    }
    set counted {count 3 values {1 2 3}}
    check {a structure that ends in an array of a length of its own} {
        [FixtureCounted counted] == 6 && $counted eq {count 3 values {-1 -2 -3}}
    }
    set block [cffi::memory new struct.Holder $holder ::Holder]
    try {
        check {structures in native memory} {
            [cffi::memory get $block struct.Holder] eq $holder && [Holder fromnative $block] eq $holder &&
            [Holder getnative $block name] eq {Bbcdefg} && [Holder frombinary [Holder tobinary $holder]] eq $holder
        }
    } finally {cffi::memory free $block}
}

# One line for each mistake or corner that ended the process before. Each has
# the result, or a part of the message, that a script sees now.
proc declarations {dll} {
    cffi::alias define ::Nothing void
    cffi::alias define ::Many {int[n]}
    cffi::alias define ::Variable struct.Counted
    cffi::Struct create ::Packed {n uchar v int[n]} -pack 1
    cffi::Struct create ::PackedPart {c uchar i struct.Counted} -pack 1
    cffi::Struct create ::Outer {c int i struct.Counted}
    cffi::Struct create ::Unsigned {count uint values int[count]}
    cffi::Struct create ::Long {count ulonglong values int[count]}
    # An object as COM lays one out: a pointer to a table of functions.
    cffi::Interface create ::Base
    ::Base methods {# {} {} first int {} # {} {} length int {length int}}
    set table [cffi::memory new {pointer[2] unsafe} [lmap name {FixtureDependency FixtureLength} {
        cffi::pointer make [$dll addressof $name]
    }]]
    set object [cffi::memory new {pointer unsafe} $table ::Base]
    foreach {name body result} {
        {an interface inherits from another} {cffi::Interface create ::Derived -inherit ::Base} ::Derived
        {a comment takes no place in an interface's table} {list [::Base.first $object] [::Base.length $object 77]} {30 77}
        {an array of a type without a size} {cffi::type size {::Nothing[n]} -vlacount 3} {error *::Nothing?n?*}
        {an array of a structure without a fixed size} {cffi::type size {::Variable[3]}} {error *::Variable?3?*}
        {a fixed size in place of a variable one} {cffi::type size {::Many[5]}} 20
        {a packed structure with an array at its end} {
            list [::Packed size -vlacount 3] [::Packed frombinary [::Packed tobinary {n 2 v {1 -2}}]]
        } {13 {n 2 v {1 -2}}}
        {a packed structure that ends in such a structure} {::PackedPart size -vlacount 3} 17
        {structures that pass by reference only: packed, with an array, text or a UUID, or around one of these} {
            cffi::Struct create ::Tight {a uchar b int} -pack 1
            cffi::Struct create ::Numbers {v int[2]}
            cffi::Struct create ::Text {t chars[4]}
            cffi::Struct create ::Ident {id uuid}
            cffi::Struct create ::Around {text struct.Text}
            lmap {type fields} {
                Tight {a 1 b 2} Numbers {v {1 2}} Text {t abc} Ident {id 01020304-0506-0708-090a-0b0c0d0e0f00} Around {text {t abc}}
            } {
                $dll function {FixtureUntouched FixtureRead} int [list v [list struct.$type byref] other {pointer nullok}]
                set tried [list [FixtureRead $fields NULL]]
                foreach {returns parameters arguments} [list int [list v struct.$type] [list $fields] struct.$type {} {}] {
                    lappend tried [catch {$dll function FixtureShort2 $returns $parameters; FixtureShort2 {*}$arguments}]
                }
                set tried
            }
        } {{0 1 1} {0 1 1} {0 1 1} {0 1 1} {0 1 1}}
        {a structure whose function says that there is more than it has room for} {
            set alone {count 2 values {1 2}}
            set within {c 7 i {count 2 values {3 4}}}
            FixtureReport alone 0 1000000
            FixtureReportWithin within 1 2000000000
            list $alone $within
        } {{count 1000000 values {1 2}} {c 7 i {count 2000000000 values {3 4}}}}
        {the same with a count beyond an int, of 32 bits and of 64} {
            set unsigned {count 2 values {1 2}}
            set long {count 2 values {1 2}}
            FixtureReportUnsigned unsigned 0 -1
            FixtureReportLong long 0 -1
            list $unsigned $long
        } {{count 4294967295 values {1 2}} {count 4294967295 values {1 2}}}
        {a structure beyond 2 GB} {cffi::Struct create ::Huge {a uchar[2000000000] b uchar[2000000000]}} {error *too large*}
        {an array beyond 2 GB} {cffi::type size {int[1073741824]}} {error *array size*}
        {a length beyond 2 GB} {::Counted size -vlacount 1073741823} {error *too large*}
        {a length in a binary value beyond 2 GB} {::Counted frombinary [binary format i 1073741823]} {error *too large*}
        {a length of 64 bits that an int would cut to one} {::Long frombinary [binary format wi 4294967297 5]} {error *too large*}
        {a structure without its array} {::Outer new} {error *}
        {a binary value that is too short} {cffi::type frombinary {int[1000000]} abcd} {error *runcated*}
        {text where bytes belong} {
            lmap script {
                {cffi::memory frombinary \u20ac} {::Short2 frombinary \u20ac\u20ac\u20ac\u20ac} {FixtureLength \u20ac 1}
            } {catch $script}
        } {1 1 1}
        {a full character array without an end mark} {
            cffi::Struct create ::Full {a chars[4] b int c winchars[2] d int}
            ::Full frombinary [binary format a4ia4i abcd 0x65656565 x\0y\0 7]
        } {a abcd b 1701143909 c xy d 7}
        {an encoding whose end mark has no room} {$dll function FixtureLength int {bytes chars.utf-32[2] n int}; FixtureLength a 1} {error *}
        {an output that the function leaves alone} {
            # Fill the memory that the next call takes its arguments from.
            set text [string repeat ab 4000]
            FixtureFillWide text 9000
            FixtureUntouched record text
            list $record $text
        } {{text {} name {}} {}}
        {an output that may be left out, with a variable and without} {
            list [FixtureOptional fresh pointer] $fresh [FixtureOptional {} pointer]
        } {0 {text {} name {}} 0}
        {handles that a function disposes of: one, none, and the array left out} {
            set handle [cffi::pointer safe [cffi::pointer make 4096 ::H]]
            set gone [list [cffi::pointer isvalid $handle] [FixtureDispose [list $handle] 1] [cffi::pointer isvalid $handle]]
            # Write zeros and then something else over the memory that the next
            # call takes its arguments from.
            set area [cffi::memory allocate 3000]
            foreach {type text} [list {winchars[1500] multisz} [lrepeat 1400 {}] {winchars[1500]} [string repeat \u4141 1400]] {
                foreach call {{FixtureDispose {} 0} {FixtureDisposeChanged {} 2}} {
                    cffi::memory set $area $type $text
                    lappend gone [{*}$call]
                }
            }
            cffi::memory free $area
            set gone
        } {1 0 0 0 0 0 0}
        {a result shorter than its buffer} {set n 20; FixtureFill buffer n; list $buffer $n} {xx 3}
        {a list of texts as large as its buffer} {set list {ab cd}; FixtureFillMany list 60000; llength $list} 1
        {a variadic function that returns an output} {FixtureVariadic 2 {int 4} {int 5}} 9
        {a structure at no address} {FixtureInvalid} {error *NULL*}
        {text at no address} {$dll function FixtureInvalid {winstring nullok} {}; FixtureInvalid} {}
        {an invalid handle stays one} {$dll function FixtureInvalid {pointer.H nullok} {}; FixtureInvalid} 0xffffffffffffffff^::H
        {a call through no function} {cffi::call NULL} {error *prototype*}
        {a list of tags with an empty one in it} {
            set tags [list ::Lower {} ::Lowest]
            cffi::pointer castable $tags ::Upper
            set tags
        } {::Lower {} ::Lowest}
        {an allocation beyond the memory} {cffi::memory allocate 999999999999999} {error *}
    } {
        $dll functions {
            FixtureFillWide int {text {winchars[n] inout} n int}
            FixtureLength int {bytes binary n int}
            {FixtureUntouched FixtureUntouched} int {record {struct.Borrowed out} text {string out}}
            {FixtureUntouched FixtureOptional} int {record {struct.Borrowed out nullifempty} pointer {pointer out}}
            {FixtureUntouched FixtureDispose} int {handles {pointer.::H[n] dispose novaluechecks} n int}
            {FixtureUntouched FixtureDisposeChanged} int {handles {pointer.::H[n] inout dispose nullifempty} n int}
            FixtureReport int {counted {struct.Counted inout} field int count int}
            {FixtureReport FixtureReportWithin} int {outer {struct.Outer inout} field int count int}
            {FixtureReport FixtureReportUnsigned} int {counted {struct.Unsigned inout} field int count int}
            {FixtureReport FixtureReportLong} int {counted {struct.Long inout} field int count int}
            FixtureFill int {buffer {chars[size] out} size {int inout}}
            {FixtureFillWide FixtureFillMany} int {list {winchars[n] inout multisz} n int}
            FixtureVariadic {int nonzero} {sum {int out retval} count int ...}
            FixtureInvalid {struct.Short2 byref} {}
        }
        # The name goes out first: it is the last line when the process ends.
        puts "     $name"
        flush stdout
        if {[catch $body value]} {set value "error $value"}
        if {$value ne $result && !([string match {error *} $result] && [string match $result $value])} {
            error "FAIL $name: $value"
        }
        puts "ok   $name"
    }
}

if {[lindex $argv 0] eq {--structures}} {
    package require -exact cffi 2.0.3
    windowsStructures
    set dll [cffi::Wrapper new [lindex $argv 1]]
    fixtureStructures $dll
    declarations $dll
    exit 0
}

set self [file normalize [info script]]
set fixture [file normalize [lindex $argv 0]]
set dependency [file normalize [lindex $argv 1]]
set scratch [file join $env(TEMP) machteld-cffi-[pid]-[binary encode hex [hash random 8]]]
set originalDir [pwd]
set originalPath $env(PATH)
file mkdir $scratch
try {
    check {lazy static package is advertised before use} {
        [package versions cffi] eq "2.0.3" && [package provide cffi] eq "" && ![namespace exists ::cffi]
    }
    check {exact package and libffi backend} {
        [package require -exact cffi 2.0.3] eq "2.0.3" && [cffi::pkgconfig get backend] eq "libffi"
    }
    check {callback and development commands are absent} {
        [info commands ::cffi::callback] eq {} && [info commands ::cffi::sandbox] eq {}
    }
    set system [cffi::Wrapper new kernel32.dll]
    $system function GetCurrentProcessId uint {}
    $system destroy
    check {bound symbol retains its module after wrapper destruction} {[GetCurrentProcessId] == [pid]}
    rename GetCurrentProcessId {}

    set safe [interp create -safe]
    try {
        check {safe interpreter cannot initialize the static package} {
            [catch {interp invokehidden $safe load {} Cffi}] &&
            [interp eval $safe {catch {package require cffi}}] && ![interp eval $safe {namespace exists ::cffi}]
        }
    } finally {interp delete $safe}
    set child [interp create]
    try {
        check {normal child can independently require and use cffi} {
            [interp eval $child {
                package require -exact cffi 2.0.3
                set d [cffi::Wrapper new kernel32.dll]
                $d function GetCurrentProcessId uint {}
                GetCurrentProcessId
            }] == [pid]
        }
    } finally {interp delete $child}

    set adjacent [file join $scratch "pé\U0001f600"]
    file mkdir $adjacent
    set candidate [file join $adjacent [file tail $fixture]]
    file copy $fixture $candidate
    file copy $dependency $scratch
    cd $scratch
    set env(PATH) "[file nativename [file dirname $fixture]];$originalPath"
    foreach path [list {} [file tail $fixture] [file join [file tail $adjacent] [file tail $fixture]] \
                       "C:[file tail $fixture]" "kernel32.dll\u0000ignored"] {
        check "DLL addressing rejects [list $path]" {[catch {cffi::Wrapper new $path}]}
    }
    check {a private dependency present only in cwd or PATH is rejected} {[catch {cffi::Wrapper new $candidate}]}
    file copy $dependency $adjacent
    set dll [cffi::Wrapper new $candidate]
    check {loaded private DLL still cannot satisfy a bare system name} {
        [catch {cffi::Wrapper new [file tail $candidate]}]
    }
    $dll function FixtureDependency int {}
    $dll function FixtureWideW winstring {text winstring}
    $dll function FixtureUnpairedW winstring {}
    $dll function FixtureMultiW {winstring multisz} {}
    check {an absolute DLL finds its adjacent private dependency} {[FixtureDependency] == 30}
    set text "A\U0001f600é"
    check {Windows text round trips a supplementary character} {[FixtureWideW $text] eq $text}
    check {invalid UTF-16 input and single or MULTI_SZ results raise errors} {
        [catch {FixtureWideW "\ud800"}] && [catch {FixtureUnpairedW}] && [catch {FixtureMultiW}]
    }
    check {invalid Windows memory APIs return Tcl errors} {[catch {cffi::memory fromwinstring "\udc00"}]}
    set p [cffi::memory frombinary [binary decode hex 00d80000]]
    try {
        check {invalid Windows memory text is rejected} {[catch {cffi::memory towinstring $p}]}
    } finally {cffi::memory free $p}
    check {symbol lookup preserves the cffi error family} {
        [catch {$dll addressof MissingFixtureEntry} message options] &&
        [lrange [dict get $options -errorcode] 0 1] eq {cffi NOT_FOUND}
    }
    foreach cmd {FixtureDependency FixtureWideW FixtureUnpairedW FixtureMultiW} {rename $cmd {}}
    $dll destroy
    set result [run -timeout 90s -- [info nameofexecutable] $self --structures $candidate]
    puts -nonewline [encoding convertfrom utf-8 [dict get $result out]]
    if {[dict get $result status] ne {ok}} {
        error "FAIL structures: [dict get $result status] [dict get $result exit] [encoding convertfrom utf-8 [dict get $result err]]"
    }
    file delete $candidate
    check {last wrapper and binding release the DLL} {![file exists $candidate]}
    set pool [pool create -width 1 -- [info nameofexecutable] $self --worker]
    try {
        pool submit $pool [list [dict create op nativePid]]
        set reply [lindex [pool wait $pool -timeout 30s] 0]
        check {worker initializes its own cffi and calls the native API} {
            [dict get $reply ok] && [dict get $reply result]
        }
    } finally {pool close $pool}
} finally {
    set env(PATH) $originalPath
    cd $originalDir
    file delete -force $scratch
}
