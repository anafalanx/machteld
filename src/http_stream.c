/* http_stream.c -- one HTTP exchange: a request, the redirects it follows, and
 * the answer.
 *
 * WinHTTP works on threads of its own. Only the Tcl thread opens and closes
 * handles, asks for the next step and uses Tcl. The callback writes down what
 * happened and rings. `http get` and `http post` sleep until it rings or a
 * clock runs out; `http stream` lets Tcl's event loop hear both. Windows may
 * ring after a cancellation, also when the interpreter is already gone: so what
 * the callback touches is a block of its own, which the last user frees.
 *
 * THE CLOCKS ARE KEPT HERE. WinHTTP's own run in steps of four seconds: with
 * them a -timeout of 500ms ended after four seconds. And it has none for an
 * exchange as a whole.
 */
#include "http_internal.h"
#include "wintext.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STREAM_BUFFER 65536
#define MOST_REDIRECTS 10
#define MOST_REPEATS 5
typedef struct Exchange Exchange;

typedef struct {
    LONG refs;
    LONG completion;
    volatile LONG64 heard;      /* GetTickCount64 at the last sign of life */
    DWORD count;
    HttpFailure failure;
    HANDLE signal;              /* for a caller that waits; NULL for a stream */
    SRWLOCK lock;
    Tcl_ThreadId owner;
    Exchange *exchange;
    int queued;
    unsigned char *body;        /* Windows reads it until the request is gone */
    DWORD length;
    unsigned char data[STREAM_BUFFER];
} Transfer;

typedef enum {
    SENDING, WRITING, RECEIVING, HEADERS_READY, NEXT_READ, QUERYING, READING,
    DATA_READY, FINISHED, FAILED, CANCELLED
} Phase;

struct Exchange {
    Tcl_Interp *interp;
    HttpOpts ask;               /* of this hop: a redirect takes things away */
    HttpUrl url;                /* of this hop */
    HttpHandles net;
    Transfer *transfer;
    Phase phase;
    int hops;
    int bodiless;               /* a redirect has turned the request into a GET */
    DWORD sent;                 /* of the body of the request */
    int repeats;                /* how often a sign-in made it start again */
    Tcl_Obj *answer, *failure, *options;
    Tcl_WideInt bytes;
    HttpFrame frame;
    ULONGLONG ends;             /* the deadline by GetTickCount64, or 0 */
    /* of a stream */
    Tcl_Command command;
    Tcl_Obj *callback;
    Tcl_TimerToken timer;
};

typedef struct {
    Tcl_Event event;
    Transfer *transfer;
} ReadyEvent;

static int ready_event(Tcl_Event *event, int flags);

static void transfer_release(Transfer *t) {
    if (InterlockedDecrement(&t->refs) != 0) return;
    if (t->signal) CloseHandle(t->signal);
    free(t->body);
    free(t);
}

/* The lock serializes posting with interpreter teardown. Only the receiving
 * Tcl thread may dereference exchange or evaluate the registered command. */
static void wake(Transfer *t) {
    if (t->signal) {
        SetEvent(t->signal);
        return;
    }
    AcquireSRWLockExclusive(&t->lock);
    if (t->exchange && !t->queued) {
        ReadyEvent *e = (ReadyEvent *)Tcl_Alloc(sizeof *e);
        e->event.proc = ready_event;
        e->transfer = t;
        InterlockedIncrement(&t->refs);
        t->queued = 1;
        Tcl_ThreadQueueEvent(t->owner, &e->event, TCL_QUEUE_TAIL);
        Tcl_ThreadAlert(t->owner);
    }
    ReleaseSRWLockExclusive(&t->lock);
}

static int discard_event(Tcl_Event *event, void *data) {
    if (event->proc != ready_event || ((ReadyEvent *)event)->transfer != data) return 0;
    transfer_release((Transfer *)data);
    return 1;
}

/* The socket error behind WinHTTP's last error on this thread, or 0. Other
 * numbers that Windows keeps in the same place say less than WinHTTP's own. */
static DWORD socket_error(void) {
    DWORD error = 0, size = sizeof error;
    return WinHttpQueryOption(NULL, WINHTTP_OPTION_EXTENDED_ERROR, &error, &size) &&
        error >= WSABASEERR && error < WSABASEERR + 2000 ? error : 0;
}

