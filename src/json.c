/*
 * json.c -- ::machteld::json encode|decode. The READER stands on the pinned
 * yyjson core (plan-machteld-015); the EMITTER is machteld's own, unchanged --
 * its byte choices (escape table, lowercase \u%04x, the postcode rule) are
 * contract behavior no vendored writer is asked to reproduce. Checked against
 * the JSONTestSuite corpus kept under test/.
 *
 * THE MAPPING, which is the hard part rather than the parsing. Tcl has no type
 * tags, so JSON's types do not survive a plain round trip unaided:
 *
 *   decode:  null -> ""      true -> 1      false -> 0
 *            number -> its LITERAL TEXT, so nothing is lost to a double and
 *                      Tcl 9's bignums keep huge integers exact
 *            string -> the string;  array -> a list;  object -> a dict
 *
 *   encode:  a value is emitted as a NUMBER only if it is already a valid JSON
 *            number literal, exactly as written. Everything else is a string.
 *
 * That last rule is the postcode rule. `string is integer` would call "01234"
 * a number and emit it as 1234 -- the exact silent corruption a type system
 * exists to prevent. A leading zero is not a valid JSON number, so "01234"
 * stays a quoted string and the postcode survives. The cost, stated plainly:
 * a string that happens to look like a number ("1.5") encodes as a number, and
 * booleans and nulls do not round-trip in PLAIN mode. Both are documented in
 * the contract; the typed mode exists for programs that need more.
 *
 * One ruled tightening against the old hand parser (plan-machteld-015, the J1
 * table): an unpaired \uD800-class surrogate escape used to decode to U+FFFD;
 * it is now a parse error. machteld does not manufacture replacement
 * characters from broken input, the wire never legally carries lone
 * surrogates, and the affected JSONTestSuite cases are implementation-defined
 * by the suite's own charter.
 */
#undef USE_TCL_STUBS
#include "machteld.h"
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "yyjson.h"
#include <float.h>

#if defined(MACHTELD_YYJSON_012_FAST) && MACHTELD_YYJSON_012_FAST && \
    YYJSON_VERSION_HEX == 0x000C00 && defined(YYJSON_DISABLE_FAST_FP_CONV) && \
    !YYJSON_DISABLE_FAST_FP_CONV && defined(YYJSON_DISABLE_NON_STANDARD) && !YYJSON_DISABLE_NON_STANDARD && \
    defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && \
    !defined(__FAST_MATH__) && !defined(_M_FP_FAST) && \
    FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021
#define MACHTELD_BOUNDED_BINARY64 1
#include <fenv.h>
#include <math.h>
#include <stdint.h>
#include <xmmintrin.h>
#endif

/* Nesting cap. JSONTestSuite deliberately includes 100000-deep input; yyjson
 * parses iteratively so nothing can smash a stack, but the CONTRACT caps the
 * depth of what a machteld program receives ("depth is capped, not crashed"),
 * and the doc-to-Tcl walk below is recursive besides. 512 is far past any real
 * document and leaves the i_structure_500_nested_arrays case
 * (implementation-defined) decoding successfully, exactly as before. */
#define JSON_MAX_DEPTH 512

static int JsonErr(Tcl_Interp *interp, const char *code, const char *msg);

/* Tcl's string representation is modified UTF-8 (notably C0 80 for NUL).
 * JSON strings and member names use real UTF-8. Keep this boundary explicit:
 * a lone surrogate must fail, never become replacement text or invalid JSON. */
/* Standard UTF-8 and Tcl's encoding agree for nonzero ASCII bytes. */
static int JsonAsciiString(const char *text, Tcl_Size length) {
    const uint64_t ones = UINT64_C(0x0101010101010101);
    const uint64_t high = UINT64_C(0x8080808080808080);
    while (length >= (Tcl_Size)sizeof(uint64_t)) {
        uint64_t word;
        memcpy(&word, text, sizeof(word));
        /* With no high bits, subtracting one per byte identifies NUL. */
        if (((word | (word - ones)) & high) != 0) return 0;
        text += sizeof(word);
        length -= sizeof(word);
    }
    while (length-- > 0) {
        unsigned char byte = (unsigned char)*text++;
        if (byte == 0 || byte >= 0x80) return 0;
    }
    return 1;
}

/* Borrow ASCII directly while the caller holds value. All other inputs
 * use the strict conversion in bytes. The caller frees bytes in both cases. */
static int JsonStringBytes(Tcl_Obj *value, Tcl_DString *bytes, const char **data, Tcl_Size *size) {
    Tcl_Size length;
    const char *text = Tcl_GetStringFromObj(value, &length);
    Tcl_DStringInit(bytes);
    if (JsonAsciiString(text, length)) {
        *data = text;
        *size = length;
        return TCL_OK;
    }
    Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
    if (utf8 == NULL) return TCL_ERROR;
    int status = Tcl_UtfToExternalDStringEx(NULL, utf8, text, length,
        TCL_ENCODING_START | TCL_ENCODING_END | TCL_ENCODING_PROFILE_STRICT,
        bytes, NULL);
    Tcl_FreeEncoding(utf8);
    if (status == TCL_OK) {
        *data = Tcl_DStringValue(bytes);
        *size = Tcl_DStringLength(bytes);
    }
    return status;
}

static yyjson_mut_val *JsonMutString(yyjson_mut_doc *doc, Tcl_Obj *value,
                                    const char **err) {
    Tcl_DString bytes;
    const char *data;
    Tcl_Size size;
    if (JsonStringBytes(value, &bytes, &data, &size) != TCL_OK) {
        Tcl_DStringFree(&bytes);
        *err = "string contains an unpaired Unicode surrogate";
        return NULL;
    }
    yyjson_mut_val *node = yyjson_mut_strncpy(doc, data, (size_t)size);
    Tcl_DStringFree(&bytes);
    if (node == NULL) *err = "out of memory";
    return node;
}

static Tcl_Obj *JsonTclString(const char *text, size_t length) {
    if (memchr(text, '\0', length) == NULL) {
        return Tcl_NewStringObj(text, (Tcl_Size)length);
    }
    /* Tcl dictionary hashing uses its canonical modified UTF-8 form. Merely
     * putting raw NUL bytes in Tcl_NewStringObj produces a key that ordinary
     * Tcl "a\0b" cannot look up, even though the displayed text is identical. */
    Tcl_Encoding utf8 = Tcl_GetEncoding(NULL, "utf-8");
    Tcl_DString value;
    Tcl_DStringInit(&value);
    if (utf8 == NULL || Tcl_ExternalToUtfDStringEx(NULL, utf8, text,
            (Tcl_Size)length, TCL_ENCODING_START | TCL_ENCODING_END |
            TCL_ENCODING_PROFILE_STRICT, &value, NULL) != TCL_OK) {
        Tcl_Panic("invalid UTF-8 in a validated JSON string");
    }
    Tcl_FreeEncoding(utf8);
    Tcl_Obj *result = Tcl_NewStringObj(Tcl_DStringValue(&value), Tcl_DStringLength(&value));
    Tcl_DStringFree(&value);
    return result;
}

/* Structure comes from what the VALUE IS, never from what its text looks like
 * (see json_emit). Tcl 9 has two list-shaped representations: the registered
 * "list" type and the unregistered "arithseries" type that `lseq` produces,
 * which can only be recognized by name. Both are arrays here. */
static int json_dict_typed(Tcl_Obj *v) {
    static const Tcl_ObjType *dictType = NULL;
    if (dictType == NULL) dictType = Tcl_GetObjType("dict");
    return v->typePtr != NULL && v->typePtr == dictType;
}

static int json_list_typed(Tcl_Obj *v) {
    static const Tcl_ObjType *listType = NULL;
    if (listType == NULL) listType = Tcl_GetObjType("list");
    const Tcl_ObjType *t = v->typePtr;
    if (t == NULL) return 0;
    if (t == listType) return 1;
    return t->name != NULL && strcmp(t->name, "arithseries") == 0;
}

/* Walk one yyjson value into the plain-mode Tcl mapping. NUMBER_AS_RAW makes
 * every number arrive as its LITERAL TEXT, which is the old parser's exact
 * behavior: nothing is lost to a double, Tcl 9's bignums keep 40-digit
 * integers, re-encoding is byte-identical. Duplicate object keys are walked
 * in wire order into Tcl_DictObjPut, so the last one wins -- also exactly as
 * before. Returns NULL with *depthErr set on a depth breach. */
