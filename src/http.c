/* http.c -- `http get|post|stream`: an HTTPS-capable client, over Windows' own stack.
 *
 * WHY THIS IS NOT A TLS IMPLEMENTATION. The obvious way to reach https from Tcl
 * is `package require tls` over a stacked channel -- a TLS record layer, a
 * handshake state machine, buffer management and renegotiation, roughly a
 * thousand lines of subtle C. WinHTTP is Windows' own HTTP client and already
 * contains all of it: certificate chain validation against the machine's trust
 * store, TLS version negotiation, proxy discovery, chunked transfer decoding
 * and keep-alive. It is serviced by Windows Update rather than by a rebuild
 * here, which means a TLS advisory is Microsoft's problem and not this exe's.
 * The OS ships the hard part, so use it.
 *
 * WHAT THIS COSTS, said plainly rather than discovered later: `package require
 * tls` still fails, so Tcl code written against the `http`+`tls` idiom does not
 * run here. This verb is Machteld's deliberately narrow API: a request in and a
 * structured result out, with the TLS implementation left to Windows.
 *
 * NO `-insecure`. There is no option to skip certificate validation. Every such
 * flag is eventually left on in something that matters, and a caller who really
 * needs an unverified endpoint has `run -- curl` and has to say so out loud.
 *
 * WHAT WinHTTP IS NOT LEFT TO DECIDE. By itself it follows a redirect with every
 * header the caller gave, to whatever host the server names, and it answers a
 * request for a Windows sign-in from servers it takes for local ones. Both hand
 * a secret to someone the caller did not choose. So redirects are followed here,
 * and a sign-in is given only when the caller asks for it.
 *
 * This file builds a request and reads an answer's headers. http_stream.c runs
 * the exchange.
 */

#include "machteld.h"
#include "wintext.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <shlwapi.h>
#include "http_internal.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>
#include <limits.h>

/* A body cap that exists so a runaway response cannot become a runaway
 * allocation. 64 MB by default, and `-maxbody` moves it; a response that
 * exceeds it fails rather than being silently truncated, because a truncated
 * body that looks complete is the failure this whole codebase is built to
 * refuse. */
#define HTTP_MAXBODY_DEFAULT (64u * 1024u * 1024u)

/* Declarations that MinGW's winhttp.h still lacks. Every supported Windows has
 * both functions; its import library knows only the first. They take and give
 * header bytes as they are, where the older functions convert them with the
 * code page of the PC. */
typedef struct {
    union { const wchar_t *wide; const char *bytes; } name;
    union { const wchar_t *wide; const char *bytes; } value;
} HttpHeader;
WINHTTPAPI DWORD WINAPI WinHttpAddRequestHeadersEx(HINTERNET request, DWORD modifiers,
    ULONGLONG flags, ULONGLONG extra, DWORD count, HttpHeader *headers);
typedef DWORD (WINAPI *QueryHeadersEx)(HINTERNET request, DWORD level, ULONGLONG flags,
    UINT codepage, DWORD *index, void *name, void *buffer, DWORD *size,
    HttpHeader **headers, DWORD *count);
#ifndef WINHTTP_QUERY_FLAG_WIRE_ENCODING
#define WINHTTP_QUERY_FLAG_WIRE_ENCODING 0x01000000
#endif
#ifndef WINHTTP_AUTOLOGON_SECURITY_LEVEL_PROXY_ONLY
#define WINHTTP_AUTOLOGON_SECURITY_LEVEL_PROXY_ONLY 3
#endif
#ifndef WINHTTP_OPTION_IPV6_FAST_FALLBACK
#define WINHTTP_OPTION_IPV6_FAST_FALLBACK 140
#endif

int http_error(Tcl_Interp *interp, const char *code, const char *message) {
    Tcl_SetObjResult(interp, Tcl_NewStringObj(message, -1));
    Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", code, (char *)NULL);
    return TCL_ERROR;
}

int http_win_error(Tcl_Interp *interp, const char *what, DWORD error) {
    Tcl_SetObjResult(interp, Tcl_ObjPrintf("%s (Windows error %lu)", what, (unsigned long)error));
    Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "oserror", (char *)NULL);
    return TCL_ERROR;
}

/* --- why an exchange failed -------------------------------------------------- */

static const struct {
    DWORD flag;
    const char *text;
} certificate_faults[] = {
    {WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID, "has expired or is not valid yet"},
    {WINHTTP_CALLBACK_STATUS_FLAG_CERT_CN_INVALID, "is for another name"},
    {WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA, "comes from an issuer that this PC does not trust"},
    {WINHTTP_CALLBACK_STATUS_FLAG_CERT_REVOKED, "has been revoked"},
    {WINHTTP_CALLBACK_STATUS_FLAG_CERT_REV_FAILED, "could not be checked for revocation"},
    {WINHTTP_CALLBACK_STATUS_FLAG_CERT_WRONG_USAGE, "is not meant for a server"},
    {WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CERT, "is not valid"},
};

