/* build_exports.c: the exported symbols of the SDK's libraries, sorted, without the starts that neighbours share.
 *
 * Each symbol has a place: the modules that link a library with it, and the version it is there from. The version is that
 * of the newest declaration that its name is made of; a symbol that no declaration claims has none. */
#include "build_exports.h"
#include "sdk_image_ast.h"
#include "sdk_image_format.h"
#include "target.h"

#include <stdlib.h>

static void *must(void *p) {
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    return p;
}

/* ---- Reading ---- */

void sdk_build_add_export(SdkBuild *b, StrView name, SdkModuleId module) {
    if (b->export_count == b->export_cap) {
        if (b->export_cap > UINT32_MAX / 2) { fprintf(stderr, "sdk build: too many symbols\n"); exit(2); }
        b->export_cap = b->export_cap ? b->export_cap * 2 : 1024;
        b->exports = must(realloc(b->exports, b->export_cap * sizeof(*b->exports)));
    }
    b->exports[b->export_count++] = (SdkBuildExport){ name, module };
}

/* Every program links these two, whatever it imports. */
static bool is_always_linked(StrView library) {
    return sv_eq_cstr(library, "/usr/lib/libSystem.B.dylib") || sv_eq_cstr(library, "/usr/lib/libobjc.A.dylib");
}

