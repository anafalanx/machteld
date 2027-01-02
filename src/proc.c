/*
 * proc.c -- machteld's process-control bridge over the winjob substrate.
 *
 * Machteldproc_Init establishes the host-owned root KILL_ON_JOB_CLOSE job for
 * every supervised launch and registers the execution-core verbs:
 *
 *   ::machteld::run    blocking one-shot -> dict {exit status out err pid truncated}
 *   ::machteld::child  async supervised children, addressed by an opaque token
 *   ::machteld::detach a program that outlives this one
 *   ::machteld::pty    a child on a terminal of its own
 *   ::machteld::watch  the changes in a directory
 *   ::machteld::wait   block until all (or any) of some children and watches are ready
 *
 * A child is launched born-in-job into the root and a per-command job (tree-kill
 * + limits); the host owns but never joins the root. One thread per child takes
 * its output, gives it its input and waits for its end (no pipe-buffer deadlock).
 * `run` and `child start` share one
 * launch/reap core -- run just reaps immediately. Native failures use
 * -errorcode {MACHTELD <DOMAIN> <code>}; a nonzero child exit remains a normal
 * result.
 */
#include "winjob.h"
#include "wintext.h"
#include "machteld.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006 /* NTDDI_WIN10_RS5: exposes the ConPTY API */
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <wchar.h>
#include <limits.h>
#include <stdint.h>

/* ---- human-unit parsing ------------------------------------------------ */

static long long parse_duration_ms(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (*p < '0' || *p > '9') return -1;
    unsigned long long value = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (value > (unsigned long long)LLONG_MAX / 10ULL ||
            (value == (unsigned long long)LLONG_MAX / 10ULL &&
             digit > (unsigned)((unsigned long long)LLONG_MAX % 10ULL))) return -1;
        value = value * 10ULL + digit;
    }
    unsigned long long mul;
    if (strcmp((const char *)p, "ms") == 0) mul = 1ULL;
    else if (strcmp((const char *)p, "s") == 0) mul = 1000ULL;
    else if (strcmp((const char *)p, "m") == 0) mul = 60000ULL;
    else if (strcmp((const char *)p, "h") == 0) mul = 3600000ULL;
    else return -1;
    if (value > (unsigned long long)LLONG_MAX / mul) return -1;
    return (long long)(value * mul);
}

static long long parse_bytes(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (*p < '0' || *p > '9') return -1;
    unsigned long long value = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (value > (unsigned long long)LLONG_MAX / 10ULL ||
            (value == (unsigned long long)LLONG_MAX / 10ULL &&
             digit > (unsigned)((unsigned long long)LLONG_MAX % 10ULL))) return -1;
        value = value * 10ULL + digit;
    }
    unsigned long long mul = 1ULL;
    if (*p == 'K' || *p == 'k') { mul = 1ULL << 10; p++; }
    else if (*p == 'M' || *p == 'm') { mul = 1ULL << 20; p++; }
    else if (*p == 'G' || *p == 'g') { mul = 1ULL << 30; p++; }
    if (*p == 'B' || *p == 'b') p++;
    if (*p != '\0' || value > (unsigned long long)LLONG_MAX / mul) return -1;
    return (long long)(value * mul);
}

/* ---- pipes to a child --------------------------------------------------- *
 *
 * Our end of such a pipe is overlapped. So one thread can wait for its data, for
 * the end of the child and for a deadline, all at once. And it can stop
 * waiting: that matters when everything of the child is gone but some other
 * program still holds the far end. The child gets an ordinary handle. */

enum { PIPE_CHUNK = 64 * 1024 };

typedef struct {
    HANDLE     h;     /* our end; NULL when there is none, or none any more */
    OVERLAPPED ov;    /* hEvent is signaled when the operation under way is done */
    int        busy;  /* an operation is under way, or done and not looked at yet */
    DWORD      error; /* what broke the pipe, unless the other side closed its end */
} pipe_end;

/* Cancels what is under way. Its buffer is ours again only when Windows has let
 * go of it, hence the wait, which cannot be long. */
static void pipe_close(pipe_end *p) {
    DWORD moved;
    if (p->busy) {
        CancelIoEx(p->h, &p->ov);
        (void)GetOverlappedResult(p->h, &p->ov, &moved, TRUE);
        p->busy = 0;
    }
    if (p->h != NULL) CloseHandle(p->h);
    if (p->ov.hEvent != NULL) CloseHandle(p->ov.hEvent);
    p->h = p->ov.hEvent = NULL;
}

static void pipe_ended(pipe_end *p, DWORD reason) {
    if (reason != ERROR_BROKEN_PIPE && reason != ERROR_NO_DATA && reason != ERROR_PIPE_NOT_CONNECTED)
        p->error = reason;
    p->busy = 0;
    pipe_close(p);
}

/* An anonymous pipe cannot be overlapped, so this one has a name. It is used
 * once: only the first instance is accepted, from this computer only, and both
 * ends are open before the name means anything to anybody. The handles are not
 * inheritable; the launcher makes the copies that the child gets. */
static int pipe_open(pipe_end *p, HANDLE *theirs, int reading) {
    static LONG64 serial;
    wchar_t name[96];
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    swprintf(name, sizeof(name) / sizeof(name[0]), L"\\\\.\\pipe\\machteld-%lu-%lld-%llx",
             (unsigned long)GetCurrentProcessId(), (long long)InterlockedIncrement64(&serial),
             (unsigned long long)now.QuadPart);
    p->ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE ours = p->ov.hEvent == NULL ? INVALID_HANDLE_VALUE
        : CreateNamedPipeW(name, (reading ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) |
                                 FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                           PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                           1, PIPE_CHUNK, PIPE_CHUNK, 0, NULL);
    if (ours == INVALID_HANDLE_VALUE) return 0;
    p->h = ours;
    /* The same rights that CreatePipe gives: a program may change the mode of the
     * end it reads from. */
    HANDLE other = CreateFileW(name, reading ? GENERIC_WRITE : GENERIC_READ | FILE_WRITE_ATTRIBUTES,
                             0, NULL, OPEN_EXISTING, 0, NULL);
    if (other == INVALID_HANDLE_VALUE) return 0;
    *theirs = other;
    return 1;
}

/* Start an operation. Its event is signaled when it is done, which may be at once. */
static void pipe_start(pipe_end *p, BOOL done) {
    if (done || GetLastError() == ERROR_IO_PENDING) p->busy = 1;
    else pipe_ended(p, GetLastError());
}

static void pipe_read(pipe_end *p, void *buf, DWORD size) {
    ResetEvent(p->ov.hEvent);
    pipe_start(p, ReadFile(p->h, buf, size, NULL, &p->ov));
}

static void pipe_write(pipe_end *p, const void *buf, DWORD size) {
    ResetEvent(p->ov.hEvent);
    pipe_start(p, WriteFile(p->h, buf, size, NULL, &p->ov));
}

static int pipe_ready(const pipe_end *p, DWORD patience) {
    return p->busy && WaitForSingleObject(p->ov.hEvent, patience) == WAIT_OBJECT_0;
}

/* The bytes that the finished operation moved. At the end of the pipe that is 0,
 * and p->h is NULL. */
static DWORD pipe_result(pipe_end *p) {
    DWORD moved = 0;
    p->busy = 0;
    if (!GetOverlappedResult(p->h, &p->ov, &moved, FALSE)) {
        pipe_ended(p, GetLastError());
        return 0;
    }
    return moved;
}

/* ---- a supervised child ------------------------------------------------ */

/* Of each captured stream the first MiB is kept. */
enum { CAPTURE_BYTES = 1024 * 1024 };

/* When the tree has ended, its pipes end too, within a moment. One that does not
 * is held by a program outside the tree, which may go on writing for ever. What
 * the tree itself wrote is at most the chunk that has arrived and the one in the
 * pipe, so this many more chunks, and this many milliseconds on an empty pipe,
 * lose nothing of it. */
enum { LAST_CHUNKS = 4, LAST_WAIT = 250 };

typedef struct {
    pipe_end pipe;
    char    *buf;        /* the captured bytes, and room for one chunk beyond the limit */
    size_t   len;
    int      truncated;
    int      by_line;    /* a callback takes it, on the interpreter's thread; buf is one chunk */
} stream_t;

typedef struct {
    Tcl_Event header;
    struct child_s *child;
} completion_event;

static int child_completed(Tcl_Event *event, int flags);

typedef struct child_s {
    char            token[32];   /* "child#N"; empty for a run's transient child */
    wj_job         *job;         /* per-command job (tree-kill + limits) */
    void           *proc;        /* process handle; NULL once reaped */
    int             pid;
    stream_t        out, err;    /* unless its stdio is inherited or handed to Tcl */
    struct {                     /* -stdin, which the supervisor writes */
        pipe_end pipe;
        char    *buf;
        size_t   len, sent;
    } in;
    SRWLOCK         lock;        /* for what the supervisor adds to out and err */
    HANDLE          doneEv;      /* whole job exited and owned I/O drained */
    HANDLE          supervisor;  /* the thread that sees to it, and to the deadline */
    Tcl_ThreadId    owner;
    Tcl_Interp     *interp;      /* accessed on the owner thread only */
    Tcl_Obj        *onexit;      /* retained callback prefix */
    completion_event *notification; /* queued once by the supervisor */
    const char     *reap_error;  /* static message, also returned on subsequent waits */
    volatile LONG   failed;      /* the supervision itself broke down */
    int             root_only;   /* the end of the program itself ends the tree */
    int             channels;    /* -channels was given */
    HANDLE          chan[3];     /* then our ends of stdin, stdout and stderr, until Tcl has them */
    /* Names alone are not identities: Tcl can recycle a closed channel's name.
     * Close handlers clear the corresponding pointer before Tcl frees it. */
    char            chIn[24], chOut[24], chErr[24];
    Tcl_Channel     owned_channels[3]; /* live only until its close handler fires */
    ULONGLONG       deadline;    /* GetTickCount64() by which it must be done */
    wj_window_mode  window;
    wj_desktop     *desktop;     /* where its windows are; NULL: where ours are */
    wj_presentation presentation;
    unsigned        shutdown_windows;
    int             shutdown_stdin;
    int             shutdown_requested;
    int             reaped;      /* wait/reap already collected the exit + output */
    volatile LONG   killed;      /* was tree-killed by machteld (child kill) */
    volatile LONG   timeout;     /* specifically: killed because -timeout elapsed */
    long long       exit_code;
    Tcl_WideInt     scope;       /* the `scope` whose body started it, 0 when none did */
    struct child_s *next;        /* registry chain */
} child_t;

/* Client data shared by the verbs: the root job and live resource registries.
 * The supervisor owns the root job but is deliberately not a member: closing a
 * KILL_ON_JOB_CLOSE job containing the host would replace its intended process
 * exit status with the kernel's job-termination status. */
typedef struct {
    Tcl_Interp *interp;
    wj_job  *root;
    wj_desktop *desktop;  /* for -desktop private: one for all, from the first use on */
    child_t *children;    /* singly-linked list of tracked children */
    struct pty_s *ptys;   /* singly-linked list of open ptys */
    struct watch_s *watches; /* singly-linked list of open directory watches */
} proc_ctx;

/* `wait` multiplexes over EVERY handle kind, not just children, so it resolves a
 * token through this seam instead of reaching into child_t. A waitable is: the
 * OS handle to block on, and whether the token is already satisfied and needs no
 * wait at all. What "ready" means is the handle kind's business -- a child is
 * ready when it has exited, a watch when it has events pending -- and `wait`
 * does not need to know which. Defined here, ahead of WaitCmd; the watch half is
 * implemented further down with the rest of that verb. */
typedef struct {
    const char *token;
    HANDLE      h;
    int         ready;    /* already satisfied: do not wait on it */
} waitable;

static int watch_waitable(proc_ctx *ctx, const char *token, waitable *w);

/* Tokens are unique in the whole process, for children, ptys, watches, pools and
 * batches alike. One that strays into another interpreter names nothing there,
 * instead of something of that interpreter's own. */
static long long next_token(void) {
    static LONG64 last;
    return InterlockedIncrement64(&last);
}

static child_t *registry_find(proc_ctx *ctx, const char *token) {
    for (child_t *c = ctx->children; c; c = c->next) {
        if (strcmp(c->token, token) == 0) return c;
    }
    return NULL;
}

static void registry_remove(proc_ctx *ctx, child_t *c) {
    c->interp = NULL; /* closing channels can reenter the Tcl event loop */
    child_t **pp = &ctx->children;
    while (*pp) {
        if (*pp == c) { *pp = c->next; c->next = NULL; return; }
        pp = &(*pp)->next;
    }
}

/* ---- option parsing (shared by run and child start) -------------------- */

typedef struct {
    long long          timeout_ms; /* -1 = none */
    unsigned long long mem;
    unsigned long long cpu_100ns;
    const char        *dir;
    Tcl_Obj           *stdin_obj;  /* the -stdin value; NULL => child stdin is the null device */
    Tcl_Obj           *env_obj;    /* the -env {K V ...} list, or NULL to inherit */
    wchar_t           *env_block;  /* what came of it, in UTF-16; the command that launches frees it */
    Tcl_Obj           *onout;      /* -onout prefix: each stdout line appended + evaluated (run only) */
    Tcl_Obj           *onerr;      /* -onerr prefix: each stderr line appended + evaluated (run only) */
    Tcl_Obj           *onexit;     /* each of these three is a list of one word at least */
    wj_window_mode     window;
    int                no_console; /* -console none: start without any console */
    int                private_desktop; /* -desktop private: its windows are on no screen */
    int                breakaway;  /* -breakaway allow: it may start processes that leave our jobs */
    int                root_only;  /* -wait root: the end of the program itself ends the whole tree */
    int                all_output; /* -truncate error: output that does not fit is an error */
    int                channels;   /* -channels: hand the pipes over as Tcl channels */
    int                inherit;    /* -inherit: the child gets OUR stdio, not pipes */
    const char        *arg0;       /* -arg0: what the child reads as argv[0], if not its own path */
    COORD              winsize;    /* -winsize: columns and rows of a pseudoconsole */
    int                cmd_index;  /* objv index where the command begins */
} run_opts;

enum {
    OPT_TIMEOUT  = 1u << 0,
    OPT_MEM      = 1u << 1,
    OPT_CPU      = 1u << 2,
    OPT_DIR      = 1u << 3,
    OPT_ARG0     = 1u << 4,
    OPT_STDIN    = 1u << 5,
    OPT_ENV      = 1u << 6,
    OPT_ONOUT    = 1u << 7,
    OPT_ONERR    = 1u << 8,
    OPT_CHANNELS = 1u << 9,
    OPT_INHERIT  = 1u << 10,
    OPT_CONSOLE  = 1u << 11,
    OPT_WINDOW   = 1u << 12,
    OPT_ONEXIT   = 1u << 13,
    OPT_BREAKAWAY = 1u << 14,
    OPT_WAIT     = 1u << 15,
    OPT_TRUNCATE = 1u << 16,
    OPT_WINSIZE  = 1u << 17,
    OPT_DESKTOP  = 1u << 18
};

/* The domain names the public command, not the internal helper. */
static int mt_error(Tcl_Interp *interp, const char *domain, const char *code, const char *msg) {
    Tcl_SetObjResult(interp, Tcl_NewStringObj(msg ? msg : "command failed", -1));
    Tcl_SetErrorCode(interp, "MACHTELD", domain, code, (char *)NULL);
    return TCL_ERROR;
}

static int mt_error_obj(Tcl_Interp *interp, const char *domain, const char *code, Tcl_Obj *message) {
    Tcl_SetObjResult(interp, message);
    Tcl_SetErrorCode(interp, "MACHTELD", domain, code, (char *)NULL);
    return TCL_ERROR;
}
#define mt_errorf(interp, domain, code, ...) mt_error_obj(interp, domain, code, Tcl_ObjPrintf(__VA_ARGS__))

/* wj_find_program did not find it; say where it looked. */
static int no_program(Tcl_Interp *interp, const char *domain, const char *name) {
    return strpbrk(name, "/\\:") != NULL
               ? mt_errorf(interp, domain, "notfound", "no program \"%s\"", name)
               : mt_errorf(interp, domain, "notfound", "no program \"%s\" in the folders of PATH", name);
}

/* A program that was found could not be started: why, in a text of ours or, when
 * that is NULL, in Windows' own words for the error `code`. Some of these have a %1
 * where the name of the file belongs. */
static int launch_failed(Tcl_Interp *interp, const char *domain, const char *exe, const char *dir,
                         const char *reason, unsigned long code) {
    if (reason != NULL) return mt_error(interp, domain, "launch", reason);
    Tcl_Obj *message = Tcl_ObjPrintf("cannot start \"%s\"", exe);
    if (dir != NULL) Tcl_AppendPrintfToObj(message, " in \"%s\"", dir);
    Tcl_AppendPrintfToObj(message, ": Windows error %lu", code);
    char *words = mt_win_reason(code);
    if (words != NULL) {
        const char *slash = strrchr(exe, '\\');
        char *gap = strstr(words, "%1");
        if (gap != NULL) *gap = '\0';
        Tcl_AppendStringsToObj(message, ", ", words, gap == NULL ? "" : slash != NULL ? slash + 1 : exe,
                               gap == NULL ? "" : gap + 2, (char *)NULL);
        free(words);
    }
    return mt_error_obj(interp, domain, "launch", message);
}

/* The text of a value, or NULL when it contains U+0000. Windows' strings end
 * there, so the rest would be lost without a word. Tcl keeps that character as
 * the two bytes C0 80. */
static const char *text_of(Tcl_Obj *value) {
    Tcl_Size length;
    const char *text = Tcl_GetStringFromObj(value, &length);
    return strstr(text, "\xC0\x80") == NULL && strlen(text) == (size_t)length ? text : NULL;
}

