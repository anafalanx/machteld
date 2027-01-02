package require machteld

# One real loopback TCP peer on this interpreter: blocked client operations
# would stop its headers, body and watchdog from being serviced.
namespace eval fixture {
    variable peers {}
    variable bulk [binary format c* [lrepeat 16384 173]]
    variable length [expr {20 * 1024 * 1024}]
    variable sent 0
    variable requests {}
    variable first [binary format H* 00ff807f41]
    proc closePeer {chan} {
        variable peers
        catch {close $chan}
        dict unset peers $chan
    }
    proc accept {chan addr port} {
        variable peers
        dict set peers $chan {}
        chan configure $chan -blocking 0 -translation binary -buffering none
        fileevent $chan readable [list fixture::request $chan]
    }
    proc request {chan} {
        variable peers
        variable requests
        variable first
        variable length
        if {[catch {read $chan} bytes] || [eof $chan]} {closePeer $chan; return}
        dict append peers $chan $bytes
        set request [dict get $peers $chan]
        set body [expr {[string first "\r\n\r\n" $request] + 4}]
        if {$body < 4} {return}
        regexp {^\S+ (\S+)} $request -> path
        if {$path in {/echo /moved}} {
            # Wait for the whole body before answering.
            set size 0
            regexp -nocase {\r\ncontent-length: *(\d+)} [string range $request 0 $body] -> size
            if {[string length $request] < $body + $size} {return}
        }
        dict set requests $path $request
        fileevent $chan readable [list fixture::drain $chan]
        switch -- $path {
            /late {return}
            /stall {
                # Leaves the body of the request where it is.
                fileevent $chan readable {}
            }
            /echo {
                puts -nonewline $chan "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: $size\r\n\r\n"
                puts -nonewline $chan [string range $request $body end]
                closePeer $chan
            }
            /moved {
                puts -nonewline $chan "HTTP/1.1 303 See Other\r\nConnection: close\r\nLocation: /small\r\nContent-Length: 0\r\n\r\n"
                closePeer $chan
            }
            /short {
                puts -nonewline $chan "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 50\r\n\r\n$first"
                closePeer $chan
            }
            /redirect {
                puts -nonewline $chan "HTTP/1.1 302 Found\r\nConnection: close\r\nLocation: /small\r\nContent-Length: 0\r\n\r\n"
                closePeer $chan
            }
            /bulk {
                puts -nonewline $chan "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: $length\r\n\r\n"
                fileevent $chan writable [list fixture::produce $chan]
            }
            /hold {
                puts -nonewline $chan "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nX-Test: yes\r\n\r\n5\r\n"
                puts -nonewline $chan $first
                puts -nonewline $chan "\r\n"
            }
            default {
                puts -nonewline $chan "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 5\r\n\r\n"
                puts -nonewline $chan $first
                closePeer $chan
            }
        }
    }
    proc drain {chan} {
        if {[catch {read $chan}] || [eof $chan]} {closePeer $chan}
    }
    proc produce {chan} {
        variable sent
        variable length
        variable bulk
        if {[catch {
            while {$sent < $length && [chan pending output $chan] < 65536} {
                puts -nonewline $chan $bulk
                incr sent [string length $bulk]
            }
            if {$sent >= $length} {fileevent $chan writable {}}
        }]} {closePeer $chan}
    }
}