static bool read_rows(SdkBuild *b, SdkModuleId m, SdkTsv *t) {
    const SdkModuleId swift = sdk_build_find_module(b, sv_from_cstr("Swift"));
    StrView f[4];
    for (int got; (got = sdk_tsv_row(t, &b->arena, f, 4)) != 0;) {
        if (got > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        if (got != 4) return sdk_build_fail(b, "%s:%u: expected 4 columns", t->path, t->line);
        if (sv_eq_cstr(f[2], "ld") || sv_eq_cstr(f[2], "reexport")) continue;
        const StrView name = sv_make(arena_copy_bytes(&b->arena, f[0].ptr, f[0].len), f[0].len);
        sdk_build_add_export(b, name, m);
        if (swift && swift != m && is_always_linked(f[1])) sdk_build_add_export(b, name, swift);
    }
    return true;
}

bool sdk_load_exports(SdkBuild *b) {
    for (uint32_t m = 1; m < b->module_count; m++) {
        SdkBuildModule *mod = &b->modules[m];
        const bool links = mod->links && mod->links[0];
        const size_t n = strlen(b->dir) + strlen(mod->info.name) + sizeof("/.symbols.tsv");
        char *path = arena_alloc(&b->arena, n, 1);
        snprintf(path, n, "%s/%s.symbols.tsv", b->dir, mod->info.name);
        SdkTsv t;
        if (!sdk_tsv_open(&t, path)) {
            if (links) sdk_build_report(b, m, "exports", mod->info.name, "no symbols file");
            else mod->info.flags |= SDK_MOD_EXPORTS;
            continue;
        }
        const bool ok = read_rows(b, m, &t);
        sdk_tsv_close(&t);
        if (!ok) return false;
        mod->info.flags |= SDK_MOD_EXPORTS;
    }
    return true;
}

/* ---- Versions ---- */

typedef struct Versions {
    SdkBuild *b;
    uint32_t *known;              /* by declaration: version + 1, 0: not asked yet */
    SdkMap by_symbol;
    SdkMap associated;            /* name of an associated type: version of the newest one */
    uint32_t *specialized;        /* by module: version + 1 of the newest function specialized in advance, 0: none */
} Versions;

static uint32_t newer(uint32_t a, uint32_t b) { return a > b ? a : b; }

/* The newest of a declaration, all that is around it and the types that extensions on the way extend. */
static uint32_t since(Versions *v, SdkDeclId id) {
    if (!id) return 0;
    if (v->known[id]) return v->known[id] - 1;
    const SdkBuildDecl *d = &v->b->decls[id];
    v->known[id] = d->introduced + 1;                      /* also ends a circle */
    const uint32_t version = newer(d->introduced, newer(since(v, d->parent), since(v, d->nominal)));
    v->known[id] = version + 1;
    return version;
}

/* `iOS 17.0` in "..., availability: macOS 14.0, iOS 17.0, *; where ...". 0: none is named. */
static uint32_t version_in(StrView args, const char *platform) {
    const char *end = args.ptr + args.len, *p = memmem(args.ptr, args.len, "availability:", 13);
    const size_t n = strlen(platform);
    const char *stop = p ? memchr(p, ';', (size_t)(end - p)) : NULL;
    if (!stop) return 0;
    for (p = memmem(p, (size_t)(stop - p), platform, n); p; p = memmem(p + n, (size_t)(stop - p) - n, platform, n)) {
        if (p[-1] != ' ' || p[n] != ' ') continue;
        uint32_t part[3] = {0}, k = 0;
        for (p += n + 1; k < 3 && p < stop && ((*p >= '0' && *p <= '9') || *p == '.'); p++) {
            if (*p == '.') k++;
            else part[k] = part[k] * 10 + (uint32_t)(*p - '0');
        }
        return part[0] << 16 | part[1] << 8 | part[2];
    }
    return 0;
}

/* @_specialize(exported: true, ..., availability: iOS 17.0, *; where T == Int): the symbol "...Ts5" belongs to it. Which
 * of several is not looked at, so each gets the version of the newest one of its module. */
static void note_specialized(Versions *v, SdkDeclId id) {
    const SdkBuildDecl *d = &v->b->decls[id];
    static const char exported[] = "exported: true";
    for (uint32_t i = 0; d->ast && i < d->ast->attrs.count; i++) {
        const AstAttr *a = &d->ast->attrs.items[i];
        StrView name = a->name;
        if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
        if (!sv_eq_cstr(name, "_specialize")) continue;
        if (!memmem(a->raw_args.ptr, a->raw_args.len, exported, sizeof(exported) - 1)) continue;
        const uint32_t from = version_in(a->raw_args, sdk_target_platform(v->b->target));
        v->specialized[d->module] = newer(v->specialized[d->module], newer(from, since(v, id)) + 1);
    }
}

static bool version_of(const Versions *v, const SdkBuildExport *e, uint32_t *version) {
    if (sdk_map_get(&v->by_symbol, e->name, version)) return true;
    const uint32_t from = v->specialized[e->module];
    if (!from || e->name.len < 3 || memcmp(e->name.ptr + e->name.len - 3, "Ts5", 3) != 0) return false;
    *version = from - 1;
    return true;
}

static void claim(Versions *v, const char *symbol, uint32_t version) {
    uint32_t before = 0;
    if (!symbol || !*symbol) return;
    const StrView name = sv_from_cstr(symbol);
    if (!sdk_map_get(&v->by_symbol, name, &before) || before < version) sdk_map_put(&v->by_symbol, name, version);
}

static void note_associated(Versions *v, SdkDeclId id) {
    const StrView name = sv_from_cstr(v->b->decls[id].name);
    uint32_t before = 0;
    const uint32_t version = since(v, id);
    if (!sdk_map_get(&v->associated, name, &before) || before < version) sdk_map_put(&v->associated, name, version);
}

/* A condition `T: Q` of a protocol is as new as T, whose place in the protocol it needs. An associated type of another
 * protocol is not looked up: the newest one with that name counts. */
static uint32_t version_of_requirement(Versions *v, SdkDeclId protocol, const SdkRequirement *r) {
    const SdkBuildDecl *p = &v->b->decls[protocol];
    const AstType *t = r->subject;
    uint32_t version = newer(since(v, protocol), since(v, r->decl)), named = 0;
    if (!t || t->kind != TYPE_NAMED) return version;
    const StrView name = t->as.named.name.name;
    const AstType *base = t->as.named.base;
    const bool own = !base || base->kind == TYPE_SELF || (base->kind == TYPE_NAMED && sv_eq_cstr(base->as.named.name.name, "Self"));
    for (uint32_t i = 0; own && i < p->member_count; i++) {
        const SdkBuildDecl *d = &v->b->decls[p->members[i]];
        if (d->kind == DECL_ASSOCIATEDTYPE && sv_eq_cstr(name, d->name)) return newer(version, since(v, p->members[i]));
    }
    sdk_map_get(&v->associated, name, &named);
    return newer(version, named);
}

static void claim_foreign(
Versions *v, const SdkBuildDecl *d, uint32_t version) {
    static const char *const starts[] = { "_", "_OBJC_CLASS_$_", "_OBJC_METACLASS_$_" };
    const SdkForeign *f = d->foreign;
    if (!f || !f->c_name || !f->c_name[0]) return;
    const bool is_class = f->kind == SDK_FOREIGN_OBJC_CLASS;
    if (!is_class && f->kind != SDK_FOREIGN_FUNCTION && f->kind != SDK_FOREIGN_GLOBAL) return;
    for (size_t i = is_class ? 1 : 0; i < (is_class ? 3u : 1u); i++) {
        const size_t n = strlen(starts[i]) + strlen(f->c_name) + 1;
        char *name = arena_alloc(&v->b->arena, n, 1);
        snprintf(name, n, "%s%s", starts[i], f->c_name);
        claim(v, name, version);
    }
}

static void claim_all(Versions *v) {
    const SdkBuild *b = v->b;
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].kind == DECL_ASSOCIATEDTYPE && b->decls[i].name) note_associated(v, i);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        const uint32_t version = newer(since(v, i), d->back_deployed_before);
        note_specialized(v, i);
        for (uint32_t k = 0; d->symbols && k < SDK_SYM_KIND_COUNT; k++)
            if (k != SDK_SYM_OPAQUE_UNDERLYING) claim(v, d->symbols[k], version);
        for (uint32_t k = 0; d->signature && k < d->signature->param_count; k++)
            claim(v, d->signature->params[k].default_symbol, version);
        /* the associated types share the list of their protocol */
        for (uint32_t k = 0; d->kind == DECL_PROTOCOL && d->generics && k < d->generics->requirement_count; k++)
            claim(v, d->generics->requirements[k].symbol, version_of_requirement(v, i, &d->generics->requirements[k]));
        claim_foreign(v, d, version);
    }
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        const SdkConformance *c = &b->conformances[i];
        const uint32_t version = newer(since(v, c->decl), newer(since(v, c->nominal), since(v, c->protocol)));
        claim(v, c->witness_table, version);
        claim(v, c->descriptor, version);
    }
}

