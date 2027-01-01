/* Read only the declarations of the exported Swift probes. Attributes such
 * as "returned" change with optimization. The ABI types must agree. */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name, *result, *arguments;
    bool seen;
} Shape;

/* b,c,s,w,l,q = i1,i8,i16,i32,i64,i128. h,f,d = half,float,double.
 * p = pointer. v = four floats. I = indirect result through sret. */
static Shape expected[] = {
    {"Byte", "c", "c", false},
    {"Bit", "b", "b", false},
    {"Half", "h", "h", false},
    {"Quad", "q", "q", false},
    {"Text", "lp", "lp", false},
    {"Object", "p", "p", false},
    {"FRef", "pp", "pp", false},
    {"Ints", "p", "p", false},
    {"Empty", "", "", false},
    {"Three", "w", "w", false},
    {"Pair32", "l", "l", false},
    {"OneLong", "lc", "lc", false},
    {"Mixed", "sdc", "sdc", false},
    {"Nested", "l", "l", false},
    {"Alt", "cfw", "cfw", false},
    {"Five", "I", "p", false},
    {"Tiny", "l", "l", false},
    {"Packed", "hhw", "hhw", false},
    {"XY", "ff", "ff", false},
    {"Wide", "dddd", "dddd", false},
    {"Split", "I", "p", false},
    {"Vec", "v", "v", false},
    {"Vec3", "v", "v", false},
    {"Vec8", "vv", "vv", false},
    {"Vec16", "vvvv", "vvvv", false},
    {"Vec32", "I", "p", false},
    {"TinyFP", "hh", "hh", false},
    {"TinyU8", "s", "s", false},
    {"Tuple", "w", "ccc", false},
    {"PairT", "l", "ww", false},
    {"FloatT", "dff", "dff", false},
    {"FiveT", "I", "lllll", false},
    {"Meta", "", "", false},
    {"ClassMeta", "p", "p", false},
    {"ProtoMeta", "pp", "pp", false},
    {"AnyMeta", "p", "p", false},
    {"SomeMeta", "c", "c", false},
    {"SomeClass", "l", "l", false},
    {"SomeByte", "s", "s", false},
    {"SomeHalf", "w", "w", false},
    {"SomeWord", "l", "l", false},
    {"SomeReal", "l", "l", false},
    {"SomeDouble", "lc", "lc", false},
    {"SomeQuad", "llc", "llc", false},
    {"SomeInt", "lc", "lc", false},
    {"TwiceInt", "ls", "ls", false},
    {"SomeBool", "c", "c", false},
    {"TwiceBool", "c", "c", false},
    {"SomeText", "ll", "ll", false},
    {"SomeThree", "w", "w", false},
    {"SomePair", "lc", "lc", false},
    {"SomeVec", "llc", "llc", false},
    {"SomeFloatT", "llc", "llc", false},
    {"SomeDoubleT", "llc", "llc", false},
    {"SomeDouble4", "I", "p", false},
    {"SomeXY", "lc", "lc", false},
    {"SomeHandle", "l", "l", false},
    {"SomeArr", "l", "l", false},
    {"SomeFunc", "ll", "ll", false},
    {"Two", "c", "c", false},
    {"Color", "c", "c", false},
    {"Single", "d", "d", false},
    {"Choice", "lc", "lc", false},
    {"Weight", "lc", "lc", false},
    {"WideChoice", "llc", "llc", false},
    {"Link", "l", "l", false},
    {"Payload", "lc", "lc", false},
    {"Short", "w", "w", false},
    {"Any", "I", "p", false},
    {"AnyObject", "p", "p", false},
    {"Exist", "I", "p", false},
    {"ObjectExist", "pp", "pp", false},
    {"SomeReader", "I", "p", false},
    {"Failure", "p", "p", false},
    {"EmptyTuple", "", "", false},
};

static char field(const char *p) {
    static const struct { const char *type; char code; } fields[] = {
        {"i1", 'b'}, {"i8", 'c'}, {"i16", 's'}, {"i32", 'w'}, {"i64", 'l'}, {"i128", 'q'},
        {"ptr", 'p'}, {"half", 'h'}, {"float", 'f'}, {"double", 'd'}, {"<4 x float>", 'v'}
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        size_t n = strlen(fields[i].type);
        if (!strncmp(p, fields[i].type, n) && !isalnum((unsigned char)p[n])) return fields[i].code;
    }
    return '?';
}

static bool signature(char *line, Shape *shape, const char *name, const char *open) {
    const char *cc = strstr(line, "swiftcc ");
    if (!cc || cc > name) return false;
    const char *ret = cc + strlen("swiftcc ");
    const char *expected_result = shape->result;
    bool indirect = *expected_result == 'I';
    if (indirect || !*expected_result) {
        if (strncmp(ret, "void ", 5)) return false;
    } else {
        const char *brace = memchr(ret, '{', (size_t)(name - ret));
        const char *p = brace ? brace + 1 : ret;
        if (!brace) {
            while (field(p) == '?' && p < name) {
                p = strchr(p, ' ');
                if (!p) return false;
                ++p;
            }
        }
        while (p < name) {
            while (*p == ' ') ++p;
            if (p >= name || !*expected_result || field(p) != *expected_result++) return false;
            const char *next = memchr(p, ',', (size_t)(name - p));
            if (!next) break;
            p = next + 1;
        }
        if (*expected_result) return false;
    }
    const char *arguments = shape->arguments;
    for (const char *p = open + 1; *p && *p != ')';) {
        while (*p == ' ') ++p;
        const char *begin = p;
        unsigned depth = 0;
        for (; *p; ++p) {
            if (!depth && (*p == ',' || *p == ')')) break;
            if (*p == '(') ++depth;
            if (*p == ')') --depth;
        }
        if (!*p) return false;
        const char *sr = strstr(begin, "sret(");
        if (sr && sr < p) {
            if (!indirect || begin != open + 1 || field(begin) != 'p') return false;
            indirect = false;
        } else if (!*arguments || field(begin) != *arguments++) return false;
        if (*p == ',') ++p;
    }
    return !indirect && !*arguments;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    FILE *input = fopen(argv[1], "r");
    if (!input) return 2;
    size_t cap = 0, count = sizeof(expected) / sizeof(expected[0]);
    char *line = NULL;
    unsigned failures = 0;
    while (getline(&line, &cap, input) >= 0) {
        if (strncmp(line, "define ", 7)) continue;
        const char *symbol = strstr(line, "@probe_");
        if (!symbol) continue;
        const char *name = symbol + strlen("@probe_");
        const char *open = strchr(name, '(');
        if (!open) { ++failures; continue; }
        size_t n = (size_t)(open - name), i = 0;
        for (; i < count; ++i)
            if (strlen(expected[i].name) == n && !memcmp(expected[i].name, name, n)) break;
        if (i == count || expected[i].seen || !signature(line, &expected[i], symbol, open)) {
            fprintf(stderr, "unexpected signature %s", line);
            ++failures;
        }
        if (i < count) expected[i].seen = true;
    }
    if (ferror(input)) ++failures;
    free(line);
    if (fclose(input)) ++failures;
    for (size_t i = 0; i < count; ++i) {
        if (!expected[i].seen) {
            fprintf(stderr, "missing probe %s\n", expected[i].name);
            ++failures;
        }
    }
    printf("%zu Swift signatures, %u failures\n", count, failures);
    return failures != 0;
}