static Tcl_Obj *yy_to_tcl(yyjson_val *v, int depth, int *depthErr) {
    if (depth >= JSON_MAX_DEPTH) {
        *depthErr = 1;
        return NULL;
    }
    switch (yyjson_get_type(v)) {
        case YYJSON_TYPE_NULL:
            return Tcl_NewObj();
        case YYJSON_TYPE_BOOL:
            return Tcl_NewIntObj(yyjson_get_bool(v) ? 1 : 0);
        case YYJSON_TYPE_RAW:
            return Tcl_NewStringObj(yyjson_get_raw(v),
                                    (Tcl_Size)yyjson_get_len(v));
        case YYJSON_TYPE_STR:
            return JsonTclString(yyjson_get_str(v), yyjson_get_len(v));
        case YYJSON_TYPE_ARR: {
            Tcl_Obj *l = Tcl_NewListObj(0, NULL);
            yyjson_arr_iter it;
            yyjson_arr_iter_init(v, &it);
            yyjson_val *el;
            while ((el = yyjson_arr_iter_next(&it)) != NULL) {
                Tcl_Obj *o = yy_to_tcl(el, depth + 1, depthErr);
                if (o == NULL) { Tcl_BounceRefCount(l); return NULL; }
                Tcl_ListObjAppendElement(NULL, l, o);
            }
            return l;
        }
        case YYJSON_TYPE_OBJ: {
            Tcl_Obj *d = Tcl_NewDictObj();
            yyjson_obj_iter it;
            yyjson_obj_iter_init(v, &it);
            yyjson_val *k;
            while ((k = yyjson_obj_iter_next(&it)) != NULL) {
                yyjson_val *val = yyjson_obj_iter_get_val(k);
                Tcl_Obj *ko = JsonTclString(yyjson_get_str(k), yyjson_get_len(k));
                Tcl_Obj *vo = yy_to_tcl(val, depth + 1, depthErr);
                if (vo == NULL) {
                    Tcl_BounceRefCount(ko);
                    Tcl_BounceRefCount(d);
                    return NULL;
                }
                Tcl_DictObjPut(NULL, d, ko, vo);
                /* A duplicate member replaces its value but keeps Tcl's
                 * existing key object. Release our unused zero-ref key. */
                Tcl_BounceRefCount(ko);
            }
            return d;
        }
        default:
            *depthErr = 0;
            return NULL;                 /* unreachable under our read flags */
    }
}

/* ---- typed values (plan-machteld-015) -----------------------------------
 *
 * A typed value is an opaque Tcl_Obj carrying real JSON identity. Containers
 * are DOCUMENT-BACKED: one constructor pass builds an immutable subtree in a
 * yyjson document, so inside a typed container there are no per-leaf Tcl_Objs
 * left to shimmer - the only shimmerable object is the handle itself. The
 * shimmer law, enforced where it is decidable: constructors accept typed
 * values and nested plain dict/list CONTAINERS (recursed), and refuse plain
 * SCALARS by name - a shimmered typed boolean has become the plain string
 * "true", indistinguishable from one that was never typed, so silence here
 * would readmit the exact corruption class this mode exists to kill.
 *
 * The refcounted wrapper owns an immutable document, a mutable document,
 * or a constructed scalar stored immediately after the wrapper. A typed
 * Tcl_Obj's intrep is {wrapper, node}. A typed value's STRING REP is its
 * JSON text - honest for debugging, and a value rebuilt from that text is
 * plain by design (text carries no type authority). */

typedef struct {
    int refCount;
    yyjson_doc     *idoc;            /* non-NULL for immutable documents */
    yyjson_mut_doc *mdoc;            /* NULL for an inline scalar */
} JsonDocWrap;

static void JsonTypeFree(Tcl_Obj *o);
static void JsonTypeDup(Tcl_Obj *src, Tcl_Obj *dst);
static void JsonTypeString(Tcl_Obj *o);

static const Tcl_ObjType jsonValueType = {
    "machteldJson",
    JsonTypeFree,
    JsonTypeDup,
    JsonTypeString,
    NULL,
    TCL_OBJTYPE_V0
};

#define JWRAP(o)  ((JsonDocWrap *)((o)->internalRep.twoPtrValue.ptr1))
#define JNODE(o)  ((o)->internalRep.twoPtrValue.ptr2)

static void JsonWrapRelease(JsonDocWrap *w) {
    if (w != NULL && --w->refCount == 0) {
        if (w->idoc != NULL) yyjson_doc_free(w->idoc);
        if (w->mdoc != NULL) yyjson_mut_doc_free(w->mdoc);
        Tcl_Free(w);
    }
}

static void JsonTypeFree(Tcl_Obj *o) {
    JsonWrapRelease(JWRAP(o));
    o->typePtr = NULL;
}

static void JsonTypeDup(Tcl_Obj *src, Tcl_Obj *dst) {
    JsonDocWrap *w = JWRAP(src);
    w->refCount++;
    dst->internalRep.twoPtrValue.ptr1 = w;
    dst->internalRep.twoPtrValue.ptr2 = JNODE(src);
    dst->typePtr = &jsonValueType;
}

/* Write one node (immutable or mutable, per the wrapper) as JSON text.
 * The typed writer is yyjson's own; its byte choices are NEW contract
 * surface with no parity debt to the plain emitter. */
static char *JsonNodeWrite(Tcl_Obj *o, size_t *lenOut) {
    JsonDocWrap *w = JWRAP(o);
    if (w->idoc != NULL) {
        return yyjson_val_write((yyjson_val *)JNODE(o), 0, lenOut);
    }
    return yyjson_mut_val_write((yyjson_mut_val *)JNODE(o), 0, lenOut);
}

static void JsonTypeString(Tcl_Obj *o) {
    size_t n = 0;
    char *s = JsonNodeWrite(o, &n);
    /* An updateStringProc cannot report an error. Like Tcl_Alloc, fail loudly
     * on allocation exhaustion instead of silently changing the value to null. */
    if (s == NULL || n >= (size_t)TCL_SIZE_MAX) {
        free(s);
        Tcl_Panic("cannot allocate the string representation of a JSON value");
    }
    o->bytes = Tcl_Alloc((Tcl_Size)n + 1);
    memcpy(o->bytes, s, n);
    o->bytes[n] = '\0';
    o->length = (Tcl_Size)n;
    free(s);
}

static Tcl_Obj *JsonNewTyped(JsonDocWrap *w, void *node) {
    Tcl_Obj *o = Tcl_NewObj();
    Tcl_InvalidateStringRep(o);
    w->refCount++;
    o->internalRep.twoPtrValue.ptr1 = w;
    o->internalRep.twoPtrValue.ptr2 = node;
    o->typePtr = &jsonValueType;
    return o;
}

static int JsonIsTyped(Tcl_Obj *o) {
    return o->typePtr == &jsonValueType;
}

/* Return just this container's direct children. Each typed handle keeps the
 * document alive and shares its subtree with the parent, exactly as get does. */
static Tcl_Obj *JsonChildren(Tcl_Obj *parent) {
    JsonDocWrap *w = JWRAP(parent);
    size_t i, count;
    if (w->idoc != NULL) {
        yyjson_val *node = JNODE(parent), *key, *value;
        if (yyjson_is_arr(node)) {
            Tcl_Obj *out = Tcl_NewListObj(0, NULL);
            yyjson_arr_foreach(node, i, count, value) {
                Tcl_ListObjAppendElement(NULL, out, JsonNewTyped(w, value));
            }
            return out;
        }
        if (yyjson_is_obj(node)) {
            Tcl_Obj *out = Tcl_NewDictObj();
            yyjson_obj_foreach(node, i, count, key, value) {
                Tcl_Obj *name = JsonTclString(yyjson_get_str(key), yyjson_get_len(key));
                Tcl_DictObjPut(NULL, out, name, JsonNewTyped(w, value));
                Tcl_BounceRefCount(name);
            }
            return out;
        }
    } else {
        yyjson_mut_val *node = JNODE(parent), *key, *value;
        if (yyjson_mut_is_arr(node)) {
            Tcl_Obj *out = Tcl_NewListObj(0, NULL);
            yyjson_mut_arr_foreach(node, i, count, value) {
                Tcl_ListObjAppendElement(NULL, out, JsonNewTyped(w, value));
            }
            return out;
        }
        if (yyjson_mut_is_obj(node)) {
            Tcl_Obj *out = Tcl_NewDictObj();
            yyjson_mut_obj_foreach(node, i, count, key, value) {
                Tcl_Obj *name = JsonTclString(yyjson_mut_get_str(key), yyjson_mut_get_len(key));
                Tcl_DictObjPut(NULL, out, name, JsonNewTyped(w, value));
                Tcl_BounceRefCount(name);
            }
            return out;
        }
    }
    return NULL;
}

/* A typed subtree's root can be shallow while its descendants are not.
 * Enforce the same total depth when composing/re-emitting typed values as on
 * decode and unwrap. Each walk stops before recursion can exceed the cap. */
static int JsonImmutableDepth(yyjson_val *v, int depth) {
    if (depth >= JSON_MAX_DEPTH) return 0;
    if (yyjson_is_arr(v)) {
        yyjson_arr_iter it;
        yyjson_arr_iter_init(v, &it);
        yyjson_val *el;
        while ((el = yyjson_arr_iter_next(&it)) != NULL) {
            if (!JsonImmutableDepth(el, depth + 1)) return 0;
        }
    } else if (yyjson_is_obj(v)) {
        yyjson_obj_iter it;
        yyjson_obj_iter_init(v, &it);
        yyjson_val *key;
        while ((key = yyjson_obj_iter_next(&it)) != NULL) {
            if (!JsonImmutableDepth(yyjson_obj_iter_get_val(key), depth + 1)) return 0;
        }
    }
    return 1;
}

static int JsonMutableDepth(yyjson_mut_val *v, int depth) {
    if (depth >= JSON_MAX_DEPTH) return 0;
    if (yyjson_mut_is_arr(v)) {
        yyjson_mut_arr_iter it;
        yyjson_mut_arr_iter_init(v, &it);
        yyjson_mut_val *el;
        while ((el = yyjson_mut_arr_iter_next(&it)) != NULL) {
            if (!JsonMutableDepth(el, depth + 1)) return 0;
        }
    } else if (yyjson_mut_is_obj(v)) {
        yyjson_mut_obj_iter it;
        yyjson_mut_obj_iter_init(v, &it);
        yyjson_mut_val *key;
        while ((key = yyjson_mut_obj_iter_next(&it)) != NULL) {
            if (!JsonMutableDepth(yyjson_mut_obj_iter_get_val(key), depth + 1)) return 0;
        }
    }
    return 1;
}