/* What is wrong with a text that Windows is to get, NULL when nothing is. Half of a
 * surrogate pair stands for no character. A message must not show it: Tcl could not
 * write such a message to a file or a terminal. */
static const char *text_fault(Tcl_Obj *value) {
    const char *text = text_of(value);
    if (text == NULL) return "contains NUL";
    wchar_t *wide = mt_utf8_to_wide(text);
    int valid = wide != NULL;
    free(wide);
    return valid ? NULL : "is not valid Unicode";
}

/* One entry of a child's environment, NAME=VALUE. `order` keeps entries of the
 * same name in the order they came in, what -env sets before what is inherited. */
typedef struct {
    const wchar_t *text;
    int name_length;
    size_t order;
    wchar_t *owned;
} env_item;

/* Ordinary entries are NAME=VALUE. Windows' per-drive current-directory
 * entries are exceptional: =C:=C:\path has the name =C:, so its separator is
 * the second '='. They must be copied and sorted with the ordinary entries. */
static int env_name_length(const wchar_t *entry) {
    int n = entry[0] == L'=' ? 1 : 0;
    while (entry[n] != L'\0' && entry[n] != L'=') n++;
    return n;
}

/* Windows requires environment names in case-insensitive Unicode ordinal
 * order, without locale influence. */
static int env_name_order(const env_item *a, const env_item *b) {
    return CompareStringOrdinal(a->text, a->name_length, b->text, b->name_length, TRUE) - CSTR_EQUAL;
}

static int env_item_order(const void *a, const void *b) {
    const env_item *x = (const env_item *)a, *y = (const env_item *)b;
    int order = env_name_order(x, y);
    return order != 0 ? order : x->order < y->order ? -1 : x->order > y->order;
}

/* The UTF-16 environment block for a child: ours with the {NAME VALUE ...} of
 * -env on top. Windows limits neither the block nor a variable in it, so its
 * size is whatever it takes. malloc'd; NULL with the error in the interpreter. */
static wchar_t *build_env_block(Tcl_Interp *interp, const char *dom, Tcl_Obj *pairs) {
    Tcl_Size words;
    Tcl_Obj **word;
    /* The values can be passwords, so no message here shows one. */
    if (Tcl_ListObjGetElements(NULL, pairs, &words, &word) != TCL_OK || words % 2 != 0) {
        mt_error(interp, dom, "badvalue", "bad -env: expected a dictionary, a list with a value after each name");
        return NULL;
    }
    size_t set = (size_t)words / 2, count = set, room = 2;
    wchar_t *inherited = GetEnvironmentStringsW(), *block = NULL;
    for (wchar_t *e = inherited; e != NULL && *e != L'\0'; e += wcslen(e) + 1) count++;
    env_item *items = (env_item *)calloc(count + 1, sizeof(*items));
    if (inherited == NULL || items == NULL) {
        mt_error(interp, dom, "oserror", "cannot copy the environment: out of memory");
        goto done;
    }
    for (size_t i = 0; i < set; i++) {
        const char *name = text_of(word[2 * i]), *value = text_of(word[2 * i + 1]);
        if (name == NULL || name[0] == '\0' || strchr(name, '=') != NULL) {
            const char *given = Tcl_GetString(word[2 * i]);
            int shown = (int)strcspn(given, "=");
            mt_errorf(interp, dom, "badvalue",
                      "bad name \"%.*s%s\" in -env: a variable needs a name without \"=\" and NUL",
                      shown, given, given[shown] != '\0' ? "=..." : "");
            goto done;
        }
        if (value == NULL) {
            mt_errorf(interp, dom, "badvalue", "the value of \"%s\" in -env contains NUL", name);
            goto done;
        }
        Tcl_Obj *entry = Tcl_ObjPrintf("%s=%s", name, value);
        items[i].owned = mt_utf8_to_wide(Tcl_GetString(entry));
        Tcl_BounceRefCount(entry);
        if (items[i].owned == NULL) {
            mt_errorf(interp, dom, "badvalue", "\"%s\" in -env is not valid Unicode", name);
            goto done;
        }
        items[i].text = items[i].owned;
    }
    size_t at = set;
    for (wchar_t *e = inherited; *e != L'\0'; e += wcslen(e) + 1) items[at++].text = e;
    for (size_t i = 0; i < count; i++) {
        items[i].order = i;
        items[i].name_length = env_name_length(items[i].text);
        room += wcslen(items[i].text) + 1;
    }
    qsort(items, count, sizeof(*items), env_item_order);

    block = (wchar_t *)malloc(room * sizeof(wchar_t));
    if (block == NULL) { mt_error(interp, dom, "oserror", "cannot copy the environment: out of memory"); goto done; }
    size_t used = 0;
    const env_item *kept = NULL;
    for (size_t i = 0; i < count; i++) {
        if (kept != NULL && kept->owned != NULL && env_name_order(kept, &items[i]) == 0) {
            if (items[i].owned == NULL) continue; /* -env sets it */
            mt_errorf(interp, dom, "badvalue", "-env names \"%s\" twice; Windows ignores case here",
                      Tcl_GetString(word[2 * items[i].order]));
            free(block);
            block = NULL;
            goto done;
        }
        kept = &items[i];
        size_t n = wcslen(kept->text) + 1;
        wmemcpy(block + used, kept->text, n);
        used += n;
    }
    block[used] = L'\0';
    if (used == 0) block[1] = L'\0'; /* an empty block still ends in two */

done:
    for (size_t i = 0; items != NULL && i < set; i++) free(items[i].owned);
    free(items);
    if (inherited != NULL) FreeEnvironmentStringsW(inherited);
    return block;
}

static const struct { const char *name; unsigned bit; } option_names[] = {
    { "-arg0", OPT_ARG0 },         { "-breakaway", OPT_BREAKAWAY }, { "-channels", OPT_CHANNELS },
    { "-console", OPT_CONSOLE },   { "-cpu", OPT_CPU },             { "-desktop", OPT_DESKTOP },
    { "-dir", OPT_DIR },
    { "-env", OPT_ENV },           { "-inherit", OPT_INHERIT },     { "-mem", OPT_MEM },
    { "-onerr", OPT_ONERR },       { "-onexit", OPT_ONEXIT },       { "-onout", OPT_ONOUT },
    { "-stdin", OPT_STDIN },       { "-timeout", OPT_TIMEOUT },     { "-truncate", OPT_TRUNCATE },
    { "-wait", OPT_WAIT },         { "-window", OPT_WINDOW },       { "-winsize", OPT_WINSIZE }
};
enum { OPTION_COUNT = sizeof(option_names) / sizeof(option_names[0]) };

/* The option a word stands for, or 0 with an error that lists those allowed here. */
static unsigned option_of(Tcl_Interp *interp, const char *dom, Tcl_Obj *word, unsigned allowed) {
    const char *text = Tcl_GetString(word);
    for (int i = 0; i < OPTION_COUNT; i++) {
        if ((option_names[i].bit & allowed) && strcmp(text, option_names[i].name) == 0)
            return option_names[i].bit;
    }
    Tcl_Obj *message = Tcl_ObjPrintf("unknown option \"%s\": expected ", text);
    for (int i = 0; i < OPTION_COUNT; i++) {
        if (option_names[i].bit & allowed) Tcl_AppendStringsToObj(message, option_names[i].name, ", ", (char *)NULL);
    }
    Tcl_AppendToObj(message, "or -- before the command", -1);
    mt_error_obj(interp, dom, "usage", message);
    return 0;
}

/* The place of a value in a list of words, or -1 with an error that names them. */
static int word_of(Tcl_Interp *interp, const char *dom, const char *option, Tcl_Obj *value,
                   const char *const *words) {
    for (int i = 0; words[i] != NULL; i++) {
        if (strcmp(Tcl_GetString(value), words[i]) == 0) return i;
    }
    Tcl_Obj *message = Tcl_ObjPrintf("bad %s \"%s\": expected ", option, Tcl_GetString(value));
    for (int i = 0; words[i] != NULL; i++)
        Tcl_AppendStringsToObj(message, i == 0 ? "" : words[i + 1] == NULL ? " or " : ", ", words[i], (char *)NULL);
    return mt_error_obj(interp, dom, "badvalue", message) == TCL_ERROR ? -1 : 0;
}

/* A duration for which Windows can be asked to wait, in milliseconds; -1 with an error. */
static long long wait_duration(Tcl_Interp *interp, const char *dom, const char *option, Tcl_Obj *value) {
    long long ms = parse_duration_ms(Tcl_GetString(value));
    if (ms >= 0 && (unsigned long long)ms < WJ_INFINITE) return ms;
    mt_errorf(interp, dom, "badvalue", "bad %s \"%s\": expected a duration such as 500ms, 30s, 5m or 2h, "
              "of at most 4294967294ms", option, Tcl_GetString(value));
    return -1;
}

/* The size of a terminal as Tcl's own consoles give it: columns and rows. */
static int winsize_of(Tcl_Interp *interp, const char *dom, Tcl_Obj *value, COORD *size) {
    Tcl_Size n;
    Tcl_Obj **part;
    int columns, rows;
    if (Tcl_ListObjGetElements(NULL, value, &n, &part) != TCL_OK || n != 2 ||
        Tcl_GetIntFromObj(NULL, part[0], &columns) != TCL_OK || Tcl_GetIntFromObj(NULL, part[1], &rows) != TCL_OK ||
        columns < 1 || columns > SHRT_MAX || rows < 1 || rows > SHRT_MAX)
        return mt_errorf(interp, dom, "badvalue", "bad window size \"%s\": expected columns and rows, "
                         "two integers from 1 to 32767 such as {80 25}", Tcl_GetString(value));
    *size = (COORD){ .X = (SHORT)columns, .Y = (SHORT)rows };
    return TCL_OK;
}

static int parse_opts(Tcl_Interp *interp, const char *dom, int objc,
                      Tcl_Obj *const objv[], int i0, unsigned allowed, run_opts *o) {
    *o = (run_opts){ .timeout_ms = -1, .winsize = { .X = 80, .Y = 25 } };
    int i = i0;
    for (; i < objc; i++) {
        const char *name = Tcl_GetString(objv[i]);
        if (strcmp(name, "--") == 0) { i++; break; }
        if (name[0] != '-' || name[1] == '\0') break;
        unsigned option = option_of(interp, dom, objv[i], allowed);
        if (option == 0) return TCL_ERROR;
        if (option == OPT_CHANNELS) { o->channels = 1; continue; }
        if (option == OPT_INHERIT) { o->inherit = 1; continue; }
        if (++i >= objc) return mt_errorf(interp, dom, "usage", "option %s needs a value", name);
        Tcl_Obj *value = objv[i];
        const char *fault;
        switch (option) {
        /* Options that take a Tcl VALUE rather than text. -stdin follows the
         * byte rule (machteld.h): a byte array is written exactly, anything
         * else as UTF-8; child_launch converts it where the writer's copy is
         * made. Reading the string representation here re-encoded every high
         * byte, so `-stdin $bytes` was never binary-safe. The others stay
         * objects for later evaluation or conversion. */
        case OPT_STDIN: o->stdin_obj = value; break;
        case OPT_ENV:   o->env_obj = value; break;
        /* A value written out in the call, such as {apply {{line} {...}}}, is text
         * until it is taken as a list here. From then on every call has the same
         * words, and Tcl compiles the script in them once and not for each line. */
        case OPT_ONOUT: case OPT_ONERR: case OPT_ONEXIT: {
            Tcl_Size length;
            if (Tcl_ListObjLength(NULL, value, &length) != TCL_OK || length == 0)
                return mt_errorf(interp, dom, "badvalue", "bad %s \"%s\": expected a nonempty command prefix",
                                 name, Tcl_GetString(value));
            *(option == OPT_ONOUT ? &o->onout : option == OPT_ONERR ? &o->onerr : &o->onexit) = value;
            break;
        }
        case OPT_CONSOLE: case OPT_DESKTOP: case OPT_BREAKAWAY: case OPT_WAIT: case OPT_TRUNCATE: {
            static const struct { unsigned bit; const char *words[3]; size_t field; } choices[] = {
                { OPT_CONSOLE,   { "default", "none" }, offsetof(run_opts, no_console) },
                { OPT_DESKTOP,   { "default", "private" }, offsetof(run_opts, private_desktop) },
                { OPT_BREAKAWAY, { "deny", "allow" },   offsetof(run_opts, breakaway) },
                { OPT_WAIT,      { "tree", "root" },    offsetof(run_opts, root_only) },
                { OPT_TRUNCATE,  { "keep", "error" },   offsetof(run_opts, all_output) }
            };
            int which = 0;
            while (choices[which].bit != option) which++;
            int word = word_of(interp, dom, name, value, choices[which].words);
            if (word < 0) return TCL_ERROR;
            *(int *)((char *)o + choices[which].field) = word;
            break;
        }
        case OPT_WINDOW: {
            static const wj_window_mode modes[] = { WJ_WINDOW_DEFAULT, WJ_WINDOW_VISIBLE, WJ_WINDOW_HIDDEN,
                                                    WJ_WINDOW_VISIBLE };
            int word = word_of(interp, dom, name, value,
                               (const char *const[]){ "default", "visible", "hidden", "normal", NULL });
            if (word < 0) return TCL_ERROR;
            o->window = modes[word];
            break;
        }
        case OPT_TIMEOUT:
            o->timeout_ms = wait_duration(interp, dom, name, value);
            if (o->timeout_ms < 0) return TCL_ERROR;
            break;
        case OPT_MEM: {
            long long bytes = parse_bytes(Tcl_GetString(value));
            if (bytes < 0) return mt_errorf(interp, dom, "badvalue",
                                            "bad -mem \"%s\": expected a size such as 512K, 128M or 2G",
                                            Tcl_GetString(value));
            o->mem = (unsigned long long)bytes;
            break;
        }
        case OPT_CPU: {
            /* Counted in units of 100 ns, which makes the longest one shorter. */
            long long ms = parse_duration_ms(Tcl_GetString(value));
            if (ms < 0 || ms > LLONG_MAX / 10000) return mt_errorf(interp, dom, "badvalue",
                                            "bad -cpu \"%s\": expected a duration such as 500ms, 30s, 5m or 2h",
                                            Tcl_GetString(value));
            o->cpu_100ns = (unsigned long long)ms * 10000ULL;
            break;
        }
        case OPT_WINSIZE:
            if (winsize_of(interp, dom, value, &o->winsize) != TCL_OK) return TCL_ERROR;
            break;
        case OPT_DIR:
            fault = text_fault(value);
            if (fault != NULL) return mt_errorf(interp, dom, "badvalue", "the folder in -dir %s", fault);
            o->dir = Tcl_GetString(value);
            break;
        case OPT_ARG0:
            fault = text_fault(value);
            if (fault != NULL) return mt_errorf(interp, dom, "badvalue", "-arg0 %s", fault);
            /* Resolution uses the command name; -arg0 only changes argv[0]. */
            o->arg0 = Tcl_GetString(value);
            break;
        }
    }
    o->cmd_index = i;
    return TCL_OK;
}

/* What the four launchers need beyond their options: the program and its
 * arguments (the caller frees the array, not the words), and the environment of
 * -env in o->env_block (the caller frees it). NULL with the error set. */
static const char **launch_words(Tcl_Interp *interp, const char *dom, int objc, Tcl_Obj *const objv[],
                                 run_opts *o, const char *usage, int *count) {
    int n = objc - o->cmd_index;
    if (n <= 0) { mt_errorf(interp, dom, "usage", "usage: %s ?--? command ?arg ...?", usage); return NULL; }
    const char **words = (const char **)calloc((size_t)n, sizeof(char *));
    if (words == NULL) { mt_error(interp, dom, "oserror", "out of memory"); return NULL; }
    for (int i = 0; i < n; i++) {
        const char *fault = text_fault(objv[o->cmd_index + i]);
        if (fault != NULL) {
            free(words);
            mt_errorf(interp, dom, "badvalue", "word %d of the command %s", i + 1, fault);
            return NULL;
        }
        words[i] = Tcl_GetString(objv[o->cmd_index + i]);
    }
    if (o->env_obj != NULL && (o->env_block = build_env_block(interp, dom, o->env_obj)) == NULL) {
        free(words);
        return NULL;
    }
    *count = n;
    return words;
}

/* ---- launch / supervise / reap / dict / free (shared core) -------------- */

/* Apply -arg0 only after executable resolution. */
static const char **argv_with_arg0(run_opts *o, int cargc, const char **cargv,
                                   const char **err) {
    if (o->arg0 == NULL) return cargv;
    const char **a = (const char **)malloc(sizeof(*a) * (size_t)cargc);
    if (a == NULL) { *err = "out of memory"; return NULL; }
    a[0] = o->arg0;
    for (int i = 1; i < cargc; i++) a[i] = cargv[i];
    return a;
}

/* Ask for the next bytes of a captured stream. They land behind those there are,
 * and beyond the limit in the room that is never looked at. */
static void stream_read(stream_t *s) {
    if (s->pipe.h != NULL) pipe_read(&s->pipe, s->buf + s->len, PIPE_CHUNK);
}

static void stream_take(child_t *c, stream_t *s) {
    DWORD got = pipe_result(&s->pipe);
    AcquireSRWLockExclusive(&c->lock);
    s->len += got;
    if (s->len > CAPTURE_BYTES) {
        s->len = CAPTURE_BYTES;
        s->truncated = 1;
    }
    ReleaseSRWLockExclusive(&c->lock);
    stream_read(s);
}

/* Give the child the next part of its input, and after the last one the end. */
static void input_write(child_t *c) {
    size_t left = c->in.len - c->in.sent;
    if (c->in.pipe.h == NULL) return; /* the child stopped reading */
    if (left == 0) pipe_close(&c->in.pipe);
    else pipe_write(&c->in.pipe, c->in.buf + c->in.sent, left < PIPE_CHUNK ? (DWORD)left : PIPE_CHUNK);
}

