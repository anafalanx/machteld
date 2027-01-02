/* Shared pre-initialization and library registration for both hosts. */
#undef USE_TCL_STUBS
#include <string.h>
#include <sys/stat.h>
#include "machteld.h"
#include "tk.h"

extern int Registry_Init(Tcl_Interp *interp);     /* Tcl's own Windows packages */
extern int Dde_Init(Tcl_Interp *interp);
extern int Dde_SafeInit(Tcl_Interp *interp);
extern int Cffi_Init(Tcl_Interp *interp);
extern int Machteldgraphviz_Init(Tcl_Interp *interp);
extern int Machteldintervals_Init(Tcl_Interp *interp);
extern int Machteldfiles_Init(Tcl_Interp *interp);
extern int Machteldnetwork_Init(Tcl_Interp *interp);
extern int Machteldencoding_Init(Tcl_Interp *interp);
extern int Machteldresource_Init(Tcl_Interp *interp);

#ifdef MACHTELD_STATIC_SQLITE
#include "sqlite3.h"
extern int Machteldstore_Init(Tcl_Interp *interp); /* src/store.c */
extern int Sqlite3_Init(Tcl_Interp *interp);      /* SQLite's Tcl binding */
#endif
#ifdef MACHTELD_PROC
extern int Machteldproc_Init(Tcl_Interp *interp); /* src/proc.c */
#endif
#ifdef MACHTELD_JSON
extern int Machteldjson_Init(Tcl_Interp *interp); /* src/json.c */
#endif
#ifdef MACHTELD_PS
extern int Machteldps_Init(Tcl_Interp *interp); /* src/ps.c */
#endif
#ifdef MACHTELD_HASH
extern int Machteldhash_Init(Tcl_Interp *interp); /* src/hash.c */
#endif
#ifdef MACHTELD_DIRS
extern int Machtelddirs_Init(Tcl_Interp *interp); /* src/dirs.c */
#endif
#ifdef MACHTELD_HTTP
extern int Machteldhttp_Init(Tcl_Interp *interp); /* src/http.c */
#endif
extern int Machteldaudio_Init(Tcl_Interp *interp);
extern int Machteldsurface_Init(Tcl_Interp *interp);
extern int Machteldpublish_Init(Tcl_Interp *interp); /* src/publish.c */
extern int Machteldlock_Init(Tcl_Interp *interp); /* src/lock.c */
extern int Machteldlog_Init(Tcl_Interp *interp); /* src/log.c */
extern int Machteldclipboard_Init(Tcl_Interp *interp); /* src/clipboard.c */
extern int Machtelddesktop_Init(Tcl_Interp *interp); /* src/desktop.c */
extern int Machteldbrowser_Init(Tcl_Interp *interp); /* src/browser.c */

/* Tcl evaluates this before init.tcl in every interpreter it initializes,
 * also in those of `interp create`. Left alone, Tcl takes its script library
 * from TCL_LIBRARY and Tk's from TK_LIBRARY, and searches for packages in
 * TCLLIBPATH, in the module path variables and in ../lib beside the
 * executable. Another user can often write there, and what is found runs as
 * part of the program. Everything that ships is in the executable, and a
 * program that needs more adds the folder itself.
 *
 * Tcl calls a tclInit command that exists instead of searching for init.tcl
 * on its own. It also announces its two Windows packages there, so this one
 * does the same. auto_path is set before init.tcl runs, because that keeps
 * TCLLIBPATH out, and again afterwards, because init.tcl adds ../lib.
 *
 * tm.tcl is loaded when a module is first looked for, and once more after
 * auto_reset. Each time it asks where the executable is and which variables
 * are set. A command in its own namespace answers, so that ../lib is the
 * embedded one and no variable exists. */
static const char embedded_libraries[] =
    "proc tclInit {} {\n"
    "    rename tclInit {}\n"
    "    global tcl_library tk_library auto_path\n"
    "    set tcl_library " MACHTELD_PAYLOAD "/tcl_library\n"
    "    set tk_library " MACHTELD_PAYLOAD "/tk_library\n"
    "    set auto_path {}\n"
    "    uplevel #0 {source $tcl_library/init.tcl}\n"
    "    set auto_path [list $tcl_library " MACHTELD_PAYLOAD "]\n"
    "    package ifneeded registry 1.3.7 {load {} Registry}\n"
    "    package ifneeded dde 1.4.6 {load {} Dde}\n"
    "    namespace eval ::tcl::tm {}\n"
    "    proc ::tcl::tm::info {question args} {\n"
    "        switch -- $question {\n"
    "            nameofexecutable {return " MACHTELD_PAYLOAD "/bin/machteld.exe}\n"
    "            exists {if {[string match env(* [lindex $args 0]]} {return 0}}\n"
    "        }\n"
    "        tailcall ::info $question {*}$args\n"
    "    }\n"
    "}\n";