/* A code of its own for every cause that a program can act on. WinHTTP has one
 * error for "cannot connect"; the socket error behind it tells a server that
 * refuses from one that cannot be reached. The message names the server only
 * when the caller did: a redirect's target is text from the network. */
int http_transport_error(Tcl_Interp *interp, const HttpUrl *url, int redirected,
                         const HttpFailure *failure) {
    const char *code = "oserror", *what = "the exchange failed";
    switch (failure->error) {
    case ERROR_WINHTTP_TIMEOUT:
        code = "timeout"; what = "no answer within the -timeout";
        break;
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        code = "unknownhost"; what = "the name of the host is not known";
        break;
    case ERROR_WINHTTP_CANNOT_CONNECT:
        if (failure->socket == WSAECONNREFUSED) {
            code = "refused"; what = "the connection was refused";
        } else if (failure->socket == WSAETIMEDOUT) {
            code = "timeout"; what = "the host does not answer";
        } else {
            code = "unreachable"; what = "the host cannot be reached";
        }
        break;
    case ERROR_WINHTTP_CONNECTION_ERROR:
        code = "closed"; what = "the server closed the connection early";
        break;
    case ERROR_WINHTTP_INVALID_SERVER_RESPONSE:
        /* WinHTTP says the same of an answer that breaks off and of one that
         * is no HTTP at all. */
        code = "closed"; what = "the server closed the connection early, or its answer is not HTTP";
        break;
    case ERROR_WINHTTP_HEADER_COUNT_EXCEEDED:
    case ERROR_WINHTTP_HEADER_SIZE_OVERFLOW:
        code = "toobig"; what = "the headers of the answer are too large";
        break;
    case ERROR_WINHTTP_SECURE_FAILURE:
    case ERROR_WINHTTP_SECURE_FAILURE_PROXY:
    case ERROR_WINHTTP_SECURE_CHANNEL_ERROR:
    case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED:
        code = "tls"; what = "no secure connection could be agreed on";
        break;
    }
    char *host = redirected ? NULL : mt_wide_to_utf8(url->host, -1);
    Tcl_Obj *message = host != NULL ? Tcl_ObjPrintf("%s:%u: ", host, url->port) :
        Tcl_NewStringObj("after a redirect: ", -1);
    free(host);
    if (strcmp(code, "tls") == 0) {
        for (size_t i = 0; i < sizeof certificate_faults / sizeof *certificate_faults; i++) {
            if (failure->certificate & certificate_faults[i].flag) {
                Tcl_AppendStringsToObj(message, strcmp(code, "tls") == 0 ? "the certificate " : " and ",
                    certificate_faults[i].text, (char *)NULL);
                code = "certificate";
            }
        }
    }
    if (strcmp(code, "certificate") != 0) Tcl_AppendToObj(message, what, -1);
    Tcl_AppendPrintfToObj(message, " (Windows error %lu)",
        (unsigned long)(failure->socket != 0 ? failure->socket : failure->error));
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", code, (char *)NULL);
    return TCL_ERROR;
}

/* --- URLs ---------------------------------------------------------------------
 *
 * CRACKED WITH WINDOWS' OWN PARSER, not a hand-rolled one: a URL splitter is a
 * security boundary. Whether two URLs have the same origin is decided on the
 * same parts that are used to connect. */

static wchar_t *wide_copy(const wchar_t *text, size_t length) {
    wchar_t *copy = malloc((length + 2) * sizeof *copy);   /* room for a "/" in front */
    if (copy != NULL) {
        wmemcpy(copy, text, length);
        copy[length] = L'\0';
    }
    return copy;
}

void http_url_free(HttpUrl *url) {
    free(url->text); free(url->host); free(url->path);
    memset(url, 0, sizeof *url);
}

int http_url(Tcl_Interp *interp, const wchar_t *text, HttpUrl *url) {
    memset(url, 0, sizeof *url);
    size_t length = wcscspn(text, L"#");       /* a fragment is the client's own */
    url->text = wide_copy(text, length);
    if (url->text == NULL) return http_error(interp, "oserror", "out of memory");
    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof parts);
    parts.dwStructSize = sizeof parts;
    parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url->text, 0, 0, &parts) ||
            (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) ||
            parts.dwHostNameLength == 0 || parts.nPort == 0) {
        http_url_free(url);
        return http_error(interp, "badvalue", "expected a URL such as http://host/path or https://host/path");
    }
    url->secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    url->port = parts.nPort;
    url->host = wide_copy(parts.lpszHostName, parts.dwHostNameLength);
    /* Path and query together. An empty path means "/", also before a query. */
    length = (size_t)parts.dwUrlPathLength + parts.dwExtraInfoLength;
    url->path = wide_copy(parts.lpszUrlPath, length);
    if (url->host == NULL || url->path == NULL) {
        http_url_free(url);
        return http_error(interp, "oserror", "out of memory");
    }
    if (url->path[0] != L'/') {
        wmemmove(url->path + 1, url->path, length + 1);
        url->path[0] = L'/';
    }
    return TCL_OK;
}