/* Supervise one child: take its output, give it its input, keep its deadline,
 * and notice its end. A child has ended when its whole job is empty. The program
 * itself can exit first while something that it started works on.
 *
 * The thread sleeps until something happens. For the end of the tree it waits
 * for one process after the other, first the program and then whatever the job
 * still holds. It does not depend on a Tcl command observing the child, so a
 * deadline holds while the interpreter does something else. */
static DWORD WINAPI child_supervisor(LPVOID arg) {
    child_t *c = (child_t *)arg;
    stream_t *const streams[2] = { &c->out, &c->err };
    HANDLE member = (HANDLE)c->proc; /* whose end is waited for; NULL: one that we cannot open */
    int program_ended = 0;
    for (int k = 0; k < 2; k++) if (!streams[k]->by_line) stream_read(streams[k]);
    input_write(c);

    for (int ended = 0; !ended;) {
        HANDLE waits[4];
        DWORD n = 0, patience = member != NULL ? INFINITE : 10;
        if (member != NULL) waits[n++] = member;
        for (int k = 0; k < 2; k++) {
            if (!streams[k]->by_line && streams[k]->pipe.busy) waits[n++] = streams[k]->pipe.ov.hEvent;
        }
        if (c->in.pipe.busy) waits[n++] = c->in.pipe.ov.hEvent;
        if (c->deadline != 0) {
            ULONGLONG now = GetTickCount64(), left = c->deadline > now ? c->deadline - now : 0;
            if (left < patience) patience = (DWORD)left;
        }
        if (n == 0) Sleep(patience);
        else if (WaitForMultipleObjects(n, waits, FALSE, patience) == WAIT_FAILED) {
            /* Cannot happen with handles of our own. Do not leave a tree unwatched. */
            InterlockedExchange(&c->failed, 1);
            InterlockedExchange(&c->killed, 1);
            wj_job_terminate(c->job, 1);
            break;
        }

        /* Everything gets its turn each time round, so that a flood on one
         * stream holds up neither the other one nor the deadline. */
        for (int k = 0; k < 2; k++) {
            if (!streams[k]->by_line && pipe_ready(&streams[k]->pipe, 0)) stream_take(c, streams[k]);
        }
        if (pipe_ready(&c->in.pipe, 0)) {
            c->in.sent += pipe_result(&c->in.pipe);
            input_write(c);
        }
        if (member == NULL || WaitForSingleObject(member, 0) == WAIT_OBJECT_0) {
            if (!program_ended) {
                DWORD code = 0;
                if (!GetExitCodeProcess(member, &code)) InterlockedExchange(&c->failed, 1);
                c->exit_code = (long long)(unsigned long long)code;
                program_ended = 1;
                if (c->root_only) {
                    /* The program was in time. To end what it left behind takes as long
                     * as it takes. */
                    c->deadline = 0;
                    wj_job_terminate(c->job, 1);
                }
            } else if (member != NULL) {
                CloseHandle(member);
            }
            void *next = NULL;
            ended = wj_job_member(c->job, &next) == 0;
            member = (HANDLE)next;
        }
        if (!ended && c->deadline != 0 && GetTickCount64() >= c->deadline) {
            InterlockedExchange(&c->timeout, 1);
            InterlockedExchange(&c->killed, 1);
            c->deadline = 0;
            wj_job_terminate(c->job, 1);
        }
    }

    for (int k = 0; k < 2; k++) {
        if (streams[k]->by_line) continue;
        for (int i = 0; i < LAST_CHUNKS && pipe_ready(&streams[k]->pipe, LAST_WAIT); i++) stream_take(c, streams[k]);
        pipe_close(&streams[k]->pipe);
    }
    pipe_close(&c->in.pipe);
    SetEvent(c->doneEv);
    if (c->notification != NULL) {
        Tcl_ThreadQueueEvent(c->owner, &c->notification->header, TCL_QUEUE_TAIL);
        Tcl_ThreadAlert(c->owner);
    }
    return 0;
}

/* The job for one command, with its caps, and the list of jobs its processes are
 * born into. The root comes first, then the narrower per-command job: the
 * required nesting order. The root lets nothing leave, ever. So a child that may
 * let something leave is in its own job only, which ends with us just the same. */
static wj_job *command_job(proc_ctx *ctx, run_opts *o, void *list[2], int *count, const char **err) {
    wj_job *job = wj_job_new(err);
    if (job == NULL) return NULL;
    if (wj_job_set_limits(job, o->mem, o->cpu_100ns, err) != 0 ||
        (o->breakaway && wj_job_allow_breakaway(job, err) != 0)) {
        wj_job_free(job);
        return NULL;
    }
    *count = 0;
    if (!o->breakaway) list[(*count)++] = wj_job_handle(ctx->root);
    list[(*count)++] = wj_job_handle(job);
    return job;
}

/* A private copy of -stdin for the supervisor. The byte rule (machteld.h): a
 * byte array is written exactly, any other value as UTF-8. */
static int input_copy(child_t *c, Tcl_Obj *value) {
    Tcl_Size n = 0;
    Tcl_DString scratch;
    const unsigned char *bytes = Machteld_ValueBytes(value, &n, &scratch);
    c->in.buf = (char *)malloc((size_t)n + 1);
    if (c->in.buf != NULL) memcpy(c->in.buf, bytes, (size_t)n);
    c->in.len = (size_t)n;
    Tcl_DStringFree(&scratch);
    return c->in.buf != NULL;
}

/* Release a child of which nothing runs any more. */
static void child_discard(child_t *c) {
    pipe_close(&c->in.pipe);
    pipe_close(&c->out.pipe);
    pipe_close(&c->err.pipe);
    for (int k = 0; k < 3; k++) if (c->chan[k] != NULL) CloseHandle(c->chan[k]);
    if (c->doneEv != NULL) CloseHandle(c->doneEv);
    wj_proc_close(c->proc);
    wj_job_free(c->job);
    free(c->in.buf);
    free(c->out.buf);
    free(c->err.buf);
    free(c);
}

/* The number of the `scope` whose body runs now, 0 when none does. The Tcl part
 * keeps track of it (tcl/machteld.tcl); an interpreter without that has none. */
static Tcl_WideInt running_scope(Tcl_Interp *interp) {
    Tcl_WideInt number = 0;
    Tcl_InterpState state = Tcl_SaveInterpState(interp, TCL_OK);
    if (Tcl_EvalEx(interp, "::machteld::ScopeCurrent", -1, 0) != TCL_OK ||
        Tcl_GetWideIntFromObj(NULL, Tcl_GetObjResult(interp), &number) != TCL_OK) number = 0;
    (void)Tcl_RestoreInterpState(interp, state);
    return number;
}

/* Launch cargv born-in-job. On success returns the child, supervised and not yet
 * reaped; on failure returns NULL with the error in the interpreter: `notfound`
 * when there is no such program, `launch` for what comes after. `track`
 * registers it under a token; otherwise it is a transient run. A stream with a
 * callback (run -onout/-onerr) is left to the caller. */
static child_t *child_launch(Tcl_Interp *interp, const char *dom, proc_ctx *ctx, run_opts *o,
                             int cargc, const char **cargv, int track) {
    const char *reason = "out of memory", **err = &reason;
    unsigned long code = 0;
    char *exe = wj_find_program(cargv[0], o->dir, o->env_block);
    if (exe == NULL) { no_program(interp, dom, cargv[0]); return NULL; }

    HANDLE theirs[3] = { NULL, NULL, NULL }, nul = NULL; /* the child's ends: ours to close after the launch */
    wj_stdio io = { NULL, NULL, NULL };
    const char **argv = NULL;
    child_t *c = (child_t *)calloc(1, sizeof(*c));
    if (c == NULL) goto fail;
    InitializeSRWLock(&c->lock);
    c->root_only = o->root_only;
    c->channels = o->channels;
    c->window = o->window;

    /* INHERIT MODE: the child gets OUR stdio, so it writes to the terminal the
     * user is looking at -- colours, progress bars, a pager, Ctrl-C. Nothing is
     * captured and nothing is read, because there is no pipe in between.
     *
     * This needs no change in the launcher: `wj_launch` duplicates whichever
     * handles it is given into inheritable copies and restricts inheritance to
     * exactly those, so handing it the parent's console handles gives the child
     * the console with every supervision guarantee intact -- born into the root
     * and per-command jobs, tree-killable, capped, deadline enforced.
     *
     * A handle can legitimately be absent (a GUI process has no console), and a
     * NULL handle cannot be duplicated, so each stream falls back to NUL
     * independently rather than the whole launch failing. */
    if (o->inherit) {
        io = (wj_stdio){ GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                         GetStdHandle(STD_ERROR_HANDLE) };
    } else if (o->channels) {
        /* Tcl reads and writes these itself, and wants ordinary pipes. */
        if (!CreatePipe(&theirs[0], &c->chan[0], NULL, 0) || !CreatePipe(&c->chan[1], &theirs[1], NULL, 0) ||
            !CreatePipe(&c->chan[2], &theirs[2], NULL, 0)) {
            reason = "cannot create the pipes to the child";
            goto fail;
        }
    } else {
        stream_t *const streams[2] = { &c->out, &c->err };
        for (int k = 0; k < 2; k++) {
            streams[k]->by_line = (k == 0 ? o->onout : o->onerr) != NULL;
            streams[k]->buf = (char *)malloc((streams[k]->by_line ? 0 : CAPTURE_BYTES) + PIPE_CHUNK);
            if (streams[k]->buf == NULL) goto fail;
        }
        if (o->stdin_obj != NULL && !input_copy(c, o->stdin_obj)) goto fail;
        if (!pipe_open(&c->out.pipe, &theirs[1], 1) || !pipe_open(&c->err.pipe, &theirs[2], 1) ||
            (o->stdin_obj != NULL && !pipe_open(&c->in.pipe, &theirs[0], 0))) {
            reason = "cannot create the pipes to the child";
            goto fail;
        }
    }
    if (!o->inherit) io = (wj_stdio){ theirs[0], theirs[1], theirs[2] };
    void **const ends[3] = { &io.in, &io.out, &io.err };
    for (int k = 0; k < 3; k++) {
        if (*ends[k] != NULL && *ends[k] != INVALID_HANDLE_VALUE) continue;
        if (nul == NULL) {
            nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING, 0, NULL);
            if (nul == INVALID_HANDLE_VALUE) { nul = NULL; reason = "cannot open NUL"; goto fail; }
        }
        *ends[k] = nul;
    }

    c->doneEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (c->doneEv == NULL) goto fail;
    void *jobs[2];
    if (o->private_desktop && ctx->desktop == NULL && (ctx->desktop = wj_desktop_new(err)) == NULL) goto fail;
    c->desktop = o->private_desktop ? ctx->desktop : NULL;
    /* A console program away from the screen has no business with our console
     * either, unless it is to use our standard streams. */
    wj_start start = { .exe = exe, .argc = cargc, .dir = o->dir, .env = o->env_block, .jobs = jobs,
                       .io = &io, .window = o->window, .desktop = c->desktop,
                       .console = o->no_console ? WJ_CONSOLE_NONE
                                  : c->desktop != NULL && !o->inherit ? WJ_CONSOLE_OWN : WJ_CONSOLE_SHARED };
    c->job = command_job(ctx, o, jobs, &start.njobs, err);
    if (c->job == NULL) goto fail;
    argv = argv_with_arg0(o, cargc, cargv, err);
    if (argv == NULL) goto fail;
    start.argv = argv;
    if (wj_launch(&start, &c->pid, &c->proc, err, &code) != 0) goto fail;
    if (o->timeout_ms >= 0) c->deadline = GetTickCount64() + (ULONGLONG)o->timeout_ms;

    if (o->onexit != NULL) {
        c->owner = Tcl_GetCurrentThread();
        c->interp = ctx->interp;
        c->onexit = o->onexit;
        Tcl_IncrRefCount(c->onexit);
        c->notification = (completion_event *)Tcl_Alloc(sizeof(completion_event));
        c->notification->header.proc = child_completed;
        c->notification->child = c;
    }
    c->supervisor = CreateThread(NULL, 0, child_supervisor, c, 0, NULL);
    if (c->supervisor == NULL) {
        reason = "cannot start the thread that supervises the child";
        if (c->notification != NULL) Tcl_Free(c->notification);
        if (c->onexit != NULL) Tcl_DecrRefCount(c->onexit);
        wj_job_terminate(c->job, 1);
        goto fail;
    }
    /* No failure path follows: the supervisor uses c from here on. */
    if (track) {
        snprintf(c->token, sizeof c->token, "child#%lld", next_token());
        c->scope = running_scope(interp);
        c->next = ctx->children;
        ctx->children = c;
    }
    goto done;

fail:
    (void)launch_failed(interp, dom, exe, o->dir, reason, code);
    if (c != NULL) child_discard(c);
    c = NULL;
done:
    for (int k = 0; k < 3; k++) if (theirs[k] != NULL) CloseHandle(theirs[k]);
    if (nul != NULL) CloseHandle(nul);
    if (argv != cargv) free((void *)argv);
    free(exe);
    return c;
}

/* Hand a child's pipes to Tcl as channels, and record their NAMES.
 *
 * THE DOUBLE-CLOSE THIS AVOIDS: Tcl_MakeFileChannel takes ownership of the OS
 * handle, so closing the channel closes the handle. child_discard would
 * close it again -- on Windows a
 * double CloseHandle is not an error you catch, it is a process that stops. So
 * the handles are nulled here the moment Tcl owns them, and every later cleanup
 * path skips what it no longer holds.
 *
 * Registered in the interp so a script can `close` them itself. A close handler
 * invalidates each borrowed pointer: a subsequently reused channel name must
 * never authorize closing some other child's pipe. */
static void child_channel_closed(void *data) {
    *(Tcl_Channel *)data = NULL;
}

static void child_channel_track(child_t *c, int index, Tcl_Channel channel) {
    c->owned_channels[index] = channel;
    Tcl_CreateCloseHandler(channel, child_channel_closed, &c->owned_channels[index]);
}

static int child_channels(Tcl_Interp *interp, child_t *c) {
    Tcl_Channel ci = Tcl_MakeFileChannel((void *)c->chan[0], TCL_WRITABLE);
    if (ci == NULL) return -1;
    c->chan[0] = NULL;
    Tcl_RegisterChannel(interp, ci);
    child_channel_track(c, 0, ci);
    snprintf(c->chIn, sizeof c->chIn, "%s", Tcl_GetChannelName(ci));

    Tcl_Channel co = Tcl_MakeFileChannel((void *)c->chan[1], TCL_READABLE);
    if (co == NULL) { Tcl_UnregisterChannel(interp, ci); c->chIn[0] = '\0'; return -1; }
    c->chan[1] = NULL;
    Tcl_RegisterChannel(interp, co);
    child_channel_track(c, 1, co);
    snprintf(c->chOut, sizeof c->chOut, "%s", Tcl_GetChannelName(co));

    Tcl_Channel ce = Tcl_MakeFileChannel((void *)c->chan[2], TCL_READABLE);
    if (ce == NULL) {
        Tcl_UnregisterChannel(interp, ci);
        Tcl_UnregisterChannel(interp, co);
        c->chIn[0] = c->chOut[0] = '\0';
        return -1;
    }
    c->chan[2] = NULL;
    Tcl_RegisterChannel(interp, ce);
    child_channel_track(c, 2, ce);
    snprintf(c->chErr, sizeof c->chErr, "%s", Tcl_GetChannelName(ce));
    /* Tcl 9 folds byte-oriented encoding into `-translation binary`; its old
     * `-encoding binary` spelling is explicitly unsupported. Line buffering on
     * stdin preserves the worker protocol default; callers can change it. */
    if (Tcl_SetChannelOption(interp, ci, "-translation", "binary") != TCL_OK ||
        Tcl_SetChannelOption(interp, co, "-translation", "binary") != TCL_OK ||
        Tcl_SetChannelOption(interp, ce, "-translation", "binary") != TCL_OK ||
        Tcl_SetChannelOption(interp, ci, "-buffering", "line") != TCL_OK) {
        Tcl_UnregisterChannel(interp, ci);
        Tcl_UnregisterChannel(interp, co);
        Tcl_UnregisterChannel(interp, ce);
        c->chIn[0] = c->chOut[0] = c->chErr[0] = '\0';
        return -1;
    }
    return 0;
}

/* Close whatever the script has not already closed. */
static void child_channels_free(Tcl_Interp *interp, child_t *c) {
    if (!c->channels) return;
    const char *names[3] = { c->chIn, c->chOut, c->chErr };
    for (int k = 0; k < 3; k++) {
        if (names[k][0] == '\0' || c->owned_channels[k] == NULL) continue;
        Tcl_Channel ch = Tcl_GetChannel(interp, names[k], NULL);
        if (ch == c->owned_channels[k]) Tcl_UnregisterChannel(interp, ch);
    }
    c->chIn[0] = c->chOut[0] = c->chErr[0] = '\0';
}

/* Wait for the end of the whole tree, and for the supervisor, which then leaves
 * the child to us. 0: it has ended. 1: not yet. -1: the supervision failed; *err
 * says how, now and whenever it is asked again. */
