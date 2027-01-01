/*
 * test_rt_records.c — descriptors, field records, contexts, metadata and patterns against swiftc.
 *
 * Both compilers write an object for tests/rt/records.swift. Every record of a struct or enum in swiftc's object has to
 * be in ours, in the same section, equally visible, with the same fields.
 */
#include "parser.h"
#include "rt_source.h"
#include "rt_records.h"

#include <time.h>
#include <unistd.h>

static int failures, checks, later;

typedef struct { char *name; RtLayout layout; } Facts;      /* of the types that are not generic; `name` has the suffix WV */
static Facts *facts;
static size_t nfacts, facts_cap;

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

static bool ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && strcmp(s + n - k, with) == 0;
}

/* Our object for all structs and enums of the file. */
static bool write_ours(const char *text, const char *path, bool exported) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    CgModule *mod = calloc(1, sizeof(*mod));
    if (!mod) return false;
    cg_mod_init(mod, "M");
    RtDecl self = { .kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M" };
    RtEmit e = { .mod = mod, .arena = &arena, .module = &self, .exported = exported };
    RtSource *source = rt_source_new(&e);
    ParseResult res;
    SourceFile *file = parse_source_file(&arena, text, (uint32_t)strlen(text), &res);
    bool ok = file && res.ok && rt_source_add(source, file, RT_ORIGIN_FILE, "_A41C9ACFC66B783E8263240A5E497A90") &&
              rt_source_resolve(source);
    if (!ok) printf("FAIL: tests/rt/records.swift: %s\n", e.error ? e.error : "does not parse");
    clock_t before = clock();
    size_t count = 0;
    for (size_t i = 0; ok && i < rt_source_count(source); i++) {
        const RtDecl *d = rt_source_decl(source, i);
        if (d->kind != RT_DECL_STRUCT && d->kind != RT_DECL_ENUM) continue;
        count++;
        const RtLayout *l = rt_decl_layout(&e, d);
        bool one = l && rt_emit_type_records(&e, d);
        if (one && d->sig.ndepths) one = rt_emit_generic_pattern(&e, d);
        else if (one && l->fixed) one = rt_emit_static_metadata(&e, d);
        const char *table = one && l->fixed && !d->sig.ndepths ? rt_symbol(&e, d, RT_SYM_VALUE_WITNESSES) : NULL;
        if (table) {
            if (nfacts == facts_cap && !(facts = realloc(facts, (facts_cap = facts_cap * 2u + 64u) * sizeof(*facts)))) abort();
            facts[nfacts++] = (Facts){ strdup(table), *l };
        }
        if (one) continue;
        printf("FAIL: %s is refused: %s\n", d->name, e.error ? e.error : "no reason");
        failures++;
        e.error = NULL;
    }
    double ms = (double)(clock() - before) * 1000.0 / CLOCKS_PER_SEC;
    if (ok && !exported) printf("%zu types written in %.2f ms\n", count, ms);
    if (ok && !cg_mod_write_obj(mod, path, CG_PLAT_MACOS)) {
        printf("FAIL: %s\n", me_error(&mod->me));
        ok = false;
    }
    cg_mod_free(mod);
    free(mod);
    arena_free(&arena);
    return ok;
}

static void first_difference(const char *want, const char *got) {
    size_t line = 0, i = 0;
    for (; want[i] && want[i] == got[i]; i++)
        if (want[i] == '\n') line = i + 1u;
    printf("    swiftc: %.*s\n    ours:   %.*s\n", (int)strcspn(want + line, "\n"), want + line, (int)strcspn(got + line, "\n"),
           got + line);
}

static const char *linkage(const RecSym *s) {
    return !s->external ? "local" : s->weak ? "shared" : s->private_ext ? "hidden" : "public";
}

/* The layout that swiftc wrote into the witness table of a type that is not generic. */
static void compare_layout(const RecObject *o, const Facts *f) {
    const RecSym *s = rec_find(o, f->name);
    if (!s) return;
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    struct { uint64_t size, stride; uint32_t flags, xi; } w;
    memcpy(&w, o->data + sec->offset + (s->addr - sec->addr) + 64u, sizeof(w));
    checks++;
    bool pod = !(w.flags & 0x10000u), takable = !(w.flags & 0x100000u);
    if (w.size == f->layout.size && w.stride == f->layout.stride && (w.flags & 0xFFu) + 1u == f->layout.align &&
        w.xi == f->layout.xi && pod == f->layout.pod && takable == f->layout.bitwise_takable) return;
    printf("FAIL: %s: swiftc %llu %llu %u %u %d %d, ours %u %u %u %u %d %d\n", f->name, w.size, w.stride, (w.flags & 0xFFu) + 1u,
           w.xi, pod, takable, f->layout.size, f->layout.stride, f->layout.align, f->layout.xi, f->layout.pod, f->layout.bitwise_takable);
    failures++;
}

