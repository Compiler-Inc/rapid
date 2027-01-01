/*
 * test_rt_mangle.c — compiler/rt_source.c and rt_mangle.c against swiftc.
 *
 * Every name we make for the declarations in tests/rt/source.swift and for functions over the types below has to be a
 * symbol of the object that swiftc writes for the same source.
 */
#include "parser.h"
#include "rt_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures, checks;

/* context, type: a function over the type is declared in that type (or at file scope for "") */
static const char *const kTypes[][2] = {
    { "", "Int" }, { "", "[Int]" }, { "", "[String: Int]?" }, { "", "Set<Int>" }, { "", "Any" }, { "", "AnyObject" },
    { "", "()" }, { "", "(Int, String)" }, { "", "(a: Int, b: (Double, Float))" }, { "", "Int.Type" }, { "", "Any.Type" },
    { "", "any Shape" }, { "", "any Shape & Hashy" }, { "", "Base & Hashy" }, { "", "(any Hashy)?" }, { "", "Error" },
    { "", "any Hashy & Sendable" }, { "", "(any Hashy).Type" }, { "", "any Hashy & AnyObject" },
    { "", "(Int) -> String" }, { "", "() -> Void" }, { "", "(Int, String) -> (Int, Int)" }, { "", "((Int, Int)) -> Int" },
    { "", "(inout Int) throws -> Void" }, { "", "() async throws -> Int" }, { "", "@Sendable () -> Void" },
    { "", "@MainActor (Int) -> Void" }, { "", "@Sendable @MainActor () async -> Void" }, { "", "((Int) -> Void) -> Void" },
    { "", "(@escaping (Int) -> Void) -> Void" }, { "", "@convention(block) (Int) -> Int" },
    { "", "@convention(c) (Int32) -> Int32" }, { "", "() throws(Oops) -> Int" },
    { "", "Plain" }, { "", "Plain.Nested" }, { "", "[Plain.Deep: Plain.Nested]" }, { "", "Pair<[Int], Int>" },
    { "", "Pair<[Int], Int>.Inner<String>" }, { "", "Pair<[Int], Int>.Side" }, { "", "Tree<Tree<Plain>>" },
    { "", "Leaf<Base>" }, { "", "Counter" }, { "", "Date" }, { "", "[Date?]" }, { "", "CGRect" }, { "", "CGFloat" },
    { "", "UnsafePointer<Int8>?" }, { "", "Range<Int>" }, { "", "Result<Int, any Error>" }, { "", "Result<Plain, Oops>" },
    { "", "(Plain, Plain, Mixed, Mixed, Plain)" }, { "", "[Character: Substitute.SubstituteOther]" }, { "", "NSObject" },
    { "", "\xC3\x9C" "ber" }, { "", "(Int64, Int8, UInt16, Bool, Bool, Float)" }, { "", "Optional<Optional<Int>>" },
    { "Pair", "A" }, { "Pair", "(A, B)" }, { "Pair", "[B: A.Element]" }, { "Pair", "Pair" }, { "Pair", "Side" },
    { "Pair", "Inner<A>" }, { "Pair", "(A) -> B" }, { "Pair", "A.Iterator" }, { "Many", "(C.ID, A.Element, A.Iterator, B)" }, { "Many.Pick", "Self" },
    { "Pair.Inner", "(A, B, C)" }, { "Pair.Inner", "Pair<[B], B>?" }, { "Pair.Side", "Self" },
    { "Uses", "S.Unit" }, { "Uses", "(S.Other, S.Unit)" }, { "Uses", "[S.Other]" }, { "Tree", "Tree<(T, T)>" },
    { "Leaf", "[Int: T]" }, { "Plain.Nested", "Self" }, { "Holder", "Handler" },
};
#define NTYPES (sizeof(kTypes) / sizeof(kTypes[0]))

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t n = 0, cap = 1u << 16;
    char *p = malloc(cap);
    for (size_t got; p && (got = fread(p + n, 1, cap - n - 1u, f)) > 0;) {
        n += got;
        if (cap - n < 2u) p = realloc(p, cap *= 2u);
    }
    fclose(f);
    if (p) p[n] = '\0';
    return p;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