static int child_reap(child_t *c, unsigned wait_ms, const char **err) {
    if (c->reaped) { *err = c->reap_error; return c->reap_error ? -1 : 0; }
    DWORD w = WaitForSingleObject(c->doneEv, wait_ms);
    if (w == WAIT_TIMEOUT) return 1;
    if (w != WAIT_OBJECT_0 || WaitForSingleObject(c->supervisor, INFINITE) != WAIT_OBJECT_0) {
        *err = "waiting for the child failed";
        return -1;
    }
    CloseHandle(c->supervisor);
    c->supervisor = NULL;
    wj_proc_close(c->proc);
    c->proc = NULL;
    c->reaped = 1;
    /* A child need not read its input to the end, or at all: that is no error. */
    if (c->failed) c->reap_error = "the supervision of the child failed";
    else if (c->out.pipe.error || c->err.pipe.error) c->reap_error = "reading the output of the child failed";
    else if (c->in.pipe.error && !c->killed) c->reap_error = "writing the input of the child failed";
    *err = c->reap_error;
    return c->reap_error ? -1 : 0;
}

/* The one result shape, shared by `run` and `child wait`. `alive` says the child
 * is STILL RUNNING -- only `child wait` can produce that, when the caller's own
 * -timeout bound expired without the child finishing. The shape does not fork
 * for it: same keys, `exit` empty because there is no exit code yet, and
 * `status running` so a caller can tell "not done" from "done, and here is how".
 * A forked shape would have been the cheaper change and the wrong one. */
static Tcl_Obj *child_dict_ex(Tcl_Interp *interp, child_t *c, int alive) {
    Tcl_Obj *d = Tcl_NewDictObj();
    Tcl_DictObjPut(interp, d, Tcl_NewStringObj("exit", -1),
                   alive ? Tcl_NewStringObj("", -1) : Tcl_NewWideIntObj((Tcl_WideInt)c->exit_code));
    const char *st = alive ? "running"
                   : c->timeout ? "timeout" : c->killed ? "killed" : (c->exit_code == 0 ? "ok" : "error");
    Tcl_DictObjPut(interp, d, Tcl_NewStringObj("status", -1), Tcl_NewStringObj(st, -1));
    Tcl_Obj *trunc = Tcl_NewListObj(0, NULL);
    const stream_t *const streams[2] = { &c->out, &c->err };
    for (int k = 0; k < 2; k++) {
        const char *name = k == 0 ? "out" : "err";
        /* While the child runs, the supervisor adds to these. */
        AcquireSRWLockShared(&c->lock);
        Tcl_Size kept = (Tcl_Size)streams[k]->len;
        int cut = streams[k]->truncated;
        ReleaseSRWLockShared(&c->lock);
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj(name, -1),
                       Tcl_NewByteArrayObj((const unsigned char *)(kept > 0 ? streams[k]->buf : ""), kept));
        if (cut) Tcl_ListObjAppendElement(interp, trunc, Tcl_NewStringObj(name, -1));
    }
    Tcl_DictObjPut(interp, d, Tcl_NewStringObj("pid", -1), Tcl_NewIntObj(c->pid));
    Tcl_DictObjPut(interp, d, Tcl_NewStringObj("truncated", -1), trunc);
    return d;
}

static Tcl_Obj *child_dict(Tcl_Interp *interp, child_t *c) {
    return child_dict_ex(interp, c, 0);
}

static int child_completed(Tcl_Event *event, int flags) {
    if (!(flags & TCL_FILE_EVENTS)) return 0;
    child_t *c = ((completion_event *)event)->child;
    Tcl_Interp *interp = c->interp;
    if (interp == NULL || Tcl_InterpDeleted(interp)) return 1;
    Tcl_Preserve(interp);
    Tcl_InterpState state = Tcl_SaveInterpState(interp, TCL_OK);
    const char *error = NULL;
    int rc = child_reap(c, 0, &error);
    Tcl_Obj *result = child_dict(interp, c);
    if (rc < 0) {
        Tcl_DictObjPut(interp, result, Tcl_NewStringObj("status", -1), Tcl_NewStringObj("oserror", -1));
        Tcl_DictObjPut(interp, result, Tcl_NewStringObj("message", -1), Tcl_NewStringObj(error, -1));
    }
    Tcl_Obj *command = Tcl_DuplicateObj(c->onexit);
    Tcl_IncrRefCount(command);
    Tcl_ListObjAppendElement(interp, command, Tcl_NewStringObj(c->token, -1));
    Tcl_ListObjAppendElement(interp, command, result);
    Tcl_DecrRefCount(c->onexit);
    c->onexit = NULL;
    /* The callback can close the child or delete the interpreter. */
    rc = Tcl_EvalObjEx(interp, command, TCL_EVAL_GLOBAL);
    Tcl_DecrRefCount(command);
    if (rc != TCL_OK && !Tcl_InterpDeleted(interp)) Tcl_BackgroundException(interp, rc);
    Tcl_RestoreInterpState(interp, state);
    Tcl_Release(interp);
    return 1;
}

static int match_child_event(Tcl_Event *event, void *data) {
    return event->proc == child_completed && ((completion_event *)event)->child == data;
}

static void child_free(child_t *c) {
    if (c == NULL) return;
    c->interp = NULL;
    /* Interpreter deletion/process exit may reach us before Tcl closes its
     * channels. Leave those channels with Tcl, but remove callbacks into c. */
    for (int k = 0; k < 3; k++) {
        if (c->owned_channels[k] != NULL) {
            Tcl_DeleteCloseHandler(c->owned_channels[k], child_channel_closed,
                                   &c->owned_channels[k]);
            c->owned_channels[k] = NULL;
        }
    }
    if (!c->reaped) {
        const char *ignored = NULL;
        wj_job_terminate(c->job, 1);
        (void)child_reap(c, 10000, &ignored);
        /* A process that Windows cannot end, one stuck in a driver perhaps, must
         * not keep us here for good. Its supervisor still uses c: leave both. */
        if (!c->reaped) return;
    }
    /* After the supervisor joins it can no longer queue a notification. */
    if (c->onexit != NULL) {
        Tcl_DeleteEvents(match_child_event, c);
        Tcl_DecrRefCount(c->onexit);
    }
    child_discard(c);
}
/* ---- live line streaming (run -onout / -onerr) ------------------------- *
 *
 * A stream with a callback is not for the supervisor: run reads it on the
 * interpreter's own thread and evaluates the callback per line -- so the Tcl
 * callback is called from the interp's thread, never a worker (no cross-thread
 * interp access). The thread sleeps until a pipe has something or the tree has
 * ended; a child writes as fast as its lines are consumed. */

typedef struct {
    stream_t *stream;
    Tcl_Obj  *callback; /* prefix; NULL: the supervisor captures this stream */
    char     *line;     /* a line whose end has not come yet */
    size_t    len, cap;
} pump_t;

/* Byte bound before UTF-8 decoding or callback allocation. LF is the record
 * separator; an optional CR still counts toward retained bytes. Keep this in
 * sync with run's explicit manifest limits and boundary regressions. */
#define RUN_LINE_BYTES (16u * 1024u * 1024u)

/* Evaluate `callback line` at global scope: the line is one appended argument,
 * without its newline or a carriage return before it. */
static int pump_emit(Tcl_Interp *interp, pump_t *p, const char *line, size_t len) {
    if (len > 0 && line[len - 1] == '\r') len--;
    Tcl_Obj *text;
    size_t plain = 0;
    while (plain < len && line[plain] > 0) plain++;
    if (plain == len) {
        text = Tcl_NewStringObj(line, (Tcl_Size)len); /* ASCII needs no decoding */
    } else {
        Tcl_DString decoded;
        Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
        int bad = Tcl_ExternalToUtfDStringEx(NULL, utf8, line, (Tcl_Size)len, TCL_ENCODING_PROFILE_STRICT,
                                             &decoded, NULL) != TCL_OK;
        Tcl_FreeEncoding(utf8);
        if (bad) {
            Tcl_DStringFree(&decoded);
            return mt_error(interp, "RUN", "badvalue",
                            "a line of output is not valid UTF-8; for bytes, use captured output or child start -channels");
        }
        text = Tcl_DStringToObj(&decoded);
    }
    Tcl_Obj *command = Tcl_DuplicateObj(p->callback);
    Tcl_IncrRefCount(command);
    int rc = Tcl_ListObjAppendElement(interp, command, text);
    if (rc == TCL_OK) rc = Tcl_EvalObjEx(interp, command, TCL_EVAL_GLOBAL);
    else Tcl_BounceRefCount(text);
    Tcl_DecrRefCount(command);
    return rc;
}

/* Keep the start of a line until its end arrives. */
static int pump_keep(Tcl_Interp *interp, pump_t *p, const char *data, size_t n) {
    if (n > RUN_LINE_BYTES - p->len) {
        return mt_error(interp, "RUN", "limit",
                        "a line of output exceeds 16777216 bytes; use child start -channels for other records than lines");
    }
    if (p->len + n > p->cap) {
        size_t cap = p->cap ? p->cap : PIPE_CHUNK;
        while (cap < p->len + n) cap *= 2;
        char *line = (char *)realloc(p->line, cap);
        if (line == NULL) return mt_error(interp, "RUN", "oserror", "out of memory for a line of output");
        p->line = line;
        p->cap = cap;
    }
    memcpy(p->line + p->len, data, n);
    p->len += n;
    return TCL_OK;
}

/* Hand on the lines that end in these bytes. Returns TCL_OK or a callback's code. */
static int pump_feed(Tcl_Interp *interp, pump_t *p, const char *data, size_t n) {
    int rc = TCL_OK;
    while (rc == TCL_OK && n > 0) {
        const char *newline = (const char *)memchr(data, '\n', n);
        size_t part = newline != NULL ? (size_t)(newline - data) : n;
        if (newline != NULL && p->len == 0) {
            rc = pump_emit(interp, p, data, part);
        } else {
            rc = pump_keep(interp, p, data, part);
            if (rc == TCL_OK && newline != NULL) {
                rc = pump_emit(interp, p, p->line, p->len);
                p->len = 0;
            }
        }
        part += newline != NULL;
        data += part;
        n -= part;
    }
    return rc;
}

/* Run the callbacks until the child's tree has ended and its output is used up.
 * Returns TCL_OK, or a callback's completion code after ending the tree. */
static int child_pump(Tcl_Interp *interp, child_t *c, run_opts *o) {
    pump_t pumps[2] = { { .stream = &c->out, .callback = o->onout }, { .stream = &c->err, .callback = o->onerr } };
    int rc = TCL_OK;
    for (int k = 0; k < 2; k++) {
        if (pumps[k].callback != NULL) pipe_read(&pumps[k].stream->pipe, pumps[k].stream->buf, PIPE_CHUNK);
    }
    for (int ended = 0; rc == TCL_OK && !ended;) {
        HANDLE waits[3];
        DWORD n = 0;
        for (int k = 0; k < 2; k++) {
            if (pumps[k].callback != NULL && pumps[k].stream->pipe.busy) waits[n++] = pumps[k].stream->pipe.ov.hEvent;
        }
        waits[n++] = c->doneEv;
        if (WaitForMultipleObjects(n, waits, FALSE, INFINITE) == WAIT_FAILED) {
            rc = mt_error(interp, "RUN", "oserror", "waiting for the output of the child failed");
            break;
        }
        /* One chunk of each stream in turn, so that a flood on one does not hold
         * up the other. */
        ended = WaitForSingleObject(c->doneEv, 0) == WAIT_OBJECT_0;
        for (int k = 0; k < 2; k++) {
            pump_t *p = &pumps[k];
            pipe_end *pipe = &p->stream->pipe;
            int chunks = p->callback == NULL ? 0 : ended ? LAST_CHUNKS : 1;
            while (rc == TCL_OK && chunks-- > 0 && pipe_ready(pipe, ended ? LAST_WAIT : 0)) {
                rc = pump_feed(interp, p, p->stream->buf, pipe_result(pipe));
                if (rc == TCL_OK && pipe->h != NULL) pipe_read(pipe, p->stream->buf, PIPE_CHUNK);
            }
        }
    }
    if (rc != TCL_OK) {
        InterlockedExchange(&c->killed, 1);
        wj_job_terminate(c->job, 1);
    }
    for (int k = 0; k < 2; k++) {
        /* A last line without a newline is a line too. */
        if (rc == TCL_OK && pumps[k].len > 0) rc = pump_emit(interp, &pumps[k], pumps[k].line, pumps[k].len);
        free(pumps[k].line);
        if (pumps[k].callback != NULL) pipe_close(&pumps[k].stream->pipe);
    }
    return rc;
}

/* ---- ::machteld::run --------------------------------------------------- */

static int RunCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    proc_ctx *ctx = (proc_ctx *)cd;
    run_opts o;
    unsigned allowed = OPT_TIMEOUT | OPT_MEM | OPT_CPU | OPT_DIR | OPT_ARG0 |
                       OPT_STDIN | OPT_ENV | OPT_ONOUT | OPT_ONERR | OPT_INHERIT | OPT_BREAKAWAY |
                       OPT_CONSOLE | OPT_WAIT | OPT_TRUNCATE | OPT_DESKTOP;
    if (parse_opts(interp, "RUN", objc, objv, 1, allowed, &o) != TCL_OK) return TCL_ERROR;
    /* Inherit and capture are exclusive, for the reason channels and capture
     * are: there is no pipe of ours to read, so a callback could never fire and
     * `out` would always be empty. Refused rather than silently doing nothing. */
    if (o.inherit && (o.onout != NULL || o.onerr != NULL)) {
        return mt_error(interp, "RUN", "usage",
                        "-inherit cannot be combined with -onout or -onerr: the child writes straight to our stdio");
    }
    if (o.inherit && o.stdin_obj != NULL) {
        return mt_error(interp, "RUN", "usage",
                        "-inherit cannot be combined with -stdin: the child reads our stdin");
    }
    int cargc = 0;
    const char **cargv = launch_words(interp, "RUN", objc, objv, &o, "run ?option value ...?", &cargc);
    if (cargv == NULL) return TCL_ERROR;

    child_t *c = child_launch(interp, "RUN", ctx, &o, cargc, cargv, 0);
    free(o.env_block);
    if (c == NULL) { free(cargv); return TCL_ERROR; }

    /* Streams with a callback are read here, line by line, until the tree has
     * ended. An error in a callback ends the tree first and is the result. */
    int rc = o.onout != NULL || o.onerr != NULL ? child_pump(interp, c, &o) : TCL_OK;
    const char *err = NULL;
    if (rc == TCL_OK && child_reap(c, WJ_INFINITE, &err) < 0) rc = mt_error(interp, "RUN", "oserror", err);
    if (rc == TCL_OK && o.all_output && (c->out.truncated || c->err.truncated)) {
        rc = mt_errorf(interp, "RUN", "limit", "%s of \"%s\" exceeds the %d bytes that run keeps; "
                       "take it line by line with %s, or with child start -channels",
                       c->out.truncated ? "standard output" : "standard error", cargv[0], CAPTURE_BYTES,
                       c->out.truncated ? "-onout" : "-onerr");
    }
    if (rc == TCL_OK) Tcl_SetObjResult(interp, child_dict(interp, c));
    child_free(c);
    free(cargv);
    return rc == TCL_OK ? TCL_OK : TCL_ERROR;
}
/* ---- ::machteld::child ------------------------------------------------- */

/* The name of a window class for Windows. It is in `wide`, which the caller frees. */
static int class_of(Tcl_Interp *interp, Tcl_Obj *value, Tcl_DString *wide, const wchar_t **name) {
    Tcl_Size len;
    const char *text = Tcl_GetStringFromObj(value, &len);
    Tcl_DStringInit(wide);
    *name = len <= 4 * 255 ? Tcl_UtfToWCharDString(text, len, wide) : NULL;
    size_t units = (size_t)Tcl_DStringLength(wide) / sizeof(wchar_t);
    if (*name != NULL && units > 0 && units <= 255 && wmemchr(*name, L'\0', units) == NULL) return TCL_OK;
    Tcl_DStringFree(wide);
    Tcl_DStringInit(wide);
    return mt_error(interp, "CHILD", "badvalue", "-class requires 1 to 255 UTF-16 units without NUL");
}

static unsigned char *png_number(unsigned char *out, unsigned long value) {
    for (int shift = 24; shift >= 0; shift -= 8) *out++ = (unsigned char)(value >> shift);
    return out;
}

static unsigned char *png_chunk(unsigned char *out, const char *kind, const unsigned char *data, Tcl_Size n) {
    unsigned char *body = png_number(out, (unsigned long)n);
    memcpy(body, kind, 4);
    if (n > 0) memcpy(body + 4, data, (size_t)n);
    return png_number(body + 4 + n, Tcl_ZlibCRC32(0, body, n + 4));
}

/* A picture as the bytes of a PNG file. */
static int png_result(Tcl_Interp *interp, const wj_picture *picture) {
    Tcl_Obj *rows = Tcl_NewByteArrayObj(picture->pixels, (Tcl_Size)picture->size);
    Tcl_IncrRefCount(rows);
    int rc = Tcl_ZlibDeflate(interp, TCL_ZLIB_FORMAT_ZLIB, rows, TCL_ZLIB_COMPRESS_DEFAULT, NULL);
    Tcl_DecrRefCount(rows);
    if (rc != TCL_OK) return mt_error(interp, "CHILD", "oserror", "cannot compress the picture");
    Tcl_Size n = 0;
    Tcl_Obj *packed = Tcl_GetObjResult(interp), *file = Tcl_NewObj();
    const unsigned char *data = Tcl_GetByteArrayFromObj(packed, &n);
    static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    unsigned char head[13], *out = Tcl_SetByteArrayLength(file, (Tcl_Size)sizeof(signature) + 3 * 12 + 13 + n);
    memcpy(out, signature, sizeof(signature));
    memcpy(png_number(png_number(head, (unsigned long)picture->width), (unsigned long)picture->height),
           (const unsigned char[]){ 8, 2, 0, 0, 0 }, 5); /* 8 bits each of red, green and blue */
    out = png_chunk(out + sizeof(signature), "IHDR", head, sizeof(head));
    (void)png_chunk(png_chunk(out, "IDAT", data, n), "IEND", NULL, 0);
    Tcl_SetObjResult(interp, file);
    return TCL_OK;
}

