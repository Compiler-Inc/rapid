/* extract_symbols.c: modules.tsv for a whole SDK, and the symbols of each module's libraries.
 *
 * Modules, their flags, libraries and overlays are read from the SDK's own text files. Which
 * modules a header module includes depends on the preprocessor, so that one fact is asked of
 * the stock dependency scanner, once for all modules. What is left out goes to
 * modules.notes.tsv with the reason. */
#include "json_cursor.h"
#include "modulemap.h"
#include "sdk_build.h"
#include "target.h"
#include "tbd.h"

#include <fts.h>
#include <glob.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct Strs { const char **items; uint32_t count, cap; } Strs;

typedef struct Mod {
    const char *name;
    const char *interface;       /* path, or NULL */
    const char *other_interface; /* the SDK has two for some modules */
    const char *abi_name, *swift_link, *interface_flags;
    bool resilient, exports_itself, seen_by_scan;
    bool beside;                 /* in the folders of the platform, not in the SDK */
    MmModule *map;               /* the Clang module, or NULL */
    Strs exports;                /* the interface's own */
    Strs includes;               /* of the Clang module */
    Strs links;                  /* "framework:UIKit", "library:z", "library:form:part"; its Swift symbols first */
    const char *overlay_of, *install_name;
    const char *used_interface;  /* the one that the compiler takes */
} Mod;

typedef struct Lister {
    const SdkExtract *x;
    Arena arena;
    StrView stub_target;
    const char *interface_file;  /* "arm64-apple-ios-simulator.swiftinterface" */
    Mod *mods;
    uint32_t count, cap;
    SdkMap by_name;
    SdkMap stubs;                /* "UIKit.framework" to an index in stub_paths */
    Strs stub_paths, maps, overlays;
    Strs near_interfaces;        /* for arm64e */
    MmMap mm;
    FILE *notes;
    char *err;
    size_t err_cap;
} Lister;

static bool fail(Lister *l, const char *what, const char *arg) {
    if (!l->err[0]) snprintf(l->err, l->err_cap, "%s: %s", what, arg);
    return false;
}

static void note(Lister *l, const char *module, const char *what, const char *why) {
    sdk_tsv_write(l->notes, module, false);
    sdk_tsv_write(l->notes, what, false);
    sdk_tsv_write(l->notes, why, true);
}

static void strs_add(Arena *a, Strs *s, const char *item) {
    if (s->count == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 8;
        const char **p = ARENA_ALLOC_N(a, const char *, cap);
        if (s->count) memcpy(p, s->items, s->count * sizeof(*p));
        s->items = p;
        s->cap = cap;
    }
    s->items[s->count++] = item;
}

static void strs_add_new(Arena *a, Strs *s, const char *item) {   /* short lists only */
    for (uint32_t i = 0; i < s->count; i++) if (strcmp(s->items[i], item) == 0) return;
    strs_add(a, s, item);
}

static const char *cat(Arena *a, const char *x, const char *y, const char *z) {
    size_t n = strlen(x), m = strlen(y), k = strlen(z);
    char *s = arena_alloc(a, n + m + k + 1, 1);
    memcpy(s, x, n);
    memcpy(s + n, y, m);
    memcpy(s + n + m, z, k + 1);
    return s;
}

static const char *cstr(Arena *a, StrView s) { return arena_copy_bytes(a, s.ptr, s.len); }

static bool ends_with(const char *s, const char *end) {
    size_t n = strlen(s), m = strlen(end);
    return n >= m && strcmp(s + n - m, end) == 0;
}

/* "a/b/X.ext" to "X" */
static const char *base_name(Arena *a, const char *path) {
    const char *slash = strrchr(path, '/');
    const char *s = slash ? slash + 1 : path, *dot = strrchr(s, '.');
    return arena_copy_bytes(a, s, dot ? (size_t)(dot - s) : strlen(s));
}

static const char *parent_dir(Arena *a, const char *path) {
    const char *slash = strrchr(path, '/');
    return arena_copy_bytes(a, path, slash ? (size_t)(slash - path) : 0);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool map_file(const char *path, StrView *out) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return false;
    *out = sv_make(t.text, (uint32_t)t.size);
    return t.size <= UINT32_MAX;
}

static void unmap_file(StrView s) {
    SdkTsv t = { .text = s.ptr, .size = s.len };
    sdk_tsv_close(&t);
}

/* ---- What is in the SDK ---- */

static Mod *find_mod(Lister *l, const char *name) {
    uint32_t i;
    return sdk_map_get(&l->by_name, sv_from_cstr(name), &i) ? &l->mods[i] : NULL;
}

static Mod *add_mod(Lister *l, const char *name) {
    Mod *old = find_mod(l, name);
    if (old) return old;
    if (l->count == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 512;
        Mod *p = realloc(l->mods, cap * sizeof(*p));
        if (!p) { fprintf(stderr, "module list: out of memory\n"); exit(2); }
        l->mods = p;
        l->cap = cap;
    }
    Mod *m = &l->mods[l->count];
    memset(m, 0, sizeof(*m));
    m->name = name;
    sdk_map_put(&l->by_name, sv_from_cstr(name), l->count++);
    return m;
}

/* Whether the folder that holds `slash` ends with `name`. */
static bool parent_is(const char *path, const char *slash, const char *name) {
    const size_t n = strlen(name);
    return (size_t)(slash - path) >= n && strncmp(slash - n, name, n) == 0;
}

static void found_stub(Lister *l, const char *path) {
    const char *dir = parent_dir(&l->arena, path);
    const char *slash = strrchr(dir, '/');
    const char *key = cat(&l->arena, base_name(&l->arena, path), ".framework", "");
    if (slash && parent_is(dir, slash, "/Versions")) {                  /* X.framework/Versions/A/X.tbd */
        dir = parent_dir(&l->arena, parent_dir(&l->arena, dir));
        slash = strrchr(dir, '/');
    }
    if (!slash || strcmp(slash + 1, key) != 0) return;
    uint32_t old;
    if (sdk_map_get(&l->stubs, sv_from_cstr(key), &old) &&
        strlen(l->stub_paths.items[old]) <= strlen(path)) return;
    sdk_map_put(&l->stubs, sv_from_cstr(key), l->stub_paths.count);
    strs_add(&l->arena, &l->stub_paths, path);
}

static bool found_interface(Lister *l, const char *path) {
    const char *dir = parent_dir(&l->arena, path);
    if (!ends_with(dir, ".swiftmodule")) return fail(l, "interface outside a module", path);
    Mod *m = add_mod(l, base_name(&l->arena, dir));
    if (m->other_interface) return fail(l, "three interfaces for one module", path);
    m->other_interface = m->interface;
    m->interface = path;
    return true;
}

