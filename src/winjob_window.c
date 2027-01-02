/* The windows of one supervised job: present one to the user, ask them to close,
 * keep them on a desktop that no user sees, and photograph one. */
#include "winjob.h"
#include "wintext.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <tcl.h> /* Tcl_StringMatch, for titles */

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

typedef struct {
    HWND window;
    DWORD pid, tid;
    HANDLE process;
    RECT rect, work;
    wj_window_facts facts;
} app_window;

typedef struct {
    wj_job *job;
    const wchar_t *filter;
    app_window best;
    int rank;
} window_search;

/* ---- a desktop of our own ----------------------------------------------- */

struct wj_desktop {
    HDESK   handle;
    wchar_t name[384];
};

wj_desktop *wj_desktop_new(const char **err) {
    static volatile LONG last;
    wchar_t station[256], name[64];
    DWORD needed;
    wj_desktop *desktop = (wj_desktop *)calloc(1, sizeof(*desktop));
    if (desktop == NULL) { *err = "out of memory"; return NULL; }
    swprintf(name, 64, L"Machteld-%lu-%ld", GetCurrentProcessId(), InterlockedIncrement(&last));
    if (GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), &needed))
        desktop->handle = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
    if (desktop->handle == NULL) {
        free(desktop);
        *err = "Windows has no room for another desktop, or does not let this user make one";
        return NULL;
    }
    swprintf(desktop->name, 384, L"%ls\\%ls", station, name);
    return desktop;
}

void wj_desktop_free(wj_desktop *desktop) {
    if (desktop == NULL) return;
    CloseDesktop(desktop->handle);
    free(desktop);
}

wchar_t *wj_desktop_name(wj_desktop *desktop) { return desktop->name; }

static HDESK desktop_handle(wj_desktop *desktop) {
    return desktop != NULL ? desktop->handle : GetThreadDesktop(GetCurrentThreadId());
}

/* ---- windows ------------------------------------------------------------ */

/* Hold a handle to the process throughout selection and presentation. Recheck
 * the HWND's owner before acting: windows can disappear during enumeration. */
static int still_owned(wj_job *job, const app_window *w) {
    DWORD pid = 0;
    return GetWindowThreadProcessId(w->window, &pid) == w->tid && pid == w->pid &&
           WaitForSingleObject(w->process, 0) == WAIT_TIMEOUT && wj_job_contains(job, w->process);
}

static int sample(app_window *w) {
    DWORD cloaked = 0;
    HRESULT hr = DwmGetWindowAttribute(w->window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    /* Fail closed when DWM cannot determine the virtual-desktop state. */
    if (FAILED(hr)) return 0;
    if (!GetWindowRect(w->window, &w->rect)) return 0;
    HMONITOR monitor = MonitorFromRect(&w->rect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = { .cbSize = sizeof(info) };
    if (!monitor || !GetMonitorInfoW(monitor, &info)) return 0;
    w->work = info.rcWork;
    /* Require a usable patch of the window on an actual monitor. Bounding the
     * whole desktop would also include gaps between dissimilar monitors. */
    RECT overlap;
    int on_screen = IntersectRect(&overlap, &w->rect, &info.rcWork) &&
                    (LONGLONG)overlap.right - overlap.left >= 32 &&
                    (LONGLONG)overlap.bottom - overlap.top >= 24;
    w->facts.visible = IsWindowVisible(w->window) != FALSE;
    w->facts.iconic = IsIconic(w->window) != FALSE;
    w->facts.cloaked = cloaked != 0;
    w->facts.on_screen = on_screen;
    w->facts.foreground = GetForegroundWindow() == w->window;
    return 1;
}

static int ordinary_window(HWND hwnd) {
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR extended = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    return !(style & WS_CHILD) && !(extended & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) &&
           (!GetWindow(hwnd, GW_OWNER) || (extended & WS_EX_APPWINDOW));
}

typedef struct {
    wj_job *job;
    unsigned posted;
    int failed;
} close_request;

static BOOL CALLBACK request_close(HWND hwnd, LPARAM data) {
    close_request *request = (close_request *)data;
    if (!ordinary_window(hwnd)) return TRUE;
    app_window w = { .window = hwnd };
    w.tid = GetWindowThreadProcessId(hwnd, &w.pid);
    if (!w.tid) return TRUE;
    w.process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, w.pid);
    if (!w.process) return TRUE;
    if (still_owned(request->job, &w)) {
        if (PostMessageW(hwnd, WM_CLOSE, 0, 0)) request->posted++;
        else if (still_owned(request->job, &w)) request->failed = 1;
    }
    CloseHandle(w.process);
    return TRUE;
}

int wj_request_close(wj_job *job, wj_desktop *desktop, unsigned *posted) {
    close_request request = { .job = job };
    SetLastError(ERROR_SUCCESS);
    BOOL ok = EnumDesktopWindows(desktop_handle(desktop), request_close, (LPARAM)&request);
    *posted = request.posted;
    return (!ok && GetLastError() != ERROR_SUCCESS) || request.failed ? -1 : 0;
}

static BOOL CALLBACK consider(HWND hwnd, LPARAM data) {
    window_search *search = (window_search *)data;
    if (!ordinary_window(hwnd)) return TRUE;
    if (search->filter) {
        wchar_t name[256];
        if (!GetClassNameW(hwnd, name, 256) ||
                CompareStringOrdinal(name, -1, search->filter, -1, TRUE) != CSTR_EQUAL) return TRUE;
    } else if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    app_window w = { .window = hwnd };
    w.tid = GetWindowThreadProcessId(hwnd, &w.pid);
    if (!w.tid) return TRUE;
    w.process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, w.pid);
    if (!w.process) return TRUE;
    if (still_owned(search->job, &w) && sample(&w) && (search->filter || w.facts.visible)) {
        int rank = 1 + 16 * !w.facts.cloaked + 8 * w.facts.visible +
                   4 * !w.facts.iconic + 2 * w.facts.on_screen + w.facts.foreground;
        if (rank > search->rank) {
            if (search->best.process) CloseHandle(search->best.process);
            search->best = w;
            search->rank = rank;
            return TRUE;
        }
    }
    CloseHandle(w.process);
    return TRUE;
}