typedef struct { char **v; size_t n; } Symbols;

static void expect(const Symbols *s, const char *name, const char *what, const char *error) {
    checks++;
    if (name && bsearch(&name, s->v, s->n, sizeof(*s->v), by_text)) return;
    failures++;
    printf("FAIL: %s: %s\n", what, name ? name : error ? error : "no name");
    size_t best = 0, at = 0;
    for (size_t i = 0; name && i < s->n; i++) {
        size_t k = 0;
        while (name[k] && s->v[i][k] == name[k]) k++;
        if (k > best) { best = k; at = i; }
    }
    if (getenv("RT_ALL")) {
        for (size_t i = 0; name && i < s->n; i++)
            if (strncmp(s->v[i], name, best) == 0) printf("  swiftc has: %s\n", s->v[i]);
    } else if (best > 8) printf("  swiftc has: %s\n", s->v[at]);
}

/* Case symbols exist for public enums of a library with evolution only. */
static const char kPublicEnums[] =
    "public enum Flat { case one, two(Int), three(x: Int, String), four(x: Int), five((Int, String)) }\n"
    "public struct Outer<A> { public enum Inner<B> { case none, both(A, B), nest(Outer<B>), fn((A) -> B) } }\n"
    "public enum Keyed<C: Identifiable, B: Hashable, A: Collection> where C.ID: Hashable, A.Element: Comparable, "
    "A.Index: Hashable, B: CustomStringConvertible { case a(A.Element), b(C.ID, A.Index), c(B) }\n"
    "public enum Bound<T: AnyObject, U: RandomAccessCollection> where U.Element == Int { case a(T), b(U) }\n"
    "public indirect enum List { case end, cons(Int, List) }\n";

static Symbols compile(const char *dir, const char *src, const char *flags, char **text) {
    char path[160], cmd[1024];
    Symbols s = { NULL, 0 };
    *text = NULL;
    snprintf(path, sizeof(path), "%s/m.swift", dir);
    FILE *f = fopen(path, "wb");
    if (!f || fputs(src, f) < 0 || fclose(f)) return s;
    snprintf(cmd, sizeof(cmd), "cd %s && xcrun swiftc -c -parse-as-library -module-name M -swift-version 5 -suppress-warnings %s "
             "-target arm64-apple-macos26.0 m.swift -o m.o > log 2>&1; nm -j m.o > syms 2>/dev/null; rm -f m.o; grep error: log",
             dir, flags);
    system(cmd);
    snprintf(path, sizeof(path), "%s/syms", dir);
    char *names = *text = slurp(path);
    size_t lines = 0;
    for (char *p = names; p && *p; p++) lines += *p == '\n';
    s.v = calloc(lines + 1u, sizeof(*s.v));
    for (char *p = names; s.v && p && *p;) {
        char *end = strchr(p, '\n');
        if (!end) break;
        *end = '\0';
        s.v[s.n++] = p;
        p = end + 1;
    }
    if (!s.n) printf("FAIL: swiftc wrote no object\n");
    else qsort(s.v, s.n, sizeof(*s.v), by_text);
    return s;
}

