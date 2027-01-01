/* Deterministic fault injection at native filesystem and SQLite boundaries.
 * Includes the authored implementations; no production test switches. */
#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <wincrypt.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <wchar.h>
#include "../../src/machteld.h"
#include "sqlite3.h"

static DWORD fake_final_path(HANDLE handle, LPWSTR buffer, DWORD capacity, DWORD flags) {
    (void)handle; (void)flags;
    if (buffer == NULL) return 16;
    /* Synthetic inconsistent boundary: a successful length must be below
     * capacity. This negative control is not a live Win32 path-growth repro;
     * documented insufficient-buffer returns are larger than capacity. */
    wmemset(buffer, L'x', capacity);
    return capacity;
}
#define GetFinalPathNameByHandleW fake_final_path
#ifndef BOUNDARY_DIRS_SOURCE
#define BOUNDARY_DIRS_SOURCE "../../src/dirs.c"
#endif
#include BOUNDARY_DIRS_SOURCE
#undef GetFinalPathNameByHandleW

static int inject_step, inject_finalize, tracking, freed;
static const Tcl_ObjType *original_type;
static Tcl_ObjType tracked_type;
static void tracked_free(Tcl_Obj *value) {
    ++freed;
    value->typePtr = original_type;
    if (original_type && original_type->freeIntRepProc) original_type->freeIntRepProc(value);
}
static Tcl_Obj *track(Tcl_Obj *value) {
    if (tracking) {
        original_type = value->typePtr;
        memset(&tracked_type, 0, sizeof tracked_type);
        if (original_type) tracked_type = *original_type;
        tracked_type.name = "boundary-test-owned-result";
        tracked_type.freeIntRepProc = tracked_free;
        value->typePtr = &tracked_type;
    }
    return value;
}
static Tcl_Obj *tracked_list(Tcl_Size count, Tcl_Obj *const values[]) {
    return track(Tcl_NewListObj(count, values));
}
static Tcl_Obj *tracked_bytes(const unsigned char *bytes, Tcl_Size count) {
    return track(Tcl_NewByteArrayObj(bytes, count));
}
static int fault_step(sqlite3_stmt *statement) {
    return inject_step ? SQLITE_IOERR : sqlite3_step(statement);
}
static int fault_finalize(sqlite3_stmt *statement) {
    int result = sqlite3_finalize(statement);
    return inject_finalize ? SQLITE_IOERR : result;
}
#define Tcl_NewListObj tracked_list
#define Tcl_NewByteArrayObj tracked_bytes
#define sqlite3_step fault_step
#define sqlite3_finalize fault_finalize
#ifndef BOUNDARY_STORE_SOURCE
#define BOUNDARY_STORE_SOURCE "../../src/store.c"
#endif
#include BOUNDARY_STORE_SOURCE
#undef Tcl_NewListObj
#undef Tcl_NewByteArrayObj
#undef sqlite3_step
#undef sqlite3_finalize

#ifndef BOUNDARY_HTTP_SOURCE
#define BOUNDARY_HTTP_SOURCE "../../src/http.c"
#endif
#include BOUNDARY_HTTP_SOURCE