static void CALLBACK completed(HINTERNET request, DWORD_PTR context, DWORD status,
                               void *info, DWORD length) {
    Transfer *t = (Transfer *)context;
    (void)request;
    if (t == NULL) return;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        transfer_release(t);
        return;
    }
    /* Also of a step within a step: a name found, the next address tried. */
    InterlockedExchange64(&t->heard, (LONG64)GetTickCount64());
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE) {
        t->failure.certificate = *(DWORD *)info;
        return;
    }
    /* The consumer may close the stream the moment it sees our completion.
     * Keep this invocation alive through its final notifier call. */
    InterlockedIncrement(&t->refs);
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        t->failure.error = ((WINHTTP_ASYNC_RESULT *)info)->dwError;
        t->failure.socket = socket_error();
        break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
    case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
        t->count = *(DWORD *)info;
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        t->count = length;
        break;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        break;
    default:
        transfer_release(t);
        return;
    }
    /* Publish the data only after Windows finished writing the shared fields.
     * Exactly one operation is outstanding for this exchange. */
    InterlockedExchange(&t->completion, (LONG)status);
    wake(t);
    transfer_release(t);
}

/* --- the steps, all on the Tcl thread ------------------------------------------ */

static void forget(Tcl_Obj **object) {
    if (*object) Tcl_DecrRefCount(*object);
    *object = NULL;
}

static void remember_failure(Exchange *x) {
    x->failure = Tcl_GetObjResult(x->interp);
    Tcl_IncrRefCount(x->failure);
    x->options = Tcl_GetReturnOptions(x->interp, TCL_ERROR);
    Tcl_IncrRefCount(x->options);
    x->phase = FAILED;
    http_close(&x->net);
}

static void fail(Exchange *x, const char *code, const char *message) {
    http_error(x->interp, code, message);
    remember_failure(x);
}

static void network_failed(Exchange *x) {
    http_transport_error(x->interp, &x->url, x->hops > 0, &x->transfer->failure);
    remember_failure(x);
}

/* A WinHTTP call on this thread was refused before it began. */
static void call_failed(Exchange *x) {
    x->transfer->failure.error = GetLastError();
    x->transfer->failure.socket = socket_error();
    network_failed(x);
}

static int available(Phase p) {
    return p == HEADERS_READY || p == DATA_READY || p == FINISHED ||
           p == FAILED || p == CANCELLED;
}

static int over(Phase p) {
    return p == FINISHED || p == FAILED || p == CANCELLED;
}

static void begin_step(Exchange *x, Phase phase) {
    x->phase = phase;
    InterlockedExchange64(&x->transfer->heard, (LONG64)GetTickCount64());
}

static DWORD body_length(const Exchange *x) {
    return x->bodiless || x->ask.method == HTTP_GET ? 0 : x->transfer->length;
}

/* THE BODY GOES OUT IN PIECES, for WinHTTP says nothing until a send is
 * complete. A large body over a slow line would look like silence while it makes
 * good progress. The first piece travels with the headers. */
static DWORD next_piece(const Exchange *x) {
    DWORD left = body_length(x) - x->sent;
    return left > STREAM_BUFFER ? STREAM_BUFFER : left;
}

static void send_first(Exchange *x) {
    Transfer *t = x->transfer;
    begin_step(x, SENDING);
    x->sent = 0;
    DWORD piece = next_piece(x);
    if (!WinHttpSendRequest(x->net.req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            piece ? t->body : WINHTTP_NO_REQUEST_DATA, piece, body_length(x), (DWORD_PTR)t)) call_failed(x);
}

static void send_next(Exchange *x, DWORD gone) {
    x->sent += gone;
    DWORD piece = next_piece(x);
    begin_step(x, piece ? WRITING : RECEIVING);
    if (!(piece ? WinHttpWriteData(x->net.req, x->transfer->body + x->sent, piece, NULL) :
                  WinHttpReceiveResponse(x->net.req, NULL))) call_failed(x);
}

static void send_request(Exchange *x) {
    Transfer *t = x->transfer;
    DWORD_PTR context = (DWORD_PTR)t;
    memset(&t->failure, 0, sizeof t->failure);
    x->repeats = 0;
    if (http_open(x->interp, &x->url, &x->ask, x->bodiless, &x->net) != TCL_OK) {
        remember_failure(x);
        return;
    }
    if (!WinHttpSetOption(x->net.req, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context) ||
            WinHttpSetStatusCallback(x->net.req, completed, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0) ==
            WINHTTP_INVALID_STATUS_CALLBACK) {
        http_win_error(x->interp, "cannot register for the progress of the request", GetLastError());
        remember_failure(x);
        return;
    }
    /* The request handle owns the block until HANDLE_CLOSING, its final
     * callback. It owns no Tcl object or interpreter pointer. */
    InterlockedIncrement(&t->refs);
    send_first(x);
}