static int JsonTypedDepth(Tcl_Obj *value, int depth) {
    JsonDocWrap *w = JWRAP(value);
    return w->idoc != NULL
        ? JsonImmutableDepth((yyjson_val *)JNODE(value), depth)
        : JsonMutableDepth((yyjson_mut_val *)JNODE(value), depth);
}

/* Build a mutable copy of a typed value's node inside doc (cross-document
 * composition: a leaf decoded from the wire can enter a constructed tree). */
static yyjson_mut_val *JsonNodeToMut(yyjson_mut_doc *doc, Tcl_Obj *o) {
    JsonDocWrap *w = JWRAP(o);
    if (w->idoc != NULL) {
        return yyjson_val_mut_copy(doc, (yyjson_val *)JNODE(o));
    }
    return yyjson_mut_val_mut_copy(doc, (yyjson_mut_val *)JNODE(o));
}

/* The constructor walk: a Tcl value into a mutable node. Typed values copy;
 * dicts and lists recurse; a plain SCALAR refuses (the shimmer law's
 * decidable edge). The dict/list decision mirrors plain encode: the value's
 * own current representation, never its text. */
static yyjson_mut_val *JsonBuildMut(Tcl_Interp *interp, yyjson_mut_doc *doc,
                                    Tcl_Obj *v, int depth, const char **err) {
    if (depth >= JSON_MAX_DEPTH) { *err = "value is too deeply nested"; return NULL; }
    if (JsonIsTyped(v)) {
        if (!JsonTypedDepth(v, depth)) {
            *err = "value is too deeply nested";
            return NULL;
        }
        yyjson_mut_val *m = JsonNodeToMut(doc, v);
        if (m == NULL) *err = "out of memory";
        return m;
    }
    if (json_dict_typed(v)) {
        yyjson_mut_val *obj = yyjson_mut_obj(doc);
        if (obj == NULL) { *err = "out of memory"; return NULL; }
        Tcl_DictSearch s;
        Tcl_Obj *k, *val;
        int done;
        if (Tcl_DictObjFirst(interp, v, &s, &k, &val, &done) != TCL_OK) {
            *err = "invalid dict";
            return NULL;
        }
        for (; !done; Tcl_DictObjNext(&s, &k, &val, &done)) {
            yyjson_mut_val *mk = JsonMutString(doc, k, err);
            yyjson_mut_val *mv = JsonBuildMut(interp, doc, val, depth + 1, err);
            if (mk == NULL || mv == NULL) {
                Tcl_DictObjDone(&s);
                if (*err == NULL) *err = "out of memory";
                return NULL;
            }
            yyjson_mut_obj_add(obj, mk, mv);
        }
        Tcl_DictObjDone(&s);
        return obj;
    }
    if (json_list_typed(v)) {
        yyjson_mut_val *arr = yyjson_mut_arr(doc);
        if (arr == NULL) { *err = "out of memory"; return NULL; }
        Tcl_Size n;
        Tcl_Obj **el;
        if (Tcl_ListObjGetElements(interp, v, &n, &el) != TCL_OK) {
            *err = "invalid list";
            return NULL;
        }
        for (Tcl_Size i = 0; i < n; i++) {
            yyjson_mut_val *mv = JsonBuildMut(interp, doc, el[i], depth + 1, err);
            if (mv == NULL) { if (*err == NULL) *err = "out of memory"; return NULL; }
            yyjson_mut_arr_append(arr, mv);
        }
        return arr;
    }
    *err = "leaf is not a typed json value (construct it with `json value`)";
    return NULL;
}

/* Plain mapping of a typed node: the shared exit to ordinary Tcl values.
 * Immutable nodes reuse yy_to_tcl; mutable nodes mirror it. */
static Tcl_Obj *yy_mut_to_tcl(yyjson_mut_val *v, int depth, int *depthErr) {
    if (depth >= JSON_MAX_DEPTH) { *depthErr = 1; return NULL; }
    switch (yyjson_mut_get_type(v)) {
        case YYJSON_TYPE_NULL: return Tcl_NewObj();
        case YYJSON_TYPE_BOOL:
            return Tcl_NewIntObj(yyjson_mut_get_bool(v) ? 1 : 0);
        case YYJSON_TYPE_RAW:
            return Tcl_NewStringObj(yyjson_mut_get_raw(v),
                                    (Tcl_Size)yyjson_mut_get_len(v));
        case YYJSON_TYPE_NUM:
        case YYJSON_TYPE_STR:
            return JsonTclString(yyjson_mut_get_str(v) != NULL
                    ? yyjson_mut_get_str(v) : "",
                    yyjson_mut_get_len(v));
        case YYJSON_TYPE_ARR: {
            Tcl_Obj *l = Tcl_NewListObj(0, NULL);
            yyjson_mut_arr_iter it;
            yyjson_mut_arr_iter_init(v, &it);
            yyjson_mut_val *el;
            while ((el = yyjson_mut_arr_iter_next(&it)) != NULL) {
                Tcl_Obj *o = yy_mut_to_tcl(el, depth + 1, depthErr);
                if (o == NULL) { Tcl_BounceRefCount(l); return NULL; }
                Tcl_ListObjAppendElement(NULL, l, o);
            }
            return l;
        }
        case YYJSON_TYPE_OBJ: {
            Tcl_Obj *d = Tcl_NewDictObj();
            yyjson_mut_obj_iter it;
            yyjson_mut_obj_iter_init(v, &it);
            yyjson_mut_val *k;
            while ((k = yyjson_mut_obj_iter_next(&it)) != NULL) {
                yyjson_mut_val *val = yyjson_mut_obj_iter_get_val(k);
                Tcl_Obj *ko = JsonTclString(yyjson_mut_get_str(k), yyjson_mut_get_len(k));
                Tcl_Obj *vo = yy_mut_to_tcl(val, depth + 1, depthErr);
                if (vo == NULL) {
                    Tcl_BounceRefCount(ko);
                    Tcl_BounceRefCount(d);
                    return NULL;
                }
                Tcl_DictObjPut(NULL, d, ko, vo);
                Tcl_BounceRefCount(ko);
            }
            return d;
        }
        default:
            *depthErr = 0;
            return NULL;
    }
}

/* The JSON type tag of a node, as the contract names it. RAW nodes are
 * numbers: NUMBER_AS_RAW and the raw constructor are how spelling survives. */
static const char *JsonNodeTag(Tcl_Obj *o) {
    JsonDocWrap *w = JWRAP(o);
    uint8_t t = (w->idoc != NULL)
        ? yyjson_get_type((yyjson_val *)JNODE(o))
        : yyjson_mut_get_type((yyjson_mut_val *)JNODE(o));
    switch (t) {
        case YYJSON_TYPE_NULL: return "null";
        case YYJSON_TYPE_BOOL: return "boolean";
        case YYJSON_TYPE_NUM:  return "number";
        case YYJSON_TYPE_RAW:  return "number";
        case YYJSON_TYPE_STR:  return "string";
        case YYJSON_TYPE_ARR:  return "array";
        case YYJSON_TYPE_OBJ:  return "object";
        default:               return "unknown";
    }
}

/* Duplicate detection for one object, linear-ish rather than quadratic: small
 * objects (the common case) are compared pairwise, larger ones are sorted by
 * (length, bytes) and scanned for adjacent equals, so a hostile 16 MiB object
 * with hundreds of thousands of members cannot turn strict decoding into a
 * denial of service. Keys are compared by length and bytes, never as C
 * strings, so an escaped NUL inside a member name cannot fold two distinct
 * names into a false duplicate. Returns 1 with *badKey naming the duplicate,
 * 0 when every member is distinct, -1 when the check itself could not
 * allocate. */
typedef struct { const char *ptr; size_t len; } JsonKey;

static int JsonKeyCompare(const void *a, const void *b) {
    const JsonKey *x = (const JsonKey *)a, *y = (const JsonKey *)b;
    if (x->len != y->len) return x->len < y->len ? -1 : 1;
    return memcmp(x->ptr, y->ptr, x->len);
}

static int JsonObjHasDuplicate(yyjson_val *obj, const char **badKey) {
    size_t n = yyjson_obj_size(obj);
    if (n < 2) return 0;
    yyjson_obj_iter it;
    yyjson_val *k;
    if (n <= 16) {
        yyjson_obj_iter_init(obj, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL) {
            const char *ks = yyjson_get_str(k);
            size_t kl = yyjson_get_len(k);
            yyjson_obj_iter rest = it;      /* the members after k */
            yyjson_val *k2;
            while ((k2 = yyjson_obj_iter_next(&rest)) != NULL) {
                if (yyjson_get_len(k2) == kl && memcmp(yyjson_get_str(k2), ks, kl) == 0) {
                    *badKey = ks;
                    return 1;
                }
            }
        }
        return 0;
    }
    if (n > SIZE_MAX / sizeof(JsonKey)) return -1;
    JsonKey *keys = (JsonKey *)malloc(n * sizeof(JsonKey));
    if (keys == NULL) return -1;
    size_t count = 0;
    yyjson_obj_iter_init(obj, &it);
    while (count < n && (k = yyjson_obj_iter_next(&it)) != NULL) {
        keys[count].ptr = yyjson_get_str(k);
        keys[count].len = yyjson_get_len(k);
        count++;
    }
    qsort(keys, count, sizeof(JsonKey), JsonKeyCompare);
    for (size_t i = 1; i < count; i++) {
        if (keys[i].len == keys[i - 1].len &&
                memcmp(keys[i].ptr, keys[i - 1].ptr, keys[i].len) == 0) {
            *badKey = keys[i].ptr;
            free(keys);
            return 1;
        }
    }
    free(keys);
    return 0;
}

