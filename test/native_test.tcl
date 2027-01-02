# Hermetic smoke tests for the non-process native surface.

package require machteld

if {[llength $argv] != 2} {
    puts stderr "usage: native_test.tcl http_fixture.exe process_fixture.exe"
    exit 2
}
set HTTP_FIXTURE [file normalize [lindex $argv 0]]
set PROCESS_FIXTURE [file normalize [lindex $argv 1]]
set WORK [file join $env(TEMP) machteld-native-test-[pid]]
file delete -force $WORK
file mkdir $WORK

set fails 0
proc check {name condition} {
    if {$condition} { puts "ok   $name" } else { incr ::fails; puts "FAIL $name" }
}
proc check_equal {name actual expected} {
    if {$actual eq $expected} {
        puts "ok   $name"
    } else {
        incr ::fails
        puts "FAIL $name (expected [list $expected], got [list $actual])"
    }
}
proc errcode_of {script} {
    if {[catch {uplevel 1 $script} message options] == 0} { return {} }
    return [dict get $options -errorcode]
}
proc wait_for_file {path {milliseconds 3000}} {
    set deadline [expr {[clock milliseconds] + $milliseconds}]
    while {[clock milliseconds] < $deadline} {
        if {[file exists $path] && [file size $path] > 0} { return 1 }
        after 25
    }
    return 0
}
proc wait_for_watch_pending {token minimum {milliseconds 3000}} {
    set deadline [expr {[clock milliseconds] + $milliseconds}]
    while {[clock milliseconds] < $deadline} {
        set state [watch info $token]
        if {[dict get $state pending] >= $minimum ||
                [dict get $state dropped] || [dict get $state failed]} {
            return 1
        }
        after 10
    }
    return 0
}
proc slurp {path} {
    set channel [open $path rb]
    set value [read $channel]
    close $channel
    return $value
}

set expected_native {audio canon child clipboard desktop detach dirs graphviz hash http intervals json links lock mtps pty run store surface wait watch}
set metadata [manifest]
check "manifest exposes the exact native surface" [expr {
    [lsort [lmap verb [dict keys $metadata] {
        if {[dict get $metadata $verb kind] eq "c"} { set verb } else { continue }
    }]] eq $expected_native}]
foreach verb $expected_native {
    check "manifest command exists: $verb" [expr {[llength [info commands ::machteld::$verb]] == 1}]
}