/* What is left behind at one hop stays behind, also when a later redirect leads
 * back to the caller's own origin, for that is the other server's word. */
static void follow(Exchange *x, DWORD status, Tcl_Obj *location) {
    HttpUrl next;
    if (x->hops == MOST_REDIRECTS) {
        fail(x, "redirect", "the server redirected more than 10 times");
        return;
    }
    if (http_url_next(x->interp, &x->url, location, &next) != TCL_OK) {
        fail(x, "redirect", "the server redirects to something that is no http or https address");
        return;
    }
    HttpHop hop = http_hop(&x->url, &next, status, x->ask.method, x->ask.redirect);
    if (hop.refusal != NULL) {
        http_url_free(&next);
        fail(x, "redirect", hop.refusal);
        return;
    }
    if (!hop.along) {
        forget(&x->ask.headers);
        forget(&x->ask.type);
        if (x->ask.signin == SIGNIN_SERVER) x->ask.signin = SIGNIN_PROXY;
    }
    if (hop.method != x->ask.method) {
        x->ask.method = hop.method;
        x->bodiless = 1;
        forget(&x->ask.type);
    }
    /* A sign-in keeps the connection open for its own steps. The next request
     * gets another: the server may close this one after its answer. */
    BOOL done = TRUE;
    (void)WinHttpSetOption(x->net.req, WINHTTP_OPTION_EXPIRE_CONNECTION, &done, sizeof done);
    http_url_free(&x->url);
    x->url = next;
    x->hops++;
    forget(&x->answer);
    send_request(x);
}

static void headers_arrived(Exchange *x) {
    DWORD status;
    if (http_response(x->interp, x->net.req, &x->url, &status, &x->frame, &x->answer) != TCL_OK) {
        remember_failure(x);
        return;
    }
    x->phase = HEADERS_READY;
    Tcl_Obj *headers = NULL, *location = NULL;
    if (x->ask.redirect != REDIRECT_NONE && (status == 301 || status == 302 || status == 303 ||
            status == 307 || status == 308)) {
        Tcl_Obj *names[] = {Tcl_NewStringObj("headers", -1), Tcl_NewStringObj("location", -1)};
        Tcl_DictObjGet(NULL, x->answer, names[0], &headers);
        Tcl_DictObjGet(NULL, headers, names[1], &location);
        Tcl_BounceRefCount(names[0]);
        Tcl_BounceRefCount(names[1]);
    }
    if (location != NULL && Tcl_GetString(location)[0] != '\0') {
        /* The answer that holds it goes away on the way. */
        Tcl_IncrRefCount(location);
        follow(x, status, location);
        Tcl_DecrRefCount(location);
    } else if (x->frame.fault != NULL) {
        fail(x, "closed", x->frame.fault);
    }
}

static void body_ended(Exchange *x) {
    if (!http_complete(x->net.req, &x->frame, x->bytes)) {
        fail(x, "closed", "the server closed the connection early: the answer is not complete");
        return;
    }
    x->phase = FINISHED;
    http_close(&x->net);
}

static int too_late(const Exchange *x) {
    return x->ends != 0 && GetTickCount64() >= x->ends;
}

/* Milliseconds until a clock runs out, or INFINITE. That of -timeout runs only
 * while the network has something to do: a consumer may take its time. */
static DWORD time_left(const Exchange *x) {
    ULONGLONG now = GetTickCount64(), end = x->ends;
    if (!available(x->phase) && x->phase != NEXT_READ) {
        ULONGLONG silent = (ULONGLONG)x->transfer->heard + (ULONGLONG)x->ask.timeout;
        if (end == 0 || silent < end) end = silent;
    }
    return end == 0 || over(x->phase) ? INFINITE : end > now ? (DWORD)(end - now) : 0;
}

static void expire(Exchange *x) {
    if (too_late(x)) {
        Tcl_SetObjResult(x->interp, Tcl_ObjPrintf(
            "the request took longer than its -deadline of %dms", (int)x->ask.deadline));
        Tcl_SetErrorCode(x->interp, "MACHTELD", "HTTP", "timeout", NULL);
    } else {
        http_transport_error(x->interp, &x->url, x->hops > 0, &(HttpFailure){.error = ERROR_WINHTTP_TIMEOUT});
    }
    remember_failure(x);
}