static int failures, checks;
static void check(const char *name, int condition) {
    ++checks;
    printf("%s %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) ++failures;
}
/* Where a redirect may lead, without a server: a loopback one has no
 * certificate that Windows accepts, so https is out of reach for the other
 * tests. Wanted is the method of the next request and whether the caller's
 * headers go along, or a refusal. */
static void check_redirects(Tcl_Interp *interp) {
    static const struct {
        const wchar_t *from, *to;
        DWORD status;
        HttpMethod method;
        HttpRedirect rule;
        const char *want;
    } cases[] = {
        {L"https://a/x", L"https://a/y", 302, HTTP_GET, REDIRECT_FOLLOW, "GET along"},
        {L"https://A/x", L"https://a:443/y", 302, HTTP_GET, REDIRECT_FOLLOW, "GET along"},
        {L"https://a/x", L"https://b/x", 302, HTTP_GET, REDIRECT_FOLLOW, "GET behind"},
        {L"https://a/x", L"https://a:444/x", 302, HTTP_GET, REDIRECT_FOLLOW, "GET behind"},
        {L"https://a/x", L"https://a.b/x", 302, HTTP_GET, REDIRECT_FOLLOW, "GET behind"},
        {L"https://a/x", L"https://a@b/x", 302, HTTP_GET, REDIRECT_FOLLOW, "GET behind"},
        {L"http://a/x", L"https://a/x", 301, HTTP_GET, REDIRECT_FOLLOW, "GET behind"},
        {L"https://a/x", L"http://a/x", 301, HTTP_GET, REDIRECT_FOLLOW, "refused"},
        {L"https://a/x", L"http://a/x", 301, HTTP_GET, REDIRECT_CARRY, "refused"},
        {L"https://a/x", L"http://a:443/x", 303, HTTP_POST, REDIRECT_CARRY, "refused"},
        {L"https://a/x", L"https://b/x", 302, HTTP_GET, REDIRECT_CARRY, "GET along"},
        {L"https://a/x", L"https://a/y", 302, HTTP_POST, REDIRECT_FOLLOW, "GET along"},
        {L"https://a/x", L"https://a/y", 302, HTTP_PUT, REDIRECT_FOLLOW, "PUT along"},
        {L"https://a/x", L"https://a/y", 303, HTTP_PUT, REDIRECT_FOLLOW, "GET along"},
        {L"https://a/x", L"https://a/y", 307, HTTP_POST, REDIRECT_FOLLOW, "POST along"},
        {L"https://a/x", L"https://b/y", 308, HTTP_POST, REDIRECT_FOLLOW, "refused"},
        {L"https://a/x", L"https://b/y", 302, HTTP_PUT, REDIRECT_FOLLOW, "refused"},
        {L"https://a/x", L"https://b/y", 308, HTTP_POST, REDIRECT_CARRY, "POST along"},
        {L"https://a/x", L"https://b/y", 303, HTTP_POST, REDIRECT_FOLLOW, "GET behind"},
    };
    static const char *const methods[] = {"GET", "POST", "PUT"};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        HttpUrl from, to;
        char got[40] = "no URL", name[200];
        if (http_url(interp, cases[i].from, &from) == TCL_OK) {
            if (http_url(interp, cases[i].to, &to) == TCL_OK) {
                HttpHop hop = http_hop(&from, &to, cases[i].status, cases[i].method, cases[i].rule);
                if (hop.refusal) strcpy(got, "refused");
                else snprintf(got, sizeof got, "%s %s", methods[hop.method], hop.along ? "along" : "behind");
                http_url_free(&to);
            }
            http_url_free(&from);
        }
        snprintf(name, sizeof name, "%s %ls -> %lu %ls: %s", methods[cases[i].method], cases[i].from,
                 (unsigned long)cases[i].status, cases[i].to, got);
        check(name, strcmp(got, cases[i].want) == 0);
    }
}
/* The word for each way in which WinHTTP gives up. An unknown host and a host
 * without a route are not to be had on the loopback interface. */