/* Where a Location leads from here. */
int http_url_next(Tcl_Interp *interp, const HttpUrl *from, Tcl_Obj *location, HttpUrl *next) {
    wchar_t *relative = mt_utf8_to_wide(Tcl_GetString(location));
    DWORD size = (DWORD)((relative != NULL ? wcslen(relative) : 0) + wcslen(from->text) + 32);
    wchar_t *full = relative != NULL ? malloc(size * sizeof *full) : NULL;
    int rc = full != NULL && SUCCEEDED(UrlCombineW(from->text, relative, full, &size, 0)) ?
        http_url(interp, full, next) : TCL_ERROR;
    free(relative);
    free(full);
    return rc;
}

/* A redirect is a server's word about where to go. What the caller gave is for
 * the origin it was given for: scheme, host and port. */
HttpHop http_hop(const HttpUrl *from, const HttpUrl *to, DWORD status, HttpMethod method,
                 HttpRedirect rule) {
    /* What browsers do, and servers count on: 303 asks for the result with a
     * GET, and so do 301 and 302 after a POST. The others repeat the request. */
    HttpHop hop = {
        .method = status == 303 || (status < 303 && method == HTTP_POST) ? HTTP_GET : method,
        .along = rule == REDIRECT_CARRY ||
            (from->secure == to->secure && from->port == to->port && _wcsicmp(from->host, to->host) == 0)
    };
    if (from->secure && !to->secure) {
        hop.refusal = "the server redirects from https to http";
    } else if (!hop.along && hop.method != HTTP_GET) {
        hop.refusal = "the server asks to send the body to another origin; -redirect carry allows that";
    }
    return hop;
}

/* --- options ------------------------------------------------------------------ */

static int http_u64(const char *s, const char **end, unsigned long long *out) {
    if (*s < '0' || *s > '9') return 0;
    unsigned long long n = 0;
    do {
        unsigned digit = (unsigned)(*s - '0');
        if (n > (ULLONG_MAX - digit) / 10u) return 0;
        n = n * 10u + digit;
        s++;
    } while (*s >= '0' && *s <= '9');
    *end = s;
    *out = n;
    return 1;
}

static int http_size(Tcl_Interp *interp, Tcl_Obj *obj, Tcl_WideInt *out) {
    const char *end;
    unsigned long long n, factor = 1u;
    int ok = http_u64(Tcl_GetString(obj), &end, &n);
    if (ok) {
        if (*end == 'K' || *end == 'k') { factor = 1ull << 10; end++; }
        else if (*end == 'M' || *end == 'm') { factor = 1ull << 20; end++; }
        else if (*end == 'G' || *end == 'g') { factor = 1ull << 30; end++; }
        if (*end == 'B' || *end == 'b') end++;
        ok = *end == '\0' && n != 0 && n <= (unsigned long long)TCL_SIZE_MAX / factor;
    }
    if (!ok) {
        Tcl_SetObjResult(interp, Tcl_ObjPrintf(
            "bad -maxbody \"%s\": expected a positive byte count such as 8M", Tcl_GetString(obj)));
        Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "badvalue", (char *)NULL);
        return TCL_ERROR;
    }
    *out = (Tcl_WideInt)(n * factor);
    return TCL_OK;
}

/* The place of a word in a list that ends with NULL. */
static int http_word(Tcl_Interp *interp, const char *option, Tcl_Obj *obj,
                     const char *const words[], const char *expected, int *out) {
    for (int i = 0; words[i] != NULL; i++) {
        if (_stricmp(Tcl_GetString(obj), words[i]) == 0) {
            *out = i;
            return TCL_OK;
        }
    }
    Tcl_SetObjResult(interp, Tcl_ObjPrintf("bad %s \"%s\": expected %s", option, Tcl_GetString(obj), expected));
    Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "badvalue", (char *)NULL);
    return TCL_ERROR;
}

/* The characters of a header name (RFC 9110, "token"). */
static int http_token(const char *s) {
    if (*s == '\0') return 0;
    for (; *s != '\0'; s++) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') ||
                strchr("!#$%&'*+-.^_`|~", *s) != NULL)) return 0;
    }
    return 1;
}

