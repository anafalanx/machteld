/* Linked into the test shells of Tcl's and Tk's own suites, in front of the
 * libraries under test, and into the DLL that holds Tk's test commands
 * (tools/upstream-tests.tcl). Some 70,000 tests written elsewhere run there, so
 * the shell itself keeps them from what a check on a person's PC must not
 * touch: every host but this one, the loudspeaker, the clipboard, the keyboard,
 * the notification area and the registry outside a key of its own.
 *
 * The libraries reach Windows through the import pointers __imp_NAME. Those
 * defined here stand in for the ones of the import libraries. The libraries
 * themselves are linked as they are. tools/upstream-tests.tcl proves that the
 * guard holds before it trusts it. A path that names another PC is not seen
 * here: a test with one belongs in tools/upstream-tests.list. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wspiapi.h>
#include <windows.h>
#include <lm.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>

#define REAL(module, name) ((__typeof__(name) *)(void *)GetProcAddress(LoadLibraryW(module), #name))

static int
is_loopback(const struct sockaddr *address)
{
    if (address->sa_family == AF_INET)
        return (ntohl(((const struct sockaddr_in *)address)->sin_addr.s_addr) >> 24) == 127;
    return address->sa_family == AF_INET6
        && IN6_IS_ADDR_LOOPBACK(&((const struct sockaddr_in6 *)address)->sin6_addr);
}

/* A server on every address would be open to the network, and Windows would ask
 * the person at the PC about it. It gets loopback in the place of "any". */
static int WSAAPI
guard_bind(SOCKET s, const struct sockaddr *address, int length)
{
    union { struct sockaddr any; struct sockaddr_in v4; struct sockaddr_in6 v6; } copy = {0};
    if (length < 0 || (size_t)length > sizeof(copy)) {
        WSASetLastError(WSAEFAULT);
        return SOCKET_ERROR;
    }
    memcpy(&copy, address, (size_t)length);
    if (copy.any.sa_family == AF_INET && copy.v4.sin_addr.s_addr == INADDR_ANY)
        copy.v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    else if (copy.any.sa_family == AF_INET6 && IN6_IS_ADDR_UNSPECIFIED(&copy.v6.sin6_addr))
        copy.v6.sin6_addr = in6addr_loopback;
    if (!is_loopback(&copy.any)) {
        WSASetLastError(WSAEADDRNOTAVAIL);
        return SOCKET_ERROR;
    }
    return REAL(L"ws2_32.dll", bind)(s, &copy.any, length);
}

/* Windows itself refuses a connection to the broadcast address, and a test
 * watches how Tcl hears of it. */
static int WSAAPI
guard_connect(SOCKET s, const struct sockaddr *address, int length)
{
    if (!is_loopback(address) && !(address->sa_family == AF_INET
            && ((const struct sockaddr_in *)address)->sin_addr.s_addr == INADDR_BROADCAST)) {
        WSASetLastError(WSAENETUNREACH);
        return SOCKET_ERROR;
    }
    return REAL(L"ws2_32.dll", connect)(s, address, length);
}

/* Asking for another name would already be a question to a name server. Tcl
 * looks names up through this function of MinGW, which wspiapi.h puts in the
 * place of getaddrinfo. */
int WINAPI
WspiapiGetAddrInfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result)
{
    struct addrinfo numeric = {0};
    if (node != NULL && *node != 0 && _stricmp(node, "localhost") != 0) {
        if (hints != NULL) numeric = *hints;
        numeric.ai_flags |= AI_NUMERICHOST;
        hints = &numeric;
    }
    return REAL(L"ws2_32.dll", getaddrinfo)(node, service, hints, result);
}

/* "file home" with the name of a person asks a domain controller. */
NET_API_STATUS WINAPI
NetGetDCName(LPCWSTR server, LPCWSTR domain, LPBYTE *buffer)
{
    (void)server;
    (void)domain;
    (void)buffer;
    return NERR_DCNotFound;
}

static BOOL WINAPI
guard_MessageBeep(UINT type)
{
    (void)type;
    return TRUE;
}

/* The desktops of a window station share its clipboard, and WinSta0 is the
 * station of the person. Tests of the clipboard run on a station of their own. */
static BOOL WINAPI
guard_OpenClipboard(HWND window)
{
    wchar_t name[64];
    DWORD size;
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, name, sizeof(name), &size)
        || _wcsicmp(name, L"WinSta0") == 0) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return REAL(L"user32.dll", OpenClipboard)(window);
}

/* A keyboard layout that is loaded belongs to the whole Windows session. It
 * stays there when the program ends, and the person finds it among their own. */
