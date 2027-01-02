#include <windows.h>

__declspec(dllimport) int cffi_dependency_value(void);

__declspec(dllexport) int FixtureDependency(void)
{
    return cffi_dependency_value();
}

__declspec(dllexport) const WCHAR *FixtureWideW(const WCHAR *text)
{
    return text;
}

__declspec(dllexport) const WCHAR *FixtureUnpairedW(void)
{
    static const WCHAR text[] = {0xd800, 0};
    return text;
}

__declspec(dllexport) const WCHAR *FixtureMultiW(void)
{
    static const WCHAR text[] = {L'a', 0, 0xdc00, 0, 0};
    return text;
}

/* Structures by value in the sizes that the Win64 convention treats
 * differently: 1, 2, 4 and 8 bytes travel in a register, all others through a
 * pointer to a copy. Each function changes what it returns, so that a value
 * handed back unread cannot pass for a result. */
typedef struct { unsigned char a; } Byte1;
typedef struct { unsigned char a, b, c; } Byte3;
typedef struct { short a, b; } Short2;
typedef struct { float a, b; } Float2;
typedef struct { double a, b, c; } Double3;
typedef struct { int n; double x; unsigned char last; } Mixed;
typedef struct { Short2 first; Mixed inner; Float2 pair; } Nested;

__declspec(dllexport) Byte1 FixtureByte1(Byte1 v) { v.a++; return v; }
__declspec(dllexport) Byte3 FixtureByte3(Byte3 v) { return (Byte3){v.c, v.a, v.b}; }
__declspec(dllexport) Short2 FixtureShort2(Short2 v) { return (Short2){v.b, v.a}; }
__declspec(dllexport) Float2 FixtureFloat2(Float2 v) { return (Float2){v.b, v.a}; }
__declspec(dllexport) Double3 FixtureDouble3(Double3 v, double scale)
{
    return (Double3){v.a * scale, v.b * scale, v.c * scale};
}
__declspec(dllexport) Nested FixtureNested(int before, Nested v, int after)
{
    v.first.a = (short)before;
    v.inner.n += after;
    v.inner.last++;
    v.pair.b = -v.pair.b;
    return v;
}

/* By reference: read one structure, change another, fill a third. */
__declspec(dllexport) int FixtureReference(const Nested *in, Short2 *change, Mixed *out)
{
    change->a += in->first.a;
    *out = in->inner;
    out->n = -out->n;
    return in->inner.n;
}

/* Arrays of structures, and structures that hold arrays. */
typedef struct { Short2 points[3]; char name[8]; WCHAR wide[4]; } Holder;

__declspec(dllexport) int FixtureArray(const Short2 *in, Short2 *out, int count)
{
    int sum = 0;
    for (int i = 0; i < count; i++) {
        sum += in[i].a;
        out[i] = (Short2){in[i].b, in[i].a};
    }
    return sum;
}

__declspec(dllexport) void FixtureHolder(Holder *h)
{
    Short2 first = h->points[0];
    h->points[0] = h->points[2];
    h->points[2] = first;
    h->name[0] = 'B';
    h->wide[0] = L'W';
}

/* A structure whose last field has as many elements as another field says. */
typedef struct { int count; int values[]; } Counted;

__declspec(dllexport) int FixtureCounted(Counted *c)
{
    int sum = 0;
    for (int i = 0; i < c->count; i++) {
        sum += c->values[i];
        c->values[i] = -c->values[i];
    }
    return sum;
}

/* Some functions of Windows say how many elements there are also when the
 * structure that they got has no room for them. */
__declspec(dllexport) int FixtureReport(int *fields, int field, int count)
{
    fields[field] = count;
    return 0;
}

/* Functions as they occur in Windows: one that leaves its outputs alone when
 * it fails, one that reports how much it wrote, and one that returns a
 * pointer value that stands for failure. */
typedef struct { const char *text; char name[4]; } Borrowed;

__declspec(dllexport) int FixtureUntouched(Borrowed *out, const char **text)
{
    (void)out;
    (void)text;
    return 0;
}

__declspec(dllexport) int FixtureFill(char *buffer, int *size)
{
    for (int i = 0; i < *size; i++) buffer[i] = 'x';
    buffer[2] = 0;
    *size = 3;
    return 1;
}

__declspec(dllexport) int FixtureFillWide(WCHAR *buffer, int size)
{
    for (int i = 0; i < size; i++) buffer[i] = L'y';
    buffer[size - 2] = 0;
    buffer[size - 1] = 0;
    return 1;
}

__declspec(dllexport) void *FixtureInvalid(void)
{
    return INVALID_HANDLE_VALUE;
}

__declspec(dllexport) int FixtureVariadic(int *out, int count, ...)
{
    __builtin_va_list args;
    __builtin_va_start(args, count);
    *out = 0;
    for (int i = 0; i < count; i++) *out += __builtin_va_arg(args, int);
    __builtin_va_end(args);
    return 1;
}

__declspec(dllexport) int FixtureLength(const unsigned char *bytes, int length)
{
    return bytes == NULL ? -1 : length;
}