/* A header value goes out as bytes, by the rule of every command that takes
 * bytes (machteld.h): a bytearray as it is, other text as UTF-8. No control
 * character gets through: a line end would begin another header, and the rest
 * is read differently by different servers. */
static int http_value_ok(Tcl_Obj *value) {
    Tcl_Size length;
    Tcl_DString scratch;
    const unsigned char *bytes = Machteld_ValueBytes(value, &length, &scratch);
    int ok = 1;
    for (Tcl_Size i = 0; ok && i < length; i++) ok = bytes[i] >= 0x20 && bytes[i] != 0x7f;
    Tcl_DStringFree(&scratch);
    return ok;
}

static int http_control_error(Tcl_Interp *interp, const char *what) {
    Tcl_SetObjResult(interp, Tcl_ObjPrintf("%s contains a control character", what));
    Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "badvalue", (char *)NULL);
    return TCL_ERROR;
}

static int http_headers_ok(Tcl_Interp *interp, Tcl_Obj *headers) {
    Tcl_DictSearch search;
    Tcl_Obj *name, *value;
    int done;
    if (Tcl_DictObjFirst(NULL, headers, &search, &name, &value, &done) != TCL_OK) {
        return http_error(interp, "badvalue", "bad -headers: expected a dictionary of names and values");
    }
    int rc = TCL_OK;
    for (; !done && rc == TCL_OK; Tcl_DictObjNext(&search, &name, &value, &done)) {
        if (!http_token(Tcl_GetString(name))) {
            Tcl_SetObjResult(interp, Tcl_ObjPrintf("bad header name \"%s\": expected letters, digits and "
                "the characters !#$%%&'*+-.^_`|~", Tcl_GetString(name)));
            Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "badvalue", (char *)NULL);
            rc = TCL_ERROR;
        } else if (!http_value_ok(value)) {
            /* The name is enough. The value may be a secret. */
            Tcl_Obj *what = Tcl_ObjPrintf("the value of header \"%s\"", Tcl_GetString(name));
            Tcl_IncrRefCount(what);
            rc = http_control_error(interp, Tcl_GetString(what));
            Tcl_DecrRefCount(what);
        }
    }
    Tcl_DictObjDone(&search);
    return rc;
}

static int http_opts(Tcl_Interp *interp, int objc, Tcl_Obj *const objv[], int first,
                     const char *const allowed[], HttpOpts *o) {
    for (int i = first; i < objc; i += 2) {
        const char *name = Tcl_GetString(objv[i]);
        int known = 0;
        for (int k = 0; allowed[k] != NULL; k++) known |= strcmp(name, allowed[k]) == 0;
        if (!known) {
            Tcl_Obj *message = Tcl_ObjPrintf("http %s: unknown option \"%s\": must be",
                Tcl_GetString(objv[1]), name);
            for (int k = 0; allowed[k] != NULL; k++) {
                Tcl_AppendStringsToObj(message, k ? ", " : " ", allowed[k], (char *)NULL);
            }
            Tcl_SetObjResult(interp, message);
            Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "usage", (char *)NULL);
            return TCL_ERROR;
        }
        if (i + 1 >= objc) {
            Tcl_SetObjResult(interp, Tcl_ObjPrintf("http %s: %s needs a value", Tcl_GetString(objv[1]), name));
            Tcl_SetErrorCode(interp, "MACHTELD", "HTTP", "usage", (char *)NULL);
            return TCL_ERROR;
        }
        Tcl_Obj *value = objv[i + 1];
        int rc = TCL_OK, word = 0;
        if (strcmp(name, "-timeout") == 0) {
            rc = Machteld_Duration(interp, "HTTP", name, value, INT_MAX, &o->timeout);
        } else if (strcmp(name, "-deadline") == 0) {
            rc = Machteld_Duration(interp, "HTTP", name, value, INT_MAX, &o->deadline);
        } else if (strcmp(name, "-maxbody") == 0) {
            rc = http_size(interp, value, &o->maxbody);
        } else if (strcmp(name, "-redirect") == 0) {
            static const char *const words[] = {"none", "follow", "carry", NULL};
            rc = http_word(interp, name, value, words, "none, follow or carry", &word);
            o->redirect = (HttpRedirect)word;
        } else if (strcmp(name, "-signin") == 0) {
            static const char *const words[] = {"none", "proxy", "server", NULL};
            rc = http_word(interp, name, value, words, "none, proxy or server", &word);
            o->signin = (HttpSignin)word;
        } else if (strcmp(name, "-method") == 0) {
            static const char *const words[] = {"get", "post", "put", NULL};
            rc = http_word(interp, name, value, words, "get, post or put", &word);
            o->method = (HttpMethod)word;
        } else if (strcmp(name, "-body") == 0) {
            o->body = value;
        } else if (strcmp(name, "-headers") == 0) {
            rc = http_headers_ok(interp, value);
            o->headers = value;
        } else {
            if (!http_value_ok(value)) rc = http_control_error(interp, name);
            if (strcmp(name, "-agent") == 0) o->agent = value;
            else o->type = value;
        }
        if (rc != TCL_OK) return rc;
    }
    if (o->method == HTTP_GET && (o->body != NULL || o->type != NULL)) {
        return http_error(interp, "usage", "-body and -type need -method post or -method put");
    }
    return TCL_OK;
}