check "SHA-256 known vector" [expr {
    [hash sum sha256 abc] eq "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}]
set random [hash random 32]
check "cryptographic random returns requested bytes" [expr {[string length $random] == 32}]
set binary_path [file join $WORK binary-hash.bin]
set binary_value [binary format H* 000180ff4142007f]
set channel [open $binary_path wb]
puts -nonewline $channel $binary_value
close $channel
check "hash file reads raw bytes including NUL/80/FF" [expr {
    [hash file sha256 $binary_path] eq [hash sum sha256 $binary_value]}]
check "hash distinguishes a missing path" [expr {
    [errcode_of [list hash file sha256 [file join $WORK missing.bin]]] eq {MACHTELD HASH notfound}}]
# The byte rule for a string is real UTF-8, the bytes `encoding convertto
# utf-8` produces. Tcl's internal string representation spells U+0000 as the
# two bytes C0 80; 0.20 digested those, so a string containing NUL hashed
# differently from its UTF-8.
check "hash sum of a string with NUL digests its UTF-8 bytes" [expr {
    [hash sum sha256 "a\0b"] eq [hash sum sha256 [encoding convertto utf-8 "a\0b"]]}]
check "hash sum of a non-ASCII string digests its UTF-8 bytes" [expr {
    [hash sum sha256 "caf\u00e9 \u4e16\u754c"] eq
    [hash sum sha256 [encoding convertto utf-8 "caf\u00e9 \u4e16\u754c"]]}]

set encoded [json encode -dict [dict create text "héllo" enabled true count 3]]
set decoded [json decode $encoded]
check "JSON native round-trip" [expr {
    [dict get $decoded text] eq "héllo" && [dict get $decoded enabled] eq "true"}]
check "JSON rejects trailing input" [expr {
    [errcode_of {json decode {{}x}}] eq {MACHTELD JSON parse}}]
# Depth applies to VALID JSON too deep for the contract; an unclosed flood
# is a parse error (the J1-table ruling, plan-machteld-015).
check "JSON reports depth separately from syntax" [expr {
    [errcode_of [list json decode \
        "[string repeat \[ 600][string repeat \] 600]"]] eq {MACHTELD JSON depth}}]
check "an unclosed flood is parse, not depth" [expr {
    [errcode_of [list json decode [string repeat \[ 600]]] eq {MACHTELD JSON parse}}]
check "JSON -- encodes option-looking scalars" [expr {
    [json encode -- -dict] eq {"-dict"} && [json encode -- -list] eq {"-list"}}]

set process [child start -- $PROCESS_FIXTURE hang 10000]
set process_id [dict get [child info $process] pid]
check_equal "mtps kill rejects duplicate -tree" \
    [errcode_of [list mtps kill $process_id -tree -tree]] {MACHTELD MTPS usage}
set killed [mtps kill $process_id]
check "mtps kill discloses partial-success shape" [expr {
    [lsort [dict keys $killed]] eq {failed killed}}]
check "mtps kill identifies the killed PID" [expr {
    $process_id in [dict get $killed killed] && [dict get $killed failed] eq {}}]
child wait $process
child close $process
check "mtps list exact arity" [expr {[errcode_of {mtps list extra}] ne {}}]

# Directory watching is exercised entirely inside a private local fixture.
set watch_root [file join $WORK watch]
file mkdir $watch_root
set watcher [watch start $watch_root -recursive]
set channel [open [file join $watch_root created.txt] w]
puts $channel data
close $channel
set events [watch read $watcher -timeout 3s]
check "watch observes a local file creation" [expr {
    [llength $events] > 0 && [lsearch -glob $events *created.txt*] >= 0}]
set info [watch info $watcher]
check "watch info identifies its root" [expr {[dict get $info directory] eq $watch_root}]
check "healthy watch info has an explicit zero Win32 status" [expr {
    ![dict get $info failed] && [dict get $info win32] == 0}]
check "watch manifest declares stable info keys" [expr {
    [dict get $metadata watch subcommands info returns]
        eq {armed directory dropped failed pending recursive token win32}}]
watch close $watcher

# Programs save by deleting a file and making it again. Whoever drops a file that
# is reported as removed would then lose one that is there. What the summary says
# for every other order of events is in test/fixtures/watch_driver.c.
set saved_path [file join $watch_root saved.txt]
set channel [open $saved_path w]
puts $channel old
close $channel
set watcher [watch start $watch_root]
file delete -force $saved_path
set channel [open $saved_path w]
puts $channel new
close $channel
check "both changes of a file that is made again arrive" [wait_for_watch_pending $watcher 2]
check_equal "a file that was deleted and made again is there" [watch read $watcher] {{path saved.txt action modified}}
file delete $saved_path
check_equal "a file that was deleted is gone" [watch read $watcher -timeout 3s] {{path saved.txt action removed}}

# A watch that nobody reads for a while keeps what happened. Every rename is two
# changes.
file mkdir [file join $watch_root one]
watch read $watcher -timeout 3s
for {set round 0} {$round < 100} {incr round} {
    file rename [file join $watch_root one] [file join $watch_root two]
    file rename [file join $watch_root two] [file join $watch_root one]
}
check "400 changes wait to be read" [wait_for_watch_pending $watcher 400 20000]
set changes [watch read $watcher -raw]
check "every one of them is there, in order" [expr {
    $changes eq [lrepeat 100 {path one action renamed-old} {path two action renamed-new} \
        {path two action renamed-old} {path one action renamed-new}]}]
watch close $watcher

# Paths beyond 260 characters, and what cannot be watched.
set long [file join $watch_root [string repeat a 120] [string repeat b 120] [string repeat c 60]]
file mkdir $long
set watcher [watch start $long]
close [open [file join $long new.txt] w]
check_equal "a folder with a path of [string length [file nativename $long]] characters can be watched" \
    [lindex [watch read $watcher -timeout 3s] 0] {path new.txt action added}
watch close $watcher
foreach {label path code} {
    "a missing folder" {[file join $watch_root missing]} notfound
    "a missing folder with a long path" {[file join $long missing]} notfound
    "a file" {[file join $watch_root created.txt]} badvalue
    "an empty name" {} badvalue
    "a name with NUL" "\[file join \$watch_root a\0b\]" badvalue
} {
    set path [subst $path]
    set failed [catch {watch start $path} message options]
    check "$label cannot be watched, and the error names it" [expr {
        $failed && [dict get $options -errorcode] eq [list MACHTELD WATCH $code] && [string first "\"$path\"" $message] >= 0}]
}

# WinHTTP is tested without public DNS or TLS dependencies. The fixture binds
# only the loopback interface and exits after the exact number of requests.
set port_file [file join $WORK http.port]
set server [child start -- $HTTP_FIXTURE $port_file 8]
check "local HTTP fixture starts" [wait_for_file $port_file]
set port [expr {[file exists $port_file] ? [string trim [slurp $port_file]] : 0}]
set base http://127.0.0.1:$port
set response [http get $base/ok -timeout 3s]
check "HTTP GET reaches loopback fixture" [expr {
    [dict get $response status] == 200 && [dict get $response body] eq "LOCAL-OK"}]
check "HTTP body is a bytearray" [string match *bytearray* \
    [tcl::unsupported::representation [dict get $response body]]]
check "HTTP preserves response headers" [expr {
    [dict get $response headers x-machteld-fixture] eq "local"}]
set response [http post $base/echo "a\0b" -type application/octet-stream -timeout 3s]
check "HTTP POST preserves binary body" [expr {[dict get $response body] eq "a\0b"}]
# The body follows the byte rule shared with hash, store, and -stdin: a
# bytearray is sent byte-for-byte and any other value as UTF-8. 0.20 read it
# with Tcl_GetByteArrayFromObj, which sent U+0080..U+00FF as Latin-1 and failed
# past U+00FF, so a JSON-encoded document with any non-ASCII text could not be
# posted correctly.
set unicode_body "café 世界"
set response [http post $base/echo $unicode_body -type text/plain -timeout 3s]
check "HTTP POST sends a non-ASCII string body as UTF-8" [expr {
    [dict get $response body] eq [encoding convertto utf-8 $unicode_body]}]
set high_bytes [binary format H* 0080ff7f]
set response [http post $base/echo $high_bytes -timeout 3s]
check "HTTP POST sends a bytearray body byte-for-byte" [expr {
    [binary encode hex [dict get $response body]] eq "0080ff7f"}]
check "HTTP refuses an oversized local body" [expr {
    [errcode_of {http get $base/large -maxbody 100 -timeout 3s}] eq {MACHTELD HTTP toobig}}]
set response [http get $base/ok#must-not-reach-server -timeout 3s]
check "HTTP does not send URL fragments" [expr {[dict get $response status] == 200}]
set response [http post $base/type body -headers {Content-Type application/custom} -timeout 3s]
check "HTTP preserves caller Content-Type" [expr {
    [dict get $response status] == 200 && [dict get $response body] eq "TYPE-OK"}]
check_equal "HTTP receive timeout retains timeout code" \
    [errcode_of {http get $base/slow -timeout 1s}] {MACHTELD HTTP timeout}
set result [child wait $server -timeout 8s]
check "local HTTP fixture exits cleanly" [expr {[dict get $result status] eq "ok"}]
child close $server

# The redirect canary (plan-machteld-015 H1/H2). Server B is the CANARY: it
# listens for a bounded window and writes a hit file on ANY connection - the
# provable zero. Server A answers 301/302/303/307/308 with relative and
# absolute Locations; the absolute ones point at B (a different port: the
# cross-origin case on loopback). Every `-redirect none` request must stop
# at the first response, Location intact, with ZERO requests reaching B and
# the Authorization/Cookie sentinels appearing nowhere in any result.
set portB_file [file join $WORK http-canary.port]
set hit_file [file join $WORK http-canary.hit]
file delete -- $hit_file
set canary [child start -- $HTTP_FIXTURE $portB_file -canary $hit_file 4]
check "canary fixture starts" [wait_for_file $portB_file]
set portB [string trim [slurp $portB_file]]
set portA_file [file join $WORK http-redir.port]
set serverA [child start -- $HTTP_FIXTURE $portA_file 12 http://127.0.0.1:$portB/ok]
check "redirect fixture starts" [wait_for_file $portA_file]
set portA [string trim [slurp $portA_file]]
set baseA http://127.0.0.1:$portA
set sentinelHeaders [dict create Authorization "Bearer SENTINEL123" Cookie "s=SENTINEL456"]
set redirOk 1
set locOk 1
set cleanOk 1
foreach code {301 302 303 307 308} {
    foreach form {rel abs} {
        set r [http get $baseA/redir/$code/$form -redirect none \
            -headers $sentinelHeaders -timeout 3s]
        if {[dict get $r status] != $code} { set redirOk 0 }
        set loc [expr {[dict exists $r headers location]
                       ? [dict get $r headers location] : ""}]
        if {$form eq "rel" && $loc ne "/ok"} { set locOk 0 }
        if {$form eq "abs" && $loc ne "http://127.0.0.1:$portB/ok"} { set locOk 0 }
        if {[string match *SENTINEL* $r]} { set cleanOk 0 }
    }
}
check "-redirect none stops at every first 3xx (5 codes x rel/abs)" $redirOk
check "-redirect none returns the Location header intact" $locOk
check "no sentinel appears in any -redirect none result" $cleanOk
check "the canary logged ZERO requests" [expr {![file exists $hit_file]}]
# H2: the omitted-option behavior is untouched - a follow still follows
# (two requests reach server A: the 302, then /ok).
set r [http get $baseA/redir/302/rel -timeout 3s]
check "omitted-option redirect still follows to the target" [expr {
    [dict get $r status] == 200 && [dict get $r body] eq "LOCAL-OK"}]
check "-redirect rejects an unknown word" [expr {
    [errcode_of [list http get $baseA/ok -redirect yes]] eq {MACHTELD HTTP badvalue}}]
set result [child wait $serverA -timeout 8s]
check "redirect fixture exits cleanly" [expr {[dict get $result status] eq "ok"}]
child close $serverA
set result [child wait $canary -timeout 8s]
check "the canary exits cleanly, hit file still absent" [expr {
    [dict get $result status] eq "ok" && ![file exists $hit_file]}]
child close $canary

check "HTTP rejects non-HTTP schemes" [expr {
    [errcode_of {http get ftp://127.0.0.1/file}] eq {MACHTELD HTTP badvalue}}]
check "HTTP offers no certificate bypass" [expr {
    "-insecure" ni [dict get $metadata http options]}]
check "HTTP GET rejects the POST-only -type option" [expr {
    [errcode_of [list http get $base/ok -type text/plain]] eq {MACHTELD HTTP usage}}]
check "HTTP manifest advertises exact GET options" [expr {
    [dict get $metadata http subcommands get options]
        eq {-agent -deadline -headers -maxbody -redirect -signin -timeout}}]
check "HTTP manifest advertises exact POST options" [expr {
    [dict get $metadata http subcommands post options]
        eq {-agent -deadline -headers -maxbody -redirect -signin -timeout -type}}]
foreach {label value} {
    "zero timeout" 0ms
    "bare timeout" 1
    "decimal timeout" 1.5s
    "unknown timeout unit" 1d
} {
    check "HTTP rejects $label" [expr {
        [errcode_of [list http get $base/ok -timeout $value]] eq {MACHTELD HTTP badvalue}}]
}
foreach value {1B 1K 1KB 1k 1kb 1M 1MB 1G 1GB} {
    check "HTTP accepts exact maxbody spelling $value" [expr {
        [errcode_of [list http get http://127.0.0.1:1/ -maxbody $value -timeout 1ms]]
            ne {MACHTELD HTTP badvalue}}]
}
foreach value {0 -1 1.5 1KiB 1MBx} {
    check "HTTP rejects invalid maxbody $value" [expr {
        [errcode_of [list http get $base/ok -maxbody $value]] eq {MACHTELD HTTP badvalue}}]
}
foreach {label script} [list \
    "NUL in URL" [list http get "http://127.0.0.1/\0x"] \
    "newline in agent" [list http get $base/ok -agent "bad\nagent"] \
    "newline in type" [list http post $base/echo x -type "bad\ntype"] \
    "newline in header value" [list http get $base/ok -headers [dict create X-Test "bad\nvalue"]]] {
    check "HTTP rejects $label" [expr {[errcode_of $script] eq {MACHTELD HTTP badvalue}}]
}

# Public certificate probes are deliberately outside the hermetic local lane.
if {[info exists ::env(MACHTELD_TEST_PUBLIC_TLS)] && $::env(MACHTELD_TEST_PUBLIC_TLS) eq "1"} {
    foreach endpoint {expired.badssl.com self-signed.badssl.com wrong.host.badssl.com} {
        check "HTTP rejects $endpoint" [expr {
            [errcode_of [list http get https://$endpoint/ -timeout 20s]] eq {MACHTELD HTTP certificate}}]
    }
}

# Tcl's file delete -force leaves a tree with such long paths, and does not say so.
run -- $env(ComSpec) /d /c rd /s /q \\\\?\\[file nativename $WORK]
check "the test leaves nothing behind" [expr {![file exists $WORK]}]
if {$fails} {
    puts stderr "$fails native test(s) failed"
    exit 1
}
puts "ALL NATIVE TESTS PASSED"