static int fit_size(LONGLONG size, int usable, int minimum) {
    if (size < minimum) return max(usable / 2, min(usable, minimum));
    if (size > usable) return usable;
    return (int)size;
}

static void place_window(const app_window *w) {
    int width = fit_size((LONGLONG)w->rect.right - w->rect.left,
                         w->work.right - w->work.left, 32);
    int height = fit_size((LONGLONG)w->rect.bottom - w->rect.top,
                          w->work.bottom - w->work.top, 24);
    if (width <= 0 || height <= 0) return;
    int x = max(w->work.left, min(w->rect.left, w->work.right - width));
    int y = max(w->work.top, min(w->rect.top, w->work.bottom - height));
    SetWindowPos(w->window, NULL, x, y, width, height,
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
}

int wj_present(wj_job *job, const wchar_t *window_class, wj_presentation *history,
               wj_window_facts *facts, const char **err) {
    *facts = (wj_window_facts){0};
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_ENUMERATE | DESKTOP_READOBJECTS);
    if (!desktop) return 0;
    window_search search = { .job = job, .filter = window_class };
    SetLastError(ERROR_SUCCESS);
    BOOL complete = EnumDesktopWindows(desktop, consider, (LPARAM)&search);
    DWORD error = GetLastError();
    CloseDesktop(desktop);
    app_window *w = &search.best;
    if (!complete) {
        if (w->process) CloseHandle(w->process);
        if (error == ERROR_ACCESS_DENIED) return 0;
        *err = "EnumDesktopWindows failed";
        return -1;
    }
    if (!w->process) return 0;
    if (!still_owned(job, w) || !sample(w) || (!window_class && !w->facts.visible)) goto done;
    if (!history->attention_requested && !w->facts.cloaked) {
        if (w->window != history->prepared_window || w->pid != history->prepared_pid ||
                w->tid != history->prepared_tid) {
            history->prepared_window = w->window;
            history->prepared_pid = w->pid;
            history->prepared_tid = w->tid;
            history->show_requested = 0;
            history->placement_requested = 0;
        }
        /* Queue each operation once. A slow or unresponsive application must
         * not block the caller's UI or accumulate work on every poll. */
        if ((!w->facts.visible || w->facts.iconic) && !history->show_requested && still_owned(job, w)) {
            history->show_requested = 1;
            ShowWindowAsync(w->window, SW_SHOWNOACTIVATE);
        }
        if (w->facts.visible && !w->facts.iconic && !w->facts.on_screen &&
                !history->placement_requested && still_owned(job, w)) {
            history->placement_requested = 1;
            place_window(w);
        }
        /* Read back queued placement before reporting ready. A caller can stop
         * polling at the first ready result; that result must finish the
         * one-time presentation even when the target handled the request now. */
        if (!still_owned(job, w) || !sample(w)) goto done;
        if (w->facts.visible && !w->facts.iconic && !w->facts.cloaked && w->facts.on_screen) {
            history->attention_requested = 1;
            if (!w->facts.foreground && still_owned(job, w) &&
                    !SetForegroundWindow(w->window) && still_owned(job, w)) {
                FLASHWINFO flash = {sizeof(flash), w->window, FLASHW_TRAY, 3, 0};
                FlashWindowEx(&flash);
            }
            w->facts.foreground = GetForegroundWindow() == w->window;
        }
    }
    if (still_owned(job, w)) *facts = w->facts;
done:
    CloseHandle(w->process);
    return 0;
}