/* "arm64e-..." for "arm64-...", where the target takes it */
static bool is_near(const Lister *l, const char *name) {
    return sdk_target_takes_arm64e(l->x->target) && strncmp(name, "arm64e-", 7) == 0 &&
           strcmp(name + 7, l->interface_file + 6) == 0;
}

static bool take_near_interfaces(Lister *l) {
    for (uint32_t i = 0; i < l->near_interfaces.count; i++) {
        const char *path = l->near_interfaces.items[i];
        const char *exact = cat(&l->arena, parent_dir(&l->arena, path), "/", l->interface_file);
        if (access(exact, R_OK) != 0 && !found_interface(l, path)) return false;
    }
    l->near_interfaces.count = 0;
    return true;
}

static bool found_file(Lister *l, const char *path, const char *name) {
    if (strcmp(name, l->interface_file) == 0) {
        return found_interface(l, path);
    } else if (is_near(l, name)) {
        strs_add(&l->arena, &l->near_interfaces, path);
    } else if (strcmp(name, "module.modulemap") == 0 || strcmp(name, "module.private.modulemap") == 0) {
        strs_add(&l->arena, &l->maps, path);
    } else if (ends_with(name, ".swiftoverlay")) {
        strs_add(&l->arena, &l->overlays, path);
    } else if (ends_with(name, ".tbd")) {
        found_stub(l, path);
    }
    return true;
}

/* `deep` false: only modules that stand in `root` itself. */
static bool walk(Lister *l, const char *root, bool deep) {
    char *paths[] = { (char *)(uintptr_t)root, NULL };
    FTS *fts = fts_open(paths, FTS_PHYSICAL | FTS_COMFOLLOW | FTS_NOCHDIR | FTS_NOSTAT, NULL);
    if (!fts) return fail(l, "cannot be read", root);
    bool ok = true;
    for (FTSENT *e; ok && (e = fts_read(fts));) {
        /* The part of another platform inside the SDK for macOS. */
        if (e->fts_info == FTS_D && (ends_with(e->fts_path, "/System/iOSSupport") ||
                                     (!deep && e->fts_level == 1 && !ends_with(e->fts_name, ".swiftmodule")))) fts_set(fts, e, FTS_SKIP);
        else if (e->fts_info == FTS_ERR || e->fts_info == FTS_DNR) ok = fail(l, "cannot be read", e->fts_path);
        else if (e->fts_info != FTS_D && e->fts_info != FTS_DP && e->fts_info != FTS_SL)
            ok = found_file(l, arena_copy_cstr(&l->arena, e->fts_path), e->fts_name);
    }
    fts_close(fts);
    ok = ok && take_near_interfaces(l);
    if (l->maps.count) qsort(l->maps.items, l->maps.count, sizeof(*l->maps.items), cmp_str);
    if (l->overlays.count) qsort(l->overlays.items, l->overlays.count, sizeof(*l->overlays.items), cmp_str);
    return ok;
}

/* ---- Interfaces ---- */

static bool word(StrView *s, StrView *out) {
    uint32_t i = 0;
    while (i < s->len && s->ptr[i] == ' ') i++;
    uint32_t start = i;
    while (i < s->len && s->ptr[i] != ' ') i++;
    *out = sv_make(s->ptr + start, i - start);
    *s = sv_make(s->ptr + i, s->len - i);
    return out->len != 0;
}

static void read_flags(Lister *l, Mod *m, StrView line) {
    const char *text = cstr(&l->arena, line);
    m->interface_flags = m->interface_flags ? cat(&l->arena, m->interface_flags, " ", text) : text;
    StrView w;
    while (word(&line, &w)) {
        const char **to = sv_eq_cstr(w, "-module-link-name") ? &m->swift_link
                        : sv_eq_cstr(w, "-module-abi-name") ? &m->abi_name : NULL;
        if (sv_eq_cstr(w, "-enable-library-evolution")) m->resilient = true;
        if (to && word(&line, &w)) *to = cstr(&l->arena, w);
    }
}

/* [attributes] [access] import [kind] A.B.C */
static void read_import(Lister *l, Mod *m, StrView line) {
    StrView w;
    bool exported = false;
    for (;;) {
        if (!word(&line, &w)) return;
        if (sv_eq_cstr(w, "import")) break;
        if (sv_eq_cstr(w, "@_exported")) exported = true;
        else if (w.ptr[0] != '@' && !sv_eq_cstr(w, "public") && !sv_eq_cstr(w, "package") &&
                 !sv_eq_cstr(w, "internal")) return;
    }
    if (!exported || !word(&line, &w)) return;
    StrView path = w;
    if (word(&line, &w) && w.ptr[0] != '/') {
        note(l, m->name, cstr(&l->arena, w), "one declaration is re-exported, the module is not");
        return;
    }
    const char *dot = memchr(path.ptr, '.', path.len);
    if (dot) path.len = (uint32_t)(dot - path.ptr);
    if (sv_eq_cstr(path, m->name)) m->exports_itself = true;
    else strs_add_new(&l->arena, &m->exports, cstr(&l->arena, path));
}

static bool strip(StrView *s, const char *prefix) {
    if (!sv_starts_with_cstr(*s, prefix)) return false;
    size_t n = strlen(prefix);
    *s = sv_make(s->ptr + n, s->len - (uint32_t)n);
    return true;
}

static bool read_interface(Lister *l, Mod *m) {
    StrView text;
    if (!map_file(m->interface, &text)) return fail(l, "cannot be read", m->interface);
    for (const char *p = text.ptr, *end = text.ptr + text.len; p < end;) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) eol = end;
        StrView line = sv_make(p, (uint32_t)(eol - p));
        p = eol + 1;
        if (strip(&line, "// swift-module-flags: ") || strip(&line, "// swift-module-flags-ignorable: "))
            read_flags(l, m, line);
        else if (line.len && (line.ptr[0] == '@' || line.ptr[0] == 'i' || line.ptr[0] == 'p'))
            read_import(l, m, line);
    }
    unmap_file(text);
    return m->interface_flags != NULL || fail(l, "no module flags", m->interface);
}

/* X.framework/Modules/X.swiftcrossimport/Y.swiftoverlay */
static bool read_overlay(Lister *l, const char *path) {
    StrView text;
    const char *a = base_name(&l->arena, parent_dir(&l->arena, path)), *b = base_name(&l->arena, path);
    if (!map_file(path, &text)) return fail(l, "cannot be read", path);
    const char *copy = cstr(&l->arena, text);
    unmap_file(text);
    uint32_t found = 0;
    for (const char *p = copy; (p = strstr(p, "name:")); found++) {
        p += 5;
        p += strspn(p, " \"'");
        const char *name = arena_copy_bytes(&l->arena, p, strcspn(p, " \"'\r\n"));
        Mod *m = find_mod(l, name);
        if (!m) { note(l, name, cat(&l->arena, a, "+", b), "overlay is not in the SDK"); continue; }
        if (m->overlay_of) return fail(l, "overlay of two pairs", path);
        m->overlay_of = cat(&l->arena, a, "+", b);
    }
    return found || fail(l, "no module in overlay file", path);
}