/* --- one request -------------------------------------------------------------- */

void http_close(HttpHandles *h) {
    if (h->req)     WinHttpCloseHandle(h->req);
    if (h->conn)    WinHttpCloseHandle(h->conn);
    if (h->session) WinHttpCloseHandle(h->session);
    memset(h, 0, sizeof *h);
}

/* One header, as bytes. Replacing a header by nothing would remove it, so an
 * empty value is added instead. */
static DWORD http_add_header(HINTERNET request, const char *name, Tcl_Obj *value) {
    Tcl_Size length;
    Tcl_DString scratch, text;
    const unsigned char *bytes = Machteld_ValueBytes(value, &length, &scratch);
    Tcl_DStringInit(&text);
    Tcl_DStringAppend(&text, (const char *)bytes, length);      /* ends it with a NUL */
    HttpHeader header = {.name = {.bytes = name}, .value = {.bytes = Tcl_DStringValue(&text)}};
    DWORD error = WinHttpAddRequestHeadersEx(request, length > 0 ?
        WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE : WINHTTP_ADDREQ_FLAG_ADD, 0, 0, 1, &header);
    Tcl_DStringFree(&text);
    Tcl_DStringFree(&scratch);
    return error;
}

static int has_type(Tcl_Obj *headers) {
    Tcl_DictSearch search;
    Tcl_Obj *name, *value;
    int done, found = 0;
    if (headers == NULL || Tcl_DictObjFirst(NULL, headers, &search, &name, &value, &done) != TCL_OK) return 0;
    for (; !done; Tcl_DictObjNext(&search, &name, &value, &done)) {
        found |= _stricmp(Tcl_GetString(name), "content-type") == 0;
    }
    Tcl_DictObjDone(&search);
    return found;
}

static DWORD http_add_headers(HINTERNET request, const HttpOpts *o, int bodiless) {
    DWORD error = ERROR_SUCCESS;
    if (o->agent != NULL) error = http_add_header(request, "User-Agent", o->agent);
    Tcl_DictSearch search;
    Tcl_Obj *name, *value;
    int done;
    if (error == ERROR_SUCCESS && o->headers != NULL &&
            Tcl_DictObjFirst(NULL, o->headers, &search, &name, &value, &done) == TCL_OK) {
        for (; !done && error == ERROR_SUCCESS; Tcl_DictObjNext(&search, &name, &value, &done)) {
            /* Content-Type, Content-Encoding and the like describe a body. */
            if (bodiless && _strnicmp(Tcl_GetString(name), "content-", 8) == 0) continue;
            error = http_add_header(request, Tcl_GetString(name), value);
        }
        Tcl_DictObjDone(&search);
    }
    if (error == ERROR_SUCCESS && !bodiless && o->method != HTTP_GET) {
        if (o->type != NULL) {
            error = http_add_header(request, "Content-Type", o->type);
        } else if (!has_type(o->headers)) {
            Tcl_Obj *type = Tcl_NewStringObj("application/octet-stream", -1);
            Tcl_IncrRefCount(type);
            error = http_add_header(request, "Content-Type", type);
            Tcl_DecrRefCount(type);
        }
    }
    return error;
}

