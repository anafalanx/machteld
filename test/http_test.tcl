# http get, http post and what they have in common with http stream: where a
# redirect takes the caller's headers and body, who gets a Windows sign-in, what
# an answer that breaks off is, the limit on the total time, and the code of
# each failure. Loopback only. http_stream_test.tcl has the event loop.
package require machteld

# The servers, in a process of their own, for http get waits inside the call.
# The path of a request carries the bytes of its answer:
#
#   /answer/HOW/HEX     send them, then close, hold or drip a body without end
#   /second/HEX/HEX     the first answer once, the second one ever after
#   /steps/N            N redirects, one after the other, and then an answer
#   /seen               the requests so far, as a list {server connection bytes ...}
if {[lindex $argv 0] eq "server"} {
    set seen {}
    proc accept {name channel address port} {
        chan configure $channel -blocking 0 -translation binary -buffering none
        set ::input($channel) {}
        set ::number($channel) [incr ::connections]
        chan event $channel readable [list request $name $channel]
    }
    proc drip {channel} {
        if {![catch {puts -nonewline $channel x}]} {after 40 [list drip $channel]}
    }
    proc reply {channel how bytes} {
        if {[catch {puts -nonewline $channel $bytes}] || $how eq "close"} {
            catch {close $channel}
        } elseif {$how eq "drip"} {
            drip $channel
        }
    }
    proc request {name channel} {
        if {[catch {read $channel} bytes] || ($bytes eq {} && [eof $channel])} {
            catch {close $channel}
            return
        }
        append ::input($channel) $bytes
        if {[string index $::input($channel) 0] eq "\x16"} {
            # The greeting of TLS. A server without it says what it thinks of that.
            reply $channel close "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n"
            return
        }
        set cut [string first "\r\n\r\n" $::input($channel)]
        if {$cut < 0} return
        set length 0
        regexp -nocase {\r\ncontent-length: *(\d+)} [string range $::input($channel) 0 $cut+1] -> length
        if {[string length $::input($channel)] < $cut + 4 + $length} return
        set whole $::input($channel)
        set ::input($channel) {}
        set target [lindex [split $whole { }] 1]
        set path [split [string trimleft [lindex [split $target ?] 0] /] /]
        switch [lindex $path 0] {
            seen {
                set list $::seen
                set ::seen {}
                reply $channel close "HTTP/1.1 200 OK\r\nContent-Length: [string length $list]\r\n\r\n$list"
                return
            }
            answer {
                lappend ::seen $name $::number($channel) [binary encode hex $whole]
                reply $channel [lindex $path 1] [binary decode hex [lindex $path 2]]
            }
            second {
                lappend ::seen $name $::number($channel) [binary encode hex $whole]
                set which 2
                if {[incr ::count($target)] == 1} {set which 1}
                reply $channel hold [binary decode hex [lindex $path $which]]
            }
            steps {
                lappend ::seen $name $::number($channel) [binary encode hex $whole]
                set left [lindex $path 1]
                if {$left > 0} {
                    reply $channel close "HTTP/1.1 302 Found\r\nLocation: /steps/[expr {$left - 1}]\r\nContent-Length: 0\r\n\r\n"
                } else {
                    reply $channel close "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ndone"
                }
            }
        }
    }
    set ports {}
    foreach name {A B} {
        # Not on ::1, which "localhost" means too, and first.
        lappend ports [lindex [chan configure [socket -server [list accept $name] -myaddr 127.0.0.1 0] -sockname] 2]
    }
    # Not through a file that the test waits for: Windows can still refuse to
    # open one that has just got its name.
    puts $ports
    flush stdout
    vwait forever
}