/* ---- Module maps ---- */

/* What holds for Swift without C++ on this target. */
static bool has_feature(StrView f, StrView arch, const char *target) {
    static const char *const yes[] = { "swift", "objc", "objc_arc", "blocks", "tls", "gnuinlineasm",
        "c99", "c11", "c17" };
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(target));
    for (size_t i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) if (sv_eq_cstr(f, yes[i])) return true;
    if (p && sv_eq_cstr(f, sdk_platform(sdk_device_platform(p->id))->module)) return true;
    if (p && p->id == SDK_MACOS && sv_eq_cstr(f, "osx")) return true;
    if (p && p->simulator && (sv_eq_cstr(f, "simulator") ||
                              sv_eq_cstr(f, p->id == SDK_TVOS_SIM ? "tvossimulator" : "iossimulator"))) return true;
    return sv_eq(f, arch);
}

static const char *unmet(Lister *l, const MmModule *m) {
    const char *dash = strchr(l->x->target, '-');
    StrView arch = sv_make(l->x->target, dash ? (uint32_t)(dash - l->x->target) : 0);
    for (uint32_t i = 0; i < m->requires.count; i++) {
        StrView f = m->requires.items[i];
        bool no = f.len && f.ptr[0] == '!';
        if (no) f = sv_make(f.ptr + 1, f.len - 1);
        if (has_feature(f, arch, l->x->target) == no) return cat(&l->arena, "requires ", cstr(&l->arena, m->requires.items[i]), "");
    }
    return NULL;
}

static bool read_maps(Lister *l) {
    mm_init(&l->mm, &l->arena);
    const char *own = cat(&l->arena, l->x->toolchain_bin, "/../lib/swift/clang/include/module.modulemap", "");
    strs_add(&l->arena, &l->maps, own);
    for (uint32_t i = 0; i < l->maps.count; i++)
        if (!mm_read(&l->mm, l->maps.items[i])) return fail(l, "module map", l->mm.error);
    if (!mm_finish(&l->mm)) return fail(l, "module map", l->mm.error);
    for (MmModule *m = l->mm.modules; m; m = m->next) {
        const char *name = cstr(&l->arena, m->name), *why = unmet(l, m);
        if (why) { note(l, name, m->file, why); continue; }
        Mod *mod = add_mod(l, name);
        if (mod->map) note(l, name, m->file, "declared again; the first one is used");
        else mod->map = m;
    }
    return true;
}

/* ---- The dependency scanner ---- */

static const char *write_imports(Lister *l) {
    const char *path = cat(&l->arena, l->x->out, "/.scan.swift", "");
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    for (uint32_t i = 0; i < l->count; i++)
        fprintf(f, "#if canImport(%s)\nimport %s\n#endif\n", l->mods[i].name, l->mods[i].name);
    return fclose(f) == 0 ? path : NULL;
}

static char *read_all(FILE *f, size_t *size) {
    size_t cap = 1u << 24, n = 0;
    char *buf = malloc(cap);
    while (buf) {
        n += fread(buf + n, 1, cap - n, f);
        if (n < cap) break;
        char *p = realloc(buf, cap *= 2);
        if (!p) free(buf);
        buf = p;
    }
    *size = n;
    return buf;
}

typedef struct Named { bool clang; StrView name; } Named;

static bool scan_name(JsonCursor *j, Named *n) {     /* { "swift": "Foundation" } */
    StrView key;
    *n = (Named){ false, sv_empty() };
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        StrView v;
        if (!json_string(j, &v)) return false;
        n->clang = sv_eq_cstr(key, "clang");
        n->name = v;
    }
    return !j->bad;
}

/* "details": { "swift": { "moduleInterfacePath": "..." } } */
static bool scan_interface(Lister *l, JsonCursor *j, Mod *m) {
    StrView key, path;
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        if (sv_eq_cstr(key, "swift")) {
            if (!scan_interface(l, j, m)) return false;
        } else if (sv_eq_cstr(key, "moduleInterfacePath") && json_peek(j) == '"') {
            if (!json_string(j, &path)) return false;
            m->used_interface = cstr(&l->arena, path);
        } else json_skip(j);
    }
    return !j->bad;
}

static bool scan_info(Lister *l, JsonCursor *j, Mod *m, bool clang) {
    StrView key;
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        if (m && !clang && sv_eq_cstr(key, "details")) {
            if (!scan_interface(l, j, m)) return false;
            continue;
        }
        if (!m || !clang || !sv_eq_cstr(key, "directDependencies")) { json_skip(j); continue; }
        json_enter(j, '[');
        while (json_next_item(j)) {
            Named n;
            if (!scan_name(j, &n)) return false;
            if (n.clang && !sv_eq_cstr(n.name, m->name))
                strs_add_new(&l->arena, &m->includes, cstr(&l->arena, n.name));
        }
    }
    return !j->bad;
}

static bool read_scan(Lister *l, StrView text) {
    JsonCursor j = json_cursor(&l->arena, text.ptr, text.len);
    StrView key;
    json_enter(&j, '{');
    while (json_next_key(&j, &key)) {
        if (!sv_eq_cstr(key, "modules")) { json_skip(&j); continue; }
        json_enter(&j, '[');
        while (json_next_item(&j)) {
            Named n;
            if (!scan_name(&j, &n)) return false;
            const char *name = cstr(&l->arena, n.name);
            Mod *m = find_mod(l, name);
            if (m) m->seen_by_scan = true;
            else if (n.clang) note(l, name, "", "found by the scanner, in no module map that was read");
            if (!json_next_item(&j) || !scan_info(l, &j, m, n.clang)) return false;
        }
    }
    return !j.bad;
}

static bool scan(Lister *l) {
    const char *file = write_imports(l);
    if (!file) return fail(l, "cannot be written", l->x->out);
    char *frontend = (char *)(uintptr_t)cat(&l->arena, l->x->toolchain_bin, "/swift-frontend", "");
    char *fw = (char *)(uintptr_t)cat(&l->arena, l->x->sdk, "/Developer/Library/Frameworks", "");
    char *play = (char *)(uintptr_t)cat(&l->arena, l->x->sdk, "/usr/lib/swift/playgrounds", "");
    char *argv[] = { frontend, "-scan-dependencies", (char *)(uintptr_t)file, "-module-name", "Scan",
        "-sdk", (char *)(uintptr_t)l->x->sdk, "-target", (char *)(uintptr_t)l->x->target,
        "-module-cache-path", (char *)(uintptr_t)l->x->cache, "-F", fw, "-F", play, NULL };
    int pid;
    FILE *f = sdk_run_about(l->x, NULL, argv, &pid);
    if (!f) return fail(l, "cannot be started", frontend);
    size_t size;
    char *text = read_all(f, &size);
    bool ran = sdk_run_end(f, pid);
    bool ok = text && size <= UINT32_MAX && read_scan(l, sv_make(text, (uint32_t)size));
    free(text);
    unlink(file);
    if (!ran) note(l, "", "scanner", "reported errors: some modules cannot be imported");
    return ok || fail(l, "bad output of the dependency scanner", file);
}

