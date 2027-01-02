/* `watch` against a Windows that this file makes up. It hands over changes,
 * losses and failures in the order that a check needs. With real files nobody can
 * arrange a full buffer, or a rename whose two halves come in separate reads.
 * Includes the authored implementation; no production test switches. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The read that `watch` has issued last, and how it ended. */
static struct {
    HANDLE issued;
    char *buffer;
    DWORD size;
    OVERLAPPED *ov;
    DWORD bytes, error;
} request;

static BOOL fake_read(HANDLE dir, void *buffer, DWORD size, BOOL tree, DWORD filter, DWORD *got,
                      OVERLAPPED *ov, LPOVERLAPPED_COMPLETION_ROUTINE done) {
    (void)dir; (void)tree; (void)filter; (void)got; (void)done;
    request.buffer = (char *)buffer;
    request.size = size;
    request.ov = ov;
    SetEvent(request.issued);
    return TRUE;
}
static BOOL fake_result(HANDLE file, OVERLAPPED *ov, DWORD *got, BOOL wait) {
    if (ov != request.ov) return GetOverlappedResult(file, ov, got, wait);
    *got = request.bytes;
    if (request.error == ERROR_SUCCESS) return TRUE;
    SetLastError(request.error);
    return FALSE;
}

/* A read waits a quarter of a second for the second half of a rename. On a full
 * processor the thread that hands it over can take longer. So the clock stands
 * still while it is on its way. */
static volatile LONG clock_stands;
static ULONGLONG fake_clock(void) {
    static ULONGLONG since;
    if (!clock_stands) since = GetTickCount64();
    return since;
}

#define ReadDirectoryChangesW fake_read
#define GetOverlappedResult fake_result
#define GetTickCount64 fake_clock
#ifndef WATCH_SOURCE
#define WATCH_SOURCE "../../src/proc.c"
#endif
#include WATCH_SOURCE

static Tcl_Interp *interp;
static int failures;