int http_open(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *o, int bodiless, HttpHandles *h) {
    static const wchar_t *const verbs[] = {L"GET", L"POST", L"PUT"};
    if (h->req)  WinHttpCloseHandle(h->req);
    if (h->conn) WinHttpCloseHandle(h->conn);
    h->req = h->conn = NULL;
    if (h->session == NULL) {
        /* A cookie that a redirect sets is sent along to the host it is for, as
         * sign-in pages need; the jar belongs to the session and goes with it.
         *
         * A name can have several addresses, and "localhost" has ::1 first. Many
         * servers listen to 127.0.0.1 alone; without the third option Windows
         * waits two seconds at the first address before it tries the next. */
        DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        BOOL both = TRUE, own = TRUE;
        h->session = WinHttpOpen(NULL, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
        if (h->session == NULL || !WinHttpSetTimeouts(h->session, 0, 0, 0, 0) ||
                !WinHttpSetOption(h->session, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never) ||
                !WinHttpSetOption(h->session, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &both, sizeof both)) {
            return http_win_error(interp, "cannot open an HTTP session", GetLastError());
        }
        /* Windows keeps connections for the next session of this process. A server
         * that closes one meanwhile makes the next request on it fail, and nobody
         * can say whether the server has seen that request. So no exchange uses a
         * connection of another. Without this option it would only share again. */
        (void)WinHttpSetOption(h->session, WINHTTP_OPTION_DISABLE_GLOBAL_POOLING, &own, sizeof own);
    }
    h->conn = WinHttpConnect(h->session, url->host, url->port, 0);
    h->req = h->conn == NULL ? NULL : WinHttpOpenRequest(h->conn, verbs[o->method], url->path, NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, url->secure ? WINHTTP_FLAG_SECURE : 0);
    /* The times are kept in http_stream.c. Windows has one more clock for the
     * headers of an answer, 90 seconds, besides the four set to 0 above. */
    DWORD forever = INFINITE;
    if (h->req == NULL ||
            !WinHttpSetOption(h->req, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &forever, sizeof forever)) {
        DWORD error = GetLastError();
        return error == ERROR_WINHTTP_INVALID_URL ?
            http_error(interp, "badvalue", "Windows does not accept the host in the URL") :
            http_win_error(interp, "cannot prepare the request", error);
    }
    /* With authentication off, a request for a sign-in is just an answer. The
     * policies alone do not do it: even the strictest one signs in to localhost
     * and to plain addresses.
     *
     * Keep-alive off as well. Within an exchange only a redirect could use the
     * connection again, and the server may have closed it by then. A sign-in
     * needs it, for it belongs to a connection. */
    DWORD off = WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_KEEP_ALIVE;
    DWORD policy = o->signin == SIGNIN_SERVER ? WINHTTP_AUTOLOGON_SECURITY_LEVEL_LOW :
        WINHTTP_AUTOLOGON_SECURITY_LEVEL_PROXY_ONLY;
    if (o->signin == SIGNIN_NONE ?
            !WinHttpSetOption(h->req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) :
            !WinHttpSetOption(h->req, WINHTTP_OPTION_AUTOLOGON_POLICY, &policy, sizeof policy)) {
        return http_win_error(interp, "cannot set the sign-in policy", GetLastError());
    }
    DWORD error = http_add_headers(h->req, o, bodiless);
    return error == ERROR_SUCCESS ? TCL_OK :
        http_win_error(interp, "Windows refused the request headers", error);
}

/* --- the answer's headers ------------------------------------------------------ */

/* RFC 9110 leaves the encoding of a header value open. Servers send UTF-8 or,
 * the older ones, Latin-1, in which every byte means something. Never the code
 * page of this PC: the same answer must read the same everywhere. */
static Tcl_Obj *http_wire_text(const char *bytes) {
    Tcl_DString text;
    Tcl_Encoding encoding = Tcl_GetEncoding(NULL, "utf-8");
    int rc = Tcl_ExternalToUtfDStringEx(NULL, encoding, bytes, -1, TCL_ENCODING_PROFILE_STRICT, &text, NULL);
    Tcl_FreeEncoding(encoding);
    if (rc != TCL_OK) {
        Tcl_DStringFree(&text);
        encoding = Tcl_GetEncoding(NULL, "iso8859-1");
        Tcl_ExternalToUtfDString(encoding, bytes, -1, &text);
        Tcl_FreeEncoding(encoding);
    }
    return Tcl_DStringToObj(&text);
}

/* RAW AND COOKED, BOTH. `headers` is a dict with lower-cased names, which is
 * what a caller wants nine times in ten -- and a dict cannot hold `Set-Cookie`
 * twice, so a repeat is joined with ", " as RFC 9110 permits for list-valued
 * fields. That is lossy for `Set-Cookie` specifically, so `rawheaders` carries
 * every line and nothing is actually lost. */
static void http_put_header(Tcl_Obj *headers, Tcl_Obj *key, Tcl_Obj *value) {
    Tcl_Obj *earlier = NULL;
    Tcl_DictObjGet(NULL, headers, key, &earlier);
    if (earlier == NULL) {
        Tcl_DictObjPut(NULL, headers, key, value);
    } else {
        Tcl_Obj *joined = Tcl_DuplicateObj(earlier);
        Tcl_AppendToObj(joined, ", ", 2);
        Tcl_AppendObjToObj(joined, value);
        Tcl_DictObjPut(NULL, headers, key, joined);
    }
    /* The dictionary keeps its first key. Then this equal one has no owner. */
    Tcl_BounceRefCount(key);
}

static Tcl_Obj *http_query_text(HINTERNET request, DWORD level) {
    wchar_t text[512];
    DWORD size = sizeof text;
    char *utf8 = WinHttpQueryHeaders(request, level, WINHTTP_HEADER_NAME_BY_INDEX, text, &size,
        WINHTTP_NO_HEADER_INDEX) ? mt_wide_to_utf8(text, -1) : NULL;
    Tcl_Obj *result = Tcl_NewStringObj(utf8 != NULL ? utf8 : "", -1);
    free(utf8);
    return result;
}

/* All headers in one block of memory, which the caller frees. */
static DWORD http_query_all(HINTERNET request, void **memory, HttpHeader **list, DWORD *count) {
    union { FARPROC address; QueryHeadersEx call; } query = {
        GetProcAddress(GetModuleHandleW(L"winhttp.dll"), "WinHttpQueryHeadersEx")
    };
    const DWORD level = WINHTTP_QUERY_RAW_HEADERS | WINHTTP_QUERY_FLAG_WIRE_ENCODING;
    *memory = NULL;
    *list = NULL;
    *count = 0;
    if (query.address == NULL) return ERROR_PROC_NOT_FOUND;
    DWORD size = 0;
    DWORD error = query.call(request, level, 0, 0, NULL, NULL, NULL, &size, list, count);
    if (error == ERROR_INSUFFICIENT_BUFFER) {
        *memory = malloc(size);
        if (*memory == NULL) return ERROR_NOT_ENOUGH_MEMORY;
        error = query.call(request, level, 0, 0, NULL, NULL, *memory, &size, list, count);
    }
    return error;
}

/* One header more. Two lengths that differ leave the end of the body to
 * whoever guesses, and RFC 9110 and 9112 have such an answer thrown away. The
 * same length twice is one. WinHTTP takes a body apart that comes in chunks. Of
 * any other coding, which no server may use unasked, it hands over the coded
 * bytes as if they were the content. */
static void http_frame(HttpFrame *frame, const char *name, const char *value) {
    const char *end;
    unsigned long long n;
    if (_stricmp(name, "content-length") == 0) {
        if (!http_u64(value, &end, &n) || *end != '\0' || n > LLONG_MAX ||
                (frame->length >= 0 && frame->length != (Tcl_WideInt)n)) {
            frame->fault = "the answer gives no single length of its body";
        } else {
            frame->length = (Tcl_WideInt)n;
        }
    } else if (_stricmp(name, "transfer-encoding") == 0) {
        if (_stricmp(value, "chunked") == 0) {
            frame->chunked = 1;
        } else if (*value != '\0' && _stricmp(value, "identity") != 0) {
            frame->fault = "the answer comes in a Transfer-Encoding that Windows does not take apart";
        }
    }
}

/* WinHTTP ends a body that is cut short as if it were complete. So count. Two
 * cases need more than that, and its own statistics have it:
 *
 * - With chunks it fails by itself when the last one is missing, but not when the
 *   server gives a length too. The statistics are only there after a proper end.
 * - A status line that nothing follows, not even the empty line, it takes for an
 *   answer. The statistics have the true size. One byte is allowed for, which
 *   Windows adds to a status line without a reason. */
int http_complete(HINTERNET request, const HttpFrame *frame, Tcl_WideInt bytes) {
    WINHTTP_REQUEST_STATS stats = {.cStats = WinHttpRequestStatMax};
    DWORD size = sizeof stats;
    if (!frame->chunked && bytes < frame->length) return 0;
    if (!(frame->chunked && frame->length >= 0) && !(frame->bare > 0 && bytes == 0)) return 1;
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_STATS, &stats, &size)) {
        return GetLastError() != ERROR_WINHTTP_INCORRECT_HANDLE_STATE;
    }
    return frame->bare == 0 || stats.rgullStats[WinHttpResponseHeadersSize] + 1 >= (ULONGLONG)frame->bare;
}

