/* extract_opaque.c: the types behind `some` results that a client may know, because the body is
 * in the interface: <M>.opaque.tsv. Read from the stock compiler's tree dump. */
#include "sdk_build.h"

#include <stdlib.h>
#include <unistd.h>

typedef struct Row { const char *usr, *type; bool differs; } Row;

typedef struct Dump {
    Arena arena;
    SdkJson *json;
    Row *rows;
    uint32_t count, cap;
    SdkMap by_usr;
} Dump;

/* Where a value stands in the dump. */
typedef struct Place {
    const char *owner;           /* the function, property or subscript around it */
    bool wanted;                 /* the expression whose type is the answer */
    bool local;                  /* in the initial value of a variable: another `some` */
} Place;

static const char *join(Arena *a, const char *x, const char *y, const char *z) {
    size_t n = strlen(x), m = strlen(y), k = strlen(z);
    char *p = arena_alloc(a, n + m + k + 1, 1);
    memcpy(p, x, n);
    memcpy(p + n, y, m);
    memcpy(p + n + m, z, k + 1);
    return p;
}

/* Branches of `if #available` may return different types; then a client asks at run time. */
static bool add_row(Dump *d, const char *usr, const char *type) {
    uint32_t i;
    if (sdk_map_get(&d->by_usr, sv_from_cstr(usr), &i)) {
        if (strcmp(d->rows[i].type, type) != 0) d->rows[i].differs = true;
        return true;
    }
    if (d->count == d->cap) {
        uint32_t cap = d->cap ? d->cap * 2 : 64;
        Row *p = realloc(d->rows, cap * sizeof(*p));
        if (!p) return false;
        d->rows = p;
        d->cap = cap;
    }
    sdk_map_put(&d->by_usr, sv_from_cstr(usr), d->count);
    d->rows[d->count++] = (Row){ usr, type, false };
    return true;
}

static bool value(Dump *d, SdkJsonToken t, Place at);

static const char *text(Dump *d) {
    StrView s = sdk_json_text(d->json);
    return arena_copy_bytes(&d->arena, s.ptr, s.len);
}

/* "_kind" and "usr" come first in every object of the dump. */
static bool object(Dump *d, Place at) {
    bool decl = false, opaque = false, wanted = at.wanted;
    at.wanted = false;
    for (;;) {
        SdkJsonToken t = sdk_json_next(d->json);
        if (t == SDK_JSON_OBJ_END) return true;
        if (t != SDK_JSON_KEY) return false;
        StrView key = sdk_json_text(d->json);
        bool is_kind = sv_eq_cstr(key, "_kind"), is_usr = sv_eq_cstr(key, "usr"), is_type = sv_eq_cstr(key, "type");
        if (sv_eq_cstr(key, "attrs")) {                /* not always valid; nothing is needed from it */
            if (!sdk_json_skip(d->json)) return false;
            continue;
        }
        Place in = at;
        in.wanted = opaque && sv_eq_cstr(key, "sub_expr");
        t = sdk_json_next(d->json);
        if (t == SDK_JSON_STR && is_kind) {
            StrView k = sdk_json_text(d->json);
            decl = sv_eq_cstr(k, "func_decl") || sv_eq_cstr(k, "var_decl") || sv_eq_cstr(k, "subscript_decl");
            opaque = sv_eq_cstr(k, "underlying_to_opaque_expr");
            at.local |= sv_eq_cstr(k, "pattern_binding_decl");
        } else if (t == SDK_JSON_STR && is_usr && decl) {
            at.owner = text(d);
            at.local = false;
        } else if (t == SDK_JSON_STR && is_type && wanted) {
            if (at.owner && !at.local && !add_row(d, at.owner, text(d))) return false;
        } else if (!value(d, t, in)) return false;
    }
}

static bool value(Dump *d, SdkJsonToken t, Place at) {
    if (t == SDK_JSON_OBJ) return object(d, at);
    if (t != SDK_JSON_ARR) return t != SDK_JSON_ERROR && t != SDK_JSON_END && t != SDK_JSON_ARR_END;
    while ((t = sdk_json_next(d->json)) != SDK_JSON_ARR_END) if (!value(d, t, at)) return false;
    return true;
}

typedef struct Args { char **v; size_t count, cap; } Args;