/* ---- Re-exports and libraries ---- */

/* Does importing it bring everything its headers include? */
static bool exports_all(Lister *l, const MmModule *m) {
    for (uint32_t i = 0; i < m->exports.count; i++) if (sv_eq_cstr(m->exports.items[i], "*")) return true;
    for (const MmModule *c = m->children; c; c = c->next)
        if (!c->is_explicit && !unmet(l, c) && exports_all(l, c)) return true;
    return false;
}

static void add_export(Lister *l, Mod *m, const char *name) {
    if (find_mod(l, name)) strs_add_new(&l->arena, &m->exports, name);
    else note(l, m->name, name, "re-exported module is not in the list");
}

static void clang_exports(Lister *l, Mod *m) {
    if (exports_all(l, m->map)) {
        for (uint32_t i = 0; i < m->includes.count; i++) add_export(l, m, m->includes.items[i]);
        return;
    }
    for (uint32_t i = 0; i < m->map->exports.count; i++) {
        StrView e = m->map->exports.items[i];
        const char *dot = memchr(e.ptr, '.', e.len);
        if (dot) e.len = (uint32_t)(dot - e.ptr);
        const char *name = cstr(&l->arena, e);
        if (!mm_child(m->map, e) && strcmp(name, m->name) != 0) add_export(l, m, name);
    }
}

static void all_exports(Lister *l, Mod *m) {
    Strs own = m->exports;
    memset(&m->exports, 0, sizeof(m->exports));
    for (uint32_t i = 0; i < own.count; i++) add_export(l, m, own.items[i]);
    if (m->map && (!m->interface || m->exports_itself)) clang_exports(l, m);
    else if (m->map) note(l, m->name, "", "its interface does not re-export the module's headers");
    if (m->exports.count) qsort(m->exports.items, m->exports.count, sizeof(*m->exports.items), cmp_str);
}

/* The X of "framework:X", "library:X:part" and "framework:X:as:Y" */
static const char *link_name(Arena *a, const char *link) {
    const char *name = strchr(link, ':') + 1;
    return arena_copy_bytes(a, name, strcspn(name, ":"));
}

/* A link to the path of a stub, or NULL. What the SDK lacks can lie beside it. */
static const char *stub_path(Lister *l, const char *link) {
    const char *name = link_name(&l->arena, link);
    if (link[0] == 'f') {
        uint32_t i;
        const char *key = cat(&l->arena, name, ".framework", "");
        return sdk_map_get(&l->stubs, sv_from_cstr(key), &i) ? l->stub_paths.items[i] : sdk_platform_stub(&l->arena, l->x, name, true);
    }
    static const char *const dirs[] = { "/usr/lib/swift/lib", "/usr/lib/lib" };
    for (int i = 0; i < 2; i++) {
        const char *p = cat(&l->arena, l->x->sdk, dirs[i], cat(&l->arena, name, ".tbd", ""));
        if (access(p, R_OK) == 0) return p;
    }
    return sdk_platform_stub(&l->arena, l->x, name, false);
}

/* A part is a library with symbols of the module that the compiler does not name for `import M`. */
static void add_link(Lister *l, Mod *m, const char *kind, const char *name, bool is_part) {
    const char *link = cat(&l->arena, kind, ":", name);
    const size_t n = strlen(link);
    if (!stub_path(l, link)) { note(l, m->name, link, "the SDK has no stub for this library"); return; }
    for (uint32_t i = 0; i < m->links.count; i++) {
        const char *old = m->links.items[i];
        if (strncmp(old, link, n) != 0 || (old[n] && old[n] != ':')) continue;
        if (!is_part && strcmp(old + n, ":part") == 0) m->links.items[i] = link;
        return;
    }
    strs_add(&l->arena, &m->links, is_part ? cat(&l->arena, link, ":part", "") : link);
}

/* `export_as Y`: where Y is linked too, the compiler names Y in place of this framework. */
static void link_as(Lister *l, Mod *m, const char *framework) {
    const char *link = cat(&l->arena, "framework:", framework, "");
    for (uint32_t i = 0; i < m->links.count; i++)
        if (strcmp(m->links.items[i], link) == 0)
            m->links.items[i] = cat(&l->arena, link, ":as:", cstr(&l->arena, m->map->export_as));
}

static void map_links(Lister *l, Mod *m, const MmModule *mm, bool is_part) {
    for (uint32_t i = 0; i < mm->links.count; i++) {
        StrView s = mm->links.items[i];
        bool fw = strip(&s, "framework ");
        add_link(l, m, fw ? "framework" : "library", cstr(&l->arena, s), is_part);
    }
    for (const MmModule *c = mm->children; c; c = c->next) map_links(l, m, c, is_part || c->is_explicit);
}

/* X of ".../X.framework/Modules/..."; NULL outside a framework */
static const char *framework_of(Lister *l, const char *path) {
    const char *end = NULL;
    for (const char *p = path; (p = strstr(p, ".framework/")); p++) end = p;
    if (!end) return NULL;
    const char *s = end;
    while (s > path && s[-1] != '/') s--;
    return arena_copy_bytes(&l->arena, s, (size_t)(end - s));
}

static void find_links(Lister *l, Mod *m) {
    const char *fw = m->interface ? framework_of(l, m->interface) : NULL;
    if (fw) add_link(l, m, "framework", fw, false);
    if (m->swift_link) add_link(l, m, "library", m->swift_link, false);
    fw = m->map && m->map->framework ? framework_of(l, m->map->file) : NULL;
    if (fw) add_link(l, m, "framework", fw, false);
    if (fw && m->map->export_as.len) link_as(l, m, fw);
    if (m->map) map_links(l, m, m->map, false);
    /* Every program links these two; no module map says so. */
    if (strcmp(m->name, "Darwin") == 0) add_link(l, m, "library", "System", true);
    if (strcmp(m->name, "ObjectiveC") == 0) add_link(l, m, "library", "objc", true);
}