/* Strictness for `decode -typed`: duplicate object members refuse at every
 * nesting level (yyjson keeps duplicates in the document; walking is the
 * verified route - the library offers no rejection flag). The same walk
 * enforces the contract's depth cap, which also bounds ITS OWN recursion
 * against the 100000-deep corpus inputs yyjson parses without blinking.
 * Returns 0 with exactly one of *badKey (a duplicate), *tooDeep, or *oom set. */
static int JsonCheckStrict(yyjson_val *v, int depth,
                           const char **badKey, int *tooDeep, int *oom) {
    if (depth >= JSON_MAX_DEPTH) { *tooDeep = 1; return 0; }
    switch (yyjson_get_type(v)) {
        case YYJSON_TYPE_ARR: {
            yyjson_arr_iter it;
            yyjson_arr_iter_init(v, &it);
            yyjson_val *el;
            while ((el = yyjson_arr_iter_next(&it)) != NULL) {
                if (!JsonCheckStrict(el, depth + 1, badKey, tooDeep, oom)) return 0;
            }
            return 1;
        }
        case YYJSON_TYPE_OBJ: {
            int duplicate = JsonObjHasDuplicate(v, badKey);
            if (duplicate < 0) { *oom = 1; return 0; }
            if (duplicate) return 0;
            yyjson_obj_iter it;
            yyjson_obj_iter_init(v, &it);
            yyjson_val *k;
            while ((k = yyjson_obj_iter_next(&it)) != NULL) {
                if (!JsonCheckStrict(yyjson_obj_iter_get_val(k), depth + 1,
                                     badKey, tooDeep, oom)) return 0;
            }
            return 1;
        }
        default:
            return 1;
    }
}

/* ---- encode ------------------------------------------------------------- */

/* Is this string EXACTLY a JSON number literal? Deliberately not `string is
 * double`, which accepts "0x10", " 1 ", "1_000", "Inf" and -- the one that
 * matters -- "01234". A leading zero is not a JSON number, so a postcode stays
 * a quoted string instead of silently becoming 1234. */
static int json_is_number_literal(const char *s, Tcl_Size n) {
    Tcl_Size i = 0;
    if (n == 0) return 0;
    if (s[i] == '-') i++;
    if (i >= n) return 0;
    if (s[i] == '0') { i++; }
    else if (s[i] >= '1' && s[i] <= '9') { while (i < n && s[i] >= '0' && s[i] <= '9') i++; }
    else return 0;
    if (i < n && s[i] == '.') {
        i++;
        if (i >= n || s[i] < '0' || s[i] > '9') return 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        if (i >= n || s[i] < '0' || s[i] > '9') return 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') i++;
    }
    return i == n;
}

static void json_quote(Tcl_DString *out, const char *s, Tcl_Size n) {
    Tcl_DStringAppend(out, "\"", 1);
    Tcl_Size start = 0;
    for (Tcl_Size i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        if (i > start) Tcl_DStringAppend(out, s + start, i - start);
        start = i + 1;
        switch (c) {
            case '"':  Tcl_DStringAppend(out, "\\\"", 2); break;
            case '\\': Tcl_DStringAppend(out, "\\\\", 2); break;
            case '\b': Tcl_DStringAppend(out, "\\b", 2);  break;
            case '\f': Tcl_DStringAppend(out, "\\f", 2);  break;
            case '\n': Tcl_DStringAppend(out, "\\n", 2);  break;
            case '\r': Tcl_DStringAppend(out, "\\r", 2);  break;
            case '\t': Tcl_DStringAppend(out, "\\t", 2);  break;
            default: {
                char escape[8];
                snprintf(escape, sizeof escape, "\\u%04x", c);
                Tcl_DStringAppend(out, escape, 6);
                break;
            }
        }
    }
    if (start < n) Tcl_DStringAppend(out, s + start, n - start);
    Tcl_DStringAppend(out, "\"", 1);
}

static int json_quote_obj(Tcl_Interp *interp, Tcl_DString *out, Tcl_Obj *value) {
    Tcl_DString bytes;
    const char *data;
    Tcl_Size size;
    if (JsonStringBytes(value, &bytes, &data, &size) != TCL_OK) {
        Tcl_DStringFree(&bytes);
        return JsonErr(interp, "type", "string contains an unpaired Unicode surrogate");
    }
    json_quote(out, data, size);
    Tcl_DStringFree(&bytes);
    return TCL_OK;
}

static int json_emit(Tcl_Interp *interp, Tcl_Obj *v, Tcl_DString *out, int as_dict, int depth, int plainOnly);

static int json_emit_list(Tcl_Interp *interp, Tcl_Obj *v, Tcl_DString *out, int depth, int plainOnly, int forced) {
    Tcl_Size n;
    Tcl_Obj **el;
    if (Tcl_ListObjGetElements(interp, v, &n, &el) != TCL_OK) return TCL_ERROR;
    if (!forced && n == 0 && Tcl_GetString(v)[0] == '\0') {
        Tcl_DStringAppend(out, "\"\"", 2);
        return TCL_OK;
    }
    Tcl_DStringAppend(out, "[", 1);
    for (Tcl_Size i = 0; i < n; i++) {
        if (i) Tcl_DStringAppend(out, ",", 1);
        if (json_emit(interp, el[i], out, 0, depth + 1, plainOnly) != TCL_OK) return TCL_ERROR;
    }
    Tcl_DStringAppend(out, "]", 1);
    return TCL_OK;
}

static int json_emit_dict(Tcl_Interp *interp, Tcl_Obj *v, Tcl_DString *out, int depth, int plainOnly, int forced) {
    Tcl_DictSearch s;
    Tcl_Obj *k, *val;
    int done;
    if (Tcl_DictObjFirst(interp, v, &s, &k, &val, &done) != TCL_OK) return TCL_ERROR;
    if (!forced && done && Tcl_GetString(v)[0] == '\0') {
        Tcl_DictObjDone(&s);
        Tcl_DStringAppend(out, "\"\"", 2);
        return TCL_OK;
    }
    Tcl_DStringAppend(out, "{", 1);
    int first = 1;
    for (; !done; Tcl_DictObjNext(&s, &k, &val, &done)) {
        if (!first) Tcl_DStringAppend(out, ",", 1);
        first = 0;
        if (json_quote_obj(interp, out, k) != TCL_OK) {
            Tcl_DictObjDone(&s);
            return TCL_ERROR;
        }
        Tcl_DStringAppend(out, ":", 1);
        if (json_emit(interp, val, out, 0, depth + 1, plainOnly) != TCL_OK) {
            Tcl_DictObjDone(&s);
            return TCL_ERROR;
        }
    }
    Tcl_DictObjDone(&s);
    Tcl_DStringAppend(out, "}", 1);
    return TCL_OK;
}

/* Structure comes from what the VALUE IS, never from what its text looks like.
 *
 * Asking "does this string parse as a list?" is the trap: in Tcl every string
 * with a space in it parses as a list, so `hello world` would encode as
 * ["hello","world"] and any sentence in a document would silently become an
 * array. That is the postcode rule again, one level up -- and it is worse,
 * because it corrupts ordinary prose rather than an unusual number.
 *
 * So the decision is the object's own current representation, which Tcl already
 * tracks: a dict is an object, a list is an array, anything else is a scalar.
 * The shared empty Tcl literal can acquire either container representation.
 * Always emit empty text as a string unless the caller supplies a JSON type
 * or forces the outer shape with -dict or -list. Inspect a container's text
 * only when it has no elements, avoiding stringification of nested trees.
 *
 * The honest caveat, documented in the contract: Tcl converts representations
 * on demand, so calling `llength` on a plain string can leave it a list object
 * and change how it encodes here. If it matters, say -dict or -list.
 */
static int json_emit(Tcl_Interp *interp, Tcl_Obj *v, Tcl_DString *out, int as_dict, int depth, int plainOnly) {
    if (depth >= JSON_MAX_DEPTH) {
        Tcl_SetObjResult(interp, Tcl_NewStringObj("value is too deeply nested", -1));
        Tcl_SetErrorCode(interp, "MACHTELD", "JSON", "depth", (char *)NULL);
        return TCL_ERROR;
    }
    /* Typed values are recognized at every nesting level and written by the
     * typed writer. On the -plain path used by worker and pool protocols they
     * refuse by name instead, preserving the distinction typed mode exists to
     * provide. */
    if (JsonIsTyped(v)) {
        if (plainOnly) {
            Tcl_SetObjResult(interp, Tcl_NewStringObj(
                "typed json value refused on a plain-only path", -1));
            Tcl_SetErrorCode(interp, "MACHTELD", "JSON", "type", (char *)NULL);
            return TCL_ERROR;
        }
        if (!JsonTypedDepth(v, depth)) {
            return JsonErr(interp, "depth", "value is too deeply nested");
        }
        size_t n = 0;
        char *s = JsonNodeWrite(v, &n);
        if (s == NULL || n > (size_t)TCL_SIZE_MAX) {
            free(s);
            Tcl_SetObjResult(interp, Tcl_NewStringObj("typed value write failed", -1));
            Tcl_SetErrorCode(interp, "MACHTELD", "JSON", "type", (char *)NULL);
            return TCL_ERROR;
        }
        Tcl_DStringAppend(out, s, (Tcl_Size)n);
        free(s);
        return TCL_OK;
    }
    if (as_dict || json_dict_typed(v)) return json_emit_dict(interp, v, out, depth, plainOnly, as_dict);
    if (json_list_typed(v)) return json_emit_list(interp, v, out, depth, plainOnly, 0);

    Tcl_Size n;
    const char *s = Tcl_GetStringFromObj(v, &n);
    if (json_is_number_literal(s, n)) { Tcl_DStringAppend(out, s, n); return TCL_OK; }
    return json_quote_obj(interp, out, v);
}

