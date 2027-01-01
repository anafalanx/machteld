/* Windows console host for opted-in programs and the interactive REPL.
 * It requires a Unicode, static Tcl/Tk build. */
#undef USE_TCL_STUBS
#include "tk.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef WIN32_LEAN_AND_MEAN
#include <locale.h>
#include <tchar.h>
#include <stdlib.h>
#include "machteld.h"
#include "wintext.h"

#if defined(__GNUC__)
int _CRT_glob = 0; /* keep the mingw CRT from glob-expanding argv */
#endif

static int Machteld_AppInit(Tcl_Interp *interp);

#ifndef MACHTELD_WRAPPED_APP
/* Tcl_Main takes the first word for the program when it has no dash, and
 * leaves the words after it in ::argv. This takes the place of a word that
 * the host has understood itself. */
static TCHAR understood[] = _T("machteld");

/* Select a matching sibling of the actual process image. argv[0] and the
 * working directory are caller-controlled and cannot identify the host.
 * Returns whether there is one. */
static int
select_companion(void)
{
    WCHAR image[32768];
    DWORD length = GetModuleFileNameW(NULL, image, (DWORD)(sizeof(image) / sizeof(*image)));
    if (!length || length >= sizeof(image) / sizeof(*image)) {
        Machteld_Refuse(1, L"cannot resolve the Windows host image path");
    }
    WCHAR *base = wcsrchr(image, L'\\');
    base = base ? base + 1 : image;
    WCHAR *extension = wcsrchr(base, L'.');
    if (!extension || extension == base || _wcsicmp(extension, L".exe") != 0 ||
            _wcsicmp(base, L"machteld.exe") == 0) return 0;
    wcscpy(extension, L".tcl");
    DWORD attributes = GetFileAttributesW(image);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return 0;
        Machteld_Refuse(1, L"cannot inspect the companion script %ls (Windows error %lu)", image, error);
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) return 0;
    char *path = mt_wide_to_utf8(image, -1);
    if (!path) {
        Machteld_Refuse(1, L"cannot represent the companion script path %ls in Tcl", image);
    }
    for (char *p = path; *p; ++p) if (*p == '\\') *p = '/';
    Tcl_SetStartupScript(Tcl_NewStringObj(path, -1), "utf-8");
    free(path);
    Machteld_SetHostMode(MACHTELD_HOST_COMPANION);
    return 1;
}

/* The first word is a verb, with or without two dashes, or it names a program.
 * A file with a verb's name does not change that: ./pack names the file. */
static void
select_verb(int argc, TCHAR **argv)
{
    static const struct {
        const WCHAR *word;
        const char *command;
    } verbs[] = {
        {L"check", "::machteld::CheckHost"},
        {L"docs", "::machteld::DocsHost"},
        {L"help", "::machteld::help"},
        {L"manifest", "::machteld::ManifestHost"},
        {L"pack", "::machteld::PackArchive"},
        {L"version", "::machteld::VersionHost"},
        {L"wrap", "::machteld::wrap"}
    };
    DWORD mode;
    const WCHAR *given = argc >= 2 ? argv[1] : L"";
    if (argc < 2 && GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)) return;
    if (*given == L'\0' || wcscmp(given, L"-") == 0) {
        Machteld_Refuse(MACHTELD_EXIT_USAGE, L"no program to run: name a program file."
            L" Programs are not read from standard input, and the prompt needs a console.");
    }
    const WCHAR *word = wcsncmp(given, L"--", 2) == 0 ? given + 2 : given;
    if (wcscmp(given, L"-h") == 0 || wcscmp(given, L"-?") == 0 || wcscmp(given, L"/?") == 0) word = L"help";
    if (wcscmp(word, L"project") == 0) {
        Machteld_Refuse(MACHTELD_EXIT_USAGE, L"%ls: the X language left Machteld with version 31;"
            L" 0.51 is the last version with it", given);
    }
    size_t i = 0, count = sizeof(verbs) / sizeof(*verbs);
    while (i < count && wcscmp(word, verbs[i].word) != 0) i++;
    if (i == count) {
        if (*given != L'-') return;
        Machteld_Refuse(MACHTELD_EXIT_USAGE,
            L"unknown option \"%ls\"; machteld.exe --help shows what there is", given);
    }
    Machteld_SetHostVerb(verbs[i].command);
    argv[1] = understood;
}
#endif

/*
 * _tmain -- console entry (wmain under -municode). Mount the zip appended to
 * this executable, select what to run, then hand off to Tcl_Main. argv[1..]
 * reach the interpreter as $argv.
 */
int
_tmain(
    int argc,
    TCHAR *argv[])
{
    setlocale(LC_ALL, "C");
    Machteld_ContainFaults();
    for (TCHAR *p = argv[0]; *p != '\0'; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }

#ifdef MACHTELD_WRAPPED_APP
    /* An application argument is never a Tcl startup selector. */
    Tcl_SetStartupScript(Tcl_NewStringObj("machteld-wrapped-entry", -1), "utf-8");
    Machteld_SetHostMode(MACHTELD_HOST_WRAPPED);
    int wrapped = 1;
#else
    /* A previously captured archive worker must still verify its supplied
     * generation, even if a sibling script was installed in the meantime. */
    if (argc >= 2 && _tcscmp(argv[1], _T("--machteld-generation")) == 0) {
        Machteld_SetHostMode(MACHTELD_HOST_GENERATION);
        argv[1] = understood;
    } else if (!select_companion()) {
        select_verb(argc, argv);
    }
    int wrapped = 0;
#endif
    Tcl_FindExecutable(NULL);
    if (Machteld_MountImage(wrapped) != TCL_OK) {
        Machteld_Refuse(1, L"the executable cannot be read or has lost its embedded runtime payload");
    }
    /* The mount is there; this finds the script library and encodings in it. */
    TclZipfs_AppHook(&argc, &argv);

    /* Not Tcl_Main: that macro puts Tcl's own panic procedure in place. */
    Tcl_MainEx(argc, argv, Machteld_AppInit, Tcl_CreateInterp());
    return 0; /* Tcl_MainEx does not return; silences a warning. */
}

/*
 * Machteld_AppInit -- console per-interpreter init: Tcl core, Tk registered as a
 * static package for on-demand loading, then register the native libraries and
 * prelude.
 */
static int
Machteld_AppInit(
    Tcl_Interp *interp)
{
    Machteld_WatchStack(interp);
    if (Machteld_PreInit(interp) != TCL_OK) {
        Machteld_Fatal(interp);
    }
    if (Tcl_Init(interp) == TCL_ERROR) {
        Machteld_Fatal(interp);
    }

    /*
     * Tk on demand: register the static Tk library with interp = NULL -- available
     * to load but NOT initialized here, so a script pulls a GUI up in-process only
     * when it asks (via `load {} Tk`, or `package require Tk` as wired in the
     * prelude). Passing a real interp here would mark Tk "loaded" without
     * initializing it, and the later on-demand load would then no-op -- hence NULL.
     */
    Tcl_StaticLibrary(NULL, "Tk", Tk_Init, Tk_SafeInit);

    /* Native libraries + the prelude are shared with the GUI host. */
    if (Machteld_RegisterLibs(interp) != TCL_OK) {
        Machteld_Fatal(interp);
    }
    return TCL_OK;
}