/* Puts the library that holds the module's Swift symbols first. */
static bool own_library(Lister *l, Mod *m) {
    uint32_t best = 0, most = 0;
    for (uint32_t i = 0; i < m->links.count; i++) {
        Arena a;
        arena_init(&a, 1u << 20);
        TbdFile f;
        char err[600] = "";
        if (!tbd_read(&a, stub_path(l, m->links.items[i]), l->stub_target, &f, err, sizeof(err))) {
            arena_free(&a);
            return fail(l, "stub", err);
        }
        uint32_t n = 0;
        for (uint32_t s = 0; m->interface && s < f.libraries[0].symbol_count; s++)
            n += sv_starts_with_cstr(f.libraries[0].symbols[s].name, "_$s");
        if (i == 0 || n > most) {
            best = i;
            most = n;
            m->install_name = cstr(&l->arena, f.libraries[0].install_name);
        }
        arena_free(&a);
    }
    if (best) {
        const char *first = m->links.items[0];
        m->links.items[0] = m->links.items[best];
        m->links.items[best] = first;
    }
    return true;
}

/* ---- Output ---- */

static const char *build_number(Lister *l) {
    const char *path = cat(&l->arena, l->x->sdk, "/System/Library/CoreServices/SystemVersion.plist", "");
    StrView text;
    if (!map_file(path, &text)) return NULL;
    const char *s = strstr(cstr(&l->arena, text), "<key>ProductBuildVersion</key>");
    unmap_file(text);
    s = s ? strstr(s, "<string>") : NULL;
    return s ? arena_copy_bytes(&l->arena, s + 8, strcspn(s + 8, "<")) : NULL;
}

static void write_list(FILE *f, const Strs *s, char end) {
    for (uint32_t i = 0; i < s->count; i++) fprintf(f, "%s%s", i ? "," : "", s->items[i]);
    fputc(end, f);
}

static void write_mod(Arena *a, FILE *f, const Mod *m) {
    const char *link = m->links.count ? m->links.items[0] : NULL;
    sdk_tsv_write(f, m->name, false);
    sdk_tsv_write(f, m->abi_name ? m->abi_name : m->name, false);
    const char *sep = "";
    if (m->interface) { fputs("swift", f); sep = ","; }
    if (m->map) { fprintf(f, "%sclang", sep); sep = ","; }
    if (m->overlay_of) { fprintf(f, "%soverlay", sep); sep = ","; }
    if (m->beside) { fprintf(f, "%sbeside", sep); sep = ","; }
    if (m->resilient) fprintf(f, "%sresilient", sep);
    fputc('\t', f);
    sdk_tsv_write(f, link ? link_name(a, link) : "", false);
    sdk_tsv_write(f, m->install_name, false);
    sdk_tsv_write(f, link && link[0] == 'f' ? "1" : "0", false);
    write_list(f, &m->exports, '\t');
    sdk_tsv_write(f, m->overlay_of, false);
    sdk_tsv_write(f, m->interface_flags, false);
    write_list(f, &m->links, '\n');
}

static int cmp_mod(const void *a, const void *b) {
    return strcmp(((const Mod *)a)->name, ((const Mod *)b)->name);
}

static bool write_modules(Lister *l) {
    const char *build = build_number(l);
    if (!build) return fail(l, "no build number", l->x->sdk);
    const char *path = cat(&l->arena, l->x->out, "/modules.tsv", ""), *tmp = cat(&l->arena, path, ".new", "");
    FILE *f = fopen(tmp, "w");
    if (!f) return fail(l, "cannot be written", tmp);
    fprintf(f, "#sdk\t%s\n#name\tabi_name\tflags\tlink_name\tinstall_name\tis_framework\texports\t"
               "overlay_of\tinterface_flags\tlinks\n", build);
    qsort(l->mods, l->count, sizeof(*l->mods), cmp_mod);
    for (uint32_t i = 0; i < l->count; i++) write_mod(&l->arena, f, &l->mods[i]);
    bool ok = !ferror(f);
    ok = fclose(f) == 0 && ok;
    return (ok && rename(tmp, path) == 0) || fail(l, "cannot be written", path);
}

/* Drops what cannot be imported, so that no re-export names it. */
static void drop_unlisted(Lister *l) {
    uint32_t n = 0;
    sdk_map_free(&l->by_name);
    for (uint32_t i = 0; i < l->count; i++) {
        Mod *m = &l->mods[i];
        if (!m->seen_by_scan && !m->interface) {
            note(l, m->name, m->map->file, "in a module map, but cannot be imported by this name");
            continue;
        }
        if (!m->seen_by_scan) note(l, m->name, m->interface, "cannot be imported; kept");
        l->mods[n] = *m;
        sdk_map_put(&l->by_name, sv_from_cstr(m->name), n++);
    }
    l->count = n;
}