/* ---- the verb ----------------------------------------------------------- */

/* The typed decode's byte limits: a documented default, a documented hard
 * cap, and -maxbytes may only ask for LESS than the cap (the organ does not
 * infer what a caller bounded elsewhere - the handoff's own law). */
#define JSON_TYPED_DEFAULT_MAXBYTES (16u * 1024u * 1024u)
#define JSON_TYPED_HARD_MAXBYTES    (64u * 1024u * 1024u)

static int JsonErr(Tcl_Interp *interp, const char *code, const char *msg) {
    Tcl_SetObjResult(interp, Tcl_NewStringObj(msg, -1));
    Tcl_SetErrorCode(interp, "MACHTELD", "JSON", code, (char *)NULL);
    return TCL_ERROR;
}

/* Resolve one get/exists path step against a typed node. Returns the child
 * node or NULL; *stepErr distinguishes absent from a non-container. */
static void *JsonStep(JsonDocWrap *w, void *node, Tcl_Obj *step,
                      const char *ss, size_t sl, int *stepErr) {
    *stepErr = 0;
    if (w->idoc != NULL) {
        yyjson_val *v = (yyjson_val *)node;
        if (yyjson_is_obj(v)) return yyjson_obj_getn(v, ss, (size_t)sl);
        if (yyjson_is_arr(v)) {
            Tcl_WideInt i;
            if (Tcl_GetWideIntFromObj(NULL, step, &i) != TCL_OK || i < 0) {
                *stepErr = 1;
                return NULL;
            }
            return yyjson_arr_get(v, (size_t)i);
        }
        *stepErr = 1;
        return NULL;
    }
    yyjson_mut_val *v = (yyjson_mut_val *)node;
    if (yyjson_mut_is_obj(v)) return yyjson_mut_obj_getn(v, ss, (size_t)sl);
    if (yyjson_mut_is_arr(v)) {
        Tcl_WideInt i;
        if (Tcl_GetWideIntFromObj(NULL, step, &i) != TCL_OK || i < 0) {
            *stepErr = 1;
            return NULL;
        }
        return yyjson_mut_arr_get(v, (size_t)i);
    }
    *stepErr = 1;
    return NULL;
}

enum JsonKind { KSTRING, KNUMBER, KBOOLEAN, KNULL, KARRAY, KOBJECT };
enum { JSON_INLINE_SCALAR_BYTES = 127 };

/* A short scalar has no children. Its wrapper owns the mutable value and its
 * spelling in one allocation. Larger spellings use yyjson's document allocator
 * so a burst of long strings or numbers can release its large allocations. */
typedef struct {
    JsonDocWrap wrap;
    yyjson_mut_val node;
    char bytes[];
} JsonScalar;

static Tcl_Obj *JsonOwnedMutable(yyjson_mut_doc *doc, yyjson_mut_val *node) {
    JsonDocWrap *w = (JsonDocWrap *)Tcl_Alloc(sizeof(*w));
    *w = (JsonDocWrap){.mdoc = doc};
    return JsonNewTyped(w, node);
}

static int JsonReturnScalar(Tcl_Interp *interp, int kind, const char *bytes,
                            size_t length, int boolean) {
    if (length > JSON_INLINE_SCALAR_BYTES) {
        yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
        if (!doc) return JsonErr(interp, "limit", "out of memory");
        yyjson_mut_val *node = kind == KSTRING
            ? yyjson_mut_strncpy(doc, bytes, length)
            : yyjson_mut_rawncpy(doc, bytes, length);
        if (!node) {
            yyjson_mut_doc_free(doc);
            return JsonErr(interp, "type", "out of memory");
        }
        Tcl_SetObjResult(interp, JsonOwnedMutable(doc, node));
        return TCL_OK;
    }

    JsonScalar *scalar = (JsonScalar *)Tcl_AttemptAlloc(sizeof(*scalar) + length + 1);
    if (!scalar) return JsonErr(interp, "limit", "out of memory");
    scalar->wrap = (JsonDocWrap){0};
    scalar->node = (yyjson_mut_val){0};
    if (bytes) {
        memcpy(scalar->bytes, bytes, length);
        scalar->bytes[length] = '\0';
        if (kind == KSTRING) yyjson_mut_set_strn(&scalar->node, scalar->bytes, length);
        else yyjson_mut_set_raw(&scalar->node, scalar->bytes, length);
    } else if (kind == KBOOLEAN) {
        yyjson_mut_set_bool(&scalar->node, boolean != 0);
    } else {
        yyjson_mut_set_null(&scalar->node);
    }
    Tcl_SetObjResult(interp, JsonNewTyped(&scalar->wrap, &scalar->node));
    return TCL_OK;
}

static int JsonSetScalar(Tcl_Interp *interp, int kind, Tcl_Obj *value) {
    if (kind == KSTRING) {
        Tcl_DString buffer;
        const char *bytes;
        Tcl_Size length;
        int status;
        if (JsonStringBytes(value, &buffer, &bytes, &length) == TCL_OK) {
            status = JsonReturnScalar(interp, kind, bytes, (size_t)length, 0);
        } else {
            status = JsonErr(interp, "type", "string contains an unpaired Unicode surrogate");
        }
        Tcl_DStringFree(&buffer);
        return status;
    }
    if (kind == KNUMBER) {
        Tcl_Size length;
        const char *bytes = Tcl_GetStringFromObj(value, &length);
        /* Raw output is available only for the exact JSON number grammar. */
        if (!json_is_number_literal(bytes, length)) return JsonErr(interp, "type", "not a JSON number literal");
        return JsonReturnScalar(interp, kind, bytes, (size_t)length, 0);
    }
    int boolean = 0;
    if (kind == KBOOLEAN && Tcl_GetBooleanFromObj(interp, value, &boolean) != TCL_OK) return TCL_ERROR;
    return JsonReturnScalar(interp, kind, NULL, 0, boolean);
}