static void check_failures(Tcl_Interp *interp) {
    static const struct {HttpFailure failure; const char *code, *text;} cases[] = {
        {{ERROR_WINHTTP_TIMEOUT, 0, 0}, "timeout", "*within the -timeout*12002*"},
        {{ERROR_WINHTTP_NAME_NOT_RESOLVED, 11001, 0}, "unknownhost", "*not known*11001*"},
        {{ERROR_WINHTTP_CANNOT_CONNECT, 10061, 0}, "refused", "*refused*10061*"},
        {{ERROR_WINHTTP_CANNOT_CONNECT, 10060, 0}, "timeout", "*does not answer*10060*"},
        {{ERROR_WINHTTP_CANNOT_CONNECT, 10051, 0}, "unreachable", "*cannot be reached*10051*"},
        {{ERROR_WINHTTP_CANNOT_CONNECT, 10065, 0}, "unreachable", "*cannot be reached*10065*"},
        {{ERROR_WINHTTP_CANNOT_CONNECT, 0, 0}, "unreachable", "*cannot be reached*12029*"},
        {{ERROR_WINHTTP_CONNECTION_ERROR, 10054, 0}, "closed", "*closed the connection early*"},
        {{ERROR_WINHTTP_INVALID_SERVER_RESPONSE, 0, 0}, "closed", "*closed the connection early*"},
        {{ERROR_WINHTTP_SECURE_FAILURE, 0, WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA}, "certificate", "*the certificate comes from*"},
        {{ERROR_WINHTTP_SECURE_FAILURE, 0, WINHTTP_CALLBACK_STATUS_FLAG_CERT_DATE_INVALID |
            WINHTTP_CALLBACK_STATUS_FLAG_CERT_CN_INVALID}, "certificate", "*the certificate has expired*and is for another name*"},
        {{ERROR_WINHTTP_SECURE_FAILURE, 0, WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR}, "tls", "*no secure connection*"},
        {{ERROR_WINHTTP_HEADER_SIZE_OVERFLOW, 0, 0}, "toobig", "*headers*"},
        {{ERROR_WINHTTP_INTERNAL_ERROR, 0, 0}, "oserror", "*12004*"},
    };
    HttpUrl url;
    check("a URL with a user and a query", http_url(interp, L"https://user:word@host:8443/path?query", &url) == TCL_OK);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char want[80], name[120];
        snprintf(want, sizeof want, "MACHTELD HTTP %s", cases[i].code);
        int rc = http_transport_error(interp, &url, 0, &cases[i].failure);
        const char *message = Tcl_GetStringResult(interp);
        int named = strncmp(message, "host:8443: ", 11) == 0 && Tcl_StringMatch(message, cases[i].text) &&
            !strstr(message, "word") && !strstr(message, "query");
        Tcl_Obj *options = Tcl_GetReturnOptions(interp, rc), *key = Tcl_NewStringObj("-errorcode", -1), *code = NULL;
        Tcl_IncrRefCount(options);
        Tcl_DictObjGet(NULL, options, key, &code);
        snprintf(name, sizeof name, "WinHTTP %lu, socket %lu: %s", (unsigned long)cases[i].failure.error,
                 (unsigned long)cases[i].failure.socket, cases[i].code);
        check(name, rc == TCL_ERROR && named && code && strcmp(Tcl_GetString(code), want) == 0);
        Tcl_BounceRefCount(key);
        Tcl_DecrRefCount(options);
        http_transport_error(interp, &url, 1, &cases[i].failure);
        check("the target of a redirect is not named", !strstr(Tcl_GetStringResult(interp), "host:"));
    }
    http_url_free(&url);
}
/* --- a server that demands a Windows sign-in -----------------------------------
 *
 * As IIS does, with Windows' own service behind it. Client and server are the
 * same user on the same PC. Windows then agrees without a password, and its
 * messages hold none and nothing made from one.
 *
 * A sign-in takes three requests. The body of a post is for the last one. The
 * answer says how much of it came, and its checksum. */
