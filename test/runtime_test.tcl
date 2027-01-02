# Tcl runtime services: CLI/logging, worker protocol, pool, pmap, help/version.

package require machteld

set MT [info nameofexecutable]
set HERE [file dirname [file normalize [info script]]]
set WORKER [file join $HERE fixtures worker_program.tcl]
set WORK [file join $env(TEMP) machteld-runtime-test-[pid]]
file delete -force $WORK
file mkdir $WORK

set fails 0
proc check {name condition} {
    if {$condition} { puts "ok   $name" } else { incr ::fails; puts "FAIL $name" }
}
proc errcode_of {script} {
    if {[catch {uplevel 1 $script} message options] == 0} { return {} }
    return [dict get $options -errorcode]
}
proc result_of {reply} {
    return [dict getdef $reply result {}]
}

# The expected version is DERIVED from src/machteld.h -- the same canonical
# regex the reference generator enforces. Two release gates in a row caught
# hardcoded versions in test files (entry_test.ps1, then here); a literal in a
# test is a list maintained by memory, and those fall behind.
set header [open [file join [file dirname [info script]] .. src machteld.h] r]
set headerText [read $header]
close $header
if {![regexp -line {^#define\s+MACHTELD_VERSION\s+"([1-9][0-9]*)"} $headerText -> expectedVersion]} {
    error "src/machteld.h has no canonical MACHTELD_VERSION"
}

set expected {app audio browser canon child cli clipboard desktop detach dirs docs graphviz hash help hls http intervals json links lock log manifest mtps pmap pool pty publish run scope store surface version wait watch worker wrap}
check "the package, its present version and the version command give the one number in machteld.h" [expr {
    [package require machteld] eq $expectedVersion && [package present machteld] eq $expectedVersion &&
    [version] eq $expectedVersion}]
# The version is one natural number, which Tcl reads as a major version: a
# floor accepts this runtime and every later one, and an upper bound, which
# Tcl excludes, refuses the runtime it names (the contract's entry rules).
set nextVersion [expr {$expectedVersion + 1}]
set priorVersion [expr {$expectedVersion - 1}]
check "this and an earlier package floor and a bounded range accept this runtime" [expr {
    [package require machteld $expectedVersion-] eq $expectedVersion &&
    [package require machteld $priorVersion-] eq $expectedVersion &&
    [package require machteld $expectedVersion-$nextVersion] eq $expectedVersion}]
check "package upper bound, later floor and bare earlier number refuse this runtime" [expr {
    [catch {package require machteld $priorVersion-$expectedVersion}] &&
    [catch {package require machteld $nextVersion-}] && [catch {package require machteld $priorVersion}]}]
# 0.50 and 0.51 had a product number beside the package's. Nothing selects or
# keeps a second one.
check "the version command takes no selector and no second number is left" [expr {
    [errcode_of {version -product}] eq {TCL WRONGARGS} && ![info exists ::machteld::productVersion] &&
    [dict get [manifest] version args] eq {} && ![dict exists [manifest] version options]}]
check "manifest exposes the compact runtime surface" [expr {
    [lsort [dict keys [manifest]]] eq $expected}]
check "retired macht command is absent" [expr {
    [info commands ::machteld::macht] eq "" && ![dict exists [manifest] macht]}]
# X registered its C commands in ::machteld::x and as ::machteld::Guard*. The
# manifest check does not see commands outside the palette, so look for them.
check "no command or package of the removed X compiler is left" [expr {
    ![namespace exists ::machteld::x] && [info commands ::machteld::Guard*] eq {} &&
    [catch {package require application-compiler}]}]
set metadata [manifest]
set missing {}
foreach verb $expected {
    if {$verb ne "clipboard" && [namespace which -command $verb] eq {}} { lappend missing $verb }
}
check "all public bare commands resolve before Tk loads and clipboard requires qualification" [expr {
    $missing eq {} && [package provide Tk] eq {} && [namespace which -command clipboard] eq {} &&
    [dict get $metadata clipboard qualified_only] && [string is boolean -strict [::machteld::clipboard owned]]}]
check "manifest distinguishes launch-window and presentation options" [expr {
    "-window" in [dict get $metadata child subcommands start options] &&
    "-class" ni [dict get $metadata child subcommands start options] &&
    [dict get $metadata child subcommands present options] eq {-class} &&
    [dict get $metadata child subcommands present returns] eq {cloaked foreground iconic onScreen status visible}}]
set pty_map [namespace ensemble configure ::machteld::pty -map]
check "PTY public ensemble agrees with merged manifest" [expr {
    [lsort [dict keys $pty_map]] eq
    [lsort [dict keys [dict get $metadata pty subcommands]]]}]
check "PTY manifest advertises its closed error-code set" [expr {
    [dict get $metadata pty codes] eq
    {badvalue launch limit nohandle notfound oserror timeout usage}}]
check "worker separates reply-only protocol codes" [expr {
    [dict get $metadata worker codes] eq {badvalue limit usage} &&
    [dict get $metadata worker replycodes] eq {failed limit notfound parse usage}}]
check "pool separates poison reply from raised codes" [expr {
    [dict get $metadata pool codes] eq {badvalue busy failed launch limit nohandle timeout usage} &&
    [dict get $metadata pool replycodes] eq {poison}}]
check "help advertises bounded embedded-reference discovery" [expr {
    [string match {*docs get*} [help]] && [string match {*docs search*} [help]] &&
    [string match {*docs schema*} [help]]}]
set embedded_module_path [file normalize \
    [file join [file dirname [info library]] tcl9 9.0]]
# The check-in that a build names comes from the sources. A private change would
# leave it, so the lock must hold none for Tcl or Tk either.
check "Tcl is upstream's 9.0.5, built from the sources of its release" [expr {
    [info patchlevel] eq "9.0.5" && $::machteld::tk_patchlevel eq "9.0.5" &&
    [tcl::build-info commit] eq "0b945a59bb0f676f0ad7e10f36b67017b100bfcfcc1a9c3d49976399e959eec1"}]
set lockFile [open [file join [file dirname [file dirname [file normalize [info script]]]] tools dependencies.lock.json]]
fconfigure $lockFile -encoding utf-8
try {set lock [json decode [read $lockFile]]} finally {close $lockFile}
check "no change to Tcl or Tk is recorded" [expr {
    [lmap patch [dict get $lock patches] {if {![string match t*@* [dict get $patch appliesTo]]} continue; set patch}] eq {}}]
check "embedded Tcl modules include msgcat" [expr {
    [package require msgcat 1.7] eq "1.7.2" &&
    [string match {//zipfs:/*} $embedded_module_path] &&
    $embedded_module_path in [tcl::tm::path list]}]
check "embedded clock has catalogs and named timezone data" [expr {
    [string match {*UTC 1970} [clock format 0 -timezone :UTC]] &&
    [string match {*1970} [clock format 0 -locale nl_BE -timezone :Europe/Brussels]]}]
check "embedded Tcl library carries legacy encodings" [expr {
    [binary encode hex [encoding convertto cp1252 \u20ac]] eq "80"}]
set pkgconfig_ok 1
foreach {key expected_value} {
    bindir,install //zipfs:/app
    bindir,runtime //zipfs:/app
    docdir,install //zipfs:/app/reference
    docdir,runtime //zipfs:/app/reference
    includedir,install //zipfs:/app
    includedir,runtime //zipfs:/app
    libdir,install //zipfs:/app
    libdir,runtime //zipfs:/app
    scriptdir,install //zipfs:/app/tcl_library
    scriptdir,runtime //zipfs:/app/tcl_library
} {
    if {[::tcl::pkgconfig get $key] ne $expected_value} {
        set pkgconfig_ok 0
    }
}
check "embedded Tcl package paths identify the self-mounted runtime" $pkgconfig_ok
set notice_ok 1
foreach {notice expected} {
    Apache-2.0.txt cf76e7aedbbc961da15e0fd7707f3fb902ec5830ef27da6514c870b32e922c07
    Tcl-9.0.5.txt c0a69a2bfd757361ec7e6143973b103c90409316b49e9c88db26ad6388e79f16
    Tk-9.0.5.txt  2cde822b93ca16ae535c954b7dfe658b4ad10df2a193628d1b358f1765e8b198
    Tk-logo-9.0.5.txt 2695adff8e900c31b4d86414d22b8a49d6dd865ca3dd99678fa355cdc46093a8
    zlib-1.4.txt e32ff4e00d9d94930537635291da39e7e612703334bf6fde8c7f1686fe8a45a2
    LibTomMath-1.3.0.txt 2fa64b163659f41965c9815882a8296d3d03ff546b76153e11445f9bdecf955a
    yyjson-0.12.0.txt 45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947
    cffi-2.0.3.txt cdff44ed75ce0f7c9625165bdb86cc4221fab9479eeda359f9d8268db2a9591d
    tclh-6afd306.txt 5f1172dc3b77b33f1e856cf7a6f9fafa427e914e3e1b2e300ca1eb766d4e1c76
    graphviz-16.1.2.txt 0becf16567beb77fa252b7664631dd177c8f9a1889e48995b45379c7130e5303
    graphviz-ellipse.txt 133e194718ad2183f397682ca271ff088de745d6859c524483e1c743f1b992cd
    expat-2.8.1.txt 31b15de82aa19a845156169a17a5488bf597e561b2c318d159ed583139b25e87
    rae.txt 6ecd1d4f5394b996f18f4c8710b78a20483cfcaa442c27b407049bc055a6c8ac
    minimp3.txt 7b9c7199a56130e88d9b8f2dd7c820ffd113f7033d624e248dfd80b52d9afd8e
    libffi-3.5.2.txt d5699fa516968e3a1550e6c902b7441c78856f2603d61bedd0b0662a26655366
    xxHash-0.8.3.txt 6ffedbc0f7878612d2b23589f1ff2ab15633e1df7963a5d9fc750ec5500c7e7a
    Lunar-MIT.txt cbb7f254644d1d37dd614d46aa6eb00a8103a95c01344fcbee5472b0fe33a1cd
    Airwave-MIT.txt f29f3917447bac41c183d1f0d0587a9cf091ce719215ecec9a4d3a47577f7564
    Els-MIT.txt 6ecd1d4f5394b996f18f4c8710b78a20483cfcaa442c27b407049bc055a6c8ac
    Ann-MIT.txt 6ecd1d4f5394b996f18f4c8710b78a20483cfcaa442c27b407049bc055a6c8ac
} {
    set path [file join //zipfs:/app/licenses $notice]
    if {![file isfile $path]} {
        set notice_ok 0
        continue
    }
    set channel [open $path rb]
    set bytes [read $channel]
    close $channel
    if {[hash sum sha256 $bytes] ne $expected} { set notice_ok 0 }
}
check "embedded runtime carries every exact required license notice" $notice_ok
set zlib_probe [binary format H* 000102037f80feff4d61636874656c64]
check "embedded Tcl zlib round-trips arbitrary bytes" [expr {
    [zlib decompress [zlib compress $zlib_probe]] eq $zlib_probe}]
set bignum_probe [expr {1 << 200}]
check "embedded Tcl supports LibTomMath bignums" [expr {
    $bignum_probe > 0 && ($bignum_probe >> 200) == 1 &&
    ($bignum_probe & ($bignum_probe - 1)) == 0}]

set spec {
    --count {type int default 2 min 1 max 8 help "number of iterations"}
    --quiet {type flag help "suppress output"}
    format  {type string default text choices {text json}}
}
set parsed [cli parse {--count 4 --quiet json} $spec]
check "CLI parses typed options and positionals" [expr {
    [dict get $parsed count] == 4 && [dict get $parsed quiet] &&
    [dict get $parsed format] eq "json"}]
check "CLI supplies declared defaults" [expr {
    [dict get [cli parse {} $spec] count] == 2}]
check "CLI returns --help as data" [expr {[dict get [cli parse {--help} $spec] help]}]
set requiredHelpSpec {
    --token {type string required 1}
    path    {type string required 1}
}
check "CLI help bypasses missing required values" [expr {
    [dict get [cli parse {--help} $requiredHelpSpec] help]}]
check "CLI help still rejects unexpected positional arguments" [expr {
    [errcode_of {cli parse {one two --help} $requiredHelpSpec}]
        eq {MACHTELD CLI usage}}]
check "CLI help still rejects malformed provided options" [expr {
    [errcode_of {cli parse {--token --help} $requiredHelpSpec}]
        eq {MACHTELD CLI usage}}]
check "CLI enforces integer ranges" [expr {
    [errcode_of {cli parse {--count 99} $spec}] eq {MACHTELD CLI usage}}]
set badCliSpecs [list \
    "default type" {--count {type int default many}} \
    "flag default" {--quiet {type flag default maybe}} \
    "default constraints" {--count {type int default 9 max 8}} \
    "minimum type" {--count {type int min low}} \
    "maximum type" {--count {type int max high}} \
    "range applicability" {--name {min 1}} \
    "range order" {--count {type int min 2 max 1}} \
    "choice type" {--count {type int choices {1 many}}} \
    "flag choices" {--quiet {type flag choices {0 1}}} \
    "default choice" {--format {default yaml choices {text json}}} \
    "required boolean" {path {required maybe}} \
    "malformed choices" [dict create --format [dict create choices "\{"]]]
foreach {label badSpec} $badCliSpecs {
    check "CLI rejects invalid $label in the spec" [expr {
        [errcode_of [list cli parse {--not-declared} $badSpec]] eq {MACHTELD CLI badvalue}}]
}
set booleanSpec {--quiet {type flag default off required no}}
check "CLI preserves valid boolean declarations" [expr {
    [dict get [cli parse {} $booleanSpec] quiet] eq "off"}]
check "CLI durations require units" [expr {
    [cli duration 2s] == 2000 && [errcode_of {cli duration 2}] eq {MACHTELD CLI badvalue}}]
check "CLI durations accept the finite DWORD boundary" [expr {
    [cli duration 4294967294ms] == 4294967294 &&
    [cli duration 0000000001193h] == 4294800000}]
foreach value {4294967295ms 4294968s 71583m 1194h 999999999999999999999999999999999999999999ms} {
    check "CLI durations reject out-of-range $value" [expr {
        [errcode_of [list cli duration $value]] eq {MACHTELD CLI badvalue}}]
}

set logfile [file join $WORK runtime.log]
log configure -level info -file $logfile
log info "hello world" key "two words"
check "log filters below its threshold" [expr {![log debug hidden]}]
set channel [open $logfile r]
set logtext [read $channel]
close $channel
check "log renders structured values unambiguously" [string match {*INFO*hello world*key="two words"*} $logtext]
check "log configuration is introspectable" [expr {
    [dict get [log configure] level] eq "info" && [dict get [log configure] file] eq $logfile}]
check "log rejects unknown levels" [expr {
    [errcode_of {log configure -level verbose}] eq {MACHTELD LOG badvalue}}]
log configure -channel stderr

# Worker schema and namespace placement are tested in-process before transport.
worker on local-double {value} { expr {$value * 2} }
check "worker reports registered argument schema" [expr {
    [dict get [worker ops] local-double] eq "value"}]
namespace eval ::runtime_fixture {
    namespace path ::machteld
    proc helper {value} { return "local:$value" }
    worker on namespaced {value} { helper $value }
}
check "worker handler stays in its declaring namespace" [expr {
    [::runtime_fixture::WorkerOp_namespaced x] eq "local:x"}]

# Real protocol framing over channel-mode supervision, including malformed
# input recovery and preservation of semantic error codes.
set worker [child start -channels -- $MT $WORKER]
set info [child info $worker]
set input [dict get $info stdin]
set output [dict get $info stdout]
# Speak the protocol the way the pool does: strict UTF-8 text over the binary
# channels `child -channels` hands over.
fconfigure $input -buffering line -translation lf -encoding utf-8
fconfigure $output -translation lf -encoding utf-8
proc ask_worker {request} {
    puts $::input [json encode -dict $request]
    flush $::input
    return [json decode [gets $::output]]
}
set reply [ask_worker {id 4 op echo text hello}]
check "worker protocol returns the request id" [expr {
    [dict get $reply id] == 4 && [result_of $reply] eq "hello"}]
set reply [ask_worker {id 5 op coded}]
check "worker protocol preserves semantic error codes" [expr {
    ![dict get $reply ok] && [dict get $reply code] eq {MACHTELD HASH badvalue}}]
puts $input "not JSON"
flush $input
set reply [json decode [gets $output]]
check "malformed request gets a failure reply" [expr {
    [dict get $reply code] eq {MACHTELD WORKER parse}}]
check "worker survives malformed input" [expr {
    [result_of [ask_worker {id 6 op echo text alive}]] eq "alive"}]
set unicode_text "café 世界"
check "worker protocol round-trips non-ASCII text" [expr {
    [result_of [ask_worker [dict create id 7 op echo text $unicode_text]]] eq $unicode_text}]
# A reply that cannot be encoded as plain JSON is still answered: an unanswered
# request would otherwise hold a director until its batch timeout.
set reply [ask_worker {id 8 op typed}]
check "worker answers an unencodable reply with a failure envelope" [expr {
    [dict get $reply id] == 8 && ![dict get $reply ok] &&
    [dict get $reply code] eq {MACHTELD WORKER failed}}]
check "worker survives an unencodable reply" [expr {
    [result_of [ask_worker {id 9 op echo text still-alive}]] eq "still-alive"}]
child close $worker

# Preserve pool correctness, ordering, large-pipe behavior, stderr draining and
# failure-mode findings as executable regressions.
set pool_token [pool create -width 4 -- $MT $WORKER]
set requests {}
for {set index 0} {$index < 24} {incr index} {
    lappend requests [dict create op echo text value-$index]
}
pool submit $pool_token $requests
set replies [pool wait $pool_token -timeout 30s]
check "pool returns every submitted item" [expr {[llength $replies] == 24}]
set expected_results {}
for {set index 0} {$index < 24} {incr index} { lappend expected_results value-$index }
check "pool preserves submission order" [expr {
    [lmap reply $replies {result_of $reply}] eq $expected_results}]
check "healthy pool reports no worker deaths" [expr {[dict get [pool info $pool_token] dead] == 0}]
pool submit $pool_token [list [dict create op echo text later]]
set later [pool wait $pool_token -timeout 10s]
check "a warm pool preserves worker identity and isolates consecutive replies" [expr {
    [llength $later] == 1 && [result_of [lindex $later 0]] eq "later" &&
    [dict get [lindex $later 0] id] == 24 && [dict get [pool info $pool_token] dead] == 0}]
pool close $pool_token

# The wire is UTF-8: non-ASCII request and reply text crosses the pool intact,
# and an item that cannot encode as plain JSON is refused at submission.
set pool_token [pool create -width 2 -- $MT $WORKER]
pool submit $pool_token [list [dict create op echo text $unicode_text] [dict create op echo text plain]]
set replies [pool wait $pool_token -timeout 30s]
check "pool carries non-ASCII text intact across its UTF-8 wire" [expr {
    [lmap reply $replies {result_of $reply}] eq [list $unicode_text plain]}]
pool close $pool_token
set pool_token [pool create -width 1 -- $MT $WORKER]
set typed_item [list [dict create op echo text [json value boolean true]]]
check "pool refuses an item that cannot encode as plain JSON" [expr {
    [errcode_of {pool submit $pool_token $typed_item}] eq {MACHTELD POOL badvalue}}]
pool close $pool_token

set pool_token [pool create -width 2 -- $MT $WORKER]
pool submit $pool_token [list [dict create op big bytes 1048576] [dict create op big bytes 2097152]]
set replies [pool wait $pool_token -timeout 30s]
check "multi-megabyte pool replies do not deadlock" [expr {
    [lmap reply $replies {string length [result_of $reply]}] eq {1048576 2097152}}]
pool close $pool_token

set pool_token [pool create -width 2 -- $MT $WORKER]
pool submit $pool_token [lrepeat 8 [dict create op noise bytes 10000]]
set replies [pool wait $pool_token -timeout 30s]
check "worker stderr cannot wedge the pool" [expr {[llength $replies] == 8}]
check "pool retains a bounded stderr diagnostic tail" [string match *diagnostic* [dict get [pool info $pool_token] stderr]]
pool close $pool_token

set pool_token [pool create -width 2 -maxtries 2 -- $MT $WORKER]
pool submit $pool_token [list [dict create op echo text before] [dict create op die] [dict create op echo text after]]
set replies [pool wait $pool_token -timeout 30s]
set pool_info [pool info $pool_token]
check "pool requeues work after worker death" [expr {
    [dict get $pool_info dead] >= 1 && [dict get $pool_info requeued] >= 1}]
check "poison item has a finite failure" [expr {
    [llength $replies] == 3 && ![dict get [lindex $replies 1] ok]}]
check "healthy items around poison still finish" [expr {
    [result_of [lindex $replies 0]] eq "before" &&
    [result_of [lindex $replies 2]] eq "after"}]
pool close $pool_token

# Pools and batches take their numbers from the sequence that children use, one
# for the whole process. So a token is never given again, in any interpreter.
set numbers {}
set other [interp create]
try {
    interp eval $other {load {} machteldproc}
    for {set round 0} {$round < 3} {incr round} {
        set pool_token [pool create -width 1 -- $MT $WORKER]
        lappend numbers [lindex [split $pool_token #] 1]
        set batch [pool submit $pool_token {}]
        set stranger [interp eval $other [list ::machteld::child start -- $MT --version]]
        lappend numbers [lindex [split $stranger #] 1]
        pool close $pool_token
    }
} finally { interp delete $other }
check "a pool token is unique in the process, over interpreters and time" [expr {
    [string is integer -strict [lindex $numbers 0]] && $numbers eq [lsort -unique -integer $numbers]}]

# A scope closes the pools that its body created, as a whole: with them go all
# their workers, also one that replaced another.
set before [child list]
scope {
    set inner_pool [pool create -width 3 -- $MT $WORKER]
    pool submit $inner_pool {{op die} {op echo text after}}
    pool wait $inner_pool -timeout 30s
}
check "scope closes a pool of its body with every worker" [expr {[child list] eq $before}]
check "a pool closed by its scope is gone, not broken" [expr {
    [errcode_of {pool info $inner_pool}] eq {MACHTELD POOL nohandle}}]
proc make_pool {} { set ::inner_pool [pool create -width 1 -- $::MT $::WORKER] }
coroutine pool_body apply {{} { scope { coroutine pool_maker make_pool } }}
check "so is one that a coroutine made for a body in another coroutine" [expr {
    [errcode_of {pool info $inner_pool}] eq {MACHTELD POOL nohandle} && [child list] eq $before}]
coroutine pool_body apply {{} { scope { make_pool; yield } }}
rename pool_body {}
check "and one whose coroutine is deleted in the scope" [expr {
    [errcode_of {pool info $inner_pool}] eq {MACHTELD POOL nohandle} && [child list] eq $before}]

# A pool from outside keeps its workers, whenever they were started: by a submit
# in the body, or by the event loop while the body waits for an answer.
set pool_token [pool create -width 1 -- $MT $WORKER]
pool submit $pool_token {{op die}}
pool wait $pool_token -timeout 30s
foreach {label requests} {
    "a worker started by submit" {{op echo text inside}}
    "a worker started by the event loop" {{op die} {op echo text inside}}
} {
    scope {
        pool submit $pool_token $requests
        pool wait $pool_token -timeout 30s
    }
    pool submit $pool_token {{op echo text outside}}
    set reply [lindex [pool wait $pool_token -timeout 30s] 0]
    check "a pool from outside a scope goes on after it: $label" [expr {
        [dict get $reply ok] && [result_of $reply] eq "outside"}]
}
pool close $pool_token
check "the pool from outside ends with its own close" [expr {[child list] eq $before}]

# A GUI/event callback may close a pool while PoolWait is running its event
# loop. Both a normal deadline and a simultaneously-ready zero timer must
# report the invalidated token, never an internal missing array element.
foreach observation_timeout {30s 0ms} {
    set before_children [child list]
    set before_channels [lsort [chan names]]
    set before_timers [lsort [after info]]
    set pool_token [pool create -width 2 -- $MT $WORKER]
    pool submit $pool_token [list [dict create op delay milliseconds 10000 text late]]
    after 0 [list pool close $pool_token]
    set close_code [errcode_of [list pool wait $pool_token -timeout $observation_timeout]]
    check "callback-close during wait ($observation_timeout) reports POOL nohandle" [expr {
        $close_code eq {MACHTELD POOL nohandle}}]
    check "callback-close ($observation_timeout) removes workers, channels and wait timer" [expr {
        [child list] eq $before_children && [lsort [chan names]] eq $before_channels &&
        [lsort [after info]] eq $before_timers &&
        ![info exists ::machteld::POOL_DONE($pool_token)]}]
    check "closed pool stays invalid for wait and repeated close" [expr {
        [errcode_of [list pool wait $pool_token]] eq {MACHTELD POOL nohandle} &&
        [errcode_of [list pool close $pool_token]] eq {MACHTELD POOL nohandle}}]
}

# An observation timeout does not terminate work. Completion subsequently
# wins over a zero observation bound, and every wait cancels its own timer.
set before_timers [lsort [after info]]
set pool_token [pool create -width 1 -- $MT $WORKER]
pool submit $pool_token [list [dict create op delay milliseconds 200 text eventual]]
check "pool observation timeout leaves work running" [expr {
    [errcode_of [list pool wait $pool_token -timeout 0ms]] eq {MACHTELD POOL timeout} &&
    [dict get [pool info $pool_token] workers] == 1 &&
    [lsort [after info]] eq $before_timers}]
set replies [pool wait $pool_token -timeout 30s]
# A completed batch can still have its bounded I/O rearm queued; that is owned
# channel housekeeping, not the observation timer this regression checks.
set remaining_timers [after info]
dict for {stream timer} [dict get $::machteld::POOL $pool_token resumes] {
    set remaining_timers [lsearch -all -inline -not -exact $remaining_timers $timer]
}
check "pool completes after observation timeout without a stale timer" [expr {
    [result_of [lindex $replies 0]] eq "eventual" &&
    [pool wait $pool_token -timeout 0ms] eq $replies &&
    [lsort $remaining_timers] eq $before_timers}]
pool close $pool_token

# Fault-inject only the event-loop primitive. This exercises the production
# PoolWait cleanup path and proves cleanup neither leaks its timer nor replaces
# the original exception. Cancel any leaked timer after the assertion so a red
# regression run cannot contaminate subsequent tests.
set before_children [child list]
set before_channels [lsort [chan names]]
set before_timers [lsort [after info]]
set pool_token [pool create -width 1 -- $MT $WORKER]
pool submit $pool_token [list [dict create op delay milliseconds 10000 text late]]
proc ::machteld::vwait {name} {
    return -code error -errorcode {TEST WAIT original} "injected wait failure"
}
try {
    set wait_rc [catch {pool wait $pool_token -timeout 30s} wait_message wait_options]
    check "pool wait preserves an event-loop failure and cancels its timer" [expr {
        $wait_rc == 1 && $wait_message eq "injected wait failure" &&
        [dict get $wait_options -errorcode] eq {TEST WAIT original} &&
        [lsort [after info]] eq $before_timers}]
} finally {
    rename ::machteld::vwait {}
    foreach timer [after info] {
        if {$timer ni $before_timers} { after cancel $timer }
    }
    pool close $pool_token
}
check "closing after wait failure removes workers and channel callbacks" [expr {
    [child list] eq $before_children && [lsort [chan names]] eq $before_channels}]

# Force a real replacement launch failure after initially successful startup.
# Changing the private recorded command is deliberate fault injection; worker
# death, launch refusal, event dispatch, waiting and cleanup remain production
# paths. A second live worker proves close also cleans surviving siblings.
set before_children [child list]
set before_channels [lsort [chan names]]
set before_timers [lsort [after info]]
set pool_token [pool create -width 2 -maxtries 2 -- $MT $WORKER]
dict set ::machteld::POOL $pool_token cmd [list [file join $WORK missing-worker.exe]]
try {
    pool submit $pool_token [list [dict create op die] \
        [dict create op delay milliseconds 10000 text late]]
    set launch_rc [catch {pool wait $pool_token -timeout 30s} launch_message launch_options]
    check "replacement launch failure wakes pool wait with its structured error" [expr {
        $launch_rc == 1 && [dict get $launch_options -errorcode] eq {MACHTELD POOL launch} &&
        [string match {*cannot start a worker*} $launch_message] &&
        [lsort [after info]] eq $before_timers}]
    check "replacement failure remains available on a repeated wait" [expr {
        [errcode_of [list pool wait $pool_token -timeout 0ms]] eq {MACHTELD POOL launch}}]
} finally {
    pool close $pool_token
}
check "replacement failure cleanup removes surviving workers and callbacks" [expr {
    [child list] eq $before_children && [lsort [chan names]] eq $before_channels &&
    [lsort [after info]] eq $before_timers &&
    ![info exists ::machteld::POOL_DONE($pool_token)]}]

# pmap closes its pool on all paths and re-raises a worker's structured failure.
set pmap_usage_rc [catch {pmap} pmap_usage_message pmap_usage_options]
check "pmap usage advertises every supported option" [expr {
    $pmap_usage_rc &&
    [dict get $pmap_usage_options -errorcode] eq {MACHTELD PMAP usage} &&
    [string first {?-maxtries n?} $pmap_usage_message] >= 0}]
set requests [lmap value {a b c d e f} {dict create op echo text $value}]
check "pmap returns plain ordered results" [expr {
    [pmap $requests -width 3 -timeout 30s -- $MT $WORKER] eq {a b c d e f}}]
check "pmap round-trips non-ASCII text" [expr {
    [pmap [list [dict create op echo text $unicode_text]] -width 1 -timeout 30s -- $MT $WORKER]
        eq [list $unicode_text]}]
set spellings {007 7 0x1F 1.50 1e3 { 12 } NaN}
set requests [lmap value $spellings {dict create op echo text $value}]
set rc [catch {pmap $requests -width 1 -timeout 30s -- $MT $WORKER} results]
check "pmap preserves numeric-looking text results" [expr {!$rc && $results eq $spellings}]
set rc [catch {pmap {{op reject message NaN code 007}} -width 1 -timeout 30s -- $MT $WORKER} msg opts]
check "pmap preserves numeric-looking error messages and codes" [expr {
    $rc && $msg eq "NaN" && [dict get $opts -errorcode] eq "007"}]
set before [child list]
check "pmap preserves worker error domain" [expr {
    [errcode_of [list pmap [list {op coded}] -width 1 -timeout 30s -- $MT $WORKER]]
        eq {MACHTELD HASH badvalue}}]
check "pmap closes workers after failure" [expr {[child list] eq $before}]
check "pmap relabels uncoded worker errors" [expr {
    [errcode_of [list pmap [list {op plain}] -width 1 -timeout 30s -- $MT $WORKER]]
        eq {MACHTELD PMAP failed}}]

file delete -force $WORK
if {$fails} {
    puts stderr "$fails runtime test(s) failed"
    exit 1
}
puts "ALL RUNTIME TESTS PASSED"