/* One step, when Windows has made one possible or there is no time left for it.
 * 0 when there is nothing to do but wait. */
static int take_step(Exchange *x) {
    Transfer *t = x->transfer;
    if (x->phase == NEXT_READ) {
        begin_step(x, QUERYING);
        if (!WinHttpQueryDataAvailable(x->net.req, NULL)) {
            call_failed(x);
            return 1;
        }
    }
    DWORD status = (DWORD)InterlockedExchange(&t->completion, 0);
    switch (status) {
    case 0:
        if (time_left(x) > 0) return 0;
        expire(x);
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        /* A sign-in takes several requests. WinHTTP repeats what went with the
         * first piece itself, and asks for the rest again. */
        if (t->failure.error == ERROR_WINHTTP_RESEND_REQUEST && x->repeats++ < MOST_REPEATS) send_first(x);
        else network_failed(x);
        break;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        send_next(x, next_piece(x));
        break;
    case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
        send_next(x, t->count);
        break;
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        headers_arrived(x);
        break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: {
        DWORD count = t->count;
        if (count == 0) {
            body_ended(x);
            break;
        }
        if (count > STREAM_BUFFER) count = STREAM_BUFFER;
        /* REFUSED, NOT TRUNCATED. A short body that looks whole is the one
         * answer this codebase never gives. */
        if (x->bytes > x->ask.maxbody - (Tcl_WideInt)count) {
            fail(x, "toobig", "the answer exceeds -maxbody; choose a larger explicit cap");
            break;
        }
        begin_step(x, READING);
        if (!WinHttpReadData(x->net.req, t->data, count, NULL)) call_failed(x);
        break;
    }
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        if (t->count == 0) {
            body_ended(x);
            break;
        }
        x->bytes += t->count;
        x->phase = DATA_READY;
        break;
    }
    return 1;
}

/* Take every step that is possible now, without waiting. HEADERS_READY and
 * DATA_READY stop here until the consumer has taken them. */
static void advance(Exchange *x) {
    if (!over(x->phase) && too_late(x)) expire(x);
    while (!available(x->phase) && take_step(x)) {}
}

/* --- life ---------------------------------------------------------------------- */

static void discard(Exchange *x) {
    Transfer *t = x->transfer;
    if (x->timer) Tcl_DeleteTimerHandler(x->timer);
    AcquireSRWLockExclusive(&t->lock);
    t->exchange = NULL;
    ReleaseSRWLockExclusive(&t->lock);
    Tcl_DeleteEvents(discard_event, t);
    forget(&x->callback);
    forget(&x->answer);
    forget(&x->failure);
    forget(&x->options);
    forget(&x->ask.agent);
    forget(&x->ask.headers);
    forget(&x->ask.type);
    http_close(&x->net);
    http_url_free(&x->url);
    transfer_release(t);
    free(x);
}

/* Takes what the exchange needs for its whole life, and sends the request. A
 * request that cannot even be sent is an exchange that has failed already. */
static Exchange *begin(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options, int waits) {
    Exchange *x = calloc(1, sizeof *x);
    Transfer *t = calloc(1, sizeof *t);
    if (x == NULL || t == NULL) {
        free(x);
        free(t);
        http_error(interp, "oserror", "out of memory");
        return NULL;
    }
    t->refs = 1;
    t->owner = Tcl_GetCurrentThread();
    t->exchange = x;
    x->transfer = t;
    x->interp = interp;
    x->ask = *options;
    x->ask.body = NULL;
    if (x->ask.agent) Tcl_IncrRefCount(x->ask.agent);
    if (x->ask.headers) Tcl_IncrRefCount(x->ask.headers);
    if (x->ask.type) Tcl_IncrRefCount(x->ask.type);
    if (options->body != NULL) {
        /* The body follows the byte rule (machteld.h). Windows may still read
         * it when the caller's value is long gone: it gets a copy. */
        Tcl_Size length;
        Tcl_DString scratch;
        const unsigned char *bytes = Machteld_ValueBytes(options->body, &length, &scratch);
        int fits = (unsigned long long)length <= MAXDWORD;
        t->body = fits ? malloc(length > 0 ? (size_t)length : 1) : NULL;
        if (t->body != NULL) {
            memcpy(t->body, bytes, (size_t)length);
            t->length = (DWORD)length;
        }
        Tcl_DStringFree(&scratch);
        if (t->body == NULL) {
            discard(x);
            http_error(interp, fits ? "oserror" : "toobig",
                fits ? "out of memory" : "the body of the request exceeds 4 GiB");
            return NULL;
        }
    }
    /* The URL is copied by cutting it again. */
    if (http_url(interp, url->text, &x->url) != TCL_OK) {
        discard(x);
        return NULL;
    }
    if (waits && (t->signal = CreateEventW(NULL, FALSE, FALSE, NULL)) == NULL) {
        DWORD error = GetLastError();
        discard(x);
        http_win_error(interp, "cannot wait for the answer", error);
        return NULL;
    }
    if (options->deadline > 0) x->ends = GetTickCount64() + (ULONGLONG)options->deadline;
    send_request(x);
    return x;
}