static int child_photo(Tcl_Interp *interp, child_t *c, int objc, Tcl_Obj *const objv[]) {
    const wchar_t *window_class = NULL;
    const char *title = NULL, *err = NULL;
    long long patience = 120000;
    int by_program = 0;
    Tcl_DString wide;
    Tcl_DStringInit(&wide);
    for (int i = 3; i < objc; i += 2) {
        const char *option = i + 1 < objc ? Tcl_GetString(objv[i]) : "";
        int rc = TCL_OK;
        if (strcmp(option, "-class") == 0) {
            Tcl_DStringFree(&wide);
            rc = class_of(interp, objv[i + 1], &wide, &window_class);
        } else if (strcmp(option, "-title") == 0) {
            title = Tcl_GetString(objv[i + 1]);
        } else if (strcmp(option, "-timeout") == 0) {
            patience = wait_duration(interp, "CHILD", option, objv[i + 1]);
            if (patience < 0) rc = TCL_ERROR;
        } else if (strcmp(option, "-source") == 0) {
            by_program = word_of(interp, "CHILD", option, objv[i + 1], (const char *const[]){ "screen", "program", NULL });
            if (by_program < 0) rc = TCL_ERROR;
        } else {
            rc = mt_error(interp, "CHILD", "usage", "child photo token ?-class name? ?-title pattern? "
                          "?-source screen|program? ?-timeout duration?");
        }
        if (rc != TCL_OK) { Tcl_DStringFree(&wide); return TCL_ERROR; }
    }
    wj_picture picture = {0};
    wj_photo result = c->reaped ? WJ_PHOTO_NO_WINDOW
                                : wj_photograph(c->job, c->desktop, window_class, title, by_program,
                                                (unsigned long)patience, &picture, &err);
    Tcl_DStringFree(&wide);
    char limit[32];
    snprintf(limit, sizeof(limit), patience % 1000 != 0 ? "%lld ms" : "%lld s", patience % 1000 != 0 ? patience : patience / 1000);
    int rc = TCL_ERROR;
    switch (result) {
    case WJ_PHOTO_NO_WINDOW:
        rc = mt_errorf(interp, "CHILD", "notfound", "\"%s\" shows no window%s", c->token,
                       window_class != NULL || title != NULL ? " of that class or title" : "");
        break;
    case WJ_PHOTO_HUNG:
        rc = mt_errorf(interp, "CHILD", "hung", "\"%s\" has not answered for %s: its window cannot be drawn", c->token, limit);
        break;
    case WJ_PHOTO_BUSY:
        rc = mt_errorf(interp, "CHILD", "timeout", "Windows has not drawn the window of \"%s\" within %s: its window manager is "
                       "held up, perhaps by a program with very many windows", c->token, limit);
        break;
    case WJ_PHOTO_FAILED:
        rc = mt_error(interp, "CHILD", "oserror", err);
        break;
    case WJ_PHOTO_DONE:
        rc = png_result(interp, &picture);
        free(picture.pixels);
        break;
    }
    return rc;
}

static int ChildCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    proc_ctx *ctx = (proc_ctx *)cd;
    static const char *const subs[] = { "start", "wait", "kill", "info", "list", "close", "present", "shutdown", "photo", NULL };
    enum { START, WAIT, KILL, INFO, LIST, CLOSE, PRESENT, SHUTDOWN, PHOTO };
    int idx;
    if (objc < 2) {
        return mt_error(interp, "CHILD", "usage", "child subcommand ?arg ...?");
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK)
        return mt_errorf(interp, "CHILD", "usage", "unknown subcommand \"%s\": expected start, wait, kill, info, list, close, present, shutdown or photo", Tcl_GetString(objv[1]));

    if (idx == START) {
        run_opts o;
        unsigned allowed = OPT_TIMEOUT | OPT_MEM | OPT_CPU | OPT_DIR | OPT_ARG0 |
                           OPT_STDIN | OPT_ENV | OPT_CHANNELS | OPT_CONSOLE | OPT_WINDOW | OPT_ONEXIT |
                           OPT_BREAKAWAY | OPT_DESKTOP;
        if (parse_opts(interp, "CHILD", objc, objv, 2, allowed, &o) != TCL_OK) return TCL_ERROR;
        if (o.channels && o.stdin_obj != NULL) {
            return mt_error(interp, "CHILD", "usage",
                            "-channels cannot be combined with -stdin: write to the stdin channel instead");
        }
        if (o.private_desktop && o.window == WJ_WINDOW_VISIBLE) {
            return mt_error(interp, "CHILD", "usage",
                            "-window visible cannot be combined with -desktop private: that desktop is on no screen");
        }
        int cargc = 0;
        const char **cargv = launch_words(interp, "CHILD", objc, objv, &o, "child start ?option value ...?", &cargc);
        if (cargv == NULL) return TCL_ERROR;
        child_t *c = child_launch(interp, "CHILD", ctx, &o, cargc, cargv, 1);
        free(o.env_block);
        free(cargv);
        if (c == NULL) return TCL_ERROR;
        if (o.channels && child_channels(interp, c) != 0) {
            Tcl_Obj *detail = Tcl_DuplicateObj(Tcl_GetObjResult(interp));
            Tcl_IncrRefCount(detail);
            registry_remove(ctx, c);
            child_free(c);
            Tcl_SetObjResult(interp, Tcl_ObjPrintf(
                "cannot configure child channels: %s", Tcl_GetString(detail)));
            Tcl_DecrRefCount(detail);
            Tcl_SetErrorCode(interp, "MACHTELD", "CHILD", "oserror", NULL);
            return TCL_ERROR;
        }
        Tcl_SetObjResult(interp, Tcl_NewStringObj(c->token, -1));
        return TCL_OK;
    }

    if (idx == LIST) {
        if (objc != 2) return mt_error(interp, "CHILD", "usage", "child list");
        Tcl_Obj *l = Tcl_NewListObj(0, NULL);
        for (child_t *c = ctx->children; c; c = c->next) {
            Tcl_ListObjAppendElement(interp, l, Tcl_NewStringObj(c->token, -1));
        }
        Tcl_SetObjResult(interp, l);
        return TCL_OK;
    }

    /* the rest take a token */
    if (objc < 3) return mt_error(interp, "CHILD", "usage", "child subcommand token ?arg ...?");
    const char *token = Tcl_GetString(objv[2]);
    child_t *c = registry_find(ctx, token);
    if (c == NULL) return mt_errorf(interp, "CHILD", "nohandle", "no child \"%s\" in this interpreter", token);

    switch (idx) {
    case WAIT: {
        const char *err = NULL;
        /* This timeout only bounds the wait; the autonomous start deadline is
         * enforced by the thread that supervises the child. */
        if (objc != 3 && objc != 5)
            return mt_error(interp, "CHILD", "usage", "child wait token ?-timeout duration?");
        unsigned wait_ms = WJ_INFINITE;
        if (objc == 5) {
            if (option_of(interp, "CHILD", objv[3], OPT_TIMEOUT) == 0) return TCL_ERROR;
            long long want = wait_duration(interp, "CHILD", "-timeout", objv[4]);
            if (want < 0) return TCL_ERROR;
            wait_ms = (unsigned)want;
        }
        int w = child_reap(c, wait_ms, &err);
        if (w == 1) {
            Tcl_SetObjResult(interp, child_dict_ex(interp, c, 1));
            return TCL_OK;
        }
        if (w < 0) return mt_error(interp, "CHILD", "oserror", err);
        Tcl_SetObjResult(interp, child_dict(interp, c));
        return TCL_OK;
    }
    case SHUTDOWN: {
        if (objc != 3) return mt_error(interp, "CHILD", "usage", "child shutdown token");
        Tcl_Channel input = NULL;
        if (!c->shutdown_requested && WaitForSingleObject(c->doneEv, 0) == WAIT_TIMEOUT) {
            if (wj_request_close(c->job, c->desktop, &c->shutdown_windows) < 0)
                return mt_error(interp, "CHILD", "oserror", "could not request child window closure");
            if (c->owned_channels[0] != NULL &&
                    Tcl_GetChannel(interp, c->chIn, NULL) == c->owned_channels[0]) {
                input = c->owned_channels[0];
                c->shutdown_stdin = 1;
            }
            c->shutdown_requested = c->shutdown_windows != 0 || c->shutdown_stdin;
        }
        Tcl_Obj *result = Tcl_NewDictObj();
        Tcl_IncrRefCount(result);
        Tcl_DictObjPut(interp, result, Tcl_NewStringObj("windows", -1), Tcl_NewWideIntObj(c->shutdown_windows));
        Tcl_DictObjPut(interp, result, Tcl_NewStringObj("stdin", -1), Tcl_NewBooleanObj(c->shutdown_stdin));
        /* Unregistering a channel can evaluate a Tcl transform that closes
         * this token. Keep the acknowledgement independent of c from here. */
        int rc = input == NULL ? TCL_OK : Tcl_UnregisterChannel(interp, input);
        if (rc == TCL_OK) Tcl_SetObjResult(interp, result);
        Tcl_DecrRefCount(result);
        return rc;
    }
    case PRESENT: {
        if (objc != 3 && (objc != 5 || strcmp(Tcl_GetString(objv[3]), "-class") != 0))
            return mt_error(interp, "CHILD", "usage", "child present token ?-class name?");
        if (c->window != WJ_WINDOW_VISIBLE)
            return mt_error(interp, "CHILD", "badvalue", "presentation requires child start -window visible or normal");
        Tcl_DString wide;
        Tcl_DStringInit(&wide);
        const wchar_t *filter = NULL;
        if (objc == 5 && class_of(interp, objv[4], &wide, &filter) != TCL_OK) return TCL_ERROR;
        wj_window_facts facts = {0};
        const char *err = NULL;
        int failed = !c->reaped && wj_present(c->job, filter, &c->presentation, &facts, &err) != 0;
        Tcl_DStringFree(&wide);
        if (failed) return mt_error(interp, "CHILD", "oserror", err);
        Tcl_Obj *d = Tcl_NewDictObj();
        int ready = facts.visible && !facts.iconic && !facts.cloaked && facts.on_screen;
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("status", -1), Tcl_NewStringObj(ready ? "ready" : "pending", -1));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("visible", -1), Tcl_NewBooleanObj(facts.visible));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("iconic", -1), Tcl_NewBooleanObj(facts.iconic));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("cloaked", -1), Tcl_NewBooleanObj(facts.cloaked));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("onScreen", -1), Tcl_NewBooleanObj(facts.on_screen));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("foreground", -1), Tcl_NewBooleanObj(facts.foreground));
        Tcl_SetObjResult(interp, d);
        return TCL_OK;
    }
    case PHOTO: return child_photo(interp, c, objc, objv);
    case KILL: {
        if (objc != 3 && objc != 4) return mt_error(interp, "CHILD", "usage", "child kill token ?exitCode?");
        unsigned code = 1;
        if (objc >= 4) {
            int v;
            if (Tcl_GetIntFromObj(interp, objv[3], &v) != TCL_OK)
                return mt_errorf(interp, "CHILD", "badvalue", "bad exit code \"%s\": expected an integer", Tcl_GetString(objv[3]));
            code = (unsigned)v;
        }
        /* What has ended by itself keeps its result. */
        unsigned active = 0;
        const char *ignored = NULL;
        if (!c->reaped && wj_job_active(c->job, &active, &ignored) == 0 && active > 0) {
            InterlockedExchange(&c->killed, 1);
            wj_job_terminate(c->job, code);
        }
        return TCL_OK;
    }
    case INFO: {
        if (objc != 3) return mt_error(interp, "CHILD", "usage", "child info token");
        Tcl_Obj *d = Tcl_NewDictObj();
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("token", -1), Tcl_NewStringObj(c->token, -1));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("pid", -1), Tcl_NewIntObj(c->pid));
        int running = WaitForSingleObject(c->doneEv, 0) == WAIT_TIMEOUT;
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("running", -1), Tcl_NewIntObj(running));
        if (c->reaped) {
            Tcl_DictObjPut(interp, d, Tcl_NewStringObj("exit", -1), Tcl_NewWideIntObj((Tcl_WideInt)c->exit_code));
        }
        /* Channel names are present only for children started with -channels. */
        if (c->channels) {
            Tcl_DictObjPut(interp, d, Tcl_NewStringObj("stdin", -1), Tcl_NewStringObj(c->chIn, -1));
            Tcl_DictObjPut(interp, d, Tcl_NewStringObj("stdout", -1), Tcl_NewStringObj(c->chOut, -1));
            Tcl_DictObjPut(interp, d, Tcl_NewStringObj("stderr", -1), Tcl_NewStringObj(c->chErr, -1));
        }
        Tcl_SetObjResult(interp, d);
        return TCL_OK;
    }
    case CLOSE:
        if (objc != 3) return mt_error(interp, "CHILD", "usage", "child close token");
        /* Tcl channel transforms can evaluate script while unregistering. A
         * reentrant close must not find and free this same child a second time. */
        registry_remove(ctx, c);
        /* Channels first: that flushes what the script has written, and the
         * child sees the end of its input. It gets no time to act on it. What
         * still runs is ended now; child shutdown and child wait are for a
         * program that is to finish by itself. */
        child_channels_free(interp, c);
        child_free(c);
        return TCL_OK;
    }
    return TCL_OK;
}

/* ---- ::machteld::wait -------------------------------------------------- */

static int WaitCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    proc_ctx *ctx = (proc_ctx *)cd;
    int any = 0;
    int i = 1;
    if (i < objc && strcmp(Tcl_GetString(objv[i]), "-any") == 0) { any = 1; i++; }
    else if (i < objc && Tcl_GetString(objv[i])[0] == '-')
        return mt_errorf(interp, "WAIT", "usage", "unknown option \"%s\": expected -any", Tcl_GetString(objv[i]));
    int n = objc - i;
    if (n <= 0) return mt_error(interp, "WAIT", "usage", "wait ?-any? token ...");
    if (n > MAXIMUM_WAIT_OBJECTS) return mt_errorf(interp, "WAIT", "usage", "%d tokens given: Windows waits for at most 64 at once", n);
    for (int k = 0; k < n; k++) {
        for (int j = 0; j < k; j++) {
            if (strcmp(Tcl_GetString(objv[i + k]), Tcl_GetString(objv[i + j])) == 0)
                return mt_errorf(interp, "WAIT", "usage", "\"%s\" is given twice", Tcl_GetString(objv[i + k]));
        }
    }

    Tcl_Obj *done = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(done);
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    waitable ws[MAXIMUM_WAIT_OBJECTS];
    for (;;) {
        Tcl_SetListObj(done, 0, NULL);
        int nh = 0;
        for (int k = 0; k < n; k++) {
            const char *tok = Tcl_GetString(objv[i + k]);
            waitable w;
            /* A token names a child or a watch; both are waitable, and `wait` is
             * the one multiplexer over all of them -- so a tool can block on
             * "either the build finished or a file changed" without polling. */
            child_t *c = registry_find(ctx, tok);
            if (c != NULL) {
                w.token = c->token;
                w.h     = c->doneEv;
                w.ready = WaitForSingleObject(c->doneEv, 0) == WAIT_OBJECT_0;
            } else if (!watch_waitable(ctx, tok, &w)) {
                Tcl_DecrRefCount(done);
                return mt_errorf(interp, "WAIT", "nohandle", "no child or watch \"%s\" in this interpreter", tok);
            }
            if (w.ready) {
                Tcl_ListObjAppendElement(interp, done, Tcl_NewStringObj(w.token, -1));
            } else {
                h[nh]  = w.h;
                ws[nh] = w;
                nh++;
            }
        }
        /* -any and some are already done, or nothing left to wait on. */
        Tcl_Size ndone = 0;
        Tcl_ListObjLength(NULL, done, &ndone);
        if (nh == 0 || (any && ndone > 0)) break;

        DWORD r = WaitForMultipleObjects((DWORD)nh, h, any ? FALSE : TRUE, INFINITE);
        if (r == WAIT_FAILED) {
            Tcl_DecrRefCount(done);
            return mt_error(interp, "WAIT", "oserror", "waiting for handles failed");
        }
        if (any) {
            if (r < WAIT_OBJECT_0 + (DWORD)nh) {
                Tcl_ListObjAppendElement(interp, done, Tcl_NewStringObj(ws[r - WAIT_OBJECT_0].token, -1));
            } else {
                Tcl_DecrRefCount(done);
                return mt_error(interp, "WAIT", "oserror", "unexpected wait result");
            }
        } else {
            if (r != WAIT_OBJECT_0) {
                Tcl_DecrRefCount(done);
                return mt_error(interp, "WAIT", "oserror", "unexpected wait result");
            }
            for (int k = 0; k < nh; k++) {
                Tcl_ListObjAppendElement(interp, done, Tcl_NewStringObj(ws[k].token, -1));
            }
        }
        break;
    }
    Tcl_SetObjResult(interp, done);
    Tcl_DecrRefCount(done);
    return TCL_OK;
}

/* ---- ::machteld::detach ------------------------------------------------ */

/* Launch a fire-and-forget daemon with NUL stdio, in no job of ours and on a
 * console of its own. When it could not outlive us, nothing is started. */