/* Packs, integer parameters and types that need not be copyable: described by hand, the parser does not read all of it. */
static const char kPacks[] =
    "public protocol P { associatedtype A; associatedtype B }\n"
    "public struct Pk<each T> { public var v: (repeat each T) }\n"
    "public struct Pk2<A, each T> { public var v: (A, repeat each T); public var g: (repeat Array<each T>) }\n"
    "public struct PkP<each T: P> { public var v: (repeat (each T).A) }\n"
    "public struct N<let n: Int> { public var a: Int }\n"
    "public struct N2<let n: Int, T> { public var a: T }\n"
    "public struct NC<T: ~Copyable>: ~Copyable { public var a: Int\n"
    "    public func f() {}\n    public func g<U>(_ u: U) {}\n    public func h<U: ~Copyable>(_ u: borrowing U) {} }\n"
    "public struct NE<A, B: ~Copyable & ~Escapable> { public var a: A }\n"
    "public struct Holder { public var p: Pk<Int, String>; public var e: Pk< >; public var n: N<5>; public var m: N<-3>;\n"
    "    public var o: N<-1>; public var q: Pk2<Int, String, [Int]>; public var z: N2<0, Int>; public var y: N2<1, Bool> }\n"
    "public func f1<each T>(_ a: repeat each T) {}\n"
    "public func f2<each T, each U>(_ a: repeat (each T, each U)) {}\n"
    "public func f2b<each T, each U>(_ a: repeat (each U, each T), b: repeat each U) {}\n"
    "public func f3<each T: P>(_ a: repeat each T) where repeat (each T).A: Hashable {}\n"
    "public func f4<each T: Hashable, U>(_ a: repeat [each T], u: U) -> (repeat each T, U) { fatalError() }\n"
    "public func f5<T: ~Copyable>(_ a: borrowing T) {}\n"
    "public func f6<T: P, let n: Int>(_ a: T, b: N<n>) {}\n"
    "public func f7<let n: Int>(_ a: N<n>) {}\n"
    "public func f8<T>(_ a: borrowing T) where T: ~Escapable, T: ~Copyable {}\n"
    "public func f9<A, each T, each U>(_ a: A, _ t: repeat each T, u: repeat each U) {}\n"
    "public func f10<each T>(_ a: Pk<repeat [each T]>) -> Pk<Int, repeat each T> { fatalError() }\n"
    "public struct Deep<each T> { public func m<each W>(_ w: repeat (each T, each W)) {} }\n";

static RtType *made(RtEmit *e, RtTypeKind kind, const RtType *inner) {
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    t->kind = kind;
    t->result = inner;
    return t;
}

static const RtType *each(RtEmit *e, const RtType *pattern) { return made(e, RT_TY_PACK_EXPANSION, pattern); }

static const RtType *integer(RtEmit *e, int64_t v) {
    RtType *t = made(e, RT_TY_INTEGER, NULL);
    t->integer = v;
    return t;
}

/* A tuple or pack of up to three types, NULL for none. */
static const RtType *list(RtEmit *e, RtTypeKind kind, const RtType *a, const RtType *b, const RtType *c) {
    RtType *t = made(e, kind, kind == RT_TY_FUNC ? list(e, RT_TY_TUPLE, NULL, NULL, NULL) : NULL);
    const RtType *in[] = { a, b, c }, **v = ARENA_ALLOC_N(e->arena, const RtType *, 3);
    RtElem *es = ARENA_ALLOC_N(e->arena, RtElem, 3);
    size_t n = 0;
    for (; n < 3 && in[n]; n++) {
        v[n] = in[n];
        es[n].type = in[n];
    }
    if (kind == RT_TY_PACK) {
        t->args = v;
        t->nargs = n;
    } else {
        t->elems = es;
        t->nelems = n;
    }
    return t;
}

/* `form`: one letter for each parameter: T, p pack, v value, c ~Copyable, e ~Copyable & ~Escapable; '/' before the
 * parameters of the next depth. */
