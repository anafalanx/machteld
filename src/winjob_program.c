/*
 * winjob_program.c -- which file a program name stands for. The rules are those
 * of cmd, as winjob.h states them, except that the current directory is never
 * searched unless PATH names it: a program of a well-known name that lies there
 * by accident or on purpose must not take the place of the real one.
 */
#include "winjob.h"
#include "wintext.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The files that Windows starts as programs: these, and with an unusual name
 * any other program image, which only a path can name. */
enum { ENDINGS = 4, ENDING_LENGTH = 4 };
static const wchar_t *const known_endings[ENDINGS] = { L".com", L".exe", L".bat", L".cmd" };

typedef struct {
    const wchar_t *order[ENDINGS];
    int count;
} ending_list;

static int is_separator(wchar_t c) {
    return c == L'\\' || c == L'/';
}

static int known_ending(const wchar_t *text) {
    for (int i = 0; i < ENDINGS; i++) {
        if (CompareStringOrdinal(text, ENDING_LENGTH, known_endings[i], ENDING_LENGTH, TRUE) == CSTR_EQUAL)
            return i;
    }
    return -1;
}

/* A variable of the environment that the child gets; NULL when it has none. */
static wchar_t *env_value(const wchar_t *env, const wchar_t *name) {
    size_t n = wcslen(name);
    if (env == NULL) {
        /* Another thread can change it between asking for the size and the value. */
        for (DWORD room = GetEnvironmentVariableW(name, NULL, 0); room > 0;) {
            wchar_t *value = (wchar_t *)malloc((size_t)room * sizeof(wchar_t));
            if (value == NULL) return NULL;
            DWORD used = GetEnvironmentVariableW(name, value, room);
            if (used < room) return value;
            free(value);
            room = used;
        }
        return NULL;
    }
    for (; *env != L'\0'; env += wcslen(env) + 1) {
        if (wcslen(env) > n && env[n] == L'=' &&
            CompareStringOrdinal(env, (int)n, name, (int)n, TRUE) == CSTR_EQUAL) return _wcsdup(env + n + 1);
    }
    return NULL;
}

/* The endings to try, in the order of PATHEXT. */
static ending_list ending_order(const wchar_t *env) {
    ending_list list = {0};
    wchar_t *value = env_value(env, L"PATHEXT");
    const wchar_t *p = value != NULL && value[0] != L'\0' ? value : L".COM;.EXE;.BAT;.CMD";
    while (*p != L'\0') {
        size_t n = wcscspn(p, L";");
        int known = n == ENDING_LENGTH ? known_ending(p) : -1;
        for (int i = 0; i < list.count && known >= 0; i++) {
            if (list.order[i] == known_endings[known]) known = -1; /* listed twice */
        }
        if (known >= 0) list.order[list.count++] = known_endings[known];
        p += n;
        if (*p == L';') p++;
    }
    free(value);
    return list;
}

static wchar_t *full_path(const wchar_t *path) {
    DWORD room = GetFullPathNameW(path, 0, NULL, NULL);
    wchar_t *full = room > 0 ? (wchar_t *)malloc((size_t)room * sizeof(wchar_t)) : NULL;
    if (full == NULL) return NULL;
    DWORD used = GetFullPathNameW(path, room, full, NULL);
    if (used > 0 && used < room) return full;
    free(full);
    return NULL;
}

static wchar_t *joined(const wchar_t *a, size_t na, const wchar_t *between, const wchar_t *b) {
    size_t nx = wcslen(between), nb = wcslen(b);
    wchar_t *out = (wchar_t *)malloc((na + nx + nb + 1) * sizeof(wchar_t));
    if (out == NULL) return NULL;
    wmemcpy(out, a, na);
    wmemcpy(out + na, between, nx);
    wmemcpy(out + na + nx, b, nb + 1);
    return out;
}

/* Windows limits an ordinary path to MAX_PATH characters, and that of a
 * directory to twelve fewer. The \\?\ form has no such limit, but takes the path
 * literally, so it must be absolute and normalized first. Takes over `full`. */
static wchar_t *lengthened(wchar_t *full) {
    if (full == NULL || wcslen(full) < MAX_PATH - 12 || wcsncmp(full, L"\\\\?\\", 4) == 0) return full;
    int share = is_separator(full[0]) && is_separator(full[1]);
    wchar_t *out = share ? joined(L"\\\\?\\UNC", 7, L"", full + 1) : joined(L"\\\\?\\", 4, L"", full);
    free(full);
    return out;
}

static wchar_t *full_of(const char *path) {
    wchar_t *wide = mt_utf8_to_wide(path);
    wchar_t *full = wide != NULL ? full_path(wide) : NULL;
    free(wide);
    return full;
}

wchar_t *wj_long_path(const char *path) {
    return lengthened(full_of(path));
}