static int DetachCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)cd;
    run_opts o;
    unsigned allowed = OPT_DIR | OPT_ARG0 | OPT_ENV;
    if (parse_opts(interp, "DETACH", objc, objv, 1, allowed, &o) != TCL_OK) return TCL_ERROR;
    int cargc = 0;
    const char **cargv = launch_words(interp, "DETACH", objc, objv, &o, "detach ?option value ...?", &cargc);
    if (cargv == NULL) return TCL_ERROR;
    char       *exe = NULL;
    int         result = TCL_ERROR;
    const char *err = NULL;
    HANDLE      nul = NULL;
    void       *proch = NULL;
    int         pid = 0;
    unsigned long code = 0;

    exe = wj_find_program(cargv[0], o.dir, o.env_block);
    if (exe == NULL) { no_program(interp, "DETACH", cargv[0]); goto cleanup; }

    nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      NULL, OPEN_EXISTING, 0, NULL);
    if (nul == INVALID_HANDLE_VALUE) { nul = NULL; mt_error(interp, "DETACH", "oserror", "open NUL failed"); goto cleanup; }
    wj_stdio io = { nul, nul, nul };
    const int owns_argv = o.arg0 != NULL;
    const char **dargv = argv_with_arg0(&o, cargc, cargv, &err);
    if (dargv == NULL) { mt_error(interp, "DETACH", "oserror", err); goto cleanup; }
    const wj_start start = { .exe = exe, .argc = cargc, .argv = dargv, .dir = o.dir,
                             .env = o.env_block, .io = &io };
    int drc = wj_launch(&start, &pid, &proch, &err, &code);
    if (owns_argv) free((void *)dargv);
    if (drc != 0) {
        (void)launch_failed(interp, "DETACH", exe, o.dir, err, code);
        goto cleanup;
    }
    Tcl_SetObjResult(interp, Tcl_NewIntObj(pid));
    result = TCL_OK;

cleanup:
    if (proch) wj_proc_close(proch); /* stop supervising; the daemon runs on */
    if (nul) CloseHandle(nul);
    free(exe);
    free(o.env_block);
    free(cargv);
    return result;
}

/* ---- ::machteld::pty (ConPTY) ------------------------------------------ *
 *
 * A ConPTY-backed child: the OS gives it a real pseudo-console (so isatty() is
 * true and it line-edits / colours / prompts as it would in a terminal), while
 * machteld drives its keyboard (send) and reads its screen (read) over two
 * pipes. It is born into the root and its per-PTY job like every supervised
 * child, so it stays supervised. Output is the raw VT/ANSI byte stream.
 */

enum {
    PTY_IO_CHUNK = 8192,
    PTY_SEND_QUEUE_LIMIT = 8 * 1024 * 1024
};

typedef enum {
    PTY_OUTPUT_ERROR = -1,
    PTY_OUTPUT_EMPTY,
    PTY_OUTPUT_CAPTURED,
    PTY_OUTPUT_LIMIT
} pty_output_status_t;

typedef struct pty_output_s {
    struct pty_output_s *next;
    DWORD length;
    char bytes[PTY_IO_CHUNK];
} pty_output_t;

typedef struct pty_s {
    char    token[32];
    HPCON   hpc;
    COORD   winsize;
    wj_job *job;
    void   *proc;
    int     pid;
    HANDLE  inW;  /* parent writes the child's input (keyboard) here */
    HANDLE  outR; /* parent reads the child's output (screen) here */
    pty_output_t *queued_head; /* output drained while a send was blocked */
    pty_output_t *queued_tail;
    size_t queued_bytes;
    char   part[4];   /* the start of a character whose rest has not come yet */
    size_t part_len;
    struct pty_s *next;
} pty_t;

typedef struct {
    HANDLE write;
    char  *buf;
    size_t len;
    volatile LONG stop;
    DWORD  error;
} writer_t;

static DWORD WINAPI writer_thread(LPVOID arg) {
    writer_t *w = (writer_t *)arg;
    size_t off = 0;
    while (off < w->len) {
        if (InterlockedCompareExchange(&w->stop, 0, 0) != 0) {
            w->error = ERROR_OPERATION_ABORTED;
            break;
        }
        size_t left = w->len - off;
        DWORD want = left > (size_t)(64 * 1024) ? (64 * 1024) : (DWORD)left;
        DWORD wrote = 0;
        BOOL ok = WriteFile(w->write, w->buf + off, want, &wrote, NULL);
        if (!ok || wrote == 0) {
            w->error = ok ? ERROR_WRITE_FAULT : GetLastError();
            break;
        }
        off += wrote;
    }
    CloseHandle(w->write);
    w->write = NULL;
    return 0;
}

static pty_t *pty_find(proc_ctx *ctx, const char *token) {
    for (pty_t *p = ctx->ptys; p; p = p->next) {
        if (strcmp(p->token, token) == 0) return p;
    }
    return NULL;
}

static void pty_output_free(pty_t *p) {
    while (p->queued_head != NULL) {
        pty_output_t *chunk = p->queued_head;
        p->queued_head = chunk->next;
        free(chunk);
    }
    p->queued_tail = NULL;
    p->queued_bytes = 0;
}

/* Capture one available output chunk without losing stream order. Allocation
 * happens before ReadFile, so an allocation failure leaves the bytes in the OS
 * pipe. The Tcl thread is the only reader while a send is in progress. */
static pty_output_status_t pty_output_capture(pty_t *p, DWORD *error) {
    DWORD available = 0;
    if (!PeekNamedPipe(p->outR, NULL, 0, NULL, &available, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED ||
                e == ERROR_NO_DATA) {
            return PTY_OUTPUT_EMPTY;
        }
        *error = e;
        return PTY_OUTPUT_ERROR;
    }
    if (available == 0) return PTY_OUTPUT_EMPTY;

    if (p->queued_bytes >= (size_t)PTY_SEND_QUEUE_LIMIT)
        return PTY_OUTPUT_LIMIT;
    size_t room = (size_t)PTY_SEND_QUEUE_LIMIT - p->queued_bytes;
    DWORD want = available < PTY_IO_CHUNK ? available : PTY_IO_CHUNK;
    if ((size_t)want > room) want = (DWORD)room;
    if (p->queued_bytes > SIZE_MAX - (size_t)want) {
        *error = ERROR_ARITHMETIC_OVERFLOW;
        return PTY_OUTPUT_ERROR;
    }
    pty_output_t *chunk = (pty_output_t *)malloc(sizeof(*chunk));
    if (chunk == NULL) {
        *error = ERROR_NOT_ENOUGH_MEMORY;
        return PTY_OUTPUT_ERROR;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(p->outR, chunk->bytes, want, &got, NULL);
    if (!ok) {
        DWORD e = GetLastError();
        free(chunk);
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED ||
                e == ERROR_NO_DATA) {
            return PTY_OUTPUT_EMPTY;
        }
        *error = e;
        return PTY_OUTPUT_ERROR;
    }
    if (got == 0) {
        free(chunk);
        return PTY_OUTPUT_EMPTY;
    }
    chunk->next = NULL;
    chunk->length = got;
    if (p->queued_tail != NULL) {
        p->queued_tail->next = chunk;
    } else {
        p->queued_head = chunk;
    }
    p->queued_tail = chunk;
    p->queued_bytes += (size_t)got;
    return PTY_OUTPUT_CAPTURED;
}

/* Output as text. A terminal writes UTF-8, and a chunk of it can end within a
 * character: its first bytes are kept back until the rest comes. NULL when
 * there is nothing else. */
static Tcl_Obj *pty_text(pty_t *p, const char *bytes, size_t n) {
    char text[sizeof(p->part) + PTY_IO_CHUNK];
    size_t len = p->part_len + n, back = 0, keep = 0;
    memcpy(text, p->part, p->part_len);
    memcpy(text + p->part_len, bytes, n);
    while (back < 3 && back < len && ((unsigned char)text[len - 1 - back] & 0xC0) == 0x80) back++;
    if (back < len) {
        unsigned char lead = (unsigned char)text[len - 1 - back];
        size_t whole = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (whole > back + 1) keep = back + 1;
    }
    len -= keep;
    memcpy(p->part, text + len, keep);
    p->part_len = keep;
    if (len == 0) return NULL;
    Tcl_DString decoded;
    Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
    (void)Tcl_ExternalToUtfDStringEx(NULL, utf8, text, (Tcl_Size)len, TCL_ENCODING_PROFILE_REPLACE, &decoded, NULL);
    Tcl_FreeEncoding(utf8);
    return Tcl_DStringToObj(&decoded);
}

/* What a send has kept, one chunk at a time. */
static Tcl_Obj *pty_queued_text(pty_t *p) {
    pty_output_t *chunk = p->queued_head;
    p->queued_head = chunk->next;
    if (p->queued_head == NULL) p->queued_tail = NULL;
    p->queued_bytes -= (size_t)chunk->length;
    Tcl_Obj *text = pty_text(p, chunk->bytes, chunk->length);
    free(chunk);
    return text;
}
/* Drain a pipe to EOF, discarding -- run on a thread during ClosePseudoConsole. */
static DWORD WINAPI pty_drain_thread(LPVOID arg) {
    HANDLE h = (HANDLE)arg;
    char buf[4096];
    DWORD got;
    while (ReadFile(h, buf, sizeof buf, &got, NULL) && got > 0) { /* discard */ }
    return 0;
}

static int pty_free(proc_ctx *ctx, pty_t *p) {
    /* Drain concurrently while closing the pseudo-console so its final output
     * cannot block console-host teardown. */
    HANDLE drain = NULL;
    if (p->outR != NULL) {
        drain = CreateThread(NULL, 0, pty_drain_thread, p->outR, 0, NULL);
        if (drain == NULL) return -1;
    }
    pty_t **pp = &ctx->ptys;
    while (*pp) { if (*pp == p) { *pp = p->next; break; } pp = &(*pp)->next; }
    if (p->job) wj_job_terminate(p->job, 1);
    if (p->inW) { CloseHandle(p->inW); p->inW = NULL; }
    if (p->hpc) { ClosePseudoConsole(p->hpc); p->hpc = NULL; }
    if (drain) {
        DWORD wr = WaitForSingleObject(drain, 5000);
        if (wr != WAIT_OBJECT_0) {
            CancelSynchronousIo(drain);
            wr = WaitForSingleObject(drain, 5000);
        }
        if (wr != WAIT_OBJECT_0) {
            CloseHandle(drain);
            return -1; /* p remains allocated because the thread may still read its handle */
        }
        CloseHandle(drain);
    }
    if (p->outR) { CloseHandle(p->outR); p->outR = NULL; }
    if (p->proc) wj_proc_close(p->proc);
    if (p->job) wj_job_free(p->job);
    pty_output_free(p);
    free(p);
    return 0;
}

/* Errors as in child_launch. */
static pty_t *pty_spawn(Tcl_Interp *interp, proc_ctx *ctx, run_opts *o, int cargc, const char **cargv) {
    const char *reason = NULL, **err = &reason;
    unsigned long code = 0;
    char *exe = wj_find_program(cargv[0], o->dir, o->env_block);
    if (exe == NULL) { no_program(interp, "PTY", cargv[0]); return NULL; }
    const int owns_argv = o->arg0 != NULL;
    const char **pargv = argv_with_arg0(o, cargc, cargv, err);
    if (pargv == NULL) { free(exe); mt_error(interp, "PTY", "launch", reason); return NULL; }

    HANDLE   inR = NULL, inW = NULL, outR = NULL, outW = NULL;
    HPCON    hpc = NULL;
    wj_job  *job = NULL;
    pty_t   *result = NULL;
    void    *proc = NULL;
    int      pid = 0;

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa); sa.lpSecurityDescriptor = NULL; sa.bInheritHandle = FALSE;
    if (!CreatePipe(&inR, &inW, &sa, 0) || !CreatePipe(&outR, &outW, &sa, 0)) {
        *err = "CreatePipe failed"; goto done;
    }

    if (FAILED(CreatePseudoConsole(o->winsize, inR, outW, 0, &hpc))) {
        *err = "CreatePseudoConsole failed"; goto done;
    }
    /* the pseudoconsole owns its own refs to the child-side ends now */
    CloseHandle(inR);  inR = NULL;
    CloseHandle(outW); outW = NULL;

    wj_start start = { .exe = exe, .argc = cargc, .argv = pargv, .dir = o->dir, .env = o->env_block,
                       .pseudoconsole = hpc };
    void *jobs[2];
    job = command_job(ctx, o, jobs, &start.njobs, err);
    if (job == NULL) goto done;
    start.jobs = jobs;

    result = (pty_t *)calloc(1, sizeof(*result));
    if (result == NULL) { *err = "out of memory"; goto done; }
    if (wj_launch(&start, &pid, &proc, err, &code) != 0) goto done;

    result->hpc = hpc; result->job = job; result->proc = proc; result->winsize = o->winsize;
    result->pid = pid; result->inW = inW; result->outR = outR;
    snprintf(result->token, sizeof result->token, "pty#%lld", next_token());
    result->next = ctx->ptys; ctx->ptys = result;
    hpc = NULL; job = NULL; inW = NULL; outR = NULL; /* ownership moved to result */

done:
    if (owns_argv) free((void *)pargv);
    if (inR) CloseHandle(inR);
    if (outW) CloseHandle(outW);
    if (result == NULL) { /* failure: unwind what we made */
        if (proc && job) wj_job_terminate(job, 1);
        if (proc) wj_proc_close(proc);
        if (inW) CloseHandle(inW);
        if (outR) CloseHandle(outR);
        if (hpc) ClosePseudoConsole(hpc);
        if (job) wj_job_free(job);
    } else if (result->proc == NULL) {
        free(result);
        result = NULL;
        if (inW) CloseHandle(inW);
        if (outR) CloseHandle(outR);
        if (hpc) ClosePseudoConsole(hpc);
        if (job) wj_job_free(job);
    }
    if (result == NULL) (void)launch_failed(interp, "PTY", exe, o->dir, reason, code);
    free(exe);
    return result;
}