static int JsonCmd(void *cd, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[]) {
    (void)cd;
    static const char *const subs[] = {
        "decode", "encode", "value", "type", "unwrap", "get", "exists", "children", NULL
    };
    enum { DECODE, ENCODE, VALUE, TYPE, UNWRAP, GET, EXISTS, CHILDREN };
    int idx;
    if (objc < 2) {
        Tcl_WrongNumArgs(interp, 1, objv, "subcommand ?arg ...?");
        return TCL_ERROR;
    }
    if (Tcl_GetIndexFromObj(interp, objv[1], subs, "subcommand", TCL_EXACT, &idx) != TCL_OK) return TCL_ERROR;

    if (idx == DECODE) {
        int typed = 0;
        int maxBytesSet = 0;
        Tcl_WideInt maxBytes = JSON_TYPED_DEFAULT_MAXBYTES;
        Tcl_Obj *textObj = NULL;
        for (int i = 2; i < objc; i++) {
            const char *a = Tcl_GetString(objv[i]);
            if (textObj == NULL && strcmp(a, "-typed") == 0) { typed = 1; continue; }
            if (textObj == NULL && strcmp(a, "-maxbytes") == 0) {
                if (i + 1 >= objc ||
                    Tcl_GetWideIntFromObj(NULL, objv[i + 1], &maxBytes) != TCL_OK ||
                    maxBytes < 1) {
                    return JsonErr(interp, "usage", "-maxbytes needs a positive byte count");
                }
                maxBytesSet = 1;
                i++;
                continue;
            }
            if (textObj != NULL) {
                return JsonErr(interp, "usage", "unknown option");
            }
            textObj = objv[i];
        }
        if (textObj == NULL) {
            Tcl_WrongNumArgs(interp, 2, objv, "?-typed? ?-maxbytes N? text");
            return TCL_ERROR;
        }
        if (!typed && maxBytesSet) {
            return JsonErr(interp, "usage", "-maxbytes applies to -typed decode");
        }
        Tcl_Size n;
        const char *s;
        Tcl_DString bytes;
        Tcl_DStringInit(&bytes);
        /* Binary input is already wire data: do not repair malformed UTF-8 by
         * converting its bytes to Tcl characters before handing it to yyjson. */
        if (textObj->typePtr != NULL && textObj->typePtr->name != NULL &&
                strcmp(textObj->typePtr->name, "bytearray") == 0) {
            s = (const char *)Tcl_GetBytesFromObj(interp, textObj, &n);
            if (s == NULL) return TCL_ERROR;
        } else {
            if (JsonStringBytes(textObj, &bytes, &s, &n) != TCL_OK) {
                Tcl_DStringFree(&bytes);
                return JsonErr(interp, "parse", "JSON text contains an unpaired Unicode surrogate");
            }
        }
        if (typed) {
            if (maxBytes > (Tcl_WideInt)JSON_TYPED_HARD_MAXBYTES) {
                Tcl_DStringFree(&bytes);
                return JsonErr(interp, "limit",
                    "-maxbytes is above the documented hard cap (64 MiB)");
            }
            if ((Tcl_WideInt)n > maxBytes) {
                Tcl_DStringFree(&bytes);
                return JsonErr(interp, "limit", "document exceeds -maxbytes");
            }
        }
        yyjson_read_err rerr;
        yyjson_doc *doc = yyjson_read_opts((char *)s, (size_t)n,
            YYJSON_READ_NUMBER_AS_RAW, NULL, &rerr);
        Tcl_DStringFree(&bytes);
        if (doc == NULL) {
            char msg[192];
            snprintf(msg, sizeof msg, "%s (byte %zu)",
                     rerr.msg ? rerr.msg : "invalid JSON", rerr.pos);
            return JsonErr(interp, "parse", msg);
        }
        if (typed) {
            const char *badKey = NULL;
            int tooDeep = 0, oom = 0;
            if (!JsonCheckStrict(yyjson_doc_get_root(doc), 0, &badKey, &tooDeep, &oom)) {
                /* badKey points INTO the document: build the message before the
                 * document is released. Formatting it afterwards read freed
                 * memory -- unnoticed on small inputs, a crash on a large one. */
                char msg[160];
                snprintf(msg, sizeof msg, "duplicate object key \"%.80s\"",
                         badKey ? badKey : "");
                yyjson_doc_free(doc);
                if (tooDeep) return JsonErr(interp, "depth", "too deeply nested");
                if (oom) return JsonErr(interp, "limit", "out of memory during strict decode");
                return JsonErr(interp, "strict", msg);
            }
            JsonDocWrap *w = (JsonDocWrap *)Tcl_Alloc(sizeof(JsonDocWrap));
            w->refCount = 0;
            w->idoc = doc;
            w->mdoc = NULL;
            Tcl_SetObjResult(interp, JsonNewTyped(w, yyjson_doc_get_root(doc)));
            return TCL_OK;
        }
        int depthErr = 0;
        Tcl_Obj *v = yy_to_tcl(yyjson_doc_get_root(doc), 0, &depthErr);
        yyjson_doc_free(doc);
        if (v == NULL) {
            return JsonErr(interp, depthErr ? "depth" : "parse",
                depthErr ? "too deeply nested" : "invalid JSON");
        }
        Tcl_SetObjResult(interp, v);
        return TCL_OK;
    }

    if (idx == VALUE) {
        static const char *const kinds[] = {
            "string", "number", "boolean", "null", "array", "object", NULL
        };
        int kind;
        if (objc < 3) {
            Tcl_WrongNumArgs(interp, 2, objv, "kind ?value?");
            return TCL_ERROR;
        }
        if (Tcl_GetIndexFromObj(interp, objv[2], kinds, "kind", TCL_EXACT, &kind) != TCL_OK) return TCL_ERROR;
        if ((kind == KNULL && objc != 3) || (kind != KNULL && objc != 4)) {
            Tcl_WrongNumArgs(interp, 3, objv, kind == KNULL ? NULL : "value");
            return TCL_ERROR;
        }
        if (kind <= KNULL) return JsonSetScalar(interp, kind, kind == KNULL ? NULL : objv[3]);
        yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
        if (doc == NULL) return JsonErr(interp, "limit", "out of memory");
        yyjson_mut_val *node = NULL;
        const char *err = NULL;
        switch (kind) {
            case KARRAY: {
                Tcl_Size an;
                Tcl_Obj **el;
                if (Tcl_ListObjGetElements(interp, objv[3], &an, &el) != TCL_OK) {
                    yyjson_mut_doc_free(doc);
                    return TCL_ERROR;
                }
                node = yyjson_mut_arr(doc);
                for (Tcl_Size i = 0; node != NULL && i < an; i++) {
                    yyjson_mut_val *mv = JsonBuildMut(interp, doc, el[i], 1, &err);
                    if (mv == NULL) { node = NULL; break; }
                    yyjson_mut_arr_append(node, mv);
                }
                break;
            }
            case KOBJECT: {
                Tcl_DictSearch ds;
                Tcl_Obj *k, *val;
                int done;
                if (Tcl_DictObjFirst(interp, objv[3], &ds, &k, &val, &done) != TCL_OK) {
                    yyjson_mut_doc_free(doc);
                    return TCL_ERROR;
                }
                node = yyjson_mut_obj(doc);
                for (; node != NULL && !done; Tcl_DictObjNext(&ds, &k, &val, &done)) {
                    yyjson_mut_val *mk = JsonMutString(doc, k, &err);
                    yyjson_mut_val *mv = JsonBuildMut(interp, doc, val, 1, &err);
                    if (mk == NULL || mv == NULL) { node = NULL; break; }
                    yyjson_mut_obj_add(node, mk, mv);
                }
                Tcl_DictObjDone(&ds);
                break;
            }
        }
        if (node == NULL) {
            yyjson_mut_doc_free(doc);
            return JsonErr(interp,
                err != NULL && strcmp(err, "value is too deeply nested") == 0 ? "depth" : "type",
                err != NULL ? err : "out of memory");
        }
        Tcl_SetObjResult(interp, JsonOwnedMutable(doc, node));
        return TCL_OK;
    }

    if (idx == TYPE || idx == UNWRAP || idx == CHILDREN) {
        if (objc != 3) { Tcl_WrongNumArgs(interp, 2, objv, "value"); return TCL_ERROR; }
        if (!JsonIsTyped(objv[2])) {
            return JsonErr(interp, "type", "not a typed json value");
        }
        if (idx == CHILDREN) {
            Tcl_Obj *children = JsonChildren(objv[2]);
            if (children == NULL) return JsonErr(interp, "type", "children requires a typed array or object");
            Tcl_SetObjResult(interp, children);
            return TCL_OK;
        }
        if (idx == TYPE) {
            Tcl_SetObjResult(interp, Tcl_NewStringObj(JsonNodeTag(objv[2]), -1));
            return TCL_OK;
        }
        JsonDocWrap *w = JWRAP(objv[2]);
        int depthErr = 0;
        Tcl_Obj *v = (w->idoc != NULL)
            ? yy_to_tcl((yyjson_val *)JNODE(objv[2]), 0, &depthErr)
            : yy_mut_to_tcl((yyjson_mut_val *)JNODE(objv[2]), 0, &depthErr);
        if (v == NULL) {
            return JsonErr(interp, depthErr ? "depth" : "type",
                depthErr ? "too deeply nested" : "cannot unwrap");
        }
        Tcl_SetObjResult(interp, v);
        return TCL_OK;
    }

    if (idx == GET || idx == EXISTS) {
        /* `exists` asks about a path, so it needs at least one step; `get`
         * with no step returns the value itself. */
        if (objc < 3 || (idx == EXISTS && objc < 4)) {
            Tcl_WrongNumArgs(interp, 2, objv, idx == EXISTS
                ? "value key|index ?key|index ...?" : "value ?key|index ...?");
            return TCL_ERROR;
        }
        if (!JsonIsTyped(objv[2])) {
            return JsonErr(interp, "type", "not a typed json value");
        }
        JsonDocWrap *w = JWRAP(objv[2]);
        void *node = JNODE(objv[2]);
        for (int i = 3; i < objc; i++) {
            int stepErr = 0;
            Tcl_DString bytes;
            const char *key;
            Tcl_Size length;
            if (JsonStringBytes(objv[i], &bytes, &key, &length) != TCL_OK) {
                Tcl_DStringFree(&bytes);
                return JsonErr(interp, "type", "path contains an unpaired Unicode surrogate");
            }
            node = JsonStep(w, node, objv[i], key, (size_t)length, &stepErr);
            Tcl_DStringFree(&bytes);
            if (node == NULL) {
                if (idx == EXISTS) {
                    Tcl_SetObjResult(interp, Tcl_NewIntObj(0));
                    return TCL_OK;
                }
                if (stepErr) {
                    return JsonErr(interp, "type",
                        "path steps into a non-container");
                }
                char msg[160];
                snprintf(msg, sizeof msg, "no member \"%.80s\"",
                         Tcl_GetString(objv[i]));
                return JsonErr(interp, "absent", msg);
            }
        }
        if (idx == EXISTS) {
            Tcl_SetObjResult(interp, Tcl_NewIntObj(1));
            return TCL_OK;
        }
        Tcl_SetObjResult(interp, JsonNewTyped(w, node));
        return TCL_OK;
    }

    /* Keep ENCODE explicit rather than relying on fall-through; the two public
     * branches then remain independently readable and testable. */
    if (idx == ENCODE) {
    int as_dict = 0, as_list = 0, plainOnly = 0, options = 1;
    Tcl_Obj *val = NULL;
    for (int i = 2; i < objc; i++) {
        const char *a = Tcl_GetString(objv[i]);
        if (options && strcmp(a, "--") == 0) { options = 0; continue; }
        if (options && strcmp(a, "-dict") == 0) { as_dict = 1; continue; }
        if (options && strcmp(a, "-list") == 0) { as_list = 1; continue; }
        if (options && strcmp(a, "-plain") == 0) { plainOnly = 1; continue; }
        if (val != NULL) {
            return JsonErr(interp, "usage", "unknown option");
        }
        val = objv[i];
    }
    if (val == NULL) { Tcl_WrongNumArgs(interp, 2, objv, "?-dict|-list? ?-plain? value"); return TCL_ERROR; }
    if (as_dict && as_list) {
        return JsonErr(interp, "usage", "-dict and -list are exclusive");
    }

    /* A typed handle's string is the native writer's JSON for its node.
     * Its document has already passed the depth check at construction.
     * Return a plain Tcl string, including when the caller retains the handle
     * for another export. Nested handles still require the outer depth check. */
    if (!as_list && !plainOnly && JsonIsTyped(val)) {
        Tcl_Size length;
        const char *text = Tcl_GetStringFromObj(val, &length);
        Tcl_SetObjResult(interp, Tcl_NewStringObj(text, length));
        return TCL_OK;
    }

    Tcl_DString out;
    Tcl_DStringInit(&out);
    if (as_list) {
        if (json_emit_list(interp, val, &out, 0, plainOnly, 1) != TCL_OK) { Tcl_DStringFree(&out); return TCL_ERROR; }
        Tcl_SetObjResult(interp, Tcl_NewStringObj(Tcl_DStringValue(&out), Tcl_DStringLength(&out)));
        Tcl_DStringFree(&out);
        return TCL_OK;
    }
    if (json_emit(interp, val, &out, as_dict, 0, plainOnly) != TCL_OK) {
        Tcl_DStringFree(&out);
        return TCL_ERROR;
    }
    Tcl_SetObjResult(interp, Tcl_NewStringObj(Tcl_DStringValue(&out), Tcl_DStringLength(&out)));
    Tcl_DStringFree(&out);
    return TCL_OK;
    }
    return TCL_OK;   /* unreachable: Tcl_GetIndexFromObj admits every branch */
}

