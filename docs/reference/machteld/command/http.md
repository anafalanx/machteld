---
id: machteld/command/http
type: command
title: http
summary: Send HTTP and HTTPS requests and stream binary bodies through Windows WinHTTP.
commands: http, http get, http post, http stream
---

# http

Applications can also serve local pages using the runtime's
`machteld::httpd` package. [Loopback server](#loopback-server)

## Synopsis

```tcl
http get url ?-headers dict? ?-timeout duration? ?-deadline duration? \
    ?-redirect none|follow|carry? ?-signin none|proxy|server? ?-maxbody size? ?-agent name?
http post url body ?-type mediaType? ?the options of get?
http stream url ?-method get|post|put? ?-body value? ?-type mediaType? ?the options of get?
```

## Arguments and options

- `url` is an HTTP or HTTPS address. A fragment stays with the caller.
- `-headers dict` gives request headers. A name consists of letters, digits and
  ``!#$%&'*+-.^_`|~``. A value goes out as bytes: a bytearray as it is, any other
  value as UTF-8. Control characters are refused, tabs and line ends included.
- `-timeout` is the longest silence: how long each step on the network may take
  without progress. It defaults to `30s`. Steps are finding the host, connecting,
  sending, waiting for the answer and every read of its body.
- `-deadline` is the limit on everything together, with the redirects and the
  whole body. There is none unless you give one.
- `-redirect` says what happens with a 301, 302, 303, 307 or 308. See below.
- `-signin` says who may be given the Windows sign-in of this user. See below.
- `-maxbody` is the largest body to accept. `get` and `post` default to 64 MiB. A
  stream has no limit unless you give one.
- `-agent` is the `User-Agent` header, `machteld` by default.
- `body`, or `-body` of a stream, is sent by the same rule as a header value: a
  bytearray as it is, other text as UTF-8. So a JSON string posts correctly
  whatever it contains.
- `-type` is the `Content-Type` of that body. It wins over one in `-headers`.
  Without either it is `application/octet-stream`.

Both times are written with a unit, as in `500ms`, `30s` or `2m`, up to
`2147483647ms`.

### Redirects

`-redirect follow`, the default, goes where the server points, at most ten times.

- At the **same origin** (scheme, host and port) the headers and the sign-in
  permission go along. So does the body after 307 and 308. After 303, and after
  301 and 302 in answer to a POST, the next request is a GET without the body.
- At **another origin** your headers, your body and the sign-in permission stay
  behind. Only `-agent` goes along. They do not come back when a later redirect
  leads home again. A 307 or 308 that needs the body there fails with
  `HTTP redirect`. Another port is another origin, and so is `https` after `http`.
- From **https to http** is always refused, with `HTTP redirect`.

`-redirect carry` takes headers, body and permission along to every origin the
server names. Use it only when you trust the first server to choose.
`-redirect none` follows nothing: the 3xx itself is the answer, with its
`location` header, and no second request goes out.

### Windows sign-in

A server can ask for the Windows sign-in of the user (NTLM, Negotiate). Machteld
does not answer that by itself, for no host, not even `localhost`. The 401 is then
simply the answer.

- `-signin proxy` answers the proxy that Windows is set up to use. Networks where
  the proxy asks for a sign-in answer 407 without it.
- `-signin server` answers the server in `url` as well.

## Results

`get` and `post` return a dictionary:

| Key | Value |
| --- | --- |
| `status` | The HTTP status, an integer. |
| `headers` | A dictionary with lowercase names. Headers that came more than once are joined with a comma and a space. |
| `rawheaders` | The status line and every header line. |
| `url` | The address that gave this answer, after any redirects. |
| `body` | A bytearray. |
| `bytes` | Its length. |

Header values are read as UTF-8, or as Latin-1 when they are not UTF-8.

## Errors

An HTTP status is a result, whatever it is. Errors have a code for each cause:

| Code | Meaning |
| --- | --- |
| `HTTP refused` | The host is there and refuses the connection: nothing listens on that port. |
| `HTTP unreachable` | There is no way to the host. |
| `HTTP unknownhost` | The name of the host is not known. |
| `HTTP timeout` | A silence longer than `-timeout`, or the whole exchange longer than `-deadline`. The message says which. |
| `HTTP closed` | The server closed the connection early. The answer is not complete, or there is none, or it is not HTTP, or it gives two different lengths or a `Transfer-Encoding` other than `chunked`. |
| `HTTP certificate` | The certificate of the server is not good. The message says why: expired, for another name, from an unknown issuer, revoked. |
| `HTTP tls` | No secure connection could be agreed on, for another reason. |
| `HTTP redirect` | The server redirects to where the request may not go, or more than ten times. |
| `HTTP toobig` | The body exceeds `-maxbody`, or the headers are more than Windows takes. |
| `HTTP badvalue`, `HTTP usage` | Wrong arguments. |
| `HTTP oserror` | Any other answer of Windows. |

A message names the host you gave, never the target of a redirect, a header value
or a query.

## Lifetime and timeouts

`get` and `post` wait inside the call. Nothing else of the program runs
meanwhile, so nothing can cancel them: give them a `-deadline`. `stream` uses the
Tcl event loop and can be cancelled at any moment.

After a timeout or another network error it is not known whether the server acted
on a POST. Repeat one only when the application can tell.

A body without a `Content-Length` and without chunks ends when the server closes
the connection. Only then can Machteld not see that something is missing.

Every call opens a connection of its own and closes it at the end, as the `http`
package of Tcl does by default. A connection that is kept for the next call can
be closed by the server in the meantime. That call would then fail, and nobody
could say whether the server had seen it. The price is a new connection for each
call, and over https a new agreement on keys, which for a small request takes
longer than the request itself. To fetch many small things, ask for them in one
request where the server allows it.

## Examples

```tcl
set r [http get https://example.com/data -deadline 1m -maxbody 8M]
if {[dict get $r status] == 200} {
    set doc [json decode [dict get $r body]]
}

set body [json encode -dict {name machteld}]
http post https://example.com/api $body -type application/json

try {
    http get $url -headers [dict create Authorization "Bearer $token"]
} trap {MACHTELD HTTP refused} {} {
    # The service is not running.
} trap {MACHTELD HTTP timeout} {} {
    # It is, and does not answer.
}
```

## Constraints

Windows checks certificates against its own trust store and finds the proxy. There
is deliberately no option to accept a bad certificate. A body over `-maxbody` is
refused, never cut.

`get` and `post` hold the complete body in memory, and a request body is copied
once for Windows. For a window, use `stream`.

Cookies that an answer sets go along with the redirects of that same exchange, to
the hosts they are for. They are forgotten afterwards.

## Subcommands

<a id="get"></a>
### get

#### Synopsis

`http get url ?-headers dict? ?-timeout d? ?-deadline d? ?-redirect how? ?-signin who? ?-maxbody size? ?-agent name?`

#### Arguments and options

The common options. There is no body, so `-type` is refused.

#### Results

The answer, as above.

#### Errors

As above.

#### Lifetime and timeouts

Waits until the answer is complete.

#### Examples

`set response [http get https://example.com -maxbody 1M -deadline 20s]`

#### Constraints

The method is GET.

#### See also

`machteld/command/http#post`.

<a id="post"></a>
### post

#### Synopsis

`http post url body ?-type mediaType? ?common options?`

#### Arguments and options

`body` is required; it may be empty. The common options, and `-type`.

#### Results

The answer, as above.

#### Errors

As above.

#### Lifetime and timeouts

Waits until the body is sent and the answer is complete.

#### Examples

`http post $url $bytes -type application/octet-stream`

#### Constraints

To send with PUT, or beside a living window, use `stream`.

#### See also

`machteld/command/json`, `machteld/command/http#stream`.

<a id="stream"></a>
### stream

#### Synopsis

`http stream url ?-method get|post|put? ?-body value? ?-type mediaType? ?common options?`

#### Arguments and options

`-method` is `get` unless you say otherwise. `-body` and `-type` need `post` or
`put`. Without `-body` those send an empty one.

#### Results

Returns a command handle at once, while the request is on its way.

`$handle next` returns a dictionary with an `event` field and never waits.

| Event | Additional fields |
| --- | --- |
| `pending` | Nothing new. The request is still being sent, or the server has to speak. |
| `headers` | `status`, `headers`, `rawheaders` and `url`, as in the answer of `get`. |
| `data` | `data` contains a binary chunk of at most 65,536 bytes. |
| `eof` | The answer is complete. |
| `cancelled` | The application cancelled this exchange. |

`$handle readable commandPrefix` arranges one callback on the Tcl event loop when
the next event or error is ready. The callback receives the handle as its last
argument. Register again when the application can accept more, or pass an empty
prefix to remove a pending callback.

#### Errors

`next` raises the errors above, `HTTP closed` included: an answer that breaks off
does not end with `eof`. The chunks before it were delivered. The handle repeats
its last error until the application closes it.

#### Lifetime and timeouts

`$handle cancel` ends the exchange in any state: while it connects, while the body
is being sent, before the first byte of the answer, and between two chunks.
`$handle close` releases the command and ends what is still running. Deleting the
interpreter does the same. `-timeout` does not run while the application takes its
time to read; `-deadline` does.

#### Examples

```tcl
proc consumeResponse {output handle} {
    try {
        set item [$handle next]
        switch [dict get $item event] {
            data {puts -nonewline $output [dict get $item data]}
            eof - cancelled {$handle close; return}
        }
        $handle readable [list consumeResponse $output]
    } on error {message options} {
        $handle close
        return -options $options $message
    }
}
set output [open response.bin wb]
set handle [http stream $url -timeout 15s]
$handle readable [list consumeResponse $output]
```

The application owns the output channel and closes it after the exchange. To send
a form while the window stays alive:

```tcl
set handle [http stream $url -method post -body $form -type application/x-www-form-urlencoded -deadline 2m]
```

#### Constraints

The runtime has one operation outstanding and one 64 KiB buffer per stream.
Windows maintains transport buffers, and the caller owns the chunks it keeps. A
consumer can pause between reads.

#### See also

`machteld/command/http#get`.

<a id="loopback-server"></a>
## Serving a local page

`package require machteld::httpd` loads the built-in server. Call
`::machteld::httpd::listen handler ?-port number?` with a Tcl command
prefix. The default port is assigned by Windows. The returned object
supports `port`, `address` and `close`. Closing it releases the listener
and all accepted connections.

```tcl
package require machteld::httpd
proc page request {
    switch -- [dict get $request target] {
        / {return [dict create type {text/html; charset=utf-8} text {<h1>Catalogue</h1>}]}
        /time {return [dict create type application/json text [json encode -dict [dict create seconds [clock seconds]]]]}
        default {return [dict create status 404 text {Page not found}]}
    }
}
set site [::machteld::httpd::listen page]
set url http://127.0.0.1:[$site port]/
# Tk's event loop serves requests while the window is open.
# When the application finishes serving, call `$site close`.
```

The handler receives a dictionary with `method`, `target`, `headers` and
`body`. The target preserves its query string. Header names are lowercase,
and each header value is a list. The body is a bytearray. Return a dictionary
with one of `text` (encoded as UTF-8) or `bytes` (a bytearray). Optional
`type` and `status` default to a suitable content type and HTTP 200.
A handler error returns HTTP 500. A HEAD request calls the handler and sends
the resulting headers.

The listener binds to IPv4 loopback and accepts HTTP/1.0 and HTTP/1.1
GET, HEAD and POST. A request body uses Content-Length framing. Each
connection serves one request. The server accepts up to 32 simultaneous
connections, 16 KiB of headers, 1 MiB of request data and 4 MiB of
response data per connection. A connection expires after 15 seconds.
Handlers run in the application's Tcl event loop. Move long work to a
worker so Tk and other requests can keep running. Applications own
authorization for any route that changes state.

## See also

`machteld/command/json`, `machteld/guide/ecosystem-policy`.