static RtGenericSig sig_of(RtEmit *e, const char *form, const RtRequirement *reqs, size_t nreqs) {
    size_t n = strlen(form), k = 0;
    unsigned *per = ARENA_ALLOC_N(e->arena, unsigned, n + 1u);
    RtGenericParam *ps = ARENA_ALLOC_N(e->arena, RtGenericParam, n + 1u);
    RtRequirement *rs = ARENA_ALLOC_N(e->arena, RtRequirement, nreqs + 1u);
    RtGenericSig s = { .params_per_depth = per, .ndepths = 1, .params = ps, .reqs = rs, .nreqs = nreqs };
    for (size_t i = 0; i < nreqs; i++) rs[i] = reqs[i];
    for (const char *p = form; *p; p++) {
        if (*p == '/') { s.ndepths++; continue; }
        ps[k++] = (RtGenericParam){ .is_pack = *p == 'p', .is_value = *p == 'v', .not_copyable = *p == 'c' || *p == 'e',
                                    .not_escapable = *p == 'e' };
        per[s.ndepths - 1u]++;
    }
    return s;
}

static RtDecl *entity(RtEmit *e, RtDeclKind kind, const char *name, const RtDecl *parent, RtGenericSig sig) {
    RtDecl *d = ARENA_ALLOC(e->arena, RtDecl);
    d->kind = kind;
    d->name = name;
    d->parent = parent;
    d->access = RT_ACCESS_PUBLIC;
    d->sig = sig;
    return d;
}