/* ---- Writing ---- */

static int by_name(const void *a, const void *b) {
    const SdkBuildExport *x = a, *y = b;
    const size_t n = x->name.len < y->name.len ? x->name.len : y->name.len;
    const int c = memcmp(x->name.ptr, y->name.ptr, n);
    if (c) return c;
    if (x->name.len != y->name.len) return x->name.len < y->name.len ? -1 : 1;
    return x->module < y->module ? -1 : x->module > y->module;
}

typedef struct Exports {
    SdkBuild *b;
    SdkExportSections *out;
    uint32_t first_id, place_count, name_count;
    SdkMap places;                /* key: the version, whether it is known, and the modules */
    SdkBytes key;
    StrView last;
    Versions versions;
} Exports;

static uint32_t place_of(Exports *x, const SdkBuildExport *e, uint32_t count) {
    uint32_t version = 0, place;
    const uint32_t known = version_of(&x->versions, e, &version);
    x->key.len = 0;
    sdk_bytes_put(&x->key, &version, sizeof(version));
    sdk_bytes_put(&x->key, &known, sizeof(known));
    for (uint32_t i = 0; i < count; i++)
        if (!i || e[i].module != e[i - 1].module) sdk_bytes_put(&x->key, &e[i].module, sizeof(e[i].module));
    const StrView key = sv_make((const char *)x->key.data, x->key.len);
    if (sdk_map_get(&x->places, key, &place)) return place;
    const uint32_t modules = (uint32_t)(key.len / 4 - 2);
    const SdkImgPlace p = { { x->first_id + (uint32_t)(x->out->ids.len / 4), modules }, version, known };
    sdk_bytes_put(&x->out->places, &p, sizeof(p));
    sdk_bytes_put(&x->out->ids, key.ptr + 8, key.len - 8);
    sdk_map_put(&x->places, sv_make(arena_copy_bytes(&x->b->arena, key.ptr, key.len), key.len), x->place_count);
    return x->place_count++;
}