static int PtyCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    proc_ctx *ctx = (proc_ctx *)cd;
    static const char *const subs[] = { "spawn", "send", "read", "resize", "close", "list", "info", NULL };
    enum { SPAWN, SEND, READ, RESIZE, CLOSE, LIST, INFO };
    int idx;
    if (objc < 2) return mt_error(interp, "PTY", "usage", "pty subcommand ?arg ...?");
    if (Tcl_GetIndexFromObj(interp, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK)
        return mt_errorf(interp, "PTY", "usage", "unknown subcommand \"%s\": expected spawn, send, read, resize, close, list or info", Tcl_GetString(objv[1]));

    if (idx == SPAWN) {
        run_opts o;
        unsigned allowed = OPT_MEM | OPT_CPU | OPT_DIR | OPT_ARG0 | OPT_ENV | OPT_BREAKAWAY | OPT_WINSIZE;
        if (parse_opts(interp, "PTY", objc, objv, 2, allowed, &o) != TCL_OK) return TCL_ERROR;
        int cargc = 0;
        const char **cargv = launch_words(interp, "PTY", objc, objv, &o, "pty spawn ?option value ...?", &cargc);
        if (cargv == NULL) return TCL_ERROR;
        pty_t *p = pty_spawn(interp, ctx, &o, cargc, cargv);
        free(o.env_block);
        free(cargv);
        if (p == NULL) return TCL_ERROR;
        Tcl_SetObjResult(interp, Tcl_NewStringObj(p->token, -1));
        return TCL_OK;
    }
    if (idx == LIST) {
        if (objc != 2) return mt_error(interp, "PTY", "usage", "pty list");
        Tcl_Obj *l = Tcl_NewListObj(0, NULL);
        for (pty_t *p = ctx->ptys; p; p = p->next) {
            Tcl_ListObjAppendElement(interp, l, Tcl_NewStringObj(p->token, -1));
        }
        Tcl_SetObjResult(interp, l);
        return TCL_OK;
    }

    if (objc < 3) return mt_error(interp, "PTY", "usage", "pty subcommand token ?arg ...?");
    pty_t *p = pty_find(ctx, Tcl_GetString(objv[2]));
    if (p == NULL) return mt_errorf(interp, "PTY", "nohandle", "no pty \"%s\" in this interpreter", Tcl_GetString(objv[2]));

    switch (idx) {
    /* INFO LOOKS WITHOUT TAKING. `pty read` consumes the child's output, so a
     * monitor built on it would eat the very bytes the program is steering by.
     * Count both output retained during a send and bytes still waiting in the
     * pipe without consuming either source. */
    case INFO: {
        if (objc != 3) return mt_error(interp, "PTY", "usage", "pty info token");
        Tcl_Obj *d = Tcl_NewDictObj();
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("token", -1), Tcl_NewStringObj(p->token, -1));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("pid", -1), Tcl_NewIntObj(p->pid));
        const char *e = NULL;
        unsigned active = 0;
        if (wj_job_active(p->job, &active, &e) != 0)
            return mt_error(interp, "PTY", "oserror", e);
        int running = active > 0;
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("running", -1), Tcl_NewIntObj(running));
        /* The program itself can end before what it started. Its exit code may be
         * any number, also the one that stands for a running process. */
        DWORD code = 0;
        int ended = WaitForSingleObject(p->proc, 0) == WAIT_OBJECT_0 && GetExitCodeProcess(p->proc, &code);
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("exit", -1),
                       ended ? Tcl_NewWideIntObj((Tcl_WideInt)code) : Tcl_NewObj());
        Tcl_Obj *size[2] = { Tcl_NewIntObj(p->winsize.X), Tcl_NewIntObj(p->winsize.Y) };
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("winsize", -1), Tcl_NewListObj(2, size));
        DWORD avail = 0;
        if (!PeekNamedPipe(p->outR, NULL, 0, NULL, &avail, NULL)) avail = 0;
        unsigned long long total = (unsigned long long)p->queued_bytes +
                                   (unsigned long long)avail;
        Tcl_WideInt pending = total > (unsigned long long)LLONG_MAX
                                  ? (Tcl_WideInt)LLONG_MAX
                                  : (Tcl_WideInt)total;
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("pending", -1),
                       Tcl_NewWideIntObj(pending));
        Tcl_SetObjResult(interp, d);
        return TCL_OK;
    }
    case RESIZE: {
        COORD size;
        if (objc != 4) return mt_error(interp, "PTY", "usage", "pty resize token {columns rows}");
        if (winsize_of(interp, "PTY", objv[3], &size) != TCL_OK) return TCL_ERROR;
        HRESULT hr = ResizePseudoConsole(p->hpc, size);
        if (FAILED(hr)) return mt_errorf(interp, "PTY", "oserror", "cannot resize \"%s\": Windows error 0x%08lx",
                                         p->token, (unsigned long)hr);
        p->winsize = size;
        return TCL_OK;
    }
    case SEND: {
        if (objc != 4) return mt_error(interp, "PTY", "usage", "pty send token bytes");
        Tcl_Size len;
        const char *s = Tcl_GetStringFromObj(objv[3], &len);
        if (len == 0) return TCL_OK;

        HANDLE write = NULL;
        if (!DuplicateHandle(GetCurrentProcess(), p->inW, GetCurrentProcess(),
                             &write, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            return mt_error(interp, "PTY", "oserror",
                            "duplicate pty input handle failed");
        }
        writer_t state = {0};
        state.write = write;
        state.buf = (char *)s;
        state.len = (size_t)len;
        HANDLE thread = CreateThread(NULL, 0, writer_thread, &state, 0, NULL);
        if (thread == NULL) {
            CloseHandle(write);
            return mt_error(interp, "PTY", "oserror",
                            "start pty input writer failed");
        }

        DWORD send_error = ERROR_SUCCESS;
        int send_limit = 0;
        for (;;) {
            DWORD status = WaitForSingleObject(thread, 0);
            if (status == WAIT_OBJECT_0) break;
            if (status == WAIT_FAILED) {
                send_error = GetLastError();
                break;
            }
            pty_output_status_t captured = pty_output_capture(p, &send_error);
            if (captured == PTY_OUTPUT_ERROR) break;
            if (captured == PTY_OUTPUT_LIMIT) {
                status = WaitForSingleObject(thread, 0);
                if (status == WAIT_OBJECT_0) break;
                if (status == WAIT_FAILED) {
                    send_error = GetLastError();
                } else {
                    send_limit = 1;
                }
                break;
            }
            if (captured == PTY_OUTPUT_EMPTY) {
                status = WaitForSingleObject(thread, 10);
                if (status == WAIT_OBJECT_0) break;
                if (status == WAIT_FAILED) {
                    send_error = GetLastError();
                    break;
                }
            }
        }
        if (send_error != ERROR_SUCCESS || send_limit) {
            InterlockedExchange(&state.stop, 1);
            /* Cancellation can land in the narrow gap between the writer's
             * stop check and its next WriteFile. Retry after bounded waits so
             * that call is cancelled too, and never return while the thread
             * can still access this stack frame or Tcl's string bytes. */
            DWORD status;
            for (;;) {
                (void)CancelSynchronousIo(thread);
                status = WaitForSingleObject(thread, 50);
                if (status == WAIT_OBJECT_0) break;
                if (status == WAIT_FAILED) {
                    DWORD exit_code = STILL_ACTIVE;
                    if (GetExitCodeThread(thread, &exit_code) &&
                            exit_code != STILL_ACTIVE) {
                        break;
                    }
                    Sleep(50);
                }
            }
        }
        CloseHandle(thread);
        if (send_limit)
            return mt_error(interp, "PTY", "limit",
                            "retained pty output reached the 8 MiB send limit");
        if (send_error != ERROR_SUCCESS)
            return mt_error(interp, "PTY", "oserror",
                            "capture output during pty write failed");
        if (state.error != ERROR_SUCCESS)
            return mt_error(interp, "PTY", "oserror", "write to pty failed");
        return TCL_OK;
    }
    case READ: {
        if (objc != 3 && objc != 5)
            return mt_error(interp, "PTY", "usage", "pty read token ?-timeout duration?");
        DWORD timeout_ms = 0;
        if (objc == 5) {
            if (option_of(interp, "PTY", objv[3], OPT_TIMEOUT) == 0) return TCL_ERROR;
            long long t = wait_duration(interp, "PTY", "-timeout", objv[4]);
            if (t < 0) return TCL_ERROR;
            timeout_ms = (DWORD)t;
        }
        Tcl_Obj *text = NULL;
        while (text == NULL && p->queued_head != NULL) text = pty_queued_text(p);
        ULONGLONG deadline = GetTickCount64() + timeout_ms;
        while (text == NULL) {
            char buf[PTY_IO_CHUNK];
            DWORD avail = 0, got = 0;
            if (!PeekNamedPipe(p->outR, NULL, 0, NULL, &avail, NULL)) break; /* output ended */
            if (avail > 0) {
                if (!ReadFile(p->outR, buf, avail < sizeof(buf) ? avail : (DWORD)sizeof(buf), &got, NULL)) break;
                text = pty_text(p, buf, got);
            } else {
                if (GetTickCount64() >= deadline) break;
                Sleep(10);
            }
        }
        Tcl_SetObjResult(interp, text != NULL ? text : Tcl_NewObj());
        return TCL_OK;
    }
    case CLOSE:
        if (objc != 3) return mt_error(interp, "PTY", "usage", "pty close token");
        if (pty_free(ctx, p) != 0)
            return mt_error(interp, "PTY", "oserror", "pty teardown failed");
        return TCL_OK;
    }
    return TCL_OK;
}

/* ---- ::machteld::watch (ReadDirectoryChangesW) -------------------------- *
 * A worker owns overlapped directory I/O and queues plain UTF-8 records. Tcl
 * objects are created only on the interpreter thread. */

typedef struct {
    int   action;   /* FILE_ACTION_* */
    char *path;     /* UTF-8, relative to the watched directory */
} wevent;

/* Between two reads Windows collects changes in a buffer as large as the one it
 * is given, and throws everything away when that is full. A local disk takes a
 * large one, which holds some ten thousand changes. A file server takes no
 * more than 64 KiB. What is read out is queued here until Tcl asks for it: by
 * size, so that a busy tree cannot use up the memory. */
enum {
    WATCH_BUFFER_LOCAL = 1024 * 1024,
    WATCH_BUFFER_REMOTE = 64 * 1024,
    WATCH_QUEUE_BYTES = 32 * 1024 * 1024
};

typedef struct watch_s {
    char    token[32];
    HANDLE  dir;        /* the directory, opened FILE_LIST_DIRECTORY */
    HANDLE  thread;
    HANDLE  stopEv;     /* manual-reset: tells the reader thread to leave */
    HANDLE  dataEv;     /* manual-reset: events are queued (what `wait` blocks on) */
    HANDLE  readyEv;    /* manual-reset: the first read is ISSUED, so nothing is missed */
    int     armed;      /* did that first read actually take? */
    int     failed;
    DWORD   error;
    CRITICAL_SECTION lock;
    wevent *ev;
    size_t  n, cap;
    size_t  bytes;      /* what the queue takes, roughly */
    int     renaming;   /* old names in the queue whose new ones have not come yet */
    int     dropped;    /* how often changes were lost: a full queue or buffer, or a name that is no text */
    int     recursive;
    char   *dir_path;   /* for diagnostics */
    struct watch_s *next;
} watch_t;

static watch_t *watch_find(proc_ctx *ctx, const char *token) {
    for (watch_t *w = ctx->watches; w; w = w->next) {
        if (strcmp(w->token, token) == 0) return w;
    }
    return NULL;
}

/* Queue one event; takes over `path`. Caller holds the lock. Over the limit we
 * count rather than grow: a caller that fell behind is told so rather than
 * quietly given less. */
static void watch_push(watch_t *w, int action, char *path) {
    size_t cost = sizeof(wevent) + strlen(path) + 32;
    if (w->n == w->cap && w->bytes + cost <= WATCH_QUEUE_BYTES) {
        size_t cap = w->cap ? w->cap * 2 : 64;
        wevent *ev = (wevent *)realloc(w->ev, cap * sizeof(*ev));
        if (ev != NULL) { w->ev = ev; w->cap = cap; }
    }
    if (w->n == w->cap || w->bytes + cost > WATCH_QUEUE_BYTES) {
        w->dropped++;
        free(path);
        return;
    }
    w->ev[w->n++] = (wevent){ .action = action, .path = path };
    w->bytes += cost;
    if (action == FILE_ACTION_RENAMED_OLD_NAME) w->renaming++;
    if (action == FILE_ACTION_RENAMED_NEW_NAME && w->renaming > 0) w->renaming--;
}

/* Queue the changes in a buffer that Windows filled. Returns 0 when they make
 * no sense. Caller holds the lock. */
static int watch_records(watch_t *w, const char *buf, size_t size) {
    const size_t header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
    for (size_t off = 0; off + header <= size;) {
        const FILE_NOTIFY_INFORMATION *fni = (const FILE_NOTIFY_INFORMATION *)(const void *)(buf + off);
        if ((fni->FileNameLength & 1u) != 0 || (size_t)fni->FileNameLength > size - off - header) return 0;
        int length = (int)(fni->FileNameLength / sizeof(WCHAR));
        /* Strict conversion (wintext.h): a name that cannot be
         * represented is counted as dropped, never renamed to
         * U+FFFD or silently skipped. */
        char *path = length > 0 ? mt_wide_to_utf8(fni->FileName, length) : NULL;
        if (path != NULL) {
            for (char *c = path; *c; c++) { if (*c == '\\') *c = '/'; }
            watch_push(w, (int)fni->Action, path);
        } else if (length > 0) {
            w->dropped++;
        }
        if (fni->NextEntryOffset == 0) break;
        if ((size_t)fni->NextEntryOffset < header || (size_t)fni->NextEntryOffset > size - off) return 0;
        off += fni->NextEntryOffset;
    }
    return 1;
}

static DWORD WINAPI watch_thread(LPVOID arg) {
    watch_t *w = (watch_t *)arg;
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                         FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE |
                         FILE_NOTIFY_CHANGE_CREATION;
    FILE_REMOTE_PROTOCOL_INFO remote;
    const DWORD size = GetFileInformationByHandleEx(w->dir, FileRemoteProtocolInfo, &remote, sizeof(remote))
                           ? WATCH_BUFFER_REMOTE : WATCH_BUFFER_LOCAL;
    /* Two buffers, so that the next read is under way before the last one is
     * looked at. malloc aligns them as the records need. */
    char *buf[2] = { (char *)malloc(size), (char *)malloc(size) };
    OVERLAPPED ov = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };
    HANDLE waits[2] = { ov.hEvent, w->stopEv };
    DWORD error = ERROR_SUCCESS;
    int turn = 0;
    if (buf[0] == NULL || buf[1] == NULL || ov.hEvent == NULL) error = ERROR_NOT_ENOUGH_MEMORY;
    else if (!ReadDirectoryChangesW(w->dir, buf[0], size, w->recursive, filter, NULL, &ov, NULL)) error = GetLastError();
    /* `watch start` blocks until this point. Returning as soon as the
     * THREAD exists is not enough: until the first read is actually
     * issued the OS is not recording anything, so a change made
     * immediately after start would be missed -- silently, which is the
     * worst way to miss it. Signal armed-or-failed either way, so a
     * failure surfaces at start instead of as permanent silence. */
    w->armed = error == ERROR_SUCCESS;
    w->error = error;
    SetEvent(w->readyEv);

    while (error == ERROR_SUCCESS) {
        DWORD got = 0;
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
            /* Stop requested: withdraw the read and reap it before leaving, so
             * the buffer is not written after this thread frees it. */
            CancelIoEx(w->dir, &ov);
            GetOverlappedResult(w->dir, &ov, &got, TRUE);
            break;
        }
        if (!GetOverlappedResult(w->dir, &ov, &got, FALSE)) error = GetLastError();
        /* Windows could not keep up, and says so in one of two ways. The watch
         * itself goes on. */
        int lost = (error == ERROR_SUCCESS && got == 0) || error == ERROR_NOTIFY_ENUM_DIR;
        if (lost) { error = ERROR_SUCCESS; got = 0; }
        const char *filled = buf[turn];
        turn = !turn;
        ResetEvent(ov.hEvent);
        if (error == ERROR_SUCCESS &&
            !ReadDirectoryChangesW(w->dir, buf[turn], size, w->recursive, filter, NULL, &ov, NULL)) error = GetLastError();

        EnterCriticalSection(&w->lock);
        if (lost) w->dropped++;
        if (got > 0 && !watch_records(w, filled, got) && error == ERROR_SUCCESS) {
            error = ERROR_INVALID_DATA;
            CancelIoEx(w->dir, &ov);
            GetOverlappedResult(w->dir, &ov, &got, TRUE);
        }
        if (w->n > 0 || w->dropped > 0) SetEvent(w->dataEv);
        LeaveCriticalSection(&w->lock);
    }
    if (error != ERROR_SUCCESS) {
        EnterCriticalSection(&w->lock);
        w->failed = 1;
        w->error = error;
        LeaveCriticalSection(&w->lock);
        SetEvent(w->dataEv);
    }
    if (ov.hEvent != NULL) CloseHandle(ov.hEvent);
    free(buf[0]);
    free(buf[1]);
    return 0;
}

static int watch_free(proc_ctx *ctx, watch_t *w) {
    watch_t **pp = &ctx->watches;
    while (*pp) { if (*pp == w) { *pp = w->next; break; } pp = &(*pp)->next; }
    if (w->stopEv) SetEvent(w->stopEv);
    if (w->thread) {
        DWORD r = WaitForSingleObject(w->thread, 5000);
        if (r == WAIT_TIMEOUT) {
            CancelIoEx(w->dir, NULL);
            if (w->dir && w->dir != INVALID_HANDLE_VALUE) {
                CloseHandle(w->dir);
                w->dir = NULL;
            }
            r = WaitForSingleObject(w->thread, 5000);
        }
        if (r != WAIT_OBJECT_0) {
            /* The thread still owns this structure. Leak it rather than freeing
             * memory it may access; the close command reports the failure. */
            return -1;
        }
        CloseHandle(w->thread);
    }
    if (w->dir && w->dir != INVALID_HANDLE_VALUE) CloseHandle(w->dir);
    if (w->stopEv) CloseHandle(w->stopEv);
    if (w->dataEv) CloseHandle(w->dataEv);
    if (w->readyEv) CloseHandle(w->readyEv);
    DeleteCriticalSection(&w->lock);
    for (size_t i = 0; i < w->n; i++) free(w->ev[i].path);
    free(w->ev);
    free(w->dir_path);
    free(w);
    return 0;
}

/* The `wait` seam: a watch is ready when it has something queued. */
static int watch_waitable(proc_ctx *ctx, const char *token, waitable *out) {
    watch_t *w = watch_find(ctx, token);
    if (w == NULL) return 0;
    EnterCriticalSection(&w->lock);
    int ready = (w->n > 0 || w->dropped > 0 || w->failed);
    LeaveCriticalSection(&w->lock);
    out->token = w->token;
    out->h     = w->dataEv;
    out->ready = ready;
    return 1;
}

static const char *watch_action_name(int action) {
    switch (action) {
        case FILE_ACTION_ADDED:            return "added";
        case FILE_ACTION_REMOVED:          return "removed";
        case FILE_ACTION_MODIFIED:         return "modified";
        case FILE_ACTION_RENAMED_OLD_NAME: return "renamed-old";
        case FILE_ACTION_RENAMED_NEW_NAME: return "renamed-new";
    }
    return "unknown";
}

static Tcl_Obj *watch_event_obj(const char *path, const char *action, const char *from) {
    Tcl_Obj *d = Tcl_NewDictObj();
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("path", -1), Tcl_NewStringObj(path, -1));
    Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("action", -1), Tcl_NewStringObj(action, -1));
    if (from != NULL) {
        Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("from", -1), Tcl_NewStringObj(from, -1));
    }
    return d;
}

/* What a batch of events says about one path. */
typedef struct {
    const char *name;
    int before;     /* it was there when the batch began */
    int present;    /* it is there at the end */
    size_t source;  /* the path that was renamed to it last, or NO_PATH */
    int moved;      /* another path's row says where it went */
} wpath;
#define NO_PATH ((size_t)-1)

/* An old name whose new one has not come yet. */
typedef struct {
    const char *name;
    size_t origin;  /* what has it: this path itself, or the one that was renamed to it */
} whalf;

static size_t folder_length(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash != NULL ? (size_t)(slash - path) : 0;
}

/* What is renamed to `name`, or NO_PATH. Windows tells a rename as two changes, the
 * old name and then the new one, both in one folder. It never mixes two renames in
 * one folder, but it does mix those in different ones. So the old name is the last
 * one in the same folder. The two can also write their folder differently, by its
 * long and by its short (8.3) name; then it has to be the only one that is left. */
static size_t watch_origin(whalf *halves, size_t *count, const char *name) {
    size_t length = folder_length(name), i = *count;
    while (i > 0 && (folder_length(halves[i - 1].name) != length || memcmp(halves[i - 1].name, name, length) != 0)) i--;
    if (i == 0 && *count == 1 && (memchr(name, '~', length) != NULL ||
                                  memchr(halves[0].name, '~', folder_length(halves[0].name)) != NULL)) i = 1;
    if (i == 0) return NO_PATH;
    size_t origin = halves[i - 1].origin;
    memmove(halves + i - 1, halves + i, (*count - i) * sizeof(*halves));
    --*count;
    return origin;
}

/* Add one row per path, in the order in which the paths first occur: what
 * became of it, whatever happened in between. A file that is deleted and made
 * again, as many programs save, is there: `modified`. */