static bool push(Args *a, const char *s) {
    if (a->count + 1 >= a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 32;
        char **v = realloc(a->v, cap * sizeof(*v));
        if (!v) return false;
        a->v = v;
        a->cap = cap;
    }
    a->v[a->count++] = (char *)(uintptr_t)s;
    a->v[a->count] = NULL;
    return true;
}

/* The flags of the interface's first lines, without the two that are given here. */
static bool interface_flags(Dump *d, Args *a, StrView source) {
    static const char key[] = "// swift-module-flags:";
    const char *p = memmem(source.ptr, source.len, key, sizeof(key) - 1), *end = source.ptr + source.len;
    if (!p) return false;
    bool drop = false;
    for (p += sizeof(key) - 1; p < end && *p != '\n';) {
        const char *e = p;
        while (e < end && *e != ' ' && *e != '\n') e++;
        StrView w = sv_make(p, (uint32_t)(e - p));
        bool named = sv_eq_cstr(w, "-target") || sv_eq_cstr(w, "-module-name");
        if (w.len && !drop && !named && !push(a, arena_copy_bytes(&d->arena, w.ptr, w.len))) return false;
        if (w.len) drop = named;
        p = e + (e < end && *e == ' ');
    }
    return true;
}

static bool may_have_one(StrView s) {
    return memmem(s.ptr, s.len, "some ", 5) &&
           (memmem(s.ptr, s.len, "@inlinable", 10) || memmem(s.ptr, s.len, "@_alwaysEmitIntoClient", 22) ||
            memmem(s.ptr, s.len, "@backDeployed", 13) || memmem(s.ptr, s.len, "@_transparent", 13));
}

/* NULL, or what went wrong. */
static const char *read_dump(Dump *d, const SdkExtract *x, const char *module, const char *path, StrView source) {
    Args a = {0};
    const char *fixed[] = { join(&d->arena, x->toolchain_bin, "/swift-frontend", ""), "-dump-ast", "-dump-ast-format",
        "json", "-target", x->target, "-sdk", x->sdk, "-module-cache-path", x->cache, "-module-name", module,
        "-suppress-warnings", "-disable-objc-attr-requires-foundation-module" };
    bool ok = true;
    for (size_t i = 0; ok && i < sizeof(fixed) / sizeof(fixed[0]); i++) ok = push(&a, fixed[i]);
    ok = ok && interface_flags(d, &a, source) && push(&a, path);
    int pid = 0;
    FILE *f = ok ? sdk_run_about(x, module, a.v, &pid) : NULL;
    free(a.v);
    if (!f) return "the compiler cannot be started with the flags of the interface";
    d->json = sdk_json_open(f);
    ok = value(d, sdk_json_next(d->json), (Place){0});
    sdk_json_close(d->json);
    if (!sdk_run_end(f, pid) && ok) return "the compiler failed";
    return ok ? NULL : "the tree dump cannot be read";
}

static bool write_rows(const Dump *d, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs("#usr\tunderlying\n", f);
    for (uint32_t i = 0; i < d->count; i++) fprintf(f, "%s\t%s\n", d->rows[i].usr, d->rows[i].differs ? "" : d->rows[i].type);
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

/* Needs <M>.swiftinterface, from part "swift". */
bool sdk_extract_opaque(const SdkExtract *x, const char *module, char *err, size_t cap) {
    Dump d = {0};
    arena_init(&d.arena, 1u << 16);
    const char *base = join(&d.arena, x->out, "/", module);
    const char *in = join(&d.arena, base, ".swiftinterface", ""), *out = join(&d.arena, base, ".opaque.tsv", "");
    const char *tmp = join(&d.arena, out, ".new", "");
    SdkTsv t;
    bool ok = sdk_tsv_open(&t, in);
    if (!ok) snprintf(err, cap, "%s cannot be read", in);
    else {
        StrView source = sv_make(t.text, (uint32_t)t.size);
        const char *why = may_have_one(source) ? read_dump(&d, x, module, in, source) : NULL;
        if (why) snprintf(err, cap, "%s", why);
        ok = !why;
        sdk_tsv_close(&t);
    }
    if (ok && !(ok = write_rows(&d, tmp) && rename(tmp, out) == 0)) {
        snprintf(err, cap, "%s cannot be written", out);
        unlink(tmp);
    }
    free(d.rows);
    sdk_map_free(&d.by_usr);
    arena_free(&d.arena);
    return ok;
}