static void compare(const char *dir, const char *text, bool testing) {
    char path[160], cmd[512];
    snprintf(path, sizeof(path), "%s/m.swift", dir);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "import Foundation\n%sfunc keep() { print(Hidden.self, HiddenE.self, Hid2.self, Hid2.In.self, Hid2.InE.self) }\n", text);
    fclose(f);
    snprintf(cmd, sizeof(cmd), "cd %s && rm -f m.o && xcrun swiftc -c -parse-as-library -module-name M -swift-version 5 "
             "-suppress-warnings %s -target arm64-apple-macos26.0 m.swift -o m.o > log 2>&1; grep error: log", dir,
             testing ? "-enable-testing" : "");
    system(cmd);
    RecObject theirs, ours;
    snprintf(path, sizeof(path), "%s/ours.o", dir);
    if (!write_ours(text, path, testing)) { failures++; return; }
    snprintf(cmd, sizeof(cmd), "%s/m.o", dir);
    if (!rec_open(&theirs, cmd) || !rec_open(&ours, path)) { printf("FAIL: cannot read the objects\n"); failures++; return; }
    static const char *const kSuffix[] = { "Mn", "MF", "MXM", "MXE", "MXX", "Mf", "N", "MP", "MI", "Hn" };
    for (size_t i = 0; i < theirs.nsyms; i++) {
        const RecSym *s = theirs.by_name[i];
        bool wanted = false;
        for (size_t k = 0; k < sizeof(kSuffix) / sizeof(*kSuffix); k++) wanted |= ends(s->name, kSuffix[k]);
        if (!wanted || strstr(s->name, "_pMF") || strstr(s->name, "$sSo")) continue;
        size_t n = strlen(s->name);
        while (n && strchr("MnFXfNPIHE", s->name[n - 1u])) n--;
        if (n && s->name[n - 1u] == 'C') continue;      /* classes are not ours yet */
        const RecSym *o = rec_find(&ours, s->name);
        const struct section_64 *a = &theirs.sects[s->sect - 1u], *b = o ? &ours.sects[o->sect - 1u] : NULL;
        if (!o && (ends(s->name, "Mf") || ends(s->name, "N"))) {
            char cache[512];
            snprintf(cache, sizeof(cache), "%.*sMl", (int)n, s->name);
            if (rec_find(&theirs, cache)) { later++; continue; }
        }
        checks++;
        if (!o) { printf("FAIL: %s is missing\n", s->name); failures++; continue; }
        if (strncmp(a->sectname, b->sectname, 16) || strncmp(a->segname, b->segname, 16) || strcmp(linkage(s), linkage(o))) {
            printf("FAIL: %s: swiftc %.16s %s, ours %.16s %s\n", s->name, a->sectname, linkage(s), b->sectname, linkage(o));
            failures++;
        }
        RecText x = { 0 }, y = { 0 };
        rec_put(&x, "%s", "");
        rec_put(&y, "%s", "");
        rec_render(&theirs, s->name, 0, &x);
        rec_render(&ours, s->name, 0, &y);
        if (strcmp(x.v, y.v)) {
            printf("FAIL: %s\n", s->name);
            first_difference(x.v, y.v);
            failures++;
        }
        free(x.v);
        free(y.v);
    }
    for (size_t i = 0; i < nfacts; i++) {
        compare_layout(&theirs, &facts[i]);
        free(facts[i].name);
    }
    nfacts = 0;
    rec_close(&theirs);
    rec_close(&ours);
}

/* What the descriptions cannot express has to be refused, not written wrongly. */
static void refuses(const char *text, const char *because) {
    Arena arena;
    arena_init(&arena, 1u << 16);
    RtDecl self = { .kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M" };
    RtEmit e = { .arena = &arena, .module = &self };
    RtSource *s = rt_source_new(&e);
    ParseResult res;
    SourceFile *file = parse_source_file(&arena, text, (uint32_t)strlen(text), &res);
    bool ok = file && res.ok && rt_source_add(s, file, RT_ORIGIN_FILE, NULL) && rt_source_resolve(s);
    for (size_t i = 0; ok && i < rt_source_count(s); i++) {
        const RtDecl *d = rt_source_decl(s, i);
        if (d->kind == RT_DECL_STRUCT || d->kind == RT_DECL_ENUM) ok = rt_decl_layout(&e, d) != NULL;
    }
    checks++;
    if (ok || !e.error || !strstr(e.error, because)) {
        printf("FAIL: refused for '%s', not '%s': %s\n", e.error ? e.error : "nothing", because, text);
        failures++;
    }
    arena_free(&arena);
}

int main(void) {
    char dir[] = "/tmp/rt_records.XXXXXX", cmd[128];
    char *text = slurp("tests/rt/records.swift");
    if (!text || !mkdtemp(dir)) { printf("FAIL: run this in the project folder\n"); return 2; }
    compare(dir, text, true);
    compare(dir, text, false);
    refuses("@objc enum E: Int { case a, b }", "raw value");
    refuses("protocol P { associatedtype A }\nstruct G<T: P, U: P, V> where U.A == T.A, V == U.A { var a: V }", "same-type");
    refuses("protocol P { associatedtype A }\nstruct G<T: P, U: P> where U.A == T.A, U == T { var a: T }", "equal");
    refuses("protocol P { associatedtype A }\nstruct G<T, U, V: P> where T == V, T == V.A { var a: T }", "equal");
    refuses("protocol P { associatedtype A }\nstruct I: P { typealias A = Int }\nstruct G<T: P> { var a: T.A }\n"
            "struct S { var g: G<I> }", "no generic parameter");
    if (failures && getenv("RT_KEEP")) printf("objects: %s\n", dir);
    else {
        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        system(cmd);
    }
    free(text);
    free(facts);
    printf("test_rt_records: %d checks, %d failures; %d metadata records need a completion function\n", checks, failures, later);
    return failures != 0;
}