static void check(const char *name, int condition) {
    printf("%s %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) failures++;
}
static const char *eval(const char *script) {
    (void)Tcl_EvalEx(interp, script, -1, TCL_EVAL_GLOBAL);
    return Tcl_GetStringResult(interp);
}
static void expect(const char *name, const char *script, const char *wanted) {
    const char *got = eval(script);
    int same = strcmp(got, wanted) == 0;
    check(name, same);
    if (!same) printf("     got %.400s\n     not %.400s\n", got, wanted);
}

/* End the read that is under way. */
static void finish(DWORD bytes, DWORD error) {
    request.bytes = bytes;
    request.error = error;
    SetEvent(request.ov->hEvent);
}
static int next_read(void) { return WaitForSingleObject(request.issued, 5000) == WAIT_OBJECT_0; }

/* One record at `at`. Returns where the next one goes, or 0 when it is full. */
static DWORD put_record(DWORD at, DWORD *last, DWORD action, const wchar_t *name, DWORD length) {
    FILE_NOTIFY_INFORMATION record = { .Action = action, .FileNameLength = length * sizeof(wchar_t) };
    const DWORD header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
    DWORD end = at + ((header + record.FileNameLength + 3) & ~3u);
    if (end > request.size) return 0;
    if (at > 0) {
        DWORD distance = at - *last;
        memcpy(request.buffer + *last, &distance, sizeof(distance));
    }
    memcpy(request.buffer + at, &record, header);
    memcpy(request.buffer + at + header, name, record.FileNameLength);
    *last = at;
    return end;
}

/* Changes as a text: + made, - deleted, ~ changed, < old name, > new name, each
 * with a name; a | begins the next read. */
static void tell(const char *changes) {
    DWORD at = 0, last = 0;
    if (!next_read()) { check("the watch reads on", 0); return; }
    while (*changes) {
        if (*changes == ' ') { changes++; continue; }
        if (*changes == '|') {
            finish(at, ERROR_SUCCESS);
            at = 0;
            changes++;
            if (!next_read()) { check("the watch reads on", 0); return; }
            continue;
        }
        static const char signs[] = "+-~<>";
        DWORD action = (DWORD)(strchr(signs, *changes++) - signs) + 1, length = 0;
        wchar_t name[32];
        while (*changes && *changes != ' ' && length < 32) name[length++] = (unsigned char)*changes++;
        at = put_record(at, &last, action, name, length);
    }
    finish(at, ERROR_SUCCESS);
}
static DWORD WINAPI tell_later(void *changes) {
    Sleep(60);
    tell((const char *)changes);
    return 0;
}

/* Wait until so many changes, or any loss or failure, are known to `watch`. */
static void settled(int pending) {
    char script[200];
    snprintf(script, sizeof(script), "set i [::machteld::watch info $w]; expr {[dict get $i pending] >= %d || "
             "([dict get $i dropped] || [dict get $i failed]) && %d == 0}", pending, pending);
    for (int i = 0; i < 1000 && strcmp(eval(script), "1") != 0; i++) Sleep(5);
}

int main(int argc, char **argv) {
    (void)argc;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    request.issued = CreateEventW(NULL, FALSE, FALSE, NULL);
    Tcl_FindExecutable(argv[0]);
    interp = Tcl_CreateInterp();
    eval("namespace eval ::machteld {}");
    if (Machteldproc_Init(interp) != TCL_OK) return 2;
    eval("set w [::machteld::watch start .]");
    eval("proc take {args} { ::machteld::watch read $::w -timeout 5s {*}$args }");

    /* What became of each path, whatever happened in between. */
    static const struct { const char *name, *changes; int count; const char *rows; } cases[] = {
        { "deleted and made again: it is there", "-a +a", 2, "{path a action modified}" },
        { "deleted, made again and written", "-a +a ~a ~a", 4, "{path a action modified}" },
        { "made and written", "+a ~a ~a", 3, "{path a action added}" },
        { "written and deleted", "~a -a", 2, "{path a action removed}" },
        { "made and deleted", "+a ~a -a", 3, "{path a action removed}" },
        { "deleted, made and deleted again", "-a +a -a", 3, "{path a action removed}" },
        { "every path once, in the order of their first change", "~b ~a ~b +c", 4,
          "{path b action modified} {path a action modified} {path c action added}" },
        { "renamed", "<a >b", 2, "{path b action renamed from a}" },
        { "changed, renamed and changed", "~a <a >b ~b", 4, "{path b action renamed from a}" },
        { "renamed twice", "<a >b <b >c", 4, "{path b action removed} {path c action renamed from a}" },
        { "renamed and back", "<a >b <b >a", 4, "{path a action modified} {path b action removed}" },
        { "renamed and deleted", "<a >b -b", 3, "{path a action removed} {path b action removed}" },
        { "the old name used again", "<a >b +a", 3, "{path a action modified} {path b action added}" },
        { "two names exchanged", "<a >t <b >a <t >b", 6,
          "{path a action modified} {path t action removed} {path b action modified}" },
        { "saved by way of a second file", "+t ~t -a <t >a", 5, "{path t action removed} {path a action modified}" },
        { "a new name without the old one", ">b", 1, "{path b action added}" },
        { "a rename told in two reads", "<a | >b", 2, "{path b action renamed from a}" },
        /* Windows mixes renames that happen in different folders at the same time. */
        { "two renames at once, one after the other", "<x/a <y/b >x/c >y/d", 4,
          "{path x/c action renamed from x/a} {path y/d action renamed from y/b}" },
        { "two renames at once, one within the other", "<x/a <y/b >y/d >x/c", 4,
          "{path y/d action renamed from y/b} {path x/c action renamed from x/a}" },
        { "two renames at once, in a folder and above it", "<a <x/a >b >x/b", 4,
          "{path b action renamed from a} {path x/b action renamed from x/a}" },
        { "two renames at once, told in two reads", "<x/a <y/b >y/d | >x/c", 4,
          "{path y/d action renamed from y/b} {path x/c action renamed from x/a}" },
        { "an old and a new name in different folders", "<x/a >y/b", 2,
          "{path x/a action removed} {path y/b action added}" },
        { "a folder by its short name, then by its long one", "<LONGFO~1/a >longfolder/b", 2,
          "{path longfolder/b action renamed from LONGFO~1/a}" },
        { "the same, with a rename in another folder", "<longfolder/a <x/c >x/d >LONGFO~1/b", 4,
          "{path x/d action renamed from x/c} {path LONGFO~1/b action renamed from longfolder/a}" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        tell(cases[i].changes);
        settled(cases[i].count);
        expect(cases[i].name, "take", cases[i].rows);
    }
    tell("-a +a <a >b");
    settled(4);
    expect("-raw gives every change as Windows told it", "take -raw",
           "{path a action removed} {path a action added} {path a action renamed-old} {path b action renamed-new}");

    /* The second half of a rename can come after the read has begun. */
    tell("~c <a");
    settled(2);
    (void)fake_clock();
    clock_stands = 1;
    HANDLE later = CreateThread(NULL, 0, tell_later, (void *)">b", 0, NULL);
    expect("a read waits for the other half of a rename", "take",
           "{path c action modified} {path b action renamed from a}");
    WaitForSingleObject(later, INFINITE);
    CloseHandle(later);
    tell("<x/a <y/b >y/d");
    settled(3);
    later = CreateThread(NULL, 0, tell_later, (void *)">x/c", 0, NULL);
    expect("also when it is not the last change so far", "take",
           "{path y/d action renamed from y/b} {path x/c action renamed from x/a}");
    clock_stands = 0;
    WaitForSingleObject(later, INFINITE);
    CloseHandle(later);
    tell("<a");
    settled(1);
    expect("an old name that never gets a new one is gone", "take", "{path a action removed}");

    /* Windows tells in two ways that it lost changes. Neither ends the watch. */
    static const DWORD losses[] = { ERROR_SUCCESS, ERROR_NOTIFY_ENUM_DIR };
    for (size_t i = 0; i < 2; i++) {
        tell("+a");
        if (next_read()) finish(0, losses[i]);
        tell("+b");
        settled(2);
        expect("a loss is told, with all that was not lost", "take",
               "{path {} action overflow count 1} {path a action added} {path b action added}");
        expect("the watch goes on after it", "list [dict get [::machteld::watch info $w] failed] "
               "[dict get [::machteld::watch info $w] dropped]", "0 0");
    }

    /* Ten thousand changes at once, the most that one save of a large project
     * does, fit in what Windows keeps between two reads. */
    DWORD at = 0, last = 0;
    if (next_read()) {
        for (int i = 0; i < 10000; i++) {
            wchar_t name[48];
            int length = _snwprintf(name, 48, L"a folder/a file with an ordinary name %04d", i);
            at = put_record(at, &last, FILE_ACTION_ADDED, name, (DWORD)length);
            if (at == 0) break;
        }
        check("ten thousand changes fit between two reads", at > 0);
        finish(at, ERROR_SUCCESS);
        settled(at > 0 ? 10000 : 0);
        expect("and each of them is told", "set rows [take]; list [llength $rows] [lindex $rows end]",
               "10000 {path {a folder/a file with an ordinary name 9999} action added}");
    }

    /* Nobody reads: what is kept is limited by its size. What came first stays. */
    static wchar_t longest[32000];
    for (size_t i = 0; i < 32000; i++) longest[i] = L'x';
    int sent = 0;
    for (int rounds = 0; rounds < 80 && next_read(); rounds++) {
        for (at = 0; at < request.size;) {
            longest[0] = (wchar_t)(L'a' + rounds % 26);
            DWORD next = put_record(at, &last, FILE_ACTION_MODIFIED, longest, 32000);
            if (next == 0) break;
            at = next;
            sent++;
        }
        finish(at, ERROR_SUCCESS);
    }
    if (next_read()) finish(0, ERROR_SUCCESS);
    /* The watch issues its next read before it stores what came with the last
     * one. So all of it has to be counted, with the loss at the end. */
    char all[160];
    snprintf(all, sizeof(all), "set i [::machteld::watch info $w]; "
             "expr {[dict get $i pending] + [dict get $i dropped] == %d}", sent + 1);
    for (int i = 0; i < 2000 && strcmp(eval(all), "1") != 0; i++) Sleep(5);
    expect("every change is kept or counted", all, "1");
    expect("a watch that nobody reads keeps no more than 32 MiB", "set n [dict get [::machteld::watch info $w] pending];"
           "expr {$n > 900 && $n * 32000 <= 32 * 1024 * 1024}", "1");
    expect("and tells how many it dropped", "set rows [take -raw]; set lost [lindex $rows 0];"
           "expr {[dict get $lost action] eq {overflow} && [dict get $lost count] > 200 && "
           "[llength $rows] == $n + 1 && [string index [dict get [lindex $rows 1] path] 0] eq {a}}", "1");
    tell("+a");
    settled(1);
    expect("after that it has room again", "take", "{path a action added}");

    /* A watch that fails tells first what it knew. */
    tell("+a");
    if (next_read()) finish(0, ERROR_ACCESS_DENIED);
    for (int i = 0; i < 1000 && strcmp(eval("dict get [::machteld::watch info $w] failed"), "1") != 0; i++) Sleep(5);
    expect("what came before a failure is told", "take", "{path a action added}");
    expect("then the failure, every time", "list [catch {take}] [catch {take}] $::errorCode", "1 1 {MACHTELD WATCH oserror}");
    eval("::machteld::watch close $w; set w [::machteld::watch start .]");

    /* A record that reaches beyond its buffer. */
    if (next_read()) {
        static const wchar_t name[] = L"abcdef";
        at = put_record(0, &last, FILE_ACTION_ADDED, name, 6);
        DWORD far_too_long = 1 << 20;
        memcpy(request.buffer + offsetof(FILE_NOTIFY_INFORMATION, FileNameLength), &far_too_long, sizeof(far_too_long));
        finish(at, ERROR_SUCCESS);
    }
    expect("a record that cannot be right ends the watch", "list [catch {take}] $::errorCode", "1 {MACHTELD WATCH oserror}");

    Tcl_DeleteInterp(interp); /* with a watch still open */
    Tcl_Finalize();
    printf("watch: %d failures\n", failures);
    return failures ? 1 : 0;
}