static void watch_summary(Tcl_Obj *out, const wevent *ev, size_t n) {
    Tcl_HashTable index;
    wpath *paths = (wpath *)Tcl_Alloc((n + 1) * sizeof(*paths));
    size_t count = 0, old_names = 0, half_count = 0;
    for (size_t i = 0; i < n; i++) old_names += ev[i].action == FILE_ACTION_RENAMED_OLD_NAME;
    whalf *halves = (whalf *)Tcl_Alloc((old_names + 1) * sizeof(*halves));
    Tcl_InitHashTable(&index, TCL_STRING_KEYS);
    for (size_t i = 0; i < n; i++) {
        int fresh, action = ev[i].action;
        Tcl_HashEntry *entry = Tcl_CreateHashEntry(&index, ev[i].path, &fresh);
        if (fresh) {
            paths[count] = (wpath){ .name = ev[i].path, .source = NO_PATH,
                                    .before = action != FILE_ACTION_ADDED && action != FILE_ACTION_RENAMED_NEW_NAME };
            Tcl_SetHashValue(entry, (void *)count++);
        }
        size_t at = (size_t)Tcl_GetHashValue(entry);
        wpath *p = &paths[at];
        size_t origin = p->source != NO_PATH ? p->source : at; /* of what has this name just now */
        p->present = action != FILE_ACTION_REMOVED && action != FILE_ACTION_RENAMED_OLD_NAME;
        if (action != FILE_ACTION_MODIFIED) p->source = NO_PATH;
        if (action == FILE_ACTION_RENAMED_OLD_NAME) halves[half_count++] = (whalf){ .name = ev[i].path, .origin = origin };
        if (action == FILE_ACTION_RENAMED_NEW_NAME) p->source = watch_origin(halves, &half_count, ev[i].path);
    }
    Tcl_DeleteHashTable(&index);
    Tcl_Free(halves);
    /* A rename is one row when the old name was known and is gone, and the new
     * one was not there before. In every other case the two names have a row each. */
    for (size_t i = 0; i < count; i++) {
        wpath *p = &paths[i];
        wpath *source = p->source != NO_PATH ? &paths[p->source] : NULL;
        if (!p->present || p->before || source == NULL || !source->before || source->present) p->source = NO_PATH;
        else source->moved = 1;
    }
    for (size_t i = 0; i < count; i++) {
        const wpath *p = &paths[i];
        if (p->moved) continue;
        Tcl_ListObjAppendElement(NULL, out, watch_event_obj(p->name,
            !p->present ? "removed" : p->before ? "modified" : p->source != NO_PATH ? "renamed" : "added",
            p->source != NO_PATH ? paths[p->source].name : NULL));
    }
    Tcl_Free(paths);
}

/* Why a directory cannot be watched, as a code. Only Windows' word that it does
 * not exist is `notfound`. */
static int watch_open_error(Tcl_Interp *interp, const char *dir, DWORD error) {
    const char *code = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? "notfound"
                       : error == ERROR_ACCESS_DENIED ? "denied" : "oserror";
    return mt_errorf(interp, "WATCH", code, "cannot watch \"%s\": %s (Windows error %lu)", dir,
                     code[0] == 'n' ? "there is no such directory"
                     : code[0] == 'd' ? "no access to it" : "it cannot be opened", (unsigned long)error);
}

static int WatchCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    proc_ctx *ctx = (proc_ctx *)cd;
    static const char *const subs[] = { "start", "read", "close", "list", "info", NULL };
    enum { START, READ, CLOSE, LIST, INFO };
    int idx;
    if (objc < 2) {
        return mt_error(interp, "WATCH", "usage", "watch subcommand ?arg ...?");
    }
    if (Tcl_GetIndexFromObj(NULL, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK)
        return mt_errorf(interp, "WATCH", "usage", "unknown subcommand \"%s\": expected start, read, close, list or info", Tcl_GetString(objv[1]));

    if (idx == START) {
        if (objc != 3 && objc != 4)
            return mt_error(interp, "WATCH", "usage", "watch start dir ?-recursive?");
        int recursive = objc == 4;
        if (recursive && strcmp(Tcl_GetString(objv[3]), "-recursive") != 0)
            return mt_errorf(interp, "WATCH", "usage", "unknown option \"%s\": expected -recursive", Tcl_GetString(objv[3]));
        const char *dir = text_of(objv[2]);
        wchar_t *wdir = dir != NULL && dir[0] != '\0' ? wj_long_path(dir) : NULL;
        if (wdir == NULL)
            return mt_errorf(interp, "WATCH", "badvalue", "bad directory name \"%s\"", Tcl_GetString(objv[2]));
        HANDLE h = CreateFileW(wdir, FILE_LIST_DIRECTORY,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
        DWORD error = GetLastError();
        free(wdir);
        if (h == INVALID_HANDLE_VALUE) return watch_open_error(interp, dir, error);
        watch_t *w = (watch_t *)calloc(1, sizeof(*w));
        if (w == NULL) { CloseHandle(h); return mt_error(interp, "WATCH", "oserror", "out of memory"); }
        w->dir = h;
        w->recursive = recursive;
        w->dir_path = _strdup(dir);
        InitializeCriticalSection(&w->lock);
        w->stopEv  = CreateEventW(NULL, TRUE, FALSE, NULL);
        w->dataEv  = CreateEventW(NULL, TRUE, FALSE, NULL);
        w->readyEv = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (w->dir_path == NULL || w->stopEv == NULL || w->dataEv == NULL || w->readyEv == NULL) {
            watch_free(ctx, w);
            return mt_error(interp, "WATCH", "oserror", "cannot allocate watch resources");
        }
        snprintf(w->token, sizeof w->token, "watch#%lld", next_token());
        w->next = ctx->watches;
        ctx->watches = w;
        w->thread = CreateThread(NULL, 0, watch_thread, w, 0, NULL);
        if (w->thread == NULL) {
            watch_free(ctx, w);
            return mt_error(interp, "WATCH", "oserror", "cannot start watch thread");
        }
        /* Do not hand back a token until the watch is actually recording. */
        if (WaitForSingleObject(w->readyEv, 5000) != WAIT_OBJECT_0 || !w->armed) {
            error = w->error;
            watch_free(ctx, w);
            /* A file can be opened like a directory, but not watched. */
            return error == ERROR_INVALID_PARAMETER
                       ? mt_errorf(interp, "WATCH", "badvalue", "cannot watch \"%s\": it is a file, not a directory", dir)
                       : mt_errorf(interp, "WATCH", "oserror", "cannot watch \"%s\": Windows reports no changes for it (Windows error %lu)",
                                   dir, (unsigned long)error);
        }
        Tcl_SetObjResult(interp, Tcl_NewStringObj(w->token, -1));
        return TCL_OK;
    }

    if (idx == LIST) {
        if (objc != 2) return mt_error(interp, "WATCH", "usage", "watch list");
        Tcl_Obj *l = Tcl_NewListObj(0, NULL);
        for (watch_t *w = ctx->watches; w; w = w->next) {
            Tcl_ListObjAppendElement(interp, l, Tcl_NewStringObj(w->token, -1));
        }
        Tcl_SetObjResult(interp, l);
        return TCL_OK;
    }

    if (objc < 3) return mt_error(interp, "WATCH", "usage", "watch subcommand token ?arg ...?");
    watch_t *w = watch_find(ctx, Tcl_GetString(objv[2]));
    if (w == NULL) return mt_errorf(interp, "WATCH", "nohandle", "no watch \"%s\" in this interpreter", Tcl_GetString(objv[2]));

    /* Info reads queue state without consuming events. */
    if (idx == INFO) {
        if (objc != 3) return mt_error(interp, "WATCH", "usage", "watch info token");
        Tcl_Obj *d = Tcl_NewDictObj();
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("token", -1), Tcl_NewStringObj(w->token, -1));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("directory", -1),
                       Tcl_NewStringObj(w->dir_path ? w->dir_path : "", -1));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("recursive", -1), Tcl_NewIntObj(w->recursive));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("armed", -1), Tcl_NewIntObj(w->armed));
        EnterCriticalSection(&w->lock);
        size_t pending = w->n;
        int dropped = w->dropped;
        int failed = w->failed;
        DWORD watch_error = w->error;
        LeaveCriticalSection(&w->lock);
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("pending", -1), Tcl_NewWideIntObj((Tcl_WideInt)pending));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("dropped", -1), Tcl_NewIntObj(dropped));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("failed", -1), Tcl_NewIntObj(failed));
        Tcl_DictObjPut(interp, d, Tcl_NewStringObj("win32", -1),
                       Tcl_NewWideIntObj(watch_error));
        Tcl_SetObjResult(interp, d);
        return TCL_OK;
    }

    if (idx == CLOSE) {
        if (objc != 3) return mt_error(interp, "WATCH", "usage", "watch close token");
        if (watch_free(ctx, w) != 0)
            return mt_error(interp, "WATCH", "oserror", "watch thread did not stop");
        return TCL_OK;
    }
    /* READ: -timeout waits for the first event; -raw disables coalescing. */
    long long tmo = 0;
    int raw = 0;
    int saw_timeout = 0;
    for (int i = 3; i < objc; i++) {
        const char *a = Tcl_GetString(objv[i]);
        if (strcmp(a, "-raw") == 0) {
            if (raw) return mt_error(interp, "WATCH", "usage", "duplicate -raw option");
            raw = 1;
            continue;
        }
        if (strcmp(a, "-timeout") == 0) {
            if (saw_timeout) return mt_error(interp, "WATCH", "usage", "duplicate -timeout option");
            if (i + 1 >= objc) return mt_error(interp, "WATCH", "usage", "option -timeout needs a value");
            tmo = wait_duration(interp, "WATCH", "-timeout", objv[++i]);
            if (tmo < 0) return TCL_ERROR;
            saw_timeout = 1;
            continue;
        }
        return mt_errorf(interp, "WATCH", "usage", "unknown option \"%s\": expected -raw or -timeout", a);
    }
    DWORD wr = WaitForSingleObject(w->dataEv, (DWORD)tmo);
    if (wr != WAIT_OBJECT_0 && wr != WAIT_TIMEOUT)
        return mt_error(interp, "WATCH", "oserror", "waiting for watch events failed");

    EnterCriticalSection(&w->lock);
    /* Windows tells a rename as two changes. The second one is on its way, unless it
     * was lost. */
    const ULONGLONG until = GetTickCount64() + 250;
    for (ULONGLONG now; !raw && !w->failed && w->renaming > 0 && (now = GetTickCount64()) < until;) {
        ResetEvent(w->dataEv);
        LeaveCriticalSection(&w->lock);
        (void)WaitForSingleObject(w->dataEv, (DWORD)(until - now));
        EnterCriticalSection(&w->lock);
    }
    /* What arrived before a failure is still told; the failure comes with the
     * next read. */
    if (w->failed && w->n == 0 && w->dropped == 0) {
        DWORD watch_error = w->error;
        LeaveCriticalSection(&w->lock);
        return mt_errorf(interp, "WATCH", "oserror", "the watch of \"%s\" ended: Windows error %lu%s", w->dir_path,
                         (unsigned long)watch_error,
                         watch_error == ERROR_ACCESS_DENIED ? ", the directory was deleted or access to it withdrawn" : "");
    }
    size_t n = w->n;
    wevent *ev = w->ev;
    int dropped = w->dropped;
    w->ev = NULL; w->n = 0; w->cap = 0; w->bytes = 0; w->renaming = 0; w->dropped = 0;
    if (!w->failed) ResetEvent(w->dataEv);
    LeaveCriticalSection(&w->lock);

    Tcl_Obj *out = Tcl_NewListObj(0, NULL);
    if (dropped > 0) {
        Tcl_Obj *d = watch_event_obj("", "overflow", NULL);
        Tcl_DictObjPut(NULL, d, Tcl_NewStringObj("count", -1), Tcl_NewIntObj(dropped));
        Tcl_ListObjAppendElement(interp, out, d);
    }
    if (raw) {
        for (size_t i = 0; i < n; i++) {
            Tcl_ListObjAppendElement(interp, out,
                watch_event_obj(ev[i].path, watch_action_name(ev[i].action), NULL));
        }
    } else {
        watch_summary(out, ev, n);
    }
    for (size_t i = 0; i < n; i++) free(ev[i].path);
    free(ev);
    Tcl_SetObjResult(interp, out);
    return TCL_OK;
}

/* ---- for the Tcl part -------------------------------------------------- */

/* ::machteld::TokenNumber: the number of a token that Tcl code hands out. */
static int TokenNumberCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)cd;
    if (objc != 1) { Tcl_WrongNumArgs(interp, 1, objv, NULL); return TCL_ERROR; }
    Tcl_SetObjResult(interp, Tcl_NewWideIntObj((Tcl_WideInt)next_token()));
    return TCL_OK;
}

/* ::machteld::EventLoops: how many event loops run on this thread, one within the
 * other. Tcl calls event handlers from the two functions below and from nowhere
 * else, whatever it is that waits: vwait, update, a dialog, an open menu, in this
 * interpreter or in another one. So a handler runs when there are more of them
 * than before. Tcl does not tell their number, but the stack shows it. */
static int EventLoopsCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    enum { PART = 256 };
    void *caller[PART];
    int loops = 0;
    (void)cd;
    if (objc != 1) { Tcl_WrongNumArgs(interp, 1, objv, NULL); return TCL_ERROR; }
    for (ULONG seen = 0, found = PART; found == PART; seen += PART) {
        found = RtlCaptureStackBackTrace(seen, PART, caller, NULL);
        for (ULONG i = 0; i < found; i++) {
            DWORD64 image = 0;
            const RUNTIME_FUNCTION *function = RtlLookupFunctionEntry((DWORD64)(uintptr_t)caller[i], &image, NULL);
            uintptr_t start = function != NULL ? (uintptr_t)image + function->BeginAddress : 0;
            loops += start == (uintptr_t)Tcl_DoOneEvent || start == (uintptr_t)Tcl_ServiceAll;
        }
    }
    Tcl_SetObjResult(interp, Tcl_NewIntObj(loops));
    return TCL_OK;
}

/* ::machteld::ScopeChildren number: the children that the body of a scope started. */
static int ScopeChildrenCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    Tcl_WideInt number;
    if (objc != 2) { Tcl_WrongNumArgs(interp, 1, objv, "number"); return TCL_ERROR; }
    if (Tcl_GetWideIntFromObj(interp, objv[1], &number) != TCL_OK) return TCL_ERROR;
    Tcl_Obj *tokens = Tcl_NewListObj(0, NULL);
    for (child_t *c = ((proc_ctx *)cd)->children; c; c = c->next) {
        if (c->scope == number) Tcl_ListObjAppendElement(interp, tokens, Tcl_NewStringObj(c->token, -1));
    }
    Tcl_SetObjResult(interp, tokens);
    return TCL_OK;
}

/* ---- registration ------------------------------------------------------ */

/* Shared by interpreter deletion and process exit. Channel ownership remains
 * with Tcl (its own deletion hook may already have closed them). Terminate and
 * reap owned jobs without evaluating Tcl callbacks during cleanup. */
static void proc_cleanup(void *cd) {
    proc_ctx *ctx = (proc_ctx *)cd;
    while (ctx->children) {
        child_t *c = ctx->children;
        ctx->children = c->next;
        child_free(c);
    }
    while (ctx->ptys) {
        pty_t *p = ctx->ptys;
        ctx->ptys = p->next;
        /* Failure may deliberately retain one structure owned by a drain
         * thread. It must not strand unrelated resources in this interpreter.
         * Unlink first: failure to create that drain thread leaves p linked. */
        (void)pty_free(ctx, p);
    }
    while (ctx->watches) {
        watch_t *w = ctx->watches;
        ctx->watches = w->next;
        (void)watch_free(ctx, w);
    }
    if (ctx->root) { wj_job_free(ctx->root); ctx->root = NULL; }
    wj_desktop_free(ctx->desktop);
    ctx->desktop = NULL;
}

static void proc_atexit(void *cd) {
    proc_cleanup(cd);
}

static void proc_interp_delete(void *cd, Tcl_Interp *interp) {
    (void)interp;
    /* An interpreter may disappear while its host keeps running. Remove the
     * exit hook before releasing client data, avoiding a later double cleanup. */
    Tcl_DeleteExitHandler(proc_atexit, cd);
    proc_cleanup(cd);
    free(cd);
}

int Machteldproc_Init(Tcl_Interp *interp) {
    if (Tcl_GetAssocData(interp, "machteld::proc", NULL) != NULL) return TCL_OK;
    const char *err = NULL;
    wj_job *root = wj_job_new(&err); /* closing the root kills every supervised tree */
    if (root == NULL) {
        Tcl_SetObjResult(interp, Tcl_NewStringObj(err ? err : "root job creation failed", -1));
        return TCL_ERROR;
    }
    proc_ctx *ctx = (proc_ctx *)calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        wj_job_free(root);
        Tcl_SetObjResult(interp, Tcl_NewStringObj("out of memory", -1));
        return TCL_ERROR;
    }
    ctx->root = root;
    ctx->interp = interp;

    if (Tcl_Eval(interp, "namespace eval ::machteld {}") != TCL_OK ||
        Tcl_PkgProvide(interp, "machteld::proc", MACHTELD_VERSION) != TCL_OK) {
        proc_cleanup(ctx);
        free(ctx);
        return TCL_ERROR;
    }
    Tcl_CreateObjCommand(interp, "::machteld::run", RunCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::child", ChildCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::wait", WaitCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::detach", DetachCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::pty", PtyCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::watch", WatchCmd, ctx, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::TokenNumber", TokenNumberCmd, NULL, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::EventLoops", EventLoopsCmd, NULL, NULL);
    Tcl_CreateObjCommand(interp, "::machteld::ScopeChildren", ScopeChildrenCmd, ctx, NULL);
    Tcl_CreateExitHandler(proc_atexit, ctx);
    Tcl_SetAssocData(interp, "machteld::proc", proc_interp_delete, ctx);
    return TCL_OK;
}