/* ---- a photograph ------------------------------------------------------- *
 *
 * Only a thread on the desktop of a window can have it drawn, so a thread of its own
 * does that. It waits for two others, the program and the window manager of Windows,
 * and nothing can call it back from there. So it has a copy of all it needs. When the
 * time is up we leave it behind, and it cleans up when it is through. */

typedef struct {
    HDESK   desktop;
    HWND    window;
    DWORD   patience;
    int     by_program;
    volatile LONG answered; /* the program has; from then on Windows is waited for */
    volatile LONG through;  /* one of the two threads is, so the other one frees this */
    wj_picture picture;
    const char *error;      /* NULL without a picture: the program did not answer */
} photograph;

typedef struct {
    wj_job *job;
    const wchar_t *window_class;
    const char *title;
    HWND found;
} photo_search;

static BOOL CALLBACK photo_consider(HWND hwnd, LPARAM data) {
    photo_search *search = (photo_search *)data;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if (search->window_class != NULL) {
        wchar_t name[256];
        if (!GetClassNameW(hwnd, name, 256) ||
            CompareStringOrdinal(name, -1, search->window_class, -1, TRUE) != CSTR_EQUAL) return TRUE;
    }
    /* Tooltips and the like are meant only when they are asked for. */
    if (search->window_class == NULL && search->title == NULL &&
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return TRUE;
    DWORD pid = 0;
    HANDLE process = GetWindowThreadProcessId(hwnd, &pid)
                         ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (process == NULL) return TRUE;
    int fits = wj_job_contains(search->job, process);
    CloseHandle(process);
    if (fits && search->title != NULL) {
        /* For a window of another process Windows answers this itself, so it
         * does not matter whether that process hangs. */
        wchar_t text[1024] = L"";
        GetWindowTextW(hwnd, text, 1024);
        char *title = mt_wide_to_utf8(text, -1);
        fits = title != NULL && Tcl_StringMatch(title, search->title);
        free(title);
    }
    if (fits) search->found = hwnd;
    return !fits;
}

/* The part of a window that can be seen, in the units of its own pixels. Around
 * it Windows keeps an invisible border to take hold of with the mouse. */
static int visible_part(HWND window, SIZE *whole, RECT *part) {
    RECT own, physical, frame;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!GetWindowRect(window, &physical)) return 0;
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = physical;
    /* A program that knows nothing of scaling draws fewer pixels than are shown. */
    SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(window));
    if (!GetWindowRect(window, &own)) return 0;
    int width = own.right - own.left, height = own.bottom - own.top;
    int wide = physical.right - physical.left, high = physical.bottom - physical.top;
    if (width <= 0 || height <= 0 || wide <= 0 || high <= 0) return 0;
    *whole = (SIZE){ width, height };
    RECT all = { 0, 0, width, height };
    RECT seen = { MulDiv(frame.left - physical.left, width, wide), MulDiv(frame.top - physical.top, height, high),
                  MulDiv(frame.right - physical.left, width, wide), MulDiv(frame.bottom - physical.top, height, high) };
    if (!IntersectRect(part, &all, &seen)) *part = all;
    return 1;
}