static bool same_file(const char *a, const char *b) {
    struct stat x, y;
    return stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static bool choose_interface(Lister *l, Mod *m) {
    if (!m->interface) return true;
    if (m->other_interface) {
        if (!m->used_interface) return fail(l, "two interfaces, and the compiler takes none", m->name);
        const char *left = same_file(m->used_interface, m->interface) ? m->other_interface : m->interface;
        if (left == m->interface) m->interface = m->other_interface;
        note(l, m->name, left, "hidden by another interface");
    }
    if (m->used_interface && !same_file(m->used_interface, m->interface))
        return fail(l, "the compiler takes another interface", m->used_interface);
    return read_interface(l, m);
}

static bool in_sdk(const Lister *l, const char *path) {
    const size_t n = strlen(l->x->sdk);
    return strncmp(path, l->x->sdk, n) == 0 && path[n] == '/';
}

static bool list(Lister *l) {
    if (!walk(l, l->x->sdk, true)) return false;
    const char *frameworks = sdk_platform_folder(&l->arena, l->x, 0), *modules = sdk_platform_folder(&l->arena, l->x, 1);
    if ((frameworks && !walk(l, frameworks, true)) || (modules && !walk(l, modules, false))) return false;
    if (!read_maps(l) || !l->count || !scan(l)) return fail(l, "no modules in", l->x->sdk);
    for (uint32_t i = 0; i < l->count; i++) if (!choose_interface(l, &l->mods[i])) return false;
    drop_unlisted(l);
    for (uint32_t i = 0; i < l->overlays.count; i++) if (!read_overlay(l, l->overlays.items[i])) return false;
    for (uint32_t i = 0; i < l->count; i++) {
        Mod *m = &l->mods[i];
        m->beside = (m->interface && !in_sdk(l, m->interface)) || (!m->interface && m->map && !in_sdk(l, m->map->file) && sdk_platform_has(l->x, m->name));
        all_exports(l, m);
        find_links(l, m);
        if (!own_library(l, m)) return false;
    }
    return write_modules(l);
}

/* "arm64-apple-ios27.3-simulator" to "arm64-apple-ios-simulator.swiftinterface" */
static const char *interface_name(Arena *a, const char *target) {
    char *out = arena_alloc(a, strlen(target) + sizeof(".swiftinterface"), 1), *o = out;
    const char *vendor = strchr(target, '-');
    for (const char *p = target; *p; p++)
        if (!vendor || p < vendor || !((*p >= '0' && *p <= '9') || *p == '.')) *o++ = *p;
    memcpy(o, ".swiftinterface", sizeof(".swiftinterface"));
    return out;
}

bool sdk_extract_module_list(const SdkExtract *x, char *err, size_t cap) {
    Lister l = { .x = x, .err = err, .err_cap = cap };
    arena_init(&l.arena, 1u << 20);
    l.stub_target = tbd_target(&l.arena, x->target);
    l.interface_file = interface_name(&l.arena, x->target);
    const char *path = cat(&l.arena, x->out, "/modules.notes.tsv", "");
    l.notes = fopen(path, "w");
    bool ok = l.notes || fail(&l, "cannot be written", path);
    if (ok) {
        fputs("#module\twhat\twhy\n", l.notes);
        ok = list(&l);
        if (fclose(l.notes) != 0) ok = fail(&l, "cannot be written", path);
    }
    free(l.mods);
    sdk_map_free(&l.by_name);
    sdk_map_free(&l.stubs);
    arena_free(&l.arena);
    return ok;
}

/* ---- Symbols of one module ---- */

typedef struct SymbolRow { StrView name, library, about; const char *flags; } SymbolRow;

typedef struct Symbols {
    const SdkExtract *x;
    Arena arena;
    StrView target;
    SymbolRow *rows;
    uint32_t count, row_cap;
    bool has_interface;
    SdkMap libraries;            /* install names that are done */
    char *err;
    size_t cap;
} Symbols;

/* The linker records a private library that is re-exported as part of the public one. */
static bool is_public(StrView install) {
    if (strip(&install, "/usr/lib/")) return !memchr(install.ptr, '/', install.len);
    if (!strip(&install, "/System/Library/Frameworks/")) return false;
    const char *slash = memchr(install.ptr, '/', install.len);
    if (!slash) return false;
    uint32_t fw = (uint32_t)(slash - install.ptr);
    const char *last = slash;                                            /* on macOS ".../X.framework/Versions/A/X" */
    if (install.len - fw > 10 && memcmp(slash, "/Versions/", 10) == 0)
        last = memchr(slash + 10, '/', install.len - fw - 10);
    if (!last) return false;
    const uint32_t name = install.len - (uint32_t)(last - install.ptr) - 1;
    return fw == name + 10 && memcmp(install.ptr, last + 1, name) == 0 && memcmp(slash - 10, ".framework", 10) == 0;
}

/* "$ld$previous$<install name>$<version>$<platform>$...": the number is that of LC_BUILD_VERSION.
 * The other directives name no platform. */
static bool other_platform(StrView s, const SdkPlatform *platform) {
    if (!strip(&s, "$ld$previous$")) return false;
    for (int field = 0; field < 2; field++) {
        const char *d = memchr(s.ptr, '$', s.len);
        if (!d) return false;
        s = sv_make(d + 1, s.len - (uint32_t)(d - s.ptr) - 1);
    }
    if (!platform) return true;
    uint32_t id = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '$') return id != platform->id;
        if (s.ptr[i] < '0' || s.ptr[i] > '9' || id > 255) break;
        id = id * 10 + (uint32_t)(s.ptr[i] - '0');
    }
    return true;
}

static void add_row(Symbols *s, StrView name, StrView library, const char *flags) {
    if (s->count == s->row_cap) {
        uint32_t cap = s->row_cap ? s->row_cap * 2 : 1024;
        SymbolRow *p = realloc(s->rows, cap * sizeof(*p));
        if (!p) { fprintf(stderr, "symbols: out of memory\n"); exit(2); }
        s->rows = p;
        s->row_cap = cap;
    }
    s->rows[s->count++] = (SymbolRow){ name, library, sv_empty(), flags };
}

static const char *flag_text(uint32_t f) {
    if (f & TBD_DIRECTIVE) return "ld";
    if (f & TBD_WEAK) return f & TBD_THREAD_LOCAL ? "weak,tls" : "weak";
    return f & TBD_THREAD_LOCAL ? "tls" : "";
}

/* A library of the platform that belongs to no module of its own: the linker finds its symbols through the one that
 * passes them on. */
static bool add_passed_on(Symbols *s, const char *path, StrView through) {
    TbdFile f;
    if (!tbd_read(&s->arena, path, s->target, &f, s->err, s->cap)) return false;
    const TbdLibrary *l = &f.libraries[0];
    for (uint32_t k = 0; l->has_target && k < l->symbol_count; k++) add_row(s, l->symbols[k].name, through, flag_text(l->symbols[k].flags));
    return true;
}

/* A re-exported library that is not in the same file gets one row; its symbols are in the
 * file of the module it belongs to. */
static bool stub_symbols(Symbols *s, const char *path) {
    TbdFile f;
    const SdkPlatform *platform = sdk_platform_from_system(sdk_target_system(s->x->target));
    if (!tbd_read(&s->arena, path, s->target, &f, s->err, s->cap)) return false;
    StrView own = f.libraries[0].install_name;
    for (uint32_t i = 0; i < f.count; i++) {
        TbdLibrary *l = &f.libraries[i];
        if (!l->has_target || sdk_map_get(&s->libraries, l->install_name, NULL)) continue;
        sdk_map_put(&s->libraries, l->install_name, 1);
        StrView library = i == 0 || is_public(l->install_name) ? l->install_name : own;
        for (uint32_t k = 0; k < l->symbol_count; k++)
            if (!other_platform(l->symbols[k].name, platform))
                add_row(s, l->symbols[k].name, library, flag_text(l->symbols[k].flags));
    }
    for (uint32_t i = 0; i < f.count; i++)
        for (uint32_t k = 0; k < f.libraries[i].reexport_count; k++) {
            StrView r = f.libraries[i].reexports[k];
            if (sdk_map_get(&s->libraries, r, NULL)) continue;
            sdk_map_put(&s->libraries, r, 1);
            const char *beside = sdk_platform_stub_at(&s->arena, s->x, r);
            if (!beside) add_row(s, r, own, "reexport");
            else if (!add_passed_on(s, beside, own)) return false;
        }
    return true;
}

/* A framework inside another one, or in its Support folder. */
static const char *nested_stub(Symbols *s, const char *name) {
    const char *dir = cat(&s->arena, s->x->sdk, "/System/Library/Frameworks/*.framework/{Frameworks,Support}/", name);
    glob_t g;
    const char *found = NULL;
    if (glob(cat(&s->arena, dir, ".framework/", cat(&s->arena, name, ".tbd", "")), GLOB_BRACE, NULL, &g) == 0 && g.gl_pathc)
        found = arena_copy_cstr(&s->arena, g.gl_pathv[0]);
    globfree(&g);
    return found;
}