static int report_failure(Exchange *x) {
    Tcl_SetObjResult(x->interp, x->failure);
    return Tcl_SetReturnOptions(x->interp, x->options);
}

/* --- http get, http post --------------------------------------------------------- */

typedef struct {
    unsigned char *bytes;
    size_t used, capacity;
} Body;

static int append_body(Body *body, const unsigned char *bytes, size_t count) {
    if (body->used + count > body->capacity) {
        size_t capacity = body->capacity ? body->capacity * 2 : STREAM_BUFFER;
        if (capacity < body->used + count) capacity = body->used + count;
        unsigned char *larger = realloc(body->bytes, capacity);
        if (larger == NULL) return 0;
        body->bytes = larger;
        body->capacity = capacity;
    }
    memcpy(body->bytes + body->used, bytes, count);
    body->used += count;
    return 1;
}

int http_exchange(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options) {
    Exchange *x = begin(interp, url, options, 1);
    if (x == NULL) return TCL_ERROR;
    Body body = {0};
    int rc = TCL_OK;
    while (rc == TCL_OK) {
        advance(x);
        if (!available(x->phase)) {
            /* Woken or not, advance looks at what there is and at the clocks. */
            WaitForSingleObject(x->transfer->signal, time_left(x));
        } else if (x->phase == FAILED) {
            rc = report_failure(x);
        } else if (x->phase == FINISHED) {
            break;
        } else {
            if (x->phase == DATA_READY && !append_body(&body, x->transfer->data, x->transfer->count)) {
                rc = http_error(interp, "oserror", "out of memory reading the answer");
            }
            x->phase = NEXT_READ;
        }
    }
    if (rc == TCL_OK) {
        /* A BYTE ARRAY, NOT A STRING. An HTTP body is bytes until something
         * says otherwise, and guessing an encoding here would corrupt every
         * image and mis-decode every page whose charset disagrees. */
        Tcl_DictObjPut(NULL, x->answer, Tcl_NewStringObj("body", -1), Tcl_NewByteArrayObj(
            body.bytes ? body.bytes : (const unsigned char *)"", (Tcl_Size)body.used));
        Tcl_DictObjPut(NULL, x->answer, Tcl_NewStringObj("bytes", -1), Tcl_NewWideIntObj(x->bytes));
        Tcl_SetObjResult(interp, x->answer);
    }
    free(body.bytes);
    discard(x);
    return rc;
}

/* --- http stream ------------------------------------------------------------------ */

static void move_stream(Exchange *x);

static void clock_rang(void *data) {
    Exchange *x = data;
    x->timer = NULL;
    /* A failure waits for the consumer, so the interpreter keeps the result
     * that it has now. */
    Tcl_InterpState saved = Tcl_SaveInterpState(x->interp, TCL_OK);
    move_stream(x);
    Tcl_RestoreInterpState(x->interp, saved);
    if (available(x->phase)) wake(x->transfer);
}

static void move_stream(Exchange *x) {
    advance(x);
    if (x->timer) Tcl_DeleteTimerHandler(x->timer);
    DWORD left = time_left(x);
    x->timer = left == INFINITE ? NULL : Tcl_CreateTimerHandler((int)left, clock_rang, x);
}