static DWORD WINAPI signin_server(void *listener) {
    static char in[400000];
    CredHandle own;
    TimeStamp when;
    if (AcquireCredentialsHandleW(NULL, L"NTLM", SECPKG_CRED_INBOUND, NULL, NULL, NULL, NULL,
            &own, &when) != SEC_E_OK) return 1;
    for (;;) {
        SOCKET peer = accept((SOCKET)listener, NULL, NULL);
        if (peer == INVALID_SOCKET) break;
        CtxtHandle context;
        int known = 0;
        for (;;) {
            int used = 0, head = 0, length = 0, got = 1;
            while (!head || used < head + length) {
                got = recv(peer, in + used, (int)sizeof in - 1 - used, 0);
                if (got <= 0) break;
                used += got;
                in[used] = '\0';
                const char *end = head ? NULL : strstr(in, "\r\n\r\n");
                if (end != NULL) {
                    const char *at = StrStrIA(in, "\r\nContent-Length:");
                    head = (int)(end - in) + 4;
                    length = at != NULL ? atoi(at + 17) : 0;
                }
            }
            if (got <= 0) break;
            unsigned char token[4096], reply[4096];
            char base64[6000] = "", out[6200], text[80];
            SECURITY_STATUS status = SEC_I_CONTINUE_NEEDED;
            const char *at = StrStrIA(in, "\r\nAuthorization: NTLM ");
            if (at != NULL) {
                DWORD size = sizeof token, room = sizeof base64;
                ULONG attributes;
                at += strlen("\r\nAuthorization: NTLM ");
                if (!CryptStringToBinaryA(at, (DWORD)strcspn(at, "\r"), CRYPT_STRING_BASE64,
                        token, &size, NULL, NULL)) break;
                SecBuffer theirs = {size, SECBUFFER_TOKEN, token}, ours = {sizeof reply, SECBUFFER_TOKEN, reply};
                SecBufferDesc input = {SECBUFFER_VERSION, 1, &theirs}, output = {SECBUFFER_VERSION, 1, &ours};
                status = AcceptSecurityContext(&own, known ? &context : NULL, &input, 0,
                    SECURITY_NATIVE_DREP, &context, &output, &attributes, &when);
                known = 1;
                if (status == SEC_I_CONTINUE_NEEDED && !CryptBinaryToStringA(reply, ours.cbBuffer,
                        CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, base64, &room)) break;
            }
            snprintf(text, sizeof text, "%d %u", used - head,
                     Tcl_ZlibCRC32(0, (const unsigned char *)in + head, used - head));
            if (status == SEC_E_OK) {
                snprintf(out, sizeof out, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s", (int)strlen(text), text);
            } else {
                snprintf(out, sizeof out, "HTTP/1.1 401 No\r\nWWW-Authenticate: NTLM%s%s\r\nContent-Length: 0\r\n\r\n",
                         base64[0] ? " " : "", base64);
            }
            send(peer, out, (int)strlen(out), 0);
        }
        if (known) DeleteSecurityContext(&context);
        closesocket(peer);
    }
    FreeCredentialsHandle(&own);
    return 0;
}
static void check_signin(Tcl_Interp *interp) {
    WSADATA data;
    struct sockaddr_in at = {.sin_family = AF_INET};
    int size = sizeof at;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    WSAStartup(MAKEWORD(2, 2), &data);
    SOCKET listener = socket(AF_INET, SOCK_STREAM, 0);
    int listening = bind(listener, (struct sockaddr *)&at, sizeof at) == 0 && listen(listener, 5) == 0 &&
        getsockname(listener, (struct sockaddr *)&at, &size) == 0;
    HANDLE thread = listening ? CreateThread(NULL, 0, signin_server, (void *)listener, 0, NULL) : NULL;
    check("a server that demands a sign-in listens", thread != NULL && Machteldhttp_Init(interp) == TCL_OK);
    Tcl_SetVar2Ex(interp, "port", NULL, Tcl_NewIntObj(ntohs(at.sin_port)), TCL_GLOBAL_ONLY);
    static const int sizes[] = {0, 10, 65536, 65537, 300000};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        char name[120];
        Tcl_SetVar2Ex(interp, "size", NULL, Tcl_NewIntObj(sizes[i]), TCL_GLOBAL_ONLY);
        int rc = Tcl_Eval(interp,
            "set body [string range [string repeat 0123456789abcdef- [expr {$size / 17 + 1}]] 0 $size-1]\n"
            "set r [::machteld::http post http://127.0.0.1:$port/ $body -signin server -timeout 20s]\n"
            "list [dict get $r status] [dict get $r body] wanted $size [zlib crc32 $body]");
        const char *got = Tcl_GetStringResult(interp);
        int same = 0;
        if (rc == TCL_OK) {
            char body[80] = "", wanted[80] = "";
            same = sscanf(got, "200 {%79[^}]} wanted %79[^\n]", body, wanted) == 2 && strcmp(body, wanted) == 0;
        }
        snprintf(name, sizeof name, "a body of %d bytes arrives whole with the sign-in", sizes[i]);
        check(name, same);
        if (!same) printf("     %s\n", got);
    }
    check("without the permission the demand is the answer", Tcl_Eval(interp,
        "dict get [::machteld::http post http://127.0.0.1:$port/ body -timeout 20s] status") == TCL_OK &&
        strcmp(Tcl_GetStringResult(interp), "401") == 0);
    closesocket(listener);
    if (thread != NULL) {
        check("the server ends", WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
        CloseHandle(thread);
    }
    WSACleanup();
}
int main(int argc, char **argv) {
    (void)argc;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    Tcl_FindExecutable(argv[0]);
    Tcl_Interp *interp = Tcl_CreateInterp();
    check("dirs init", Machtelddirs_Init(interp) == TCL_OK);
    check("canonical path refuses synthetic equal-capacity result", Tcl_Eval(interp,
        "::machteld::canon .") == TCL_ERROR);
    const char *error_code = Tcl_GetVar(interp, "errorCode", TCL_GLOBAL_ONLY);
    check("invalid capacity result has stable error code", error_code != NULL &&
        strcmp(error_code, "MACHTELD DIRS oserror") == 0);
#ifndef BOUNDARY_BEFORE_CAPACITY_GUARDS
    check("capacity starts bounded", dirs_capacity(0, 0, 1, 16) == 32);
    check("capacity grows", dirs_capacity(32, 30, 5, 16) == 64);
    check("capacity refuses addition overflow", dirs_capacity(32, SIZE_MAX, 1, 16) == 0);
    check("capacity refuses multiplication overflow", dirs_capacity(32, 0, SIZE_MAX, 16) == 0);
    check("join refuses synthetic overflow", dirs_join(L"", SIZE_MAX, L"", 1) == NULL);
    check("join refuses suffix overflow", dirs_join(L"", 0, L"", SIZE_MAX) == NULL);
#endif
    check("store init", Machteldstore_Init(interp) == TCL_OK);
    check("store fixture", Tcl_Eval(interp,
        "::machteld::store open; ::machteld::store put key value") == TCL_OK);
    tracking = 1; inject_finalize = 1; freed = 0;
    check("GET finalization error", Tcl_Eval(interp, "::machteld::store get key") == TCL_ERROR);
    check("GET error releases result", freed == 1);
    int missing_result = Tcl_Eval(interp, "::machteld::store get missing");
    error_code = Tcl_GetVar(interp, "errorCode", TCL_GLOBAL_ONLY);
    check("missing GET finalization error not hidden as notfound",
        missing_result == TCL_ERROR && error_code != NULL &&
        strcmp(error_code, "MACHTELD STORE sqlite") == 0);
    inject_finalize = 0; inject_step = 1; freed = 0;
    check("KEYS stepping error", Tcl_Eval(interp, "::machteld::store keys") == TCL_ERROR);
    check("KEYS error releases result", freed == 1);
    tracking = 0; inject_step = 0;
    check("store usable after errors", Tcl_Eval(interp,
        "::machteld::store get key; ::machteld::store close") == TCL_OK);
    Tcl_Obj *headers = Tcl_NewDictObj();
    Tcl_IncrRefCount(headers);
    tracking = 1; freed = 0;
    http_put_header(headers, track(Tcl_NewStringObj("x-duplicate", -1)), Tcl_NewStringObj("first", -1));
    check("the key of a header stays", freed == 0);
    http_put_header(headers, track(Tcl_NewStringObj("x-duplicate", -1)), Tcl_NewStringObj("next", -1));
    check("duplicate header key is released", freed == 1);
    check("both values are kept", strcmp(Tcl_GetString(headers), "x-duplicate {first, next}") == 0);
    tracking = 0;
    Tcl_DecrRefCount(headers);
    check("retained header key released with dictionary", freed == 2);
    check_redirects(interp);
    check_failures(interp);
    check_signin(interp);
    Tcl_DeleteInterp(interp);
    Tcl_Finalize();
    printf("native boundary: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
