/* Use -parse-as-library -emit-ir -module-name Probe on generics.swift.
 * Pass the IR file to this checker, once for -Onone and once for -O. */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef struct { const char *symbol, *args; bool seen; } Probe;

/* p = pointer, i = i64, s = swiftself, r = sret. The optional suffix is
 * the LLVM argument name. Ignore optimizer-dependent pointer attributes. */
#define CHECK(symbol, args) {symbol, args, false}
static Probe probes[] = {
    CHECK("9freeTypes", "p,p,pT,pU"),
    CHECK("9reordered", "p,p,i,pT,pU,pT.Alpha,pT.Beta,pU.Alpha"),
    CHECK("7forward", "p,p,pA,pB,pA.Alpha,pB.Alpha,pB.Beta"),
    CHECK("7markers", "r,p,pT"),
    CHECK("9inherited", "p,pT,pT.Derived"),
    CHECK("8metatype", "p,pT,pT.Alpha"),
    CHECK("10associated", "p,p,pT,pU,pT.Source,pU.Beta,pT.Item.Alpha"),
    CHECK("7equated", "p,p,pT,pU,pT.Source,pU.Alpha"),
    CHECK("4CellV5fetch", "p,p\"Cell<T>\",pV,pV.Beta,s"),
    CHECK("7inspect", "pT,pT.Alpha"),
    CHECK("11constrained", "p\"Cell<T>\",pT.Beta,s"),
    CHECK("8dispatch", "p,p,pT,pU,pT.Reader,pU.Beta"),
    CHECK("EP5fetch", "p,p,p,s,pSelf,pSelfWitnessTable"),
    CHECK("10nodeMethod", "p,pV,pV.Beta,s"),
    CHECK("10fromBranch", "p"),
    CHECK("8fromNode", "p"),
    CHECK("5extra", "p,pT.Beta"),
    CHECK("8fromType", "p"),
    CHECK("8fromCell", "p,pT,pT.Alpha"),
    CHECK("9inoutNode", "p,pT,pT.Alpha"),
    CHECK("10objectOnly", "p,pT,pT.Alpha"),
    CHECK("12optionalNode", "i,pT,pT.Alpha"),
    CHECK("9plainPack", "p,i,p\"each E\""),
    CHECK("9mixedPack", "p,p,i,pT,p\"each E\",pT.Beta,p\"each E.Alpha\""),
    CHECK("10pairedPack", "p,i,p\"each E\",p\"each F\",p\"each E.Alpha\",p\"each F.Beta\""),
    CHECK("13separatePacks", "p,p,i,i,p\"each E\",p\"each F\",p\"each E.Alpha\",p\"each F.Beta\""),
    CHECK("10valueFirst", "i,p,iN,pT,pT.Alpha"),
    CHECK("9valueLast", "i,p,pT,iN,pT.Alpha"),
};
#undef CHECK

static bool arguments(const char *start, const char *spec) {
    const char *p = strchr(start, '(');
    if (!p) return false;
    ++p;
    while (*spec) {
        const char *end = p;
        int depth = 0;
        while (*end && (depth || (*end != ',' && *end != ')'))) {
            if (*end == '(') ++depth;
            if (*end == ')') --depth;
            ++end;
        }
        if (!*end || end == p || end - p >= 512) return false;
        char arg[512];
        memcpy(arg, p, (size_t)(end - p));
        arg[end - p] = '\0';
        char kind = strstr(arg, "swiftself") ? 's' : strstr(arg, "sret(") ? 'r'
                  : !strncmp(arg, "ptr ", 4) ? 'p' : !strncmp(arg, "i64 ", 4) ? 'i' : '?';
        if (*spec++ != kind) return false;
        size_t n = strcspn(spec, ",");
        const char *name = strrchr(arg, '%');
        if (n && (!name || strlen(name + 1) != n || strncmp(name + 1, spec, n))) return false;
        spec += n;
        if (!*spec) return *end == ')';
        if (*end != ',') return false;
        ++spec;
        p = end + 1;
        while (*p == ' ') ++p;
    }
    return false;
}

/* GEP indices use words before optimization and bytes afterwards. The
 * class offsets depend on the declaring class, including its superclass. */
typedef struct { const char *owner, *plain, *optimized, *loaded; bool seen; } Recovery;
#define WORD(owner, base, index, bytes, result) \
    {owner, "ptr, ptr " base ", i64 " #index "\n", "i8, ptr " base ", i64 " #bytes "\n", \
     result " = load ptr,", false}
