/*
 * test_rt_class.c — places of generic arguments, field offsets and vtable entries in class metadata against swiftc.
 *
 * swiftc compiles tests/rt/classes.swift. Its class descriptors tell where each part begins, and its metadata which
 * function stands in each entry. The methods and their order are read from its method descriptors.
 */
#include "../compiler/parser.h"
#include "../compiler/rt_source.h"
#include "rt_records.h"

#include <unistd.h>

static int failures, checks;

static void same(const char *cls, const char *what, uint64_t want, uint64_t got) {
    checks++;
    if (want == got) return;
    printf("FAIL: %s: %s: swiftc %llu, ours %llu\n", cls, what, want, got);
    failures++;
}

static bool ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && strcmp(s + n - k, with) == 0;
}

static uint32_t word(const RecObject *o, const RecSym *s, uint64_t off) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    uint32_t v;
    memcpy(&v, o->data + sec->offset + (s->addr - sec->addr) + off, 4);
    return v;
}

/* What the pointer at an offset from a symbol refers to. */
static const char *pointee(const RecObject *o, const RecSym *s, uint64_t off) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    uint64_t at = s->addr - sec->addr + off;
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + sec->reloff);
    uint32_t k = rec_reloc_at(o, sec, at);
    if (k >= sec->nreloc || (uint64_t)r[k].r_address != at || !r[k].r_extern) return "";
    return o->strings + o->all[r[k].r_symbolnum].n_un.n_strx;
}

/* The methods of a class in vtable order, from the symbols inside its descriptor. */
static void add_methods(RtEmit *e, const RecObject *o, const RecSym *descriptor, RtDecl *d) {
    const RecSym *end = o->syms + o->nsyms, *s = descriptor + 1;
    size_t n = 0;
    while (s + n < end && ends(s[n].name, "Tq")) n++;
    RtMethod *m = ARENA_ALLOC_N(e->arena, RtMethod, n + 1u);
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(s[i].name) - 2u;
        m[i].descriptor = arena_copy_cstr(e->arena, s[i].name);
        m[i].symbol = arena_copy_bytes(e->arena, s[i].name, len);
        m[i].instance = true;
    }
    d->methods = m;
    d->nmethods = n;
}

static void check_class(RtEmit *e, const RecObject *o, const RtDecl *d) {
    const RecSym *desc = rec_find(o, rt_symbol(e, d, RT_SYM_DESCRIPTOR));
    const RtClassMembers *m = rt_class_members(e, d);
    if (!desc || !m) { printf("FAIL: %s: %s\n", d->name, m ? "no descriptor" : e->error); failures++; return; }
    uint32_t flags = word(o, desc, 0);
    bool resilient = (flags >> 29) & 1u;
    same(d->name, "start known", !resilient, m->fixed);
    uint32_t members = word(o, desc, 32);
    same(d->name, "number of members", members, (m->end - m->generic_args) / 8u);
    if (!resilient) same(d->name, "size of the metadata", word(o, desc, 28), m->end / 8u);
    if (word(o, desc, 36)) same(d->name, "field offsets", word(o, desc, 40), m->field_offsets / 8u);
    same(d->name, "has a vtable", flags >> 31, d->nmethods != 0);
    if (d->nmethods) {
        uint64_t header = desc[1].addr - desc->addr - 8u;
        same(d->name, "vtable", word(o, desc, header), m->vtable / 8u);
        same(d->name, "entries", word(o, desc, header + 4u), d->nmethods);
    }
    if (!m->fixed) {
        checks++;
        if (!rec_find(o, m->base)) { printf("FAIL: %s: %s is not in swiftc's object\n", d->name, m->base); failures++; }
        return;
    }
    const RecSym *meta = d->sig.ndepths ? NULL : rec_find(o, rt_symbol(e, d, RT_SYM_METADATA));
    if (!meta) return;
    /* every entry of the class and its superclasses holds the method or an override of it */
    for (const RtDecl *a = d; a && a->origin == RT_ORIGIN_FILE; a = a->superclass ? a->superclass->decl : NULL)
        for (size_t i = 0; i < a->nmethods; i++) {
            const RtDecl *owner = NULL;
            uint32_t offset = 0;
            checks++;
            if (!rt_vtable_entry(e, a, i, &owner, &offset) || owner != a) {
                printf("FAIL: %s: entry of %s: %s\n", d->name, a->methods[i].symbol, e->error ? e->error : "wrong class");
                failures++;
                continue;
            }
            const char *got = pointee(o, meta, offset), *want = a->methods[i].symbol;
            const char *tail = want + strlen("_$s1M") + 1u + strlen(a->name) + 1u;
            /* an override with another calling convention stands behind a thunk: its name, the entry's name, TV */
            if (strcmp(got, want) == 0 || (a != d && (ends(got, tail) || ends(got, "TV")))) {
                /* the same entry asked for as an override */
                RtMethod over = { .symbol = got, .descriptor = a->methods[i].descriptor, .introduced_by = a };
                RtDecl sub = *d;
                uint32_t again = 0;
                sub.methods = &over;
                sub.nmethods = 1;
                if (a != d && (!rt_vtable_entry(e, &sub, 0, &owner, &again) || owner != a || again != offset)) {
                    printf("FAIL: %s: override of %s\n", d->name, want);
                    failures++;
                }
                continue;
            }
            printf("FAIL: %s: entry at %u is '%s', not %s\n", d->name, offset, got, want);
            failures++;
        }
}

