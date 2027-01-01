#ifndef MACHTELD_HTTP_INTERNAL_H
#define MACHTELD_HTTP_INTERNAL_H
#include "machteld.h"
#include <windows.h>
#include <winhttp.h>

typedef enum {HTTP_GET, HTTP_POST, HTTP_PUT} HttpMethod;

/* -redirect. The first 3xx is the answer; or follow it, and leave the caller's
 * headers and body behind when it leads to another origin; or take them along. */
typedef enum {REDIRECT_NONE, REDIRECT_FOLLOW, REDIRECT_CARRY} HttpRedirect;

/* -signin: who may be given this user's Windows sign-in when asking for it. */
typedef enum {SIGNIN_NONE, SIGNIN_PROXY, SIGNIN_SERVER} HttpSignin;

/* What the caller asked for. NULL is "not given". The Tcl values are borrowed;
 * an exchange takes references of its own. */
typedef struct {
    HttpMethod   method;
    HttpRedirect redirect;
    HttpSignin   signin;
    Tcl_WideInt  timeout;      /* ms the network may go without progress */
    Tcl_WideInt  deadline;     /* ms for everything together; 0 is no limit */
    Tcl_WideInt  maxbody;
    Tcl_Obj     *agent, *headers, *type, *body;
} HttpOpts;

/* A URL, cut by the parser that WinHTTP itself uses: the host in here is the
 * one that is connected to and the one the certificate is checked against. */
typedef struct {
    wchar_t *text;             /* complete, without its fragment */
    wchar_t *host;
    wchar_t *path;             /* with the query */
    INTERNET_PORT port;
    int secure;
} HttpUrl;

typedef struct {
    HINTERNET session, conn, req;
} HttpHandles;

/* Why WinHTTP gave up: its own error, the socket error behind it, and what was
 * wrong with the certificate (WINHTTP_CALLBACK_STATUS_FLAG_...). */
typedef struct {
    DWORD error, socket, certificate;
} HttpFailure;

int http_error(Tcl_Interp *interp, const char *code, const char *message);
int http_win_error(Tcl_Interp *interp, const char *what, DWORD error);
int http_transport_error(Tcl_Interp *interp, const HttpUrl *url, int redirected,
                         const HttpFailure *failure);

int http_url(Tcl_Interp *interp, const wchar_t *text, HttpUrl *url);
int http_url_next(Tcl_Interp *interp, const HttpUrl *from, Tcl_Obj *location, HttpUrl *next);
void http_url_free(HttpUrl *url);

/* What a redirect makes of a request. `along`: the caller's headers, the
 * sign-in and the body, when the method still has one, go to the next server.
 * `refusal`: it may not be followed, and why. */
typedef struct {
    HttpMethod method;
    int along;
    const char *refusal;
} HttpHop;
HttpHop http_hop(const HttpUrl *from, const HttpUrl *to, DWORD status, HttpMethod method,
                 HttpRedirect rule);

/* Build the request for one hop. The session is made for the first one and
 * kept; `bodiless` leaves out the headers that describe a body. */
int http_open(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options, int bodiless,
              HttpHandles *handles);
void http_close(HttpHandles *handles);

/* How an answer says where it ends. */
typedef struct {
    Tcl_WideInt length;        /* of its Content-Length, or -1 */
    int chunked;
    Tcl_Size bare;             /* the size of an answer without one header, or 0 */
    const char *fault;         /* why nobody can tell, or NULL */
} HttpFrame;

/* The answer's status, headers, rawheaders and url, as a dictionary with one
 * reference that is the caller's. */
int http_response(Tcl_Interp *interp, HINTERNET request, const HttpUrl *url,
                  DWORD *status, HttpFrame *frame, Tcl_Obj **answer);

/* Whether the answer came to its own end, when WinHTTP has no more of it after
 * `bytes` of its body. */
int http_complete(HINTERNET request, const HttpFrame *frame, Tcl_WideInt bytes);

/* http_stream.c: run one exchange and wait for it, or make a command of it. */
int http_exchange(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options);
int http_stream(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options);
#endif