static int
require_payload_file(Tcl_Interp *interp, const char *name, const char *message)
{
    Tcl_StatBuf info;
    Tcl_Obj *path = Tcl_NewStringObj(name, -1);
    Tcl_IncrRefCount(path);
    int exists = Tcl_FSStat(path, &info) == 0 && S_ISREG(info.st_mode);
    Tcl_DecrRefCount(path);
    return exists ? TCL_OK : Machteld_EntryError(interp, "payload", message);
}

/* Private accessor for services that read the runtime's own files. In
 * particular, documentation must never select an ambient zipfs mount merely
 * because it happens to contain /reference. */
static int
PayloadRootCmd(void *client_data, Tcl_Interp *interp, int objc,
               Tcl_Obj *const objv[])
{
    (void)client_data;
    (void)objv;
    if (objc != 1) {
        return Machteld_EntryError(interp, "badvalue",
            "wrong # args: should be \"::machteld::PayloadRoot\"");
    }
    Tcl_SetObjResult(interp, Tcl_NewStringObj(MACHTELD_PAYLOAD, -1));
    return TCL_OK;
}

int
Machteld_PreInit(Tcl_Interp *interp)
{
    if (require_payload_file(interp, MACHTELD_PAYLOAD "/tcl_library/init.tcl",
            "embedded Tcl library is missing or corrupt") != TCL_OK ||
            require_payload_file(interp, MACHTELD_PAYLOAD "/tk_library/tk.tcl",
            "embedded Tk library is missing or corrupt") != TCL_OK ||
            require_payload_file(interp, MACHTELD_PAYLOAD "/machteld.tcl",
            "embedded machteld prelude is missing or corrupt") != TCL_OK) {
        return TCL_ERROR;
    }
    (void)Tcl_SetPreInitScript(embedded_libraries);

    /* Tcl has appended the encoding folders beside TCL_LIBRARY and beside the
     * executable. This list is the process's, not the interpreter's. */
    Tcl_Obj *encodings = Tcl_NewStringObj(MACHTELD_PAYLOAD "/tcl_library/encoding", -1);
    Tcl_Obj *search = Tcl_NewListObj(1, &encodings);
    Tcl_IncrRefCount(search);
    int status = Tcl_SetEncodingSearchPath(search);
    Tcl_DecrRefCount(search);
    return status;
}