static void packs(RtEmit *e, const Symbols *s) {
    const RtGenericSig none = { 0 };
    const RtType *t = rt_type_param(e, 0, 0), *u = rt_type_param(e, 0, 1), *v = rt_type_param(e, 0, 2);
    const RtType *w = rt_type_param(e, 1, 0), *in = rt_std_type(e, "Int"), *str = rt_std_type(e, "String");
    const RtDecl *m = e->module, *array = rt_std_decl(e, "Array");
    const RtType *ts = rt_type_apply(e, array, &t, 1), *us = rt_type_apply(e, array, &u, 1);
    const RtType *ints = rt_type_apply(e, array, &in, 1);
    RtDecl *p = entity(e, RT_DECL_PROTOCOL, "P", m, none);
    RtType *ta = made(e, RT_TY_ASSOC, t);
    ta->proto = p;
    ta->name = "A";
    const RtRequirement tp = { .kind = RT_REQ_CONFORMS, .subject = t, .proto = p };
    const RtRequirement f3r[] = { tp, { .kind = RT_REQ_CONFORMS, .subject = ta, .proto = rt_std_decl(e, "Hashable") } };
    const RtRequirement th = { .kind = RT_REQ_CONFORMS, .subject = t, .proto = rt_std_decl(e, "Hashable") };
    const RtRequirement tu = { .kind = RT_REQ_SAME_SHAPE, .subject = t, .type = u };
    const RtRequirement tw = { .kind = RT_REQ_SAME_SHAPE, .subject = t, .type = w };
    RtDecl *pk = entity(e, RT_DECL_STRUCT, "Pk", m, sig_of(e, "p", NULL, 0));
    RtDecl *pk2 = entity(e, RT_DECL_STRUCT, "Pk2", m, sig_of(e, "Tp", NULL, 0));
    RtDecl *pkp = entity(e, RT_DECL_STRUCT, "PkP", m, sig_of(e, "p", &tp, 1));
    RtDecl *n1 = entity(e, RT_DECL_STRUCT, "N", m, sig_of(e, "v", NULL, 0));
    RtDecl *n2 = entity(e, RT_DECL_STRUCT, "N2", m, sig_of(e, "vT", NULL, 0));
    RtDecl *nc = entity(e, RT_DECL_STRUCT, "NC", m, sig_of(e, "c", NULL, 0));
    RtDecl *ne = entity(e, RT_DECL_STRUCT, "NE", m, sig_of(e, "Te", NULL, 0));
    RtDecl *h = entity(e, RT_DECL_STRUCT, "Holder", m, none);
    RtDecl *deep = entity(e, RT_DECL_STRUCT, "Deep", m, sig_of(e, "p", NULL, 0));
#define L(kind, a, b, c) list(e, RT_TY_##kind, a, b, c)
#define APPLY1(d, a) rt_type_apply(e, d, (const RtType *const[]){ a }, 1)
#define APPLY2(d, a, b) rt_type_apply(e, d, (const RtType *const[]){ a, b }, 2)
    const struct { const RtDecl *parent; const char *name; const RtType *type; } vars[] = {
        { pk, "v", L(TUPLE, each(e, t), NULL, NULL) }, { pk2, "v", L(TUPLE, t, each(e, u), NULL) },
        { pk2, "g", L(TUPLE, each(e, us), NULL, NULL) }, { pkp, "v", L(TUPLE, each(e, ta), NULL, NULL) },
        { n1, "a", in }, { n2, "a", u }, { nc, "a", in }, { ne, "a", t },
        { h, "p", APPLY1(pk, L(PACK, in, str, NULL)) }, { h, "e", APPLY1(pk, L(PACK, NULL, NULL, NULL)) },
        { h, "n", APPLY1(n1, integer(e, 5)) }, { h, "m", APPLY1(n1, integer(e, -3)) }, { h, "o", APPLY1(n1, integer(e, -1)) },
        { h, "q", APPLY2(pk2, in, L(PACK, str, ints, NULL)) }, { h, "z", APPLY2(n2, integer(e, 0), in) },
        { h, "y", APPLY2(n2, integer(e, 1), rt_std_type(e, "Bool")) },
    };
    for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++) {
        RtDecl *d = entity(e, RT_DECL_VAR, vars[i].name, vars[i].parent, vars[i].parent->sig);
        d->type = vars[i].type;
        expect(s, rt_member_symbol(e, d, "vg"), vars[i].name, e->error);
    }
    static const char *const kB[] = { NULL, "b" }, *const kU[] = { NULL, "u" }, *const kNU[] = { NULL, NULL, "u" };
    const struct { const char *name; const RtType *type; RtGenericSig sig; const RtDecl *parent; const char *const *labels; } fs[] = {
        { "f1", L(FUNC, each(e, t), NULL, NULL), sig_of(e, "p", NULL, 0), m, NULL },
        { "f2", L(FUNC, each(e, L(TUPLE, t, u, NULL)), NULL, NULL), sig_of(e, "pp", &tu, 1), m, NULL },
        { "f2b", L(FUNC, each(e, L(TUPLE, u, t, NULL)), each(e, u), NULL), sig_of(e, "pp", &tu, 1), m, kB },
        { "f3", L(FUNC, each(e, t), NULL, NULL), sig_of(e, "p", f3r, 2), m, NULL },
        { "f4", L(FUNC, each(e, ts), u, NULL), sig_of(e, "pT", &th, 1), m, kU },
        { "f5", L(FUNC, t, NULL, NULL), sig_of(e, "c", NULL, 0), m, NULL },
        { "f6", L(FUNC, t, APPLY1(n1, u), NULL), sig_of(e, "Tv", &tp, 1), m, kB },
        { "f7", L(FUNC, APPLY1(n1, t), NULL, NULL), sig_of(e, "v", NULL, 0), m, NULL },
        { "f8", L(FUNC, t, NULL, NULL), sig_of(e, "e", NULL, 0), m, NULL },
        { "f9", L(FUNC, t, each(e, u), each(e, v)), sig_of(e, "Tpp", NULL, 0), m, kNU },
        { "f10", L(FUNC, APPLY1(pk, L(PACK, each(e, ts), NULL, NULL)), NULL, NULL), sig_of(e, "p", NULL, 0), m, NULL },
        { "m", L(FUNC, each(e, L(TUPLE, t, w, NULL)), NULL, NULL), sig_of(e, "p/p", &tw, 1), deep, NULL },
        { "f", L(FUNC, NULL, NULL, NULL), nc->sig, nc, NULL },
        { "g", L(FUNC, w, NULL, NULL), sig_of(e, "c/T", NULL, 0), nc, NULL },
        { "h", L(FUNC, w, NULL, NULL), sig_of(e, "c/c", NULL, 0), nc, NULL },
    };
    for (size_t i = 0; i < sizeof(fs) / sizeof(fs[0]); i++) {
        RtDecl *d = entity(e, RT_DECL_FUNC, fs[i].name, fs[i].parent, fs[i].sig);
        RtType *ty = ARENA_ALLOC(e->arena, RtType);
        *ty = *fs[i].type;
        if (strcmp(fs[i].name, "f4") == 0) ty->result = L(TUPLE, each(e, t), u, NULL);
        if (strcmp(fs[i].name, "f10") == 0) ty->result = APPLY1(pk, L(PACK, in, each(e, t), NULL));
        d->type = ty;
        d->labels = fs[i].labels;
        d->nlabels = fs[i].labels ? ty->nelems : 0;
        expect(s, rt_member_symbol(e, d, "F"), fs[i].name, e->error);
    }
    /* arguments in place of parameters */
    const RtType *args[] = { in, L(PACK, str, ints, NULL) }, *empty[] = { in, L(PACK, NULL, NULL, NULL) };
    const struct { const RtType *type; const RtType *const *with; const char *want; } subs[] = {
        { L(TUPLE, t, each(e, u), NULL), args, "Si_SSSaySiGt" },
        { L(TUPLE, each(e, us), NULL, NULL), args, "SaySSG_SaySaySiGGt" },
        { L(TUPLE, t, each(e, u), NULL), empty, "Si" }, { L(TUPLE, each(e, u), NULL, NULL), empty, "yt" },
        { rt_type_of_decl(e, pk2), args, "1M3Pk2VySiSS_SaySiGQPG" },
        { L(TUPLE, each(e, L(TUPLE, t, u, NULL)), NULL, NULL), args, "Si_SSt_Si_SaySiGtt" },
    };
    for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
        const RtType *got = rt_type_substitute(e, subs[i].type, &pk2->sig, subs[i].with);
        const char *name = got ? rt_mangled_type(e, got) : NULL;
        checks++;
        if (name && strcmp(name, subs[i].want) == 0) continue;
        failures++;
        printf("FAIL: substitution %zu: %s, expected %s\n", i, name ? name : e->error, subs[i].want);
    }
}