set checks 0
proc check {label condition} {
    if {![uplevel 1 [list expr $condition]]} {error "FAIL http: $label"}
    puts "ok   http: [string map {\n \\n} $label]"
    incr ::checks
}
# The last word of the error code, or the status of the answer.
proc outcome {args} {
    if {[catch {uplevel 1 $args} result options]} {
        set ::message $result
        if {[lrange [dict get $options -errorcode] 0 1] ne {MACHTELD HTTP}} {return [dict get $options -errorcode]}
        return [lindex [dict get $options -errorcode] 2]
    }
    set ::answer $result
    return [dict get $result status]
}
proc say {status {headers {}} {body {}}} {
    set raw "HTTP/1.1 $status Test\r\n"
    foreach {name value} $headers {append raw "$name: $value\r\n"}
    return "${raw}Content-Length: [string length $body]\r\n\r\n$body"
}
proc at {server raw {how close}} {
    return http://127.0.0.1:[dict get $::ports $server]/answer/$how/[binary encode hex $raw]
}
# The requests since the last time: a list of {server method headers body connection}.
proc seen {} {
    set result {}
    foreach {server connection hex} [dict get [http get http://127.0.0.1:[dict get $::ports A]/seen] body] {
        set bytes [binary decode hex $hex]
        set cut [string first "\r\n\r\n" $bytes]
        set lines [split [string map {\r\n \n} [string range $bytes 0 $cut-1]] \n]
        set headers {}
        foreach line [lrange $lines 1 end] {
            regexp {^([^:]*): ?(.*)$} $line -> name value
            dict set headers [string tolower $name] $value
        }
        lappend result [list $server [lindex $lines 0 0] $headers [string range $bytes $cut+4 end] $connection]
    }
    return $result
}
# The names of the caller's own headers that arrived with a request.
proc carried {request} {
    lsort [lmap name [dict keys [lindex $request 2]] {
        if {$name in {host connection user-agent content-length}} continue
        set name
    }]
}

set server [child start -timeout 120s -channels -- [info nameofexecutable] [file normalize [info script]] server]
try {
    if {[gets [dict get [child info $server] stdout] line] < 0} {error "the test server did not start: [child info $server]"}
    lassign $line a b
    set ports [dict create A $a B $b]
    set secret [dict create Authorization {Bearer SECRET} Cookie sid=1 X-Api-Key k]
    set names {authorization cookie x-api-key}
    set fine [say 200 {} fine]

    # --- a redirect to another origin ---
    foreach status {301 302 303 307 308} {
        check "$status to another origin leaves the caller's headers behind" {
            [outcome http get [at A [say $status [list Location [at B $fine]]]] -headers $secret] == 200 &&
            [dict get $answer body] eq "fine" && [dict get $answer url] eq [at B $fine] &&
            [lmap r [seen] {list [lindex $r 0] [carried $r]}] eq [list [list A $names] {B {}}]}
    }
    check "the same host by another name is another origin" {
        [outcome http get [at A [say 302 [list Location [string map {127.0.0.1 localhost} [at A $fine]]]]] \
            -headers $secret] == 200 && [lmap r [seen] {carried $r}] eq [list $names {}]}
    check "what was left behind does not come back with the next redirect" {
        [outcome http get [at A [say 302 [list Location [at B [say 302 [list Location [at A $fine]]]]]]] \
            -headers $secret] == 200 &&
        [lmap r [seen] {list [lindex $r 0] [carried $r]}] eq [list [list A $names] {B {}} {A {}}]}
    check "the same origin gets the headers again" {
        [outcome http get [at A [say 302 [list Location [at A $fine]]]] -headers $secret] == 200 &&
        [lmap r [seen] {carried $r}] eq [list $names $names]}
    check "-redirect carry takes them along" {
        [outcome http get [at A [say 302 [list Location [at B $fine]]]] -headers $secret -redirect carry] == 200 &&
        [lmap r [seen] {list [lindex $r 0] [carried $r]}] eq [list [list A $names] [list B $names]]}
    check "-redirect none asks nobody else" {
        [outcome http get [at A [say 302 [list Location [at B $fine]]]] -headers $secret -redirect none] == 302 &&
        [dict get $answer headers location] eq [at B $fine] && [lmap r [seen] {lindex $r 0}] eq {A}}

    # --- and the body ---
    foreach {status method} {301 GET 302 GET 303 GET 307 POST 308 POST} {
        set wanted [list POST {content-type x-id} {the body}]
        if {$method eq "GET"} {set wanted {GET x-id {}}}
        check "a POST after $status at the same origin is a $method" {
            [outcome http post [at A [say $status [list Location [at A $fine]]]] "the body" -type text/plain -headers {X-Id 7}] == 200 &&
            [lmap r [seen] {list [lindex $r 1] [carried $r] [lindex $r 3]}] eq
                [list {POST {content-type x-id} {the body}} $wanted]}
    }
    check "after 303 to another origin neither headers nor body go along" {
        [outcome http post [at A [say 303 [list Location [at B $fine]]]] "the body" -headers $secret] == 200 &&
        [lrange [lindex [seen] 1] 0 1] eq {B GET}}
    foreach status {307 308} {
        check "$status cannot fetch the body to another origin" {
            [outcome http post [at A [say $status [list Location [at B $fine]]]] "the body"] eq "redirect" &&
            [string match *-redirect* $message] && [lmap r [seen] {lindex $r 0}] eq {A}}
        check "$status with -redirect carry can" {
            [outcome http post [at A [say $status [list Location [at B $fine]]]] "the body" -redirect carry -headers $secret] == 200 &&
            [lindex [seen] 1 3] eq "the body"}
    }
    check "ten redirects are followed" {
        [outcome http get http://127.0.0.1:$a/steps/10] == 200 && [dict get $answer body] eq "done" && [llength [seen]] == 11}
    check "an eleventh is given up" {[outcome http get http://127.0.0.1:$a/steps/11] eq "redirect" && [llength [seen]] == 11}
    foreach target {ftp://127.0.0.1/x file:///c:/x javascript:1 http:///x} {
        check "no redirect to $target" {
            [outcome http get [at A [say 302 [list Location $target]]]] eq "redirect" && ![string match *$target* $message]}
    }
    seen
    check "a 3xx without a Location is an answer" {[outcome http get [at A [say 302]]] == 302}
    check "a path in UTF-8 is followed" {
        [outcome http get [at A [say 302 [list Location [encoding convertto utf-8 /answer/close/[binary encode hex $fine]?é]]]]] == 200 &&
        [string match *?é [dict get $answer url]]}

    # --- a request for a Windows sign-in ---
    seen
    foreach host {127.0.0.1 localhost} {
        foreach scheme {NTLM Negotiate} {
            set ask [binary encode hex [say 401 [list WWW-Authenticate $scheme]]]
            set url http://$host:$a/second/$ask/[binary encode hex $fine]?$host
            check "$host gets no answer to its $scheme request" {
                [outcome http get $url] == 401 && [dict get $answer headers www-authenticate] eq $scheme &&
                [lmap r [seen] {carried $r}] eq {{}}}
            check "-signin proxy does not include the server" {
                [outcome http get $url,proxy -signin proxy] == 401 && [lmap r [seen] {carried $r}] eq {{}}}
            # Only the first of its steps. native_boundary_driver.c takes them all.
            check "-signin server answers it" {
                [outcome http get $url,server -signin server] == 200 &&
                [lmap r [seen] {carried $r}] eq {{} authorization}}
        }
    }
    check "the permission stays behind at another origin" {
        [outcome http get [at B [say 302 [list Location $url,far]]] -signin server] == 401 &&
        [lmap r [seen] {carried $r}] eq {{} {}}}

    # --- connections ---
    # A server may close a connection that it offered to keep. Who uses it again
    # just then fails, and cannot know whether the server saw the request.
    foreach options {{} {-signin proxy} {-signin server}} {
        foreach i {1 2 3} {outcome http get [at A $fine hold] {*}$options}
        check "no call uses a connection of another, options {$options}" {
            [llength [lsort -unique [lmap r [seen] {lindex $r 4}]]] == 3}
        outcome http get [at A [say 302 [list Location [at A $fine hold]]] hold] {*}$options
        check "nor does the request after a redirect, options {$options}" {
            [llength [lsort -unique [lmap r [seen] {lindex $r 4}]]] == 2}
    }
    outcome http get $url,kept -signin server
    check "the steps of one sign-in share theirs" {
        [lmap r [set steps [seen]] {carried $r}] eq {{} authorization} && [lindex $steps 0 4] == [lindex $steps 1 4]}

    # --- an answer that breaks off ---
    # Cut before every byte of its body, and whole. However the server says how
    # long it is, only the whole one is an answer.
    set chunks "5\r\nhello\r\n5;x=1\r\nworld\r\n0\r\n\r\n"
    foreach {label headers body} [list \
        "a length"                     "Content-Length: 10" helloworld \
        "the same length twice"        "Content-Length: 10\r\nContent-Length: 10" helloworld \
        "chunks"                       "Transfer-Encoding: chunked" $chunks \
        "chunks and a length"          "Content-Length: 10\r\nTransfer-Encoding: Chunked" $chunks \
        "chunks and a wrong length"    "Transfer-Encoding: chunked\r\nContent-Length: 7" $chunks \
        "no coding and a length"       "Transfer-Encoding: identity\r\nContent-Length: 10" helloworld \
    ] {
        set start "HTTP/1.1 200 OK\r\n$headers\r\n\r\n"
        set wrong {}
        for {set cut 0} {$cut < [string length $body]} {incr cut} {
            set result [outcome http get [at A $start[string range $body 0 $cut-1]]]
            if {$result ne "closed"} {lappend wrong "$cut: $result"}
        }
        check "an answer with $label is not complete before its last byte ($wrong)" {$wrong eq {}}
        check "an answer with $label is complete with it" {
            [outcome http get [at A $start$body]] == 200 && [dict get $answer body] eq "helloworld"}
    }
    set start "HTTP/1.1 200 OK\r\nX-A: b\r\n\r\n"
    set wrong {}
    for {set cut 0} {$cut < [string length $start]} {incr cut} {
        set result [outcome http get [at A [string range $start 0 $cut-1]]]
        if {$result ne "closed"} {lappend wrong "$cut: $result"}
    }
    check "headers are not complete before their last byte ($wrong)" {$wrong eq {}}
    check "two lengths that differ are no answer" {
        [outcome http get [at A "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 10\r\n\r\nhello"]] eq "closed" &&
        [string match "*no single length*" $message]}
    check "a coding that Windows leaves in the body is no answer" {
        [outcome http get [at A "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n$chunks"]] eq "closed" &&
        [string match "*Transfer-Encoding*" $message]}
    foreach {label raw} {
        "the body is shorter than announced" "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nhello"
        "there is no body at all" "HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\n"
        "a chunk is cut" "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n9\r\nhello"
        "the last chunk is missing" "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n"
        "the headers are cut" "HTTP/1.1 200 OK\r\nContent-Le"
        "there is no answer" ""
    } {
        check "it is an error when $label" {
            [outcome http get [at A $raw]] eq "closed" && [string match "*server closed the connection early*" $message]}
    }
    foreach {label raw body} {
        "a complete body" "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello" hello
        "a complete chunked body" "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n" hello
        "a body that ends with the connection" "HTTP/1.1 200 OK\r\n\r\nhello" hello
        "an empty body" "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n" {}
        "a status line and the empty line" "HTTP/1.1 200 OK\r\n\r\n" {}
        "the same without a reason" "HTTP/1.1 200\r\n\r\n" {}
        "a body after such a line" "HTTP/1.1 200 OK\r\n\r\nhello" hello
        "no body after 204" "HTTP/1.1 204 No Content\r\n\r\n" {}
        "no body after 304" "HTTP/1.1 304 Not Modified\r\nContent-Length: 50\r\n\r\n" {}
    } {
        check "it is no error when there is $label" {
            [outcome http get [at A $raw]] in {200 204 304} && [dict get $answer body] eq $body &&
            [dict get $answer bytes] == [string length $body]}
    }

    # --- the limit on the total time ---
    set endless [at A "HTTP/1.1 200 OK\r\n\r\n" drip]
    set start [clock milliseconds]
    check "-deadline ends an exchange that keeps making progress" {
        [outcome http get $endless -timeout 20s -deadline 600ms] eq "timeout" && [string match *-deadline*600ms* $message]}
    check "it ends in time" {[clock milliseconds] - $start < 5000}
    check "-deadline covers a server that says nothing" {
        [outcome http get [at A "" hold] -timeout 20s -deadline 300ms] eq "timeout"}
    foreach {label raw} {"before the answer" "" "within its headers" "HTTP/1.1 200 OK\r\nX-A" "within its body" "HTTP/1.1 200 OK\r\n\r\nx"} {
        set start [clock milliseconds]
        check "-timeout ends a silence $label" {
            [outcome http get [at A $raw hold] -timeout 300ms -deadline 20s] eq "timeout" && [string match *-timeout* $message]}
        # Windows' own clock for this runs in steps of four seconds.
        check "and not long after it" {[clock milliseconds] - $start < 3000}
    }
    check "a slow answer is no silence" {
        [outcome http get [at A "HTTP/1.1 200 OK\r\nContent-Length: 60\r\n\r\n" drip] -timeout 2s] == 200 && [dict get $answer bytes] == 60}
    check "a request within its deadline is not disturbed" {[outcome http get [at A $fine] -deadline 20s] == 200}

    # --- a code for each cause ---
    set free [socket -server {} -myaddr 127.0.0.1 0]
    set closed [lindex [chan configure $free -sockname] 2]
    close $free
    check "a refused connection is refused" {
        [outcome http get http://127.0.0.1:$closed/] eq "refused" && [string match "127.0.0.1:$closed: *10061*" $message]}
    check "an address without a route is unreachable" {[outcome http get http://240.0.0.1:$closed/] eq "unreachable"}
    check "a server without TLS gives no secure connection" {
        [outcome http get [string map {http: https:} [at A $fine]]] eq "tls"}
    check "a redirect to a closed port does not name it" {
        [outcome http get [at A [say 302 [list Location http://127.0.0.1:$closed/who]]]] eq "refused" &&
        ![string match *$closed* $message]}

    # --- the bytes of a header ---
    seen
    set latin [binary decode hex 636166e9]
    outcome http get [at A $fine] -agent [list caf\u00e9 1.0] -headers [list X-Text caf\u00e9\u20ac X-Bytes $latin X-Empty {} X-Spaces {a  b}]
    set headers [lindex [seen] 0 2]
    check "text goes out as UTF-8 and a bytearray as it is" {
        [dict get $headers x-text] eq [encoding convertto utf-8 caf\u00e9\u20ac] && [dict get $headers x-bytes] eq $latin &&
        [dict get $headers x-empty] eq {} && [dict get $headers x-spaces] eq {a  b} &&
        [dict get $headers user-agent] eq [encoding convertto utf-8 [list caf\u00e9 1.0]]}
    foreach {label value} [list "a line end" "a\r\nX-More: b" "a tab" "a\tb" "a NUL" "a\0b" "an escape" "a\x1bb" "a delete" "a\x7fb"] {
        check "$label in a header value is refused, and the value not repeated" {
            [outcome http get [at A $fine] -headers [list X-Test $value]] eq "badvalue" && ![string match "*$value*" $message] &&
            [string match *X-Test* $message]}
    }
    foreach name [list {} {A B} A:B "A\n" "A(" caf\u00e9] {
        check "[list $name] is no header name" {[outcome http get [at A $fine] -headers [list $name x]] eq "badvalue"}
    }
    check "nothing of that was sent" {[seen] eq {}}
    outcome http get [at A [say 200 [list X-Latin $latin X-Utf8 [encoding convertto utf-8 caf\u00e9] Set-Cookie a=1 Set-Cookie b=2]]]
    check "answers are read as UTF-8 or Latin-1, never by the code page of the PC" {
        [dict get $answer headers x-latin] eq "caf\u00e9" && [dict get $answer headers x-utf8] eq "caf\u00e9"}
    check "rawheaders keeps every line" {
        [dict get $answer headers set-cookie] eq "a=1, b=2" && [string match "HTTP/1.1 200 Test\r\n*Set-Cookie: a=1\r\nSet-Cookie: b=2\r\n*\r\n\r\n" [dict get $answer rawheaders]]}

    # --- arguments ---
    seen
    foreach args {{-redirect all} {-signin yes} {-timeout 5} {-timeout 0s} {-deadline 1.5s} {-deadline 5} {-maxbody 1.5M} {-headers {a b c}}} {
        check "http get $args is refused with its value" {
            [outcome http get [at A $fine] {*}$args] eq "badvalue" &&
            ([lindex $args 0] eq "-headers" || [string match "*\"[lindex $args 1]\"*" $message])}
    }
    foreach args {{-type text/plain} {-body x} {-method post} {-bogus 1} -timeout} {
        check "http get does not take $args" {[outcome http get [at A $fine] {*}$args] eq "usage"}
    }
    foreach url [list ftp://127.0.0.1/ 127.0.0.1/x http:///x http://127.0.0.1:0/ "http://127.0.0.1/a\nb" {} http://[string repeat a 64].test/] {
        check "[list $url] is no URL for http" {[outcome http get $url] eq "badvalue"}
    }
    check "nothing of that was sent either" {[seen] eq {}}
} finally {child close $server}
puts "HTTP requests: $checks checks passed"