static HKL WINAPI
guard_LoadKeyboardLayoutW(LPCWSTR name, UINT flags)
{
    (void)name;
    (void)flags;
    SetLastError(ERROR_ACCESS_DENIED);
    return NULL;
}

static BOOL WINAPI
guard_Shell_NotifyIconW(DWORD message, PNOTIFYICONDATAW data)
{
    (void)message;
    (void)data;
    return FALSE;
}

/* The tests of the registry command make keys at the root of HKEY_CURRENT_USER.
 * For them that root is a key below Software whose name the tool gives. Every
 * other test, and every other root, may read and not write.
 *
 * RegOverridePredefKey would say the same in one call, but Windows takes it
 * back as soon as a program opens the root itself, as "registry delete" does. */
static wchar_t private_key[128];
static HKEY private_root;

static LSTATUS
guarded_root(HKEY *root, REGSAM access)
{
    const REGSAM writes = KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_CREATE_LINK | DELETE | WRITE_DAC | WRITE_OWNER
        | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED;
    /* Any other handle came from an open that passed here. */
    if (((ULONG_PTR)*root & 0x80000000u) == 0) return ERROR_SUCCESS;
    if (*root == HKEY_CURRENT_USER && private_root != NULL) {
        *root = private_root;
        return ERROR_SUCCESS;
    }
    return access & writes ? ERROR_ACCESS_DENIED : ERROR_SUCCESS;
}

static LSTATUS WINAPI
guard_RegOpenKeyExW(HKEY root, LPCWSTR name, DWORD options, REGSAM access, PHKEY result)
{
    LSTATUS status = guarded_root(&root, access);
    return status ? status : REAL(L"advapi32.dll", RegOpenKeyExW)(root, name, options, access, result);
}

static LSTATUS WINAPI
guard_RegCreateKeyExW(HKEY root, LPCWSTR name, DWORD reserved, LPWSTR class_name, DWORD options, REGSAM access,
    const LPSECURITY_ATTRIBUTES security, PHKEY result, LPDWORD disposition)
{
    LSTATUS status = guarded_root(&root, KEY_CREATE_SUB_KEY);
    return status ? status
        : REAL(L"advapi32.dll", RegCreateKeyExW)(root, name, reserved, class_name, options, access, security, result,
            disposition);
}

/* Even this PC by its own name would be a way round the key above. Windows
 * itself refuses what is no name. */
static LSTATUS WINAPI
guard_RegConnectRegistryW(LPCWSTR host, HKEY root, PHKEY result)
{
    return host != NULL && host[wcsspn(host, L"\\")] != 0 ? ERROR_BAD_NETPATH
        : REAL(L"advapi32.dll", RegConnectRegistryW)(host, root, result);
}

__typeof__(bind) *__imp_bind = guard_bind;
__typeof__(connect) *__imp_connect = guard_connect;
__typeof__(NetGetDCName) *__imp_NetGetDCName = NetGetDCName;
__typeof__(MessageBeep) *__imp_MessageBeep = guard_MessageBeep;
__typeof__(OpenClipboard) *__imp_OpenClipboard = guard_OpenClipboard;
__typeof__(LoadKeyboardLayoutW) *__imp_LoadKeyboardLayoutW = guard_LoadKeyboardLayoutW;
__typeof__(Shell_NotifyIconW) *__imp_Shell_NotifyIconW = guard_Shell_NotifyIconW;
__typeof__(RegOpenKeyExW) *__imp_RegOpenKeyExW = guard_RegOpenKeyExW;
__typeof__(RegCreateKeyExW) *__imp_RegCreateKeyExW = guard_RegCreateKeyExW;
__typeof__(RegConnectRegistryW) *__imp_RegConnectRegistryW = guard_RegConnectRegistryW;

static void
close_registry(void)
{
    RegCloseKey(private_root);
    RegDeleteTreeW(HKEY_CURRENT_USER, private_key);
}

__attribute__((constructor)) static void
open_registry(void)
{
    wchar_t name[96];
    DWORD length = GetEnvironmentVariableW(L"MACHTELD_GUARD_REGISTRY", name, sizeof(name) / sizeof(*name));
    if (length == 0) return;
    if (length >= sizeof(name) / sizeof(*name)
        || swprintf(private_key, sizeof(private_key) / sizeof(*private_key), L"Software\\%ls", name) < 0
        || REAL(L"advapi32.dll", RegCreateKeyExW)(HKEY_CURRENT_USER, private_key, 0, NULL, 0, KEY_ALL_ACCESS, NULL,
            &private_root, NULL)) {
        fputs("upstream_guard: no registry key for the tests\n", stderr);
        ExitProcess(3);
    }
    atexit(close_registry);
}