#ifdef MACHTELD_BOUNDED_BINARY64
static int JsonBinary64Text(Tcl_Interp *interp, const char *text, Tcl_Size length) {
    /* The pinned reader truncates long mantissas above 768 significant digits.
     * Cap this path at 128 total bytes. Tcl can still use its nearest-mode
     * shortcuts for wider canonical integers on this thread. */
    if (length > 128) {
        Tcl_SetObjResult(interp, Tcl_NewStringObj("long", -1));
        return TCL_OK;
    }
    const char *end = text + length;
    int negative = text != end && *text == '-';
    if (text != end && (*text == '+' || negative)) text++;
    if (text == end || *text < '0' || *text > '9') goto invalid;
    /* X permits leading decimal zeroes. Leave one digit for the JSON reader. */
    while (text + 1 < end && *text == '0' && text[1] >= '0' && text[1] <= '9') text++;
    yyjson_val parsed;
    if (yyjson_read_number(text, &parsed, YYJSON_READ_ALLOW_INF_AND_NAN, NULL, NULL) != end) goto invalid;
    double number = yyjson_get_num(&parsed);
    if (!isfinite(number)) {
        Tcl_SetObjResult(interp, Tcl_NewStringObj("binary64 overflow", -1));
        return TCL_ERROR;
    }
    Tcl_SetObjResult(interp, Tcl_NewDoubleObj(negative && number != 0.0 ? -number : number));
    return TCL_OK;
invalid:
    Tcl_SetObjResult(interp, Tcl_NewStringObj("expected a finite binary64 number", -1));
    return TCL_ERROR;
}

static int JsonBoundedBinary64(void *data, Tcl_Interp *interp, Tcl_Size objc, Tcl_Obj *const objv[]) {
    if (objc != 2) {
        Tcl_WrongNumArgs(interp, 1, objv, "value");
        return TCL_ERROR;
    }
    Tcl_Obj *value = objv[1];
    Tcl_ObjInternalRep *rep = data != NULL && !Tcl_HasStringRep(value)
            ? Tcl_FetchInternalRep(value, data) : NULL;
    if (rep != NULL) {
        /* A string spelling, when present, is authoritative. A pure Tcl
         * double already contains the wire bits, even with DAZ active. */
        uint64_t bits;
        memcpy(&bits, &rep->doubleValue, sizeof(bits));
        uint64_t magnitude = bits & UINT64_C(0x7fffffffffffffff);
        if (magnitude >= UINT64_C(0x7ff0000000000000)) {
            /* An error from Tcl_EvalObjv may stringify its arguments to make
             * the stack trace. Reject in the generated caller without giving
             * a borrowed infinity or NaN a string representation. */
            Tcl_SetObjResult(interp, Tcl_NewStringObj("nonfinite", -1));
            return TCL_OK;
        }
        Tcl_SetObjResult(interp, magnitude ? Tcl_DuplicateObj(value) : Tcl_NewDoubleObj(0.0));
        return TCL_OK;
    }
    /* The default SSE control bits select nearest, mask exceptions and keep
     * subnormals. Empty selects Tcl's integer-only path on other controls. */
    if ((_mm_getcsr() & 0xffc0u) != 0x1f80u || fegetround() != FE_TONEAREST) return TCL_OK;
    Tcl_Obj *copy = NULL;
    if (!Tcl_HasStringRep(value)) {
        copy = Tcl_DuplicateObj(value);
        Tcl_IncrRefCount(copy);
        value = copy;
    }
    Tcl_Size length;
    const char *text = Tcl_GetStringFromObj(value, &length);
    int code = JsonBinary64Text(interp, text, length);
    if (copy != NULL) Tcl_DecrRefCount(copy);
    return code;
}
#endif

/* Return -1 when the language's order-independent object or decimal-number
 * comparison is needed. Inspect each corresponding member at most once. */
static int JsonCompareOrdered(yyjson_val *left, yyjson_val *right, unsigned depth) {
    if (depth >= 12) return -1;
    yyjson_type type = yyjson_get_type(left);
    yyjson_type other = yyjson_get_type(right);
    if (type == YYJSON_TYPE_NUM || other == YYJSON_TYPE_NUM) return -1;
    if (other != type) return 0;
    switch (type) {
        case YYJSON_TYPE_NULL:
        case YYJSON_TYPE_BOOL:
        case YYJSON_TYPE_STR: return yyjson_equals(left, right);
        case YYJSON_TYPE_RAW: return yyjson_equals(left, right) ? 1 : -1;
        case YYJSON_TYPE_ARR: {
            if (yyjson_arr_size(left) != yyjson_arr_size(right)) return 0;
            yyjson_arr_iter a = yyjson_arr_iter_with(left), b = yyjson_arr_iter_with(right);
            yyjson_val *child;
            while ((child = yyjson_arr_iter_next(&a)) != NULL) {
                int same = JsonCompareOrdered(child, yyjson_arr_iter_next(&b), depth + 1);
                if (same != 1) return same;
            }
            return 1;
        }
        case YYJSON_TYPE_OBJ: {
            if (yyjson_obj_size(left) != yyjson_obj_size(right)) return 0;
            yyjson_obj_iter a = yyjson_obj_iter_with(left), b = yyjson_obj_iter_with(right);
            yyjson_val *key;
            while ((key = yyjson_obj_iter_next(&a)) != NULL) {
                yyjson_val *otherKey = yyjson_obj_iter_next(&b);
                if (!yyjson_equals(key, otherKey)) return -1;
                int same = JsonCompareOrdered(yyjson_obj_iter_get_val(key),
                        yyjson_obj_iter_get_val(otherKey), depth + 1);
                if (same != 1) return same;
            }
            return 1;
        }
        default: return -1;
    }
}

/* The normal Tcl path already handles empty containers and a single scalar
 * cheaply. A single nested container may hold a large evidence document. */
static int JsonEvidenceContainer(yyjson_val *node) {
    if (!yyjson_is_ctn(node) || yyjson_get_len(node) == 0) return 0;
    if (yyjson_get_len(node) > 1) return 1;
    if (yyjson_is_arr(node)) return yyjson_is_ctn(yyjson_arr_get_first(node));
    yyjson_obj_iter members = yyjson_obj_iter_with(node);
    return yyjson_is_ctn(yyjson_obj_iter_get_val(yyjson_obj_iter_next(&members)));
}

static int JsonCompareEvidence(void *data, Tcl_Interp *interp, Tcl_Size objc, Tcl_Obj *const objv[]) {
    (void)data;
    if (objc != 3) {
        Tcl_WrongNumArgs(interp, 1, objv, "left right");
        return TCL_ERROR;
    }
    int same = -1;
    if (JsonIsTyped(objv[1]) && JsonIsTyped(objv[2]) &&
            JWRAP(objv[1])->idoc != NULL && JWRAP(objv[2])->idoc != NULL) {
        yyjson_val *left = JNODE(objv[1]);
        if (JsonEvidenceContainer(left)) {
            same = JsonCompareOrdered(left, JNODE(objv[2]), 0);
        }
    }
    Tcl_SetObjResult(interp, Tcl_NewIntObj(same));
    return TCL_OK;
}


/* Convert required scalar fields from an already parsed wire document.
 * Refuse slower scalar kinds so the regular validator supplies its diagnostics. */
enum { JSON_PROJECTION_FIELDS = 16, JSON_PROJECTION_NAME = 255 };
typedef struct {
    char name[JSON_PROJECTION_NAME];
    size_t length;
    char kind;
} JsonProjectionField;

/* Inspect only an existing spelling. A caller may own a native type whose
 * string conversion is observable. */
static char JsonProjectionKind(Tcl_Obj *type) {
    if (!Tcl_HasStringRep(type)) return 0;
    Tcl_Size length;
    const char *name = Tcl_GetStringFromObj(type, &length);
    if (length == 3 && memcmp(name, "int", 3) == 0) return 'i';
    if (length == 4 && memcmp(name, "text", 4) == 0) return 't';
    if (length == 4 && memcmp(name, "bool", 4) == 0) return 'b';
    return 0;
}

/* Only the built-in dict iterator sees the caller's descriptor. Capture a
 * small private schema without requesting a foreign object's string rep. */