int main(void) {
    char dir[] = "/tmp/rt_class.XXXXXX", cmd[512], text[1u << 14];
    FILE *f = fopen("tests/rt/classes.swift", "rb");
    if (!f || !mkdtemp(dir)) { printf("FAIL: run this in the project folder\n"); return 2; }
    text[fread(text, 1, sizeof(text) - 1u, f)] = '\0';
    fclose(f);
    snprintf(cmd, sizeof(cmd), "(echo import Foundation; cat tests/rt/classes.swift) > %s/m.swift && cd %s && xcrun swiftc -c "
             "-parse-as-library -module-name M -swift-version 5 -suppress-warnings -target arm64-apple-macos26.0 m.swift -o m.o "
             "> log 2>&1; grep error: log", dir, dir);
    system(cmd);
    RecObject o;
    snprintf(cmd, sizeof(cmd), "%s/m.o", dir);
    bool ok = rec_open(&o, cmd);
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    system(cmd);
    if (!ok) { printf("FAIL: swiftc wrote no object\n"); return 1; }

    /* the class of another module is described by hand below */
    char *foreign = strstr(text, ": JSONEncoder");
    if (foreign) memset(foreign, ' ', strlen(": JSONEncoder"));

    Arena arena;
    arena_init(&arena, 1u << 20);
    static CgModule mod;
    cg_mod_init(&mod, "M");
    RtDecl self = { .kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M" };
    RtDecl foundation = { .kind = RT_DECL_MODULE, .origin = RT_ORIGIN_EXTERNAL, .access = RT_ACCESS_PUBLIC, .name = "Foundation" };
    RtDecl encoder = { .kind = RT_DECL_CLASS, .origin = RT_ORIGIN_EXTERNAL, .access = RT_ACCESS_OPEN, .name = "JSONEncoder",
                       .parent = &foundation, .resilient = true };
    RtEmit e = { .mod = &mod, .arena = &arena, .module = &self };
    RtSource *source = rt_source_new(&e);
    ParseResult res;
    SourceFile *file = parse_source_file(&arena, text, (uint32_t)strlen(text), &res);
    if (!file || !res.ok || !rt_source_add(source, file, RT_ORIGIN_FILE, NULL) || !rt_source_resolve(source)) {
        printf("FAIL: tests/rt/classes.swift: %s\n", e.error ? e.error : "does not parse");
        return 1;
    }
    size_t n = rt_source_count(source);
    for (size_t i = 0; i < n; i++) {
        RtDecl *d = (RtDecl *)(uintptr_t)rt_source_decl(source, i);
        if (strcmp(d->name, "Coder") == 0) d->superclass = rt_type_of_decl(&e, &encoder);
        const RecSym *desc = rec_find(&o, rt_symbol(&e, d, RT_SYM_DESCRIPTOR));
        if (desc) add_methods(&e, &o, desc, d);
    }
    /* subclasses first: the order of the questions must not matter */
    for (size_t i = n; i-- > 0;) check_class(&e, &o, rt_source_decl(source, i));
    checks++;
    if (rt_class_members(&e, &encoder)) { printf("FAIL: a class that may change has no fixed places\n"); failures++; }
    rec_close(&o);
    cg_mod_free(&mod);
    arena_free(&arena);
    printf("test_rt_class: %zu classes, %d checks, %d failures\n", n, checks, failures);
    return failures != 0;
}