wchar_t *wj_short_path(const char *path, size_t limit) {
    wchar_t *full = full_of(path);
    if (full == NULL || wcslen(full) <= limit) return full;
    full = lengthened(full);
    DWORD room = full != NULL ? GetShortPathNameW(full, NULL, 0) : 0;
    wchar_t *brief = room > 0 ? (wchar_t *)malloc((size_t)room * sizeof(wchar_t)) : NULL;
    DWORD used = brief != NULL ? GetShortPathNameW(full, brief, room) : 0;
    free(full);
    if (used > 0 && used < room) {
        /* Back from \\?\C:\ to C:\, and from \\?\UNC\server to \\server. */
        int share = wcsncmp(brief, L"\\\\?\\UNC\\", 8) == 0;
        size_t skip = share ? 6 : wcsncmp(brief, L"\\\\?\\", 4) == 0 ? 4 : 0;
        if (share) brief[6] = L'\\';
        if (used - skip <= limit) {
            wmemmove(brief, brief + skip, used - skip + 1);
            return brief;
        }
    }
    free(brief);
    return NULL;
}

/* `path` as it looks from the folder `base`, an absolute path. */
static wchar_t *seen_from(const wchar_t *base, const wchar_t *path) {
    int same_drive = base[0] != L'\0' && base[1] == L':';
    if (path[0] != L'\0' && path[1] == L':') {
        /* C:tool is relative to the folder that is current on drive C. */
        same_drive = same_drive && CompareStringOrdinal(base, 1, path, 1, TRUE) == CSTR_EQUAL;
        if (is_separator(path[2]) || !same_drive) return full_path(path);
        path += 2;
    } else if (is_separator(path[0])) {
        /* \tool is relative to the drive, \\server\share\tool to nothing. */
        if (is_separator(path[1]) || !same_drive) return full_path(path);
        wchar_t *rooted = joined(base, 2, L"", path);
        wchar_t *full = rooted != NULL ? full_path(rooted) : NULL;
        free(rooted);
        return full;
    }
    wchar_t *below = joined(base, wcslen(base), L"\\", path);
    wchar_t *full = below != NULL ? full_path(below) : NULL;
    free(below);
    return full;
}

static int is_file(const wchar_t *full) {
    wchar_t *path = lengthened(_wcsdup(full));
    DWORD attributes = path != NULL ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    free(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

/* The program that `stem`, an absolute path, stands for. Takes over `stem`. */
static wchar_t *program_at(wchar_t *stem, const ending_list *endings, int is_path) {
    if (stem == NULL) return NULL;
    size_t n = wcslen(stem);
    int complete = n > ENDING_LENGTH && known_ending(stem + n - ENDING_LENGTH) >= 0;
    if (complete && is_file(stem)) return stem;
    for (int i = 0; i < endings->count; i++) {
        wchar_t *candidate = joined(stem, n, L"", endings->order[i]);
        if (candidate != NULL && is_file(candidate)) {
            free(stem);
            return candidate;
        }
        free(candidate);
    }
    if (is_path && !complete && is_file(stem)) return stem;
    free(stem);
    return NULL;
}

char *wj_find_program(const char *name, const char *dir, const wchar_t *env) {
    wchar_t *wanted = mt_utf8_to_wide(name);
    wchar_t *folder = mt_utf8_to_wide(dir != NULL && dir[0] != '\0' ? dir : ".");
    wchar_t *base = folder != NULL ? full_path(folder) : NULL;
    wchar_t *found = NULL;
    free(folder);
    if (wanted != NULL && wanted[0] != L'\0' && base != NULL) {
        ending_list endings = ending_order(env);
        if (wcspbrk(wanted, L"\\/:") != NULL) {
            found = program_at(seen_from(base, wanted), &endings, 1);
        } else {
            wchar_t *path = env_value(env, L"PATH");
            wchar_t *entry = path != NULL ? _wcsdup(path) : NULL;
            for (const wchar_t *p = path; entry != NULL && found == NULL && *p != L'\0';) {
                /* A semicolon within quotes belongs to the folder's name. */
                size_t n = 0;
                int quoted = 0;
                for (; *p != L'\0' && (quoted || *p != L';'); p++) {
                    if (*p == L'"') quoted = !quoted;
                    else entry[n++] = *p;
                }
                entry[n] = L'\0';
                if (*p == L';') p++;
                if (n == 0) continue;
                wchar_t *in = seen_from(base, entry);
                if (in == NULL) continue;
                n = wcslen(in);
                found = program_at(joined(in, n, is_separator(in[n - 1]) ? L"" : L"\\", wanted), &endings, 0);
                free(in);
            }
            free(entry);
            free(path);
        }
    }
    char *result = found != NULL ? mt_wide_to_utf8(found, -1) : NULL;
    free(found);
    free(base);
    free(wanted);
    return result;
}