static const char *link_stub(Symbols *s, StrView link) {
    bool fw = strip(&link, "framework:");
    if (!fw) strip(&link, "library:");
    const char *whole = cstr(&s->arena, link), *sdk = s->x->sdk;
    const char *name = arena_copy_bytes(&s->arena, whole, strcspn(whole, ":"));
    static const char *const fw_dirs[] = { "/System/Library/Frameworks/", "/System/Library/SubFrameworks/",
        "/Developer/Library/Frameworks/", "/usr/lib/swift/playgrounds/" };
    static const char *const lib_dirs[] = { "/usr/lib/swift/lib", "/usr/lib/lib" };
    for (int i = 0; i < (fw ? 4 : 2); i++) {
        const char *file = fw ? cat(&s->arena, name, ".framework/", name) : name;
        const char *p = cat(&s->arena, cat(&s->arena, sdk, fw ? fw_dirs[i] : lib_dirs[i], file), ".tbd", "");
        if (access(p, R_OK) == 0) return p;
    }
    const char *nested = fw ? nested_stub(s, name) : NULL;
    return nested ? nested : sdk_platform_stub(&s->arena, s->x, name, fw);
}

/* The module's `links`. NULL: no such module. */
static const char *module_links(Symbols *s, const char *module) {
    SdkTsv t;
    const char *path = cat(&s->arena, s->x->out, "/modules.tsv", ""), *links = NULL;
    if (!sdk_tsv_open(&t, path)) return NULL;
    StrView f[16];
    for (int n; !links && (n = sdk_tsv_row(&t, &s->arena, f, 16)) != 0;)
        if (n == 10 && sv_eq_cstr(f[0], module)) {
            links = cstr(&s->arena, f[9]);
            s->has_interface = sv_starts_with_cstr(f[2], "swift");
        }
    sdk_tsv_close(&t);
    return links;
}

static bool module_symbols(Symbols *s, const char *module) {
    const char *links = module_links(s, module);
    if (!links) { snprintf(s->err, s->cap, "not in modules.tsv"); return false; }
    while (*links) {
        size_t n = strcspn(links, ",");
        const char *path = link_stub(s, sv_make(links, (uint32_t)n));
        if (!path) { snprintf(s->err, s->cap, "no stub for %.*s", (int)n, links); return false; }
        if (!stub_symbols(s, path)) return false;
        links += n + (links[n] == ',');
    }
    return true;
}

/* Names that a mangled name does not state plainly: the type and protocol of a conformance, the parts of
 * an associated type. The demangler is asked for these. */
static bool sv_ends(StrView s, const char *end) {
    size_t n = strlen(end);
    return s.len >= n && memcmp(s.ptr + s.len - n, end, n) == 0;
}

static bool needs_about(const SymbolRow *r) {
    static const char *const ends[] = { "Mc", "WP", "Mp", "Tl", "Tb", "Tn" };
    if (!sv_starts_with_cstr(r->name, "_$s")) return false;
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) if (sv_ends(r->name, ends[i])) return true;
    return false;
}

/* "<A where A: P> (extension in E):M.T<A>.U" to "M.T.U": no generic parameters, no extensions */
static uint32_t plain_path(StrView s, char *out) {
    static const char extension[] = "(extension in ";
    uint32_t n = 0, angle = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '>' && i && s.ptr[i - 1] == '-') { if (!angle) out[n++] = c; continue; }
        if (c == '<') { angle++; continue; }
        if (c == '>') { angle -= angle > 0; continue; }
        if (angle || (c == ' ' && !n)) continue;
        if (s.len - i >= sizeof(extension) && memcmp(s.ptr + i, extension, sizeof(extension) - 1) == 0) {
            while (i < s.len && s.ptr[i] != ':') i++;
            continue;
        }
        out[n++] = c;
    }
    return n;
}

/* "protocol witness table for <A where A: P> M.T<A> : M.Q in N" to "M.T: M.Q" */
static StrView conformance(Arena *a, StrView s) {
    const char *in = NULL, *colon = NULL;
    for (const char *p = s.ptr + s.len; !in && p > s.ptr + 4; p--) if (memcmp(p - 4, " in ", 4) == 0) in = p - 4;
    for (const char *p = in; !colon && p && p > s.ptr + 3; p--) if (memcmp(p - 3, " : ", 3) == 0) colon = p - 3;
    if (!colon) return sv_empty();
    char *out = arena_alloc(a, s.len, 1);
    uint32_t n = plain_path(sv_make(s.ptr, (uint32_t)(colon - s.ptr)), out);
    uint32_t protocol = (uint32_t)(in - colon) - 3;
    memcpy(out + n, ": ", 2);
    memcpy(out + n + 2, colon + 3, protocol);
    return sv_make(out, n + 2 + protocol);
}

static StrView about(Arena *a, StrView line) {
    if (strip(&line, "protocol conformance descriptor for ") || strip(&line, "protocol witness table for "))
        return conformance(a, line);
    if (strip(&line, "protocol descriptor for ") || strip(&line, "associated type descriptor for ") ||
        strip(&line, "base conformance descriptor for ") || strip(&line, "associated conformance descriptor for "))
        return line;
    return sv_empty();
}

static bool take_abouts(Symbols *s, char *text, size_t size) {
    const char *p = text, *end = text + size;
    for (uint32_t i = 0; i < s->count; i++) {
        if (!needs_about(&s->rows[i])) continue;
        const char *eol = p < end ? memchr(p, '\n', (size_t)(end - p)) : NULL;
        if (!eol) { snprintf(s->err, s->cap, "the demangler gave too few lines"); return false; }
        s->rows[i].about = arena_copy_sv(&s->arena, about(&s->arena, sv_make(p, (uint32_t)(eol - p))));
        if (!s->rows[i].about.len) {
            snprintf(s->err, s->cap, "not understood: %.*s", (int)(eol - p), p);
            return false;
        }
        p = eol + 1;
    }
    return true;
}

static bool demangle(Symbols *s, const char *names) {
    FILE *f = fopen(names, "w");
    if (!f) return false;
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->count; i++)
        if (needs_about(&s->rows[i])) { fprintf(f, "%.*s\n", (int)s->rows[i].name.len, s->rows[i].name.ptr); n++; }
    if (fclose(f) != 0) return false;
    if (!n) return true;
    char *argv[] = { "/bin/sh", "-c", "exec \"$0\" -no-sugar < \"$1\"",
                     (char *)(uintptr_t)cat(&s->arena, s->x->toolchain_bin, "/swift-demangle", ""),
                     (char *)(uintptr_t)names, NULL };
    int pid;
    FILE *out = sdk_run(argv, &pid);
    if (!out) return false;
    size_t size;
    char *text = read_all(out, &size);
    bool ok = sdk_run_end(out, pid) && text && take_abouts(s, text, size);
    free(text);
    return ok;
}