int main(void) {
    char dir[] = "/tmp/rt_mangle.XXXXXX", cmd[128];
    if (!mkdtemp(dir)) return 2;
    char *decls = slurp("tests/rt/source.swift");
    if (!decls) { printf("FAIL: run this in the project folder\n"); return 2; }
    size_t cap = strlen(decls) + 65536u, len = 0;
    char *src = malloc(cap);
    if (!src) return 2;
    len += (size_t)snprintf(src, cap, "%s", decls);
    for (size_t i = 0; i < NTYPES; i++) {
        const char *c = kTypes[i][0], *t = kTypes[i][1];
        /* arrays and optionals of the type show whether substitutions are counted as swiftc does */
        len += (size_t)snprintf(src + len, cap - len, *c ? "extension %s { func probe%zu(_ a: [%s], with b: (%s)?) -> (%s) "
                                "{ fatalError() } }\n" : "%sfunc probe%zu(_ a: [%s], with b: (%s)?) -> (%s) "
                                "{ fatalError() }\n", c, i, t, t, t);
    }
    char *names;
    Symbols s = compile(dir, src, "", &names);
    if (!s.n) return 1;

    Arena arena;
    arena_init(&arena, 1u << 20);
    CgModule *mod = calloc(1, sizeof(*mod));
    if (!mod) return 2;
    cg_mod_init(mod, "M");
    RtDecl self = { .kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M" };
    RtEmit e = { .mod = mod, .arena = &arena, .module = &self };
    RtSource *source = rt_source_new(&e);
    ParseResult res;
    SourceFile *file = parse_source_file(&arena, decls, (uint32_t)strlen(decls), &res);
    if (!file || !res.ok || !rt_source_add(source, file, RT_ORIGIN_FILE, "_A41C9ACFC66B783E8263240A5E497A90") || !rt_source_resolve(source)) {
        printf("FAIL: tests/rt/source.swift: %s\n", e.error ? e.error : "does not parse");
        return 1;
    }
    for (size_t i = 0; i < rt_source_count(source); i++) {
        const RtDecl *d = rt_source_decl(source, i);
        expect(&s, rt_symbol(&e, d, RT_SYM_DESCRIPTOR), d->name, e.error);
        if (d->kind == RT_DECL_PROTOCOL) continue;
        expect(&s, rt_symbol(&e, d, RT_SYM_FIELDS), d->name, e.error);
        expect(&s, rt_symbol(&e, d, RT_SYM_ACCESSOR), d->name, e.error);
        for (size_t k = 0; k < d->ncases; k++) {
            if (d->cases[k].payload) expect(&s, rt_typeref(&e, d->cases[k].payload, &d->sig), d->cases[k].name, e.error);
        }
        for (size_t k = 0; k < d->nfields; k++) {
            if (d->kind == RT_DECL_CLASS) expect(&s, rt_field_offset_symbol(&e, d, &d->fields[k]), d->fields[k].name, e.error);
            expect(&s, rt_field_typeref(&e, &d->fields[k], &d->sig), d->fields[k].name, e.error);
        }
        e.error = NULL;
    }
    for (size_t i = 0; i < NTYPES; i++) {
        const RtDecl *context = *kTypes[i][0] ? rt_source_find(source, kTypes[i][0]) : &self;
        const RtType *t = rt_source_parse_type(source, kTypes[i][1], context);
        const char *name = NULL;
        if (t) {
            char fn[32];
            snprintf(fn, sizeof(fn), "probe%zu", i);
            const RtType *args[1] = { t };
            RtElem ps[2] = { { .type = rt_type_apply(&e, rt_std_decl(&e, "Array"), args, 1) },
                             { .type = rt_type_apply(&e, rt_std_decl(&e, "Optional"), args, 1) } };
            RtType type = { .kind = RT_TY_FUNC, .elems = ps, .nelems = 2, .result = t };
            const char *labels[2] = { NULL, "with" };
            RtDecl d = { .kind = RT_DECL_FUNC, .name = fn, .parent = context, .sig = context->sig, .type = &type,
                         .labels = labels, .nlabels = 2 };
            name = rt_member_symbol(&e, &d, "F");
        }
        expect(&s, name, kTypes[i][1], e.error);
        e.error = NULL;
    }
    char *enum_names;
    Symbols es = compile(dir, kPublicEnums, "-enable-library-evolution", &enum_names);
    RtSource *enums = rt_source_new(&e);
    file = parse_source_file(&arena, kPublicEnums, (uint32_t)strlen(kPublicEnums), &res);
    if (!es.n || !rt_source_add(enums, file, RT_ORIGIN_FILE, NULL) || !rt_source_resolve(enums)) return 1;
    for (size_t i = 0; i < rt_source_count(enums); i++) {
        const RtDecl *d = rt_source_decl(enums, i);
        for (size_t k = 0; k < d->ncases; k++) expect(&es, rt_case_symbol(&e, d, &d->cases[k]), d->cases[k].name, e.error);
    }
    char *pack_names;
    Symbols ps = compile(dir, kPacks, "", &pack_names);
    if (!ps.n) return 1;
    packs(&e, &ps);
    free(ps.v);
    free(pack_names);
    free(es.v);
    free(enum_names);
    if (failures && getenv("RT_KEEP")) printf("swiftc's symbols: %s/syms\n", dir);
    else {
        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        system(cmd);
    }
    cg_mod_free(mod);
    free(mod);
    arena_free(&arena);
    free(s.v);
    free(names);
    free(src);
    free(decls);
    printf("test_rt_mangle: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