static Recovery paths[] = {
    WORD("4CellV5fetch", "%\"Cell<T>\"", 2, 16, "%T"),
    WORD("4CellV5fetch", "%\"Cell<T>\"", 3, 24, "%T.Alpha"),
    {"8fromNode", "%1 = load ptr, ptr %0,", NULL, NULL, false},
    WORD("8fromNode", "%1", 10, 80, "%T"),
    WORD("8fromNode", "%1", 11, 88, "%T.Alpha"),
    WORD("8fromType", "%0", 10, 80, "%T"),
    WORD("8fromType", "%0", 11, 88, "%T.Alpha"),
    WORD("10fromBranch", "%1", 14, 112, "%V"),
    WORD("10fromBranch", "%1", 15, 120, "%U"),
    WORD("10fromBranch", "%1", 16, 128, "%V.Beta"),
    WORD("10fromBranch", "%1", 17, 136, "%U.Alpha"),
    {"9inherited", "%T.Derived, i32 1\n", "%T.Derived, i64 8\n", "%T.Alpha = load ptr,", false},
    {"10associated", "@swift_getAssociatedTypeWitness(i64 0, ptr %T.Source, ptr %T,", NULL, NULL, false},
    {"8dispatch", "%T.Reader, i32 1\n", "%T.Reader, i64 8\n", NULL, false},
};
#undef WORD

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: generics file.ll\n", stderr); return 2; }
    FILE *ir = fopen(argv[1], "r");
    if (!ir) { perror(argv[1]); return 2; }
    char line[8192], previous[8192] = "";
    const char *owner = "";
    bool ok = true, forwarded = false, dispatched = false;
    while (fgets(line, sizeof(line), ir)) {
        if (!strncmp(line, "define ", 7)) {
            owner = "";
            if (!strstr(line, "swiftcc ") || (!strstr(line, "TW\"(") &&
                strncmp(line, "define swiftcc ", 15))) continue;
            for (size_t j = 0; j < COUNT(probes); ++j) {
                Probe *p = &probes[j];
                const char *symbol = strstr(line, p->symbol);
                if (!symbol) continue;
                if (p->seen || !arguments(symbol, p->args)) {
                    fprintf(stderr, "expected one %s (%s), got %s", p->symbol, p->args, line);
                    ok = false;
                }
                p->seen = true;
                owner = p->symbol;
                break;
            }
        }
        if (line[0] == '}') owner = "";
        if (!*owner) continue;
        for (size_t j = 0; j < COUNT(paths); ++j) {
            Recovery *r = &paths[j];
            if (strcmp(owner, r->owner) || (r->loaded && !strstr(line, r->loaded))) continue;
            const char *source = r->loaded ? previous : line;
            if (strstr(source, r->plain) || (r->optimized && strstr(source, r->optimized))) r->seen = true;
        }
        memcpy(previous, line, strlen(line) + 1);
        const char *call = strstr(line, "call swiftcc i64 ");
        if (!call) continue;
        /* Specialization can remove both unused value parameters. */
        if (!strcmp(owner, "7forward") && strstr(call, "9reordered"))
            forwarded |= arguments(call, "p,p,i,pB,pA,pB.Alpha,pB.Beta,pA.Alpha") ||
                         (strstr(call, "FTf") && arguments(call, "i,pB,pA,pB.Alpha,pB.Beta,pA.Alpha"));
        if (!strcmp(owner, "8dispatch") && strstr(call, "call swiftcc i64 %"))
            dispatched |= arguments(call, "p1,pU,pU.Beta,s0,pT,pT.Reader");
    }
    if (ferror(ir)) ok = false;
    if (fclose(ir)) ok = false;
    for (size_t j = 0; j < COUNT(probes); ++j)
        if (!probes[j].seen) { fprintf(stderr, "missing %s\n", probes[j].symbol); ok = false; }
    for (size_t j = 0; j < COUNT(paths); ++j)
        if (!paths[j].seen) { fprintf(stderr, "missing recovery %s[%zu]\n", paths[j].owner, j); ok = false; }
    if (!forwarded || !dispatched) {
        fprintf(stderr, "unexpected call order (forwarded=%d dispatched=%d)\n", forwarded, dispatched);
        ok = false;
    }
    if (!ok) return 1;
    printf("generics: %zu signatures, %zu recovery checks, 2 calls\n", COUNT(probes), COUNT(paths));
    return 0;
}
