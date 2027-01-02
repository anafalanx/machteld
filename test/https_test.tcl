# A certificate that Windows does not accept is an error with a code of its own,
# and the message says what is wrong with it. The server is a loopback one with
# a certificate of its own making; no certificate store of this PC is touched,
# so a good certificate cannot be tested here. --public-tls does that.
package require machteld

if {[llength $argv] != 1} {error "usage: https_test.tcl nts_server.exe"}
set fixture [file normalize [lindex $argv 0]]
set checks 0
proc check {label condition} {
    if {![uplevel 1 [list expr $condition]]} {error "FAIL https: $label"}
    puts "ok   https: $label"
    incr ::checks
}
set work [file tempdir]
try {
    foreach {mode host code text} {
        https           localhost certificate {*the certificate comes from an issuer that this PC does not trust*}
        https-expired   localhost certificate {*the certificate has expired*and*does not trust*}
        https-wronghost localhost certificate {*the certificate is for another name*and*does not trust*}
        https-old       localhost tls         {*no secure connection*}
    } {
        set ready [file join $work $mode.port]
        set server [child start -timeout 60s -- $fixture $mode [file join $work $mode.der] $ready]
        try {
            set deadline [expr {[clock milliseconds] + 15000}]
            while {![file exists $ready] || [file size $ready] < 2} {
                if {[clock milliseconds] > $deadline} {error "the server for $mode did not start"}
                after 20
            }
            set channel [open $ready]
            set port [string trim [read $channel]]
            close $channel
            set failed [catch {http get https://$host:$port/ -timeout 20s} message options]
            puts "     $message"
            check "$mode is refused with the code $code" {$failed && [dict get $options -errorcode] eq [list MACHTELD HTTP $code]}
            check "$mode says why, and whose certificate" {[string match $text $message] && [string match "$host:$port: *" $message]}
            set stream [http stream https://$host:$port/ -timeout 20s]
            set ready {}
            $stream readable {lappend ready}
            set timer [after 25000 {set ready late}]
            try {vwait ready} finally {after cancel $timer}
            set failed [catch {$stream next} again options]
            check "a stream says the same" {$failed && $again eq $message && [dict get $options -errorcode] eq [list MACHTELD HTTP $code]}
            $stream close
        } finally {child close $server}
    }
} finally {file delete -force -- $work}
puts "HTTPS certificates: $checks checks passed"