int http_response(Tcl_Interp *interp, HINTERNET request, const HttpUrl *url,
                  DWORD *status, HttpFrame *frame, Tcl_Obj **answer) {
    DWORD size = sizeof *status;
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, status, &size, WINHTTP_NO_HEADER_INDEX)) {
        return http_win_error(interp, "cannot read the status of the answer", GetLastError());
    }
    void *memory;
    HttpHeader *list;
    DWORD count;
    DWORD error = http_query_all(request, &memory, &list, &count);
    char *address = mt_wide_to_utf8(url->text, -1);
    if (error != ERROR_SUCCESS || address == NULL) {
        free(memory);
        free(address);
        return http_win_error(interp, "cannot read the headers of the answer", error);
    }
    Tcl_Obj *headers = Tcl_NewDictObj();
    Tcl_Obj *raw = http_query_text(request, WINHTTP_QUERY_VERSION);
    Tcl_Obj *reason = http_query_text(request, WINHTTP_QUERY_STATUS_TEXT);
    Tcl_AppendPrintfToObj(raw, " %lu %s\r\n", (unsigned long)*status, Tcl_GetString(reason));
    Tcl_BounceRefCount(reason);
    *frame = (HttpFrame){.length = -1};
    for (DWORD i = 0; i < count; i++) {
        http_frame(frame, list[i].name.bytes, list[i].value.bytes);
        Tcl_Obj *name = http_wire_text(list[i].name.bytes), *value = http_wire_text(list[i].value.bytes);
        Tcl_IncrRefCount(value);
        Tcl_AppendStringsToObj(raw, Tcl_GetString(name), ": ", Tcl_GetString(value), "\r\n", (char *)NULL);
        /* A new string, and nobody else's yet. */
        for (char *c = Tcl_GetString(name); *c != '\0'; c++) {
            if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
        }
        http_put_header(headers, name, value);
        Tcl_DecrRefCount(value);
    }
    Tcl_AppendToObj(raw, "\r\n", 2);
    free(memory);
    if (*status == 204 || *status == 304) {
        /* These have no body, whatever their headers tell of one. */
        *frame = (HttpFrame){.length = -1};
    }
    if (count == 0) frame->bare = Tcl_GetCharLength(raw);
    Tcl_Obj *d = Tcl_NewDictObj();
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("status", -1), Tcl_NewWideIntObj(*status));
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("headers", -1), headers);
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("rawheaders", -1), raw);
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("url", -1), Tcl_NewStringObj(address, -1));
    free(address);
    Tcl_IncrRefCount(d);
    *answer = d;
    return TCL_OK;
}