static int ready_event(Tcl_Event *event, int flags) {
    if (!(flags & TCL_FILE_EVENTS)) return 0;
    Transfer *t = ((ReadyEvent *)event)->transfer;
    AcquireSRWLockExclusive(&t->lock);
    t->queued = 0;
    Exchange *x = t->exchange;
    ReleaseSRWLockExclusive(&t->lock);
    if (!x) {
        transfer_release(t);
        return 1;
    }
    /* Also when nobody is waiting for it: the body has to go out, and a redirect
     * to be followed, as long as events are handled. */
    Tcl_Interp *interp = x->interp;
    Tcl_InterpState saved = Tcl_SaveInterpState(interp, TCL_OK);
    move_stream(x);
    if (!x->callback || !available(x->phase)) {
        Tcl_RestoreInterpState(interp, saved);
        transfer_release(t);
        return 1;
    }
    /* The callback can cancel, close, rename its command, register a new
     * callback, or delete the interpreter. Do not touch x after evaluation. */
    Tcl_Obj *script = x->callback;
    x->callback = NULL;
    Tcl_Obj *name = Tcl_NewObj();
    Tcl_GetCommandFullName(interp, x->command, name);
    Tcl_ListObjAppendElement(NULL, script, name);
    Tcl_Preserve(interp);
    int code = Tcl_EvalObjEx(interp, script, TCL_EVAL_GLOBAL);
    if (code != TCL_OK && !Tcl_InterpDeleted(interp)) Tcl_BackgroundException(interp, code);
    Tcl_DecrRefCount(script);
    Tcl_RestoreInterpState(interp, saved);
    Tcl_Release(interp);
    transfer_release(t);
    return 1;
}

static int next_event(Exchange *x) {
    move_stream(x);
    if (x->phase == FAILED) return report_failure(x);
    Tcl_Obj *result;
    const char *event;
    if (x->phase == HEADERS_READY) {
        result = x->answer;
        x->answer = NULL;
        x->phase = NEXT_READ;
        event = "headers";
    } else {
        result = Tcl_NewDictObj();
        Tcl_IncrRefCount(result);
        event = x->phase == FINISHED ? "eof" : x->phase == CANCELLED ? "cancelled" : "pending";
        if (x->phase == DATA_READY) {
            Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("data", -1),
                           Tcl_NewByteArrayObj(x->transfer->data, x->transfer->count));
            x->phase = NEXT_READ;
            event = "data";
        }
    }
    Tcl_DictObjPut(NULL, result, Tcl_NewStringObj("event", -1), Tcl_NewStringObj(event, -1));
    Tcl_SetObjResult(x->interp, result);
    Tcl_DecrRefCount(result);
    return TCL_OK;
}

static int StreamCmd(void *clientData, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    Exchange *x = (Exchange *)clientData;
    static const char *const words[] = { "next", "readable", "cancel", "close", NULL };
    enum { NEXT, READABLE, CANCEL, CLOSE };
    int op;
    if (objc < 2) {
        Tcl_WrongNumArgs(interp, 1, objv, "next|readable|cancel|close ?commandPrefix?");
        return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], words, "operation", TCL_EXACT, &op) != TCL_OK) return TCL_ERROR;
    if (objc != (op == READABLE ? 3 : 2)) {
        Tcl_WrongNumArgs(interp, 2, objv, op == READABLE ? "commandPrefix" : "");
        return TCL_ERROR;
    }
    if (op == NEXT) return next_event(x);
    if (op == CLOSE) {
        Tcl_DeleteCommandFromToken(interp, x->command);
        return TCL_OK;
    }
    if (op == CANCEL) {
        if (!over(x->phase)) {
            x->phase = CANCELLED;
            http_close(&x->net);
            wake(x->transfer);
        }
        return TCL_OK;
    }
    Tcl_Size length;
    if (Tcl_ListObjLength(interp, objv[2], &length) != TCL_OK) return TCL_ERROR;
    forget(&x->callback);
    if (length) {
        x->callback = Tcl_DuplicateObj(objv[2]);
        Tcl_IncrRefCount(x->callback);
        wake(x->transfer);
    }
    return TCL_OK;
}

static void destroy_stream(void *clientData) {
    discard((Exchange *)clientData);
}

int http_stream(Tcl_Interp *interp, const HttpUrl *url, const HttpOpts *options) {
    static LONG64 serial;
    Exchange *x = begin(interp, url, options, 0);
    if (x == NULL) return TCL_ERROR;
    char name[80];
    do {
        snprintf(name, sizeof name, "::machteld::httpStream%lld", (long long)InterlockedIncrement64(&serial));
    } while (Tcl_FindCommand(interp, name, NULL, TCL_GLOBAL_ONLY));
    x->command = Tcl_CreateObjCommand(interp, name, StreamCmd, x, destroy_stream);
    if (!x->command) {
        discard(x);
        return TCL_ERROR;
    }
    move_stream(x);
    Tcl_SetObjResult(interp, Tcl_NewStringObj(name, -1));
    return TCL_OK;
}