static int JsonProjectionSchema(Tcl_Obj *layout, JsonProjectionField *fields) {
    if (layout->typePtr == NULL || layout->typePtr != Tcl_GetObjType("dict")) return 0;
    Tcl_Size count;
    if (Tcl_DictObjSize(NULL, layout, &count) != TCL_OK ||
            count == 0 || count > JSON_PROJECTION_FIELDS) return 0;
    Tcl_DictSearch search;
    Tcl_Obj *key, *value;
    int done, used = 0;
    if (Tcl_DictObjFirst(NULL, layout, &search, &key, &value, &done) != TCL_OK) return 0;
    for (; !done; Tcl_DictObjNext(&search, &key, &value, &done)) {
        if (!Tcl_HasStringRep(key)) break;
        Tcl_Size length;
        const char *name = Tcl_GetStringFromObj(key, &length);
        if (length < 1 || length > JSON_PROJECTION_NAME) break;
        size_t len = (size_t)length;
        size_t j = 0;
        while (j < len) {
            char c = name[j];
            if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (j != 0 && c >= '0' && c <= '9'))) break;
            ++j;
        }
        if (j != len) break;
        char tag = JsonProjectionKind(value);
        if (!tag) break;
        JsonProjectionField *field = &fields[used++];
        memcpy(field->name, name, len);
        field->length = len;
        field->kind = tag;
    }
    Tcl_DictObjDone(&search);
    return used == count ? used : 0;
}

static Tcl_Obj *JsonFieldScalar(char kind, yyjson_val *node) {
    if (kind == 't') return yyjson_is_str(node)
        ? JsonTclString(yyjson_get_str(node), yyjson_get_len(node)) : NULL;
    if (kind == 'b') return yyjson_is_bool(node)
        ? Tcl_NewBooleanObj(yyjson_get_bool(node)) : NULL;
    if (!yyjson_is_raw(node)) return NULL;
    const char *digits = yyjson_get_raw(node);
    size_t n = yyjson_get_len(node), start = digits[0] == '-';
    if (n - start > 18) {
        /* JSON forbids padding. A long integral literal already has X's
         * canonical spelling; let Tcl build its exact integer representation. */
        for (size_t i = start; i < n; ++i) {
            if (digits[i] < '0' || digits[i] > '9') return NULL;
        }
        Tcl_Obj *exact = Tcl_NewStringObj(digits, (Tcl_Size)n);
        void *number;
        int type;
        if (Tcl_GetNumberFromObj(NULL, exact, &number, &type) == TCL_OK &&
                (type == TCL_NUMBER_INT || type == TCL_NUMBER_BIG)) {
            /* fromWire returns the numeric result of expr {$digits + 0}.
             * Extensions see that fresh number without cached text. */
            Tcl_InvalidateStringRep(exact);
            return exact;
        }
        Tcl_BounceRefCount(exact);
        return NULL;
    }
    Tcl_WideInt value = 0;
    for (size_t i = start; i < n; ++i) {
        if (digits[i] < '0' || digits[i] > '9') return NULL;
        value = value * 10 + (digits[i] - '0');
    }
    return Tcl_NewWideIntObj(start ? -value : value);
}

static Tcl_Obj *JsonFieldRow(JsonDocWrap *wrap, yyjson_val *row,
        const JsonProjectionField *fields, int count) {
    if (!yyjson_is_obj(row)) return NULL;
    Tcl_Obj *out = Tcl_NewDictObj();
    yyjson_val *key, *value;
    size_t i, size;
    Tcl_Size found = 0;
    yyjson_obj_foreach(row, i, size, key, value) {
        const char *spelling = yyjson_get_str(key);
        size_t length = yyjson_get_len(key);
        int which = 0;
        while (which < count && (fields[which].length != length ||
                memcmp(fields[which].name, spelling, length))) ++which;
        Tcl_Obj *member;
        if (which != count) {
            member = JsonFieldScalar(fields[which].kind, value);
            if (!member) {
                Tcl_BounceRefCount(out);
                return NULL;
            }
            ++found;
        } else {
            member = JsonNewTyped(wrap, value);
        }
        Tcl_Obj *name = JsonTclString(spelling, length);
        Tcl_DictObjPut(NULL, out, name, member);
        Tcl_BounceRefCount(name);
    }
    /* Typed decode already checked that object member names are unique. */
    if (found == count) return out;
    Tcl_BounceRefCount(out);
    return NULL;
}

static int JsonProjectRows(void *data, Tcl_Interp *ip, Tcl_Size objc, Tcl_Obj *const args[]) {
    (void)data;
    if (objc != 3) {
        Tcl_WrongNumArgs(ip, 1, args, "layout array");
        return TCL_ERROR;
    }
    Tcl_Obj *array = args[2], *layout = args[1];
    if (!JsonIsTyped(array) || !JWRAP(array)->idoc ||
            !yyjson_is_arr((yyjson_val *)JNODE(array))) return TCL_OK;
    JsonDocWrap *wrap = JWRAP(array);
    yyjson_val *root = JNODE(array);
    ++wrap->refCount;
    JsonProjectionField fields[JSON_PROJECTION_FIELDS];
    int count = JsonProjectionSchema(layout, fields);
    if (!count) {
        JsonWrapRelease(wrap);
        return TCL_OK;
    }
    Tcl_Obj *out = Tcl_NewListObj(0, NULL);
    yyjson_val *row;
    size_t i, size;
    yyjson_arr_foreach(root, i, size, row) {
        Tcl_Obj *result = JsonFieldRow(wrap, row, fields, count);
        if (!result) {
            Tcl_Obj *failed[] = {Tcl_NewWideIntObj((Tcl_WideInt)i), JsonNewTyped(wrap, row)};
            Tcl_SetObjResult(ip, Tcl_NewListObj(2, failed));
            Tcl_BounceRefCount(out);
            JsonWrapRelease(wrap);
            return TCL_OK;
        }
        Tcl_ListObjAppendElement(NULL, out, result);
    }
    Tcl_SetObjResult(ip, Tcl_NewListObj(1, &out));
    JsonWrapRelease(wrap);
    return TCL_OK;
}

/* A single result word holds the projected list. An empty result leaves the
 * original array to the Tcl reader, including its first failing index. */
static int JsonProjectScalars(void *data, Tcl_Interp *interp, Tcl_Size objc, Tcl_Obj *const args[]) {
    (void)data;
    if (objc != 3) {
        Tcl_WrongNumArgs(interp, 1, args, "type array");
        return TCL_ERROR;
    }
    Tcl_Obj *array = args[2];
    if (!JsonIsTyped(array) || !JWRAP(array)->idoc ||
            Tcl_LimitTypeEnabled(interp, TCL_LIMIT_COMMANDS) ||
            Tcl_LimitTypeEnabled(interp, TCL_LIMIT_TIME)) return TCL_OK;
    yyjson_val *root = JNODE(array);
    if (!yyjson_is_arr(root) || yyjson_arr_size(root) == 0) return TCL_OK;
    char kind = JsonProjectionKind(args[1]);
    if (!kind) return TCL_OK;
    JsonDocWrap *wrap = JWRAP(array);
    ++wrap->refCount;
    Tcl_Obj *out = Tcl_NewListObj(0, NULL);
    Tcl_IncrRefCount(out);
    size_t i, count;
    yyjson_val *node;
    yyjson_arr_foreach(root, i, count, node) {
        if ((i & 63) == 0 && Tcl_AsyncReady()) break;
        Tcl_Obj *value = JsonFieldScalar(kind, node);
        if (!value) break;
        Tcl_ListObjAppendElement(NULL, out, value);
    }
    if (i == count) Tcl_SetObjResult(interp, Tcl_NewListObj(1, &out));
    Tcl_DecrRefCount(out);
    JsonWrapRelease(wrap);
    return TCL_OK;
}

int Machteldjson_Init(Tcl_Interp *interp) {
    Tcl_Namespace *ns = Tcl_FindNamespace(interp, "::machteld::x", NULL, TCL_GLOBAL_ONLY);
    if (ns == NULL) ns = Tcl_CreateNamespace(interp, "::machteld::x", NULL, NULL);
    if (!ns || !Tcl_CreateObjCommand2(interp, "::machteld::x::projectRows", JsonProjectRows, NULL, NULL)
            || Tcl_Export(interp, ns, "projectRows", 0) != TCL_OK) return TCL_ERROR;
    if (!Tcl_CreateObjCommand2(interp, "::machteld::x::projectScalars", JsonProjectScalars, NULL, NULL)
            || Tcl_Export(interp, ns, "projectScalars", 0) != TCL_OK) return TCL_ERROR;
    if (ns == NULL || !Tcl_CreateObjCommand2(interp, "::machteld::x::compareEvidence",
            JsonCompareEvidence, NULL, NULL) || Tcl_Export(interp, ns, "compareEvidence", 0) != TCL_OK) {
        return TCL_ERROR;
    }
#ifdef MACHTELD_BOUNDED_BINARY64
    if (yyjson_version() == YYJSON_VERSION_HEX) {
        const Tcl_ObjType *doubleType = Tcl_GetObjType("double");
        if (!Tcl_CreateObjCommand2(interp, "::machteld::x::boundedBinary64",
                JsonBoundedBinary64, NULL, NULL) || Tcl_Export(interp, ns, "boundedBinary64", 0) != TCL_OK) {
            return TCL_ERROR;
        }
        if (doubleType && (!Tcl_CreateObjCommand2(interp, "::machteld::x::readBinary64",
                JsonBoundedBinary64, (void *)doubleType, NULL) || Tcl_Export(interp, ns, "readBinary64", 0) != TCL_OK)) {
            return TCL_ERROR;
        }
    }
#endif
    if (Tcl_CreateObjCommand(interp, "::machteld::json", JsonCmd, NULL, NULL) == NULL) {
        return TCL_ERROR;
    }
    if (Tcl_PkgProvide(interp, "machteld::json", MACHTELD_VERSION) != TCL_OK) {
        Tcl_DeleteCommand(interp, "::machteld::json");
        return TCL_ERROR;
    }
    return TCL_OK;
}