static void put_name(Exports *x, StrView name, uint32_t place, uint32_t per_block) {
    SdkBytes *names = &x->out->names;
    size_t shared = 0;
    if (x->name_count % per_block == 0) {
        const uint32_t at = (uint32_t)names->len;
        sdk_bytes_put(&x->out->blocks, &at, sizeof(at));
    } else {
        while (shared < x->last.len && shared < name.len && x->last.ptr[shared] == name.ptr[shared]) shared++;
        sdk_bytes_varint(names, shared);
    }
    sdk_bytes_varint(names, name.len - shared);
    sdk_bytes_varint(names, place);
    sdk_bytes_put(names, name.ptr + shared, name.len - shared);
    x->last = name;
}

static void put_slot(uint32_t *slots, uint32_t cap, StrView name, uint32_t block) {
    const uint32_t hash = sdk_img_hash(0, name);
    uint32_t i = hash & (cap - 1);
    while (slots[i]) i = (i + 1) & (cap - 1);
    slots[i] = sdk_img_export_slot(hash, block);
}

static bool put_names(Exports *x, uint32_t names) {
    const SdkBuild *b = x->b;
    uint32_t per_block = 16, cap = 4;
    while (names / per_block >= SDK_IMG_EXPORT_BLOCKS) per_block *= 2;
    while ((uint64_t)cap * 3 < (uint64_t)names * 4) cap *= 2;
    uint32_t *slots = must(calloc(cap, sizeof(*slots)));
    for (uint32_t i = 0, n; i < b->export_count; i += n) {
        const SdkBuildExport *e = &b->exports[i];
        for (n = 1; i + n < b->export_count && sv_eq(e[n].name, e->name); n++) {}
        put_name(x, e->name, place_of(x, e, n), per_block);
        put_slot(slots, cap, e->name, x->name_count++ / per_block);
    }
    sdk_bytes_put(&x->out->slots, slots, cap * sizeof(*slots));
    free(slots);
    return x->out->names.len <= UINT32_MAX || sdk_build_fail(x->b, "the exported symbols need more than 4 GB");
}

bool sdk_make_exports(SdkBuild *b, uint32_t first_id, SdkExportSections *out) {
    Exports x = { .b = b, .out = out, .first_id = first_id };
    x.versions = (Versions){ .b = b, .known = must(calloc(b->decl_count + 1u, sizeof(uint32_t))),
                              .specialized = must(calloc(b->module_count + 1u, sizeof(uint32_t))) };
    claim_all(&x.versions);
    if (b->export_count) qsort(b->exports, b->export_count, sizeof(*b->exports), by_name);
    uint32_t names = 0;
    for (uint32_t i = 0; i < b->export_count; i++) names += !i || !sv_eq(b->exports[i].name, b->exports[i - 1].name);
    const bool ok = put_names(&x, names);
    sdk_map_free(&x.versions.by_symbol);
    sdk_map_free(&x.versions.associated);
    sdk_map_free(&x.places);
    free(x.versions.known);
    free(x.versions.specialized);
    free(x.key.data);
    return ok;
}