int
Machteld_RegisterLibs(Tcl_Interp *interp)
{
    if (Tcl_CreateObjCommand(interp, "::machteld::PayloadRoot",
            PayloadRootCmd, NULL, NULL) == NULL) {
        return Machteld_EntryError(interp, "state",
            "cannot register the trusted payload accessor");
    }

    if (Machteldresource_Init(interp) != TCL_OK ||
            Tcl_CreateObjCommand(interp, "::machteld::WrapTemplate",
                Machteld_WrapTemplate, NULL, NULL) == NULL) return TCL_ERROR;
    /* Every interpreter's tclInit announces these two. */
    Tcl_StaticLibrary(NULL, "Registry", Registry_Init, NULL);
    Tcl_StaticLibrary(NULL, "Dde", Dde_Init, Dde_SafeInit);
    Tcl_StaticLibrary(NULL, "Machteldfiles", Machteldfiles_Init, NULL);
    Tcl_StaticLibrary(NULL, "Machteldnetwork", Machteldnetwork_Init, NULL);
    if (Tcl_EvalEx(interp, "package ifneeded machteld::network 1.0 {load {} Machteldnetwork}",
                   -1, TCL_EVAL_GLOBAL) != TCL_OK) return TCL_ERROR;
    Tcl_StaticLibrary(NULL, "Machteldencoding", Machteldencoding_Init, NULL);
    if (Tcl_EvalEx(interp, "package ifneeded machteld::encoding 1.0 {load {} Machteldencoding}",
                   -1, TCL_EVAL_GLOBAL) != TCL_OK) return TCL_ERROR;
    if (Tcl_EvalEx(interp, "package ifneeded machteld::files 1.0 {load {} Machteldfiles}",
                   -1, TCL_EVAL_GLOBAL) != TCL_OK) return TCL_ERROR;
    Tcl_StaticLibrary(NULL, "Cffi", Cffi_Init, NULL);
    if (Tcl_EvalEx(interp, "package ifneeded cffi 2.0.3 {load {} Cffi}",
                   -1, TCL_EVAL_GLOBAL) != TCL_OK) {
        return TCL_ERROR;
    }

#ifdef MACHTELD_STATIC_SQLITE
    if (Machteldstore_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldstore", Machteldstore_Init, NULL);
    /* A NULL interpreter registers the binding without marking it loaded.
     * Its sqlite3 command is created when the program requires the package. */
    Tcl_StaticLibrary(NULL, "Sqlite3", Sqlite3_Init, NULL);
    if (Tcl_EvalEx(interp, "package ifneeded sqlite3 " SQLITE_VERSION
                            " {load {} Sqlite3}", -1, TCL_EVAL_GLOBAL) != TCL_OK) {
        return TCL_ERROR;
    }
#endif

#ifdef MACHTELD_PROC
    /* Process control backed by Windows jobs and explicit child ownership. */
    if (Machteldproc_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldproc", Machteldproc_Init, NULL);
#endif

#ifdef MACHTELD_JSON
    /* JSON conversion directly between bytes and Tcl values. */
    if (Machteldjson_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldjson", Machteldjson_Init, NULL);
#endif

#ifdef MACHTELD_PS
    /* Inspection and signalling for machine processes not owned as children. */
    if (Machteldps_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldps", Machteldps_Init, NULL);
#endif

#ifdef MACHTELD_HASH
    /* Digests, HMAC, and cryptographic random through Windows CNG. */
    if (Machteldhash_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldhash", Machteldhash_Init, NULL);
#endif
#ifdef MACHTELD_DIRS
    /* Native enumeration includes hidden entries and reports unreadable
     * branches rather than silently returning a partial tree. */
    if (Machtelddirs_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machtelddirs", Machtelddirs_Init, NULL);
#endif
#ifdef MACHTELD_HTTP
    /* HTTPS through WinHTTP, including OS certificate and proxy policy. */
    if (Machteldhttp_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldhttp", Machteldhttp_Init, NULL);
#endif
    if (Machteldaudio_Init(interp) != TCL_OK) return TCL_ERROR;
    Tcl_StaticLibrary(interp, "machteldaudio", Machteldaudio_Init, NULL);
    if (Machteldsurface_Init(interp) != TCL_OK) return TCL_ERROR;
    Tcl_StaticLibrary(interp, "machteldsurface", Machteldsurface_Init, NULL);
    if (Machteldpublish_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldpublish", Machteldpublish_Init, NULL);
    if (Machteldlog_Init(interp) != TCL_OK) return TCL_ERROR;
    if (Machteldlock_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldlock", Machteldlock_Init, NULL);
    if (Machteldclipboard_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldclipboard", Machteldclipboard_Init, NULL);
    if (Machteldgraphviz_Init(interp) != TCL_OK) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldgraphviz", Machteldgraphviz_Init, NULL);
    if (Machteldintervals_Init(interp) != TCL_OK) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldintervals", Machteldintervals_Init, NULL);

    if (Machtelddesktop_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machtelddesktop", Machtelddesktop_Init, NULL);
    if (Machteldbrowser_Init(interp) == TCL_ERROR) {
        return TCL_ERROR;
    }
    Tcl_StaticLibrary(interp, "machteldbrowser", Machteldbrowser_Init, NULL);
    /* The prelude registers `package require Tk` against the statically
     * linked Tk. It reads the library's own patch level from this variable,
     * so no hand-maintained literal can drift from what `load {} Tk` provides. */
    if (Tcl_SetVar2Ex(interp, "::machteld::tk_patchlevel", NULL,
            Tcl_NewStringObj(TK_PATCH_LEVEL, -1),
            TCL_GLOBAL_ONLY | TCL_LEAVE_ERR_MSG) == NULL) {
        return Machteld_EntryError(interp, "state",
            "cannot record the linked Tk version");
    }
    Tcl_Obj *prelude = Tcl_NewStringObj(MACHTELD_PAYLOAD "/machteld.tcl", -1);
    Tcl_IncrRefCount(prelude);
    if (Tcl_FSEvalFileEx(interp, prelude, "utf-8") != TCL_OK) {
        Tcl_Obj *detail = Tcl_DuplicateObj(Tcl_GetObjResult(interp));
        Tcl_IncrRefCount(detail);
        Tcl_SetObjResult(interp, Tcl_ObjPrintf(
            "embedded machteld prelude failed: %s", Tcl_GetString(detail)));
        Tcl_SetErrorCode(interp, "MACHTELD", "ENTRY", "payload", NULL);
        Tcl_DecrRefCount(detail);
        Tcl_DecrRefCount(prelude);
        return TCL_ERROR;
    }
    if (Tcl_SetVar2Ex(interp, "::machteld::prelude", NULL, prelude,
            TCL_GLOBAL_ONLY | TCL_LEAVE_ERR_MSG) == NULL) {
        Tcl_DecrRefCount(prelude);
        return Machteld_EntryError(interp, "state",
            "cannot retain the embedded machteld prelude path");
    }
    Tcl_DecrRefCount(prelude);
    return Machteld_EntryGate(interp);
}