proc expect {expression message} {
    if {![uplevel 1 [list expr $expression]]} {error $message}
    incr ::checks
}
proc tick {duration} {
    set token [after $duration {set ::ticks 1}]
    vwait ::ticks
    after cancel $token
}
proc readable {s} {set ::ready $s}
proc event {s} {
    set r [$s next]
    if {[dict get $r event] ne "pending"} {return $r}
    set ::ready {}
    $s readable readable
    set timer [after 20000 {set ::ready timeout}]
    try {vwait ::ready} finally {after cancel $timer}
    if {$::ready ne $s} {error "stream readiness expired"}
    set r [$s next]
    if {[dict get $r event] eq "pending"} {error "notified before a stream event was ready"}
    return $r
}
set checks 0
set listener [socket -server fixture::accept -myaddr 127.0.0.1 0]
set base http://127.0.0.1:[lindex [chan configure $listener -sockname] end]
set handles {}
try {
    set s [::machteld::http stream $base/hold -headers {X-Caller kept}]
    lappend handles $s
    set headers [event $s]
    expect {[dict get $headers event] eq "headers" && [dict get $headers status] == 200 &&
        [dict get $headers headers x-test] eq "yes" && [string match -nocase "*X-Test: yes*" [dict get $headers rawheaders]]} "missing response metadata"
    expect {[string match -nocase "*X-Caller: kept*" [dict get $fixture::requests /hold]]} "client header was lost"
    set early [event $s]
    expect {[dict get $early event] eq "data" && [dict get $early data] eq $fixture::first} "first binary chunk waited for EOF"
    set waiting [$s next]
    expect {[dict get $waiting event] eq "pending"} "open response failed to remain pending"
    set ::ready {}
    $s readable readable
    set started [clock milliseconds]
    $s cancel
    set timer [after 2000 {set ::ready timeout}]
    try {vwait ::ready} finally {after cancel $timer}
    expect {$::ready eq $s && [dict get [$s next] event] eq "cancelled" &&
        [clock milliseconds] - $started < 2000} "cancellation while waiting for more body bytes was late"
    $s cancel
    $s close

    set s [::machteld::http stream $base/late -timeout 500ms]
    lappend handles $s
    set rc [catch {event $s} message options]
    expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP timeout}} "header timeout lost its error code"
    $s close

    set s [::machteld::http stream $base/late -timeout 15s]
    lappend handles $s
    set deadline [expr {[clock milliseconds] + 5000}]
    while {![dict exists $fixture::requests /late] && [clock milliseconds] < $deadline} {tick 5; $s next}
    expect {[dict exists $fixture::requests /late]} "headers fixture never received request"
    set started [clock milliseconds]
    $s cancel
    expect {[dict get [$s next] event] eq "cancelled" && [clock milliseconds] - $started < 1000} "cancel before headers blocked"
    $s close

    set s [::machteld::http stream $base/redirect -redirect none]
    lappend handles $s
    set redirect [event $s]
    expect {[dict get $redirect status] == 302 && [dict get $redirect headers location] eq "/small" &&
        [dict get [event $s] event] eq "eof"} "no-redirect response changed"
    $s close

    set s [::machteld::http stream $base/small -maxbody 4]
    lappend handles $s
    event $s
    set rc [catch {event $s} message options]
    expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP toobig}} "wrong byte-limit failure"
    $s close

    set before [dict get [::machteld::mtps info [pid]] private]
    set s [::machteld::http stream $base/bulk]
    lappend handles $s
    event $s
    tick 400
    set peak [dict get [::machteld::mtps info [pid]] private]
    expect {$fixture::sent < $fixture::length} "an idle consumer drained the entire large response"
    set total 0
    set biggest 0
    set sampleAt 1048576
    while {1} {
        set r [event $s]
        if {[dict get $r event] eq "eof"} break
        set bytes [dict get $r data]
        set n [string length $bytes]
        if {[string trim $bytes [binary format c 173]] ne {}} {error "bulk data changed"}
        incr total $n
        set biggest [expr {max($biggest,$n)}]
        if {$total >= $sampleAt} {
            set peak [expr {max($peak,[dict get [::machteld::mtps info [pid]] private])}]
            incr sampleAt 1048576
        }
    }
    expect {$total == $fixture::length && $biggest > 0 && $biggest <= 65536} "incorrect total or unbounded chunk"
    expect {$peak - $before < $fixture::length / 2} "private bytes grew by at least half the response"
    puts "20 MiB response, largest chunk $biggest bytes, peak sampled private-byte increase [expr {$peak - $before}]"
    expect {[dict get [$s next] event] eq "eof"} "EOF was not stable"
    $s close

    set s [::machteld::http stream $base/small]
    lappend handles $s
    set ::closed 0
    $s readable [list apply {{handle} {
        $handle next
        $handle close
        set ::closed 1
    }}]
    set timeout [after 5000 {set ::closed -1}]
    try {vwait ::closed} finally {after cancel $timeout}
    expect {$::closed == 1 && [info commands $s] eq {}} "closing a stream in its own callback failed"

    # Sending. The interpreter of this test is also the server, and a timer
    # runs beside both: nothing of it waits for the upload.
    proc collect {s} {
        set body {}
        while {1} {
            set item [event $s]
            switch [dict get $item event] {
                headers {set ::head $item}
                data {append body [dict get $item data]}
                eof {$s close; return $body}
            }
        }
    }
    proc count {} {incr ::beats; set ::beat [after 10 count]}
    set upload [binary format c* [lmap i [lrepeat 65536 0] {expr {int(rand() * 256)}}]]
    set upload [string repeat $upload 64]
    foreach method {post put} {
        set ::beats 0
        set ::beat [after 10 count]
        try {
            set s [::machteld::http stream $base/echo -method $method -body $upload -type application/x-test -headers {X-Id 7}]
            lappend handles $s
            set echoed [collect $s]
        } finally {after cancel $::beat}
        set request [dict get $fixture::requests /echo]
        expect {$echoed eq $upload} "a 4 MiB body sent with $method changed on the way"
        expect {[string match "[string toupper $method] /echo *" $request] &&
            [string match -nocase "*\r\ncontent-type: application/x-test\r\n*" $request] &&
            [string match -nocase "*\r\nx-id: 7\r\n*" $request] && [dict get $::head status] == 200} "$method lost its headers"
        expect {$::beats > 0} "the event loop stood still during $method"
    }
    foreach {value bytes} [list "h\u00e9" [encoding convertto utf-8 "h\u00e9"] {} {} [binary format H* 00ff] [binary format H* 00ff]] {
        set s [::machteld::http stream $base/echo -method post -body $value]
        lappend handles $s
        expect {[collect $s] eq $bytes} "body [list $value] did not follow the byte rule"
    }
    expect {[string match -nocase "*\r\ncontent-type: application/octet-stream\r\n*" [dict get $fixture::requests /echo]]} "no default content type"
    set s [::machteld::http stream $base/echo -method put]
    lappend handles $s
    expect {[collect $s] eq {} && [string match -nocase "*\r\ncontent-length: 0\r\n*" [dict get $fixture::requests /echo]]} "a put without a body"
    set s [::machteld::http stream $base/moved -method post -body secret]
    lappend handles $s
    expect {[collect $s] eq $fixture::first && [dict get $::head url] eq "$base/small" &&
        [string match "GET /small *" [dict get $fixture::requests /small]]} "a 303 after a post is a get"

    # A server that does not read: the upload is under way when it is cancelled.
    set s [::machteld::http stream $base/stall -method post -body [string repeat $upload 8]]
    lappend handles $s
    set ::ready {}
    $s readable readable
    set deadline [expr {[clock milliseconds] + 10000}]
    while {![dict exists $fixture::requests /stall] && [clock milliseconds] < $deadline} {tick 5}
    tick 50
    expect {[dict exists $fixture::requests /stall] && $::ready eq {} && [dict get [$s next] event] eq "pending"} "the upload did not wait for its server"
    set started [clock milliseconds]
    $s cancel
    expect {[dict get [$s next] event] eq "cancelled" && [clock milliseconds] - $started < 1000} "cancel during an upload was late"
    $s close

    # The total time, also for an answer that has begun, and heard of through
    # the event loop.
    set s [::machteld::http stream $base/hold -timeout 20s -deadline 400ms]
    lappend handles $s
    event $s
    event $s
    set rc [catch {event $s} message options]
    expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP timeout} && [string match *-deadline* $message]} "a stream outlived its deadline"
    expect {[catch {$s next} again] && $again eq $message} "the failure did not stay"
    $s close
    set s [::machteld::http stream $base/small -deadline 20s]
    lappend handles $s
    expect {[collect $s] eq $fixture::first} "a stream within its deadline"
    # Its clock goes away with the handle.
    set s [::machteld::http stream $base/late -deadline 200ms]
    $s close
    tick 300
    # A consumer may take longer than -timeout: that is no silence of the server.
    set s [::machteld::http stream $base/small -timeout 1s]
    lappend handles $s
    event $s
    tick 1300
    expect {[collect $s] eq $fixture::first} "a slow consumer was taken for a silent server"

    set s [::machteld::http stream $base/short]
    lappend handles $s
    event $s
    expect {[dict get [event $s] data] eq $fixture::first} "the bytes before the break are delivered"
    set rc [catch {event $s} message options]
    expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP closed}} "an answer that broke off ended like a complete one"
    $s close

    foreach {options code} {{-body x} usage {-type text/plain} usage {-method delete} badvalue {-method get -body x} usage {-method post -body} usage} {
        set rc [catch {::machteld::http stream $base/small {*}$options} message options]
        expect {$rc && [dict get $options -errorcode] eq [list MACHTELD HTTP $code]} "stream options were accepted: $message"
    }

    set rc [catch {::machteld::http stream file:///local.txt} message options]
    expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP badvalue}} "non-HTTP URL was accepted"

    # Exercise late native completions after interpreter deletion on each
    # side of a request, with an event already queued and a callback armed.
    for {set i 0} {$i < 24} {incr i} {
        set slave [interp create]
        try {
            $slave eval {load {} machteldhttp}
            set handle [$slave eval [list ::machteld::http stream $base/late]]
            $slave eval [list $handle readable {apply {{s} {}}}]
            if {$i % 3 == 0} {update}
            if {$i % 3 == 1} {$slave eval [list $handle cancel]}
        } finally {
            interp delete $slave
        }
        update
    }
    expect {1} "interpreter disposal failed"

    if {[info exists ::env(MACHTELD_TEST_PUBLIC_TLS)] && $::env(MACHTELD_TEST_PUBLIC_TLS) eq "1"} {
        foreach endpoint {expired.badssl.com self-signed.badssl.com wrong.host.badssl.com} {
            set s [::machteld::http stream https://$endpoint/ -timeout 15s]
            lappend handles $s
            set rc [catch {event $s} message options]
            expect {$rc && [dict get $options -errorcode] eq {MACHTELD HTTP certificate}} "stream accepted invalid TLS from $endpoint"
            $s close
        }
        set s [::machteld::http stream https://example.com/ -timeout 15s]
        lappend handles $s
        expect {[dict get [event $s] status] == 200 && [dict get [event $s] event] eq "data"} "trusted HTTPS failed"
        $s close
    }
} finally {
    foreach handle $handles {if {[llength [info commands $handle]]} {$handle close}}
    foreach chan [dict keys $fixture::peers] {fixture::closePeer $chan}
    close $listener
}
puts "$checks response streaming checks passed"