/* --- the command --------------------------------------------------------------- */

static int HttpCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)cd;
    static const char *const subs[] = {"get", "post", "stream", NULL};
    enum {H_GET, H_POST, H_STREAM};
    static const char *const get_options[] = {"-agent", "-deadline", "-headers", "-maxbody", "-redirect",
        "-signin", "-timeout", NULL};
    static const char *const post_options[] = {"-agent", "-deadline", "-headers", "-maxbody", "-redirect",
        "-signin", "-timeout", "-type", NULL};
    static const char *const stream_options[] = {"-agent", "-body", "-deadline", "-headers", "-maxbody",
        "-method", "-redirect", "-signin", "-timeout", "-type", NULL};
    static const char *const *const allowed[] = {get_options, post_options, stream_options};
    int sub;
    if (objc < 3) {
        Tcl_WrongNumArgs(interp, 1, objv, "get|stream url ?option value ...? | post url body ?option value ...?");
        return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], subs, "subcommand", TCL_EXACT, &sub) != TCL_OK) {
        return TCL_ERROR;
    }
    if (sub == H_POST && objc < 4) {
        Tcl_WrongNumArgs(interp, 2, objv, "url body ?option value ...?");
        return TCL_ERROR;
    }
    Tcl_Obj *agent = Tcl_NewStringObj("machteld", -1);
    Tcl_IncrRefCount(agent);
    HttpOpts o = {
        .method = sub == H_POST ? HTTP_POST : HTTP_GET,
        .redirect = REDIRECT_FOLLOW,
        .timeout = 30000,
        .maxbody = sub == H_STREAM ? TCL_SIZE_MAX : HTTP_MAXBODY_DEFAULT,
        .agent = agent,
        .body = sub == H_POST ? objv[3] : NULL
    };
    wchar_t *text = NULL;
    HttpUrl url = {0};
    int rc = http_opts(interp, objc, objv, sub == H_POST ? 4 : 3, allowed[sub], &o);
    if (rc == TCL_OK) {
        text = http_value_ok(objv[2]) ? mt_utf8_to_wide(Tcl_GetString(objv[2])) : NULL;
        rc = text != NULL ? http_url(interp, text, &url) :
            http_error(interp, "badvalue", "the url contains a control character or is no valid text");
    }
    if (rc == TCL_OK) {
        rc = sub == H_STREAM ? http_stream(interp, &url, &o) : http_exchange(interp, &url, &o);
    }
    free(text);
    http_url_free(&url);
    Tcl_DecrRefCount(agent);
    return rc;
}

int Machteldhttp_Init(Tcl_Interp *interp) {
    if (Tcl_CreateObjCommand(interp, "::machteld::http", HttpCmd, NULL, NULL) == NULL) {
        return TCL_ERROR;
    }
    if (Tcl_PkgProvide(interp, "machteld::http", MACHTELD_VERSION) != TCL_OK) {
        Tcl_DeleteCommand(interp, "::machteld::http");
        return TCL_ERROR;
    }
    return TCL_OK;
}
