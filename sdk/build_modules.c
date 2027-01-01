/* build_modules.c: modules.tsv into the build model. */
#include "sdk_build.h"

enum { F_NAME, F_ABI, F_FLAGS, F_LINK, F_INSTALL, F_FRAMEWORK, F_EXPORTS, F_OVERLAY, F_INTERFACE, F_LINKS, F_COUNT };

static const char *text(SdkBuild *b, StrView s) { return s.len ? arena_copy_bytes(&b->arena, s.ptr, s.len) : ""; }

/* Takes the part before `sep` off the front. */
static bool part(StrView *s, char sep, StrView *out) {
    if (!s->len) return false;
    const char *at = memchr(s->ptr, sep, s->len);
    uint32_t n = at ? (uint32_t)(at - s->ptr) : s->len;
    *out = sv_make(s->ptr, n);
    *s = at ? sv_make(at + 1, s->len - n - 1) : sv_empty();
    return true;
}

static bool flags(SdkBuild *b, StrView list, uint32_t *out) {
    static const struct { const char *name; uint32_t flag; } names[] = {
        { "swift", SDK_MOD_SWIFT }, { "clang", SDK_MOD_CLANG },
        { "overlay", SDK_MOD_OVERLAY }, { "resilient", SDK_MOD_RESILIENT },
        { "beside", SDK_MOD_BESIDE },
    };
    for (StrView f; part(&list, ',', &f);) {
        uint32_t flag = 0;
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
            if (sv_eq_cstr(f, names[i].name)) flag = names[i].flag;
        if (!flag) return sdk_build_fail(b, "modules.tsv: unknown flag '%.*s'", (int)f.len, f.ptr);
        *out |= flag;
    }
    return true;
}

/* `-module-link-name X -autolink-force-load`: who imports the module loads X, even without using a symbol of it. */
static void find_forced_link(SdkBuild *b, SdkBuildModule *m) {
    StrView flag, rest = sv_from_cstr(m->interface_flags), name = sv_empty();
    bool is_forced = false;
    while (part(&rest, ' ', &flag)) {
        if (sv_eq_cstr(flag, "-autolink-force-load")) is_forced = true;
        if (sv_eq_cstr(flag, "-module-link-name") && !part(&rest, ' ', &name)) break;
    }
    if (!is_forced || !name.len) return;
    StrView links = sv_from_cstr(m->links), link;
    while (part(&links, ',', &link)) {
        const uint32_t kind = sizeof("library:") - 1;
        if (!sv_starts_with_cstr(link, "library:") || !sv_eq(sv_make(link.ptr + kind, link.len - kind), name)) continue;
        m->forced_link = text(b, name);
        return;
    }
    sdk_build_report(b, (SdkModuleId)(m - b->modules), "link", text(b, name),
                     "to be loaded always, and not among the links");
}

static bool add_row(
SdkBuild *b, const StrView *f, uint32_t line) {
    if (!f[F_NAME].len) return sdk_build_fail(b, "modules.tsv:%u: no name", line);
    SdkModuleId id = sdk_build_add_module(b, text(b, f[F_NAME]));
    SdkBuildModule *m = &b->modules[id];
    if (f[F_ABI].len) m->info.abi_name = text(b, f[F_ABI]);
    m->info.link_name = text(b, f[F_LINK]);
    m->info.install_name = text(b, f[F_INSTALL]);
    m->info.is_framework = sv_eq_cstr(f[F_FRAMEWORK], "1");
    m->interface_flags = text(b, f[F_INTERFACE]);
    m->links = text(b, f[F_LINKS]);
    find_forced_link(b, m);
    StrView pair = f[F_OVERLAY], a;
    if (part(&pair, '+', &a)) {
        if (!pair.len) return sdk_build_fail(b, "modules.tsv:%u: bad overlay pair", line);
        m->overlay_a = text(b, a);
        m->overlay_b = text(b, pair);
    }
    return flags(b, f[F_FLAGS], &m->info.flags);
}

static bool add_exports(SdkBuild *b, const SdkMap *names, SdkModuleId id, StrView list) {
    for (StrView e; part(&list, ',', &e);) {
        uint32_t to;
        if (!sdk_map_get(names, e, &to))
            return sdk_build_fail(b, "modules.tsv: %s re-exports %.*s, which is not in the list",
                                  b->modules[id].info.name, (int)e.len, e.ptr);
        SdkBuildModule *m = &b->modules[id];
        sdk_build_push(&m->exports, &m->export_count, &m->export_cap, to);
    }
    return true;
}

static bool read_rows(SdkBuild *b, SdkTsv *t, SdkMap *names, StrView **exports) {
    StrView f[F_COUNT];
    uint32_t cap = 0;
    for (int n; (n = sdk_tsv_row(t, &b->arena, f, F_COUNT)) != 0;) {
        if (n == 2 && sv_eq_cstr(f[0], "#sdk")) { b->sdk_build = text(b, f[1]); continue; }
        if (n > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        if (n != F_COUNT) return sdk_build_fail(b, "modules.tsv:%u: expected %d columns", t->line, F_COUNT);
        if (sdk_map_get(names, f[F_NAME], NULL))
            return sdk_build_fail(b, "modules.tsv:%u: %.*s is there twice", t->line, (int)f[0].len, f[0].ptr);
        if (!add_row(b, f, t->line)) return false;
        SdkModuleId id = b->module_count - 1;
        sdk_map_put(names, sv_from_cstr(b->modules[id].info.name), id);
        if (id >= cap) {
            uint32_t bigger = cap ? cap * 2 : 256;
            StrView *p = ARENA_ALLOC_N(&b->arena, StrView, bigger);
            if (cap) memcpy(p, *exports, cap * sizeof(*p));
            *exports = p;
            cap = bigger;
        }
        (*exports)[id] = arena_copy_sv(&b->arena, f[F_EXPORTS]);
    }
    return true;
}

bool sdk_load_modules(SdkBuild *b) {
    size_t n = strlen(b->dir) + sizeof("/modules.tsv");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/modules.tsv", b->dir);
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return sdk_build_fail(b, "%s: cannot be read", path);
    SdkMap names = { 0 };
    StrView *exports = NULL;
    bool ok = read_rows(b, &t, &names, &exports);
    sdk_tsv_close(&t);
    for (uint32_t i = 1; ok && i < b->module_count; i++) ok = add_exports(b, &names, i, exports[i]);
    sdk_map_free(&names);
    if (ok && (!b->sdk_build || !b->sdk_build[0])) ok = sdk_build_fail(b, "modules.tsv: no #sdk line");
    if (ok && b->module_count == 1) ok = sdk_build_fail(b, "modules.tsv: no modules");
    return ok;
}