static bool write_rows(const Symbols *s, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs("#symbol\tlibrary\tflags\tabout\n", f);
    for (uint32_t i = 0; i < s->count; i++) {
        const SymbolRow *r = &s->rows[i];
        fprintf(f, "%.*s\t%.*s\t%s\t%.*s\n", (int)r->name.len, r->name.ptr, (int)r->library.len, r->library.ptr,
                r->flags, (int)r->about.len, r->about.ptr);
    }
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

/* ---- Mangled names of declarations ----
 * The compiler's own identifiers (USRs) differ from symbols where a type moved between modules:
 * CGFloat is in CoreFoundation, and symbols name CoreGraphics. The digester knows both. */

typedef struct DeclName {
    const char *usr, *mangled;
    int64_t order;               /* of a stored property of a type with fixed layout; -1: none */
    bool stored;
} DeclName;

typedef struct Names {
    DeclName *items;
    uint32_t count, cap;
    SdkMap seen;
    Arena *arena;
} Names;

static bool add_name(Names *n, StrView usr, StrView mangled, int64_t order, bool stored) {
    uint32_t i;
    if (!sdk_map_get(&n->seen, usr, &i)) {
        if (n->count == n->cap) {
            uint32_t cap = n->cap ? n->cap * 2 : 1024;
            DeclName *p = realloc(n->items, cap * sizeof(*p));
            if (!p) return false;
            n->items = p;
            n->cap = cap;
        }
        i = n->count++;
        n->items[i] = (DeclName){ cstr(n->arena, usr), cstr(n->arena, mangled), -1, false };
        sdk_map_put(&n->seen, sv_from_cstr(n->items[i].usr), i);
    }
    if (order >= 0) n->items[i].order = order;
    n->items[i].stored |= stored;
    return true;
}

static bool write_names(const Names *n, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs("#usr\tmangled\tstored\n", f);
    for (uint32_t i = 0; i < n->count; i++) {
        const DeclName *d = &n->items[i];
        fprintf(f, "%s\t%s\t", d->usr, d->mangled);
        if (d->order >= 0) fprintf(f, "%lld\n", (long long)d->order);
        else fputs(d->stored ? "+\n" : "\n", f);
    }
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

static bool digest_value(Names *n, JsonCursor *j);

static bool digest_object(Names *n, JsonCursor *j) {
    StrView key, usr = sv_empty(), mangled = sv_empty(), order = sv_empty(), yes = sv_empty();
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        bool ok;
        if (sv_eq_cstr(key, "usr")) ok = json_string(j, &usr);
        else if (sv_eq_cstr(key, "mangledName")) ok = json_string(j, &mangled);
        else if (sv_eq_cstr(key, "fixedbinaryorder")) ok = json_scalar(j, &order);
        else if (sv_eq_cstr(key, "hasStorage")) ok = json_scalar(j, &yes);
        else ok = digest_value(n, j);
        if (!ok) return false;
    }
    int64_t at = order.len ? 0 : -1;
    for (uint32_t i = 0; i < order.len; i++) at = at * 10 + (order.ptr[i] - '0');
    if (usr.len && mangled.len && !add_name(n, usr, mangled, at, sv_eq_cstr(yes, "true"))) return false;
    return !j->bad;
}

static bool digest_value(Names *n, JsonCursor *j) {
    char c = json_peek(j);
    if (c == '{') return digest_object(n, j);
    if (c != '[') return json_skip(j);
    json_enter(j, '[');
    while (json_next_item(j)) if (!digest_value(n, j)) return false;
    return !j->bad;
}

static bool run_digester(Symbols *s, const char *module, const char *json, bool abi) {
    char *tool = (char *)(uintptr_t)cat(&s->arena, s->x->toolchain_bin, "/swift-api-digester", "");
    char *fw = (char *)(uintptr_t)cat(&s->arena, s->x->sdk, "/Developer/Library/Frameworks", "");
    char *play = (char *)(uintptr_t)cat(&s->arena, s->x->sdk, "/usr/lib/swift/playgrounds", "");
    char *argv[] = { tool, "-dump-sdk", "-abort-on-module-fail", "-avoid-location", "-avoid-tool-args",
        "-module", (char *)(uintptr_t)module, "-o", (char *)(uintptr_t)json,
        "-sdk", (char *)(uintptr_t)s->x->sdk, "-target", (char *)(uintptr_t)s->x->target,
        "-module-cache-path", (char *)(uintptr_t)s->x->cache, "-F", fw, "-F", play, abi ? "-abi" : NULL, NULL };
    int pid;
    FILE *f = sdk_run_about(s->x, module, argv, &pid);
    if (!f) return false;
    char text[4096];
    while (fread(text, 1, sizeof(text), f) == sizeof(text)) {}
    return sdk_run_end(f, pid);
}

/* The file is kept: it depends on the SDK alone and takes seconds to make. */
static bool names_are_there(const char *path) {
    FILE *f = fopen(path, "r");
    if (f) fclose(f);
    return f != NULL;
}

/* One mode leaves out what is only usable from inlinable code, the other what has no symbol. */
static bool add_names(Symbols *s, Names *n, const char *module, const char *json, bool abi) {
    StrView text = sv_empty();
    if (!run_digester(s, module, json, abi) || !map_file(json, &text)) return false;
    JsonCursor j = json_cursor(&s->arena, text.ptr, text.len);
    bool ok = digest_value(n, &j);
    unmap_file(text);
    return ok;
}

static bool extract_names(Symbols *s, const char *module) {
    const char *path = cat(&s->arena, cat(&s->arena, s->x->out, "/", module), ".mangled.tsv", "");
    if (names_are_there(path)) return true;
    const char *tmp = cat(&s->arena, path, ".new", ""), *json = cat(&s->arena, path, ".json", "");
    Names n = { .arena = &s->arena };
    bool ok = add_names(s, &n, module, json, false) && add_names(s, &n, module, json, true) && write_names(&n, tmp);
    free(n.items);
    sdk_map_free(&n.seen);
    unlink(json);
    if (ok && rename(tmp, path) == 0) return true;
    unlink(tmp);
    snprintf(s->err, s->cap, "no mangled names from the digester");
    return false;
}

bool sdk_extract_symbols(const SdkExtract *x, const char *module, char *err, size_t cap) {
    Symbols s = { .x = x, .err = err, .cap = cap };
    arena_init(&s.arena, 1u << 20);
    s.target = tbd_target(&s.arena, x->target);
    const char *path = cat(&s.arena, cat(&s.arena, x->out, "/", module), ".symbols.tsv", "");
    const char *tmp = cat(&s.arena, path, ".new", ""), *names = cat(&s.arena, path, ".names", "");
    bool ok = module_symbols(&s, module) && demangle(&s, names) && write_rows(&s, tmp) && rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    unlink(names);
    ok = ok && (!s.has_interface || extract_names(&s, module));
    if (!ok && !err[0]) snprintf(err, cap, "%s: cannot be written", path);
    free(s.rows);
    sdk_map_free(&s.libraries);
    arena_free(&s.arena);
    return ok;
}