static void take_picture(photograph *p) {
    SIZE whole;
    RECT part;
    HDC dc = NULL;
    HBITMAP bitmap = NULL;
    void *bits = NULL;
    if (!visible_part(p->window, &whole, &part)) return;
    p->error = "Windows cannot draw the window";
    BITMAPINFO info = { .bmiHeader = { .biSize = sizeof(info.bmiHeader), .biWidth = whole.cx, .biHeight = -whole.cy,
                                       .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB } };
    dc = CreateCompatibleDC(NULL);
    if (dc != NULL) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ before = bitmap != NULL ? SelectObject(dc, bitmap) : NULL;
    BOOL drawn = before != NULL && PrintWindow(p->window, dc, p->by_program ? 0 : PW_RENDERFULLCONTENT);
    /* For a picture Windows has the window painted at once. Tcl looks whether there is
     * a message, and then waits for it in a second step. When it has seen that there is
     * something to paint, and the picture sees to that in between, no message comes:
     * the program stands still, with all its timers, until somebody touches it. On a
     * desktop that nobody sees, that is for ever. So give it a message. */
    PostMessageW(p->window, WM_NULL, 0, 0);
    if (drawn) {
        GdiFlush();
        wj_picture picture = { .width = part.right - part.left, .height = part.bottom - part.top };
        picture.size = ((size_t)picture.width * 3 + 1) * (size_t)picture.height;
        unsigned char *out = picture.pixels = (unsigned char *)malloc(picture.size);
        for (LONG y = part.top; out != NULL && y < part.bottom; y++) {
            const unsigned char *in = (const unsigned char *)bits + ((size_t)y * (size_t)whole.cx + (size_t)part.left) * 4;
            *out++ = 0;
            for (LONG x = part.left; x < part.right; x++, in += 4) {
                *out++ = in[2];
                *out++ = in[1];
                *out++ = in[0];
            }
        }
        p->error = picture.pixels != NULL ? NULL : "out of memory";
        p->picture = picture;
    }
    if (before != NULL) SelectObject(dc, before);
    if (bitmap != NULL) DeleteObject(bitmap);
    if (dc != NULL) DeleteDC(dc);
}

static DWORD WINAPI photo_thread(LPVOID arg) {
    photograph *p = (photograph *)arg;
    DWORD_PTR answer;
    p->error = "the window is gone";
    if (SetThreadDesktop(p->desktop)) {
        /* A program may be busy with something else for a while, that is no failure. */
        if (SendMessageTimeoutW(p->window, WM_NULL, 0, 0, SMTO_NORMAL, p->patience, &answer)) {
            InterlockedExchange(&p->answered, 1);
            take_picture(p);
        } else if (IsWindow(p->window)) {
            p->error = NULL;
        }
    }
    if (InterlockedExchange(&p->through, 1)) { free(p->picture.pixels); free(p); }
    return 0;
}

wj_photo wj_photograph(wj_job *job, wj_desktop *desktop, const wchar_t *window_class, const char *title,
                       int by_program, unsigned long patience_ms, wj_picture *picture, const char **err) {
    photo_search search = { .job = job, .window_class = window_class, .title = title };
    EnumDesktopWindows(desktop_handle(desktop), photo_consider, (LPARAM)&search); /* from the top down */
    if (search.found == NULL) return WJ_PHOTO_NO_WINDOW;
    photograph *p = (photograph *)calloc(1, sizeof(*p));
    HANDLE thread = NULL;
    if (p != NULL) {
        p->desktop = desktop_handle(desktop);
        p->window = search.found;
        p->patience = patience_ms;
        p->by_program = by_program;
        thread = CreateThread(NULL, 0, photo_thread, p, 0, NULL);
    }
    if (thread == NULL) { free(p); *err = "out of memory"; return WJ_PHOTO_FAILED; }
    DWORD ended = WaitForSingleObject(thread, patience_ms);
    CloseHandle(thread);
    if (ended != WAIT_OBJECT_0) {
        /* Who has not come to an end? The program, when it has not answered, or when
         * Windows has come to think that it hangs: then it does so while it paints. */
        int windows = p->answered && !by_program && !IsHungAppWindow(search.found);
        if (!InterlockedExchange(&p->through, 1)) return windows ? WJ_PHOTO_BUSY : WJ_PHOTO_HUNG;
    }
    wj_photo result = p->picture.pixels != NULL ? WJ_PHOTO_DONE : p->error == NULL ? WJ_PHOTO_HUNG : WJ_PHOTO_FAILED;
    *picture = p->picture;
    *err = p->error;
    free(p);
    return result;
}
