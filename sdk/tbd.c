/* tbd.c: see tbd.h. */
#include "tbd.h"
#include "json_cursor.h"
#include "target.h"

#include <stdio.h>
#include <sys/stat.h>

typedef struct Ctx {
    Arena *arena;
    StrView target, near;        /* near: taken by a library that lacks the target, or empty */
    StrView now;                 /* the one for this library */
    TbdFile *out;
    char *err;
    size_t err_cap;
} Ctx;

static void *grow(Arena *a, void *items, uint32_t count, uint32_t *cap, size_t size) {
    if (count < *cap) return items;
    uint32_t n = *cap ? *cap * 2 : 8;
    void *p = arena_alloc(a, (size_t)n * size, _Alignof(max_align_t));
    if (count) memcpy(p, items, (size_t)count * size);
    *cap = n;
    return p;
}

static TbdLibrary *add_library(Ctx *c) {
    TbdFile *f = c->out;
    f->libraries = grow(c->arena, f->libraries, f->count, &f->cap, sizeof(*f->libraries));
    TbdLibrary *l = &f->libraries[f->count++];
    memset(l, 0, sizeof(*l));
    return l;
}

static void add_symbol(Ctx *c, TbdLibrary *l, const char *prefix, StrView name, uint32_t flags) {
    if (prefix[0]) {
        size_t n = strlen(prefix);
        char *s = arena_alloc(c->arena, n + name.len + 1, 1);
        memcpy(s, prefix, n);
        memcpy(s + n, name.ptr, name.len);
        s[n + name.len] = 0;
        name = sv_make(s, (uint32_t)n + name.len);
    } else if (sv_starts_with_cstr(name, "$ld$")) flags |= TBD_DIRECTIVE;
    l->symbols = grow(c->arena, l->symbols, l->symbol_count, &l->symbol_cap, sizeof(*l->symbols));
    l->symbols[l->symbol_count++] = (TbdSymbol){ name, flags };
}

static void add_reexport(Ctx *c, TbdLibrary *l, StrView name) {
    l->reexports = grow(c->arena, l->reexports, l->reexport_count, &l->reexport_cap, sizeof(StrView));
    l->reexports[l->reexport_count++] = name;
}

typedef enum { K_NONE, K_SYMBOL, K_WEAK, K_TLS, K_CLASS, K_EH, K_IVAR } Kind;

static void add_kind(Ctx *c, TbdLibrary *l, Kind k, StrView s, uint32_t flags) {
    switch (k) {
    case K_NONE: break;
    case K_SYMBOL: add_symbol(c, l, "", s, flags); break;
    case K_WEAK: add_symbol(c, l, "", s, flags | TBD_WEAK); break;
    case K_TLS: add_symbol(c, l, "", s, flags | TBD_THREAD_LOCAL); break;
    case K_CLASS:
        add_symbol(c, l, "_OBJC_CLASS_$_", s, flags);
        add_symbol(c, l, "_OBJC_METACLASS_$_", s, flags);
        break;
    case K_EH: add_symbol(c, l, "_OBJC_EHTYPE_$_", s, flags); break;
    case K_IVAR: add_symbol(c, l, "_OBJC_IVAR_$_", s, flags); break;
    }
}

/* ---- Version 4: the part of YAML that stubs use ---- */

typedef enum { Y_END, Y_SCALAR, Y_KEY, Y_OPEN, Y_CLOSE, Y_COMMA, Y_DASH, Y_DOC, Y_STOP, Y_BAD } YTok;

typedef struct Yaml {
    Ctx *c;
    const char *p, *end, *line_start;
    int line;
    YTok tok;
    StrView text;
    uint32_t col;                /* of the token */
    const char *why;
} Yaml;

static bool ybad(Yaml *y, const char *why) {
    if (!y->why) y->why = why;
    y->tok = Y_BAD;
    return false;
}

static void yspace(Yaml *y) {
    for (; y->p < y->end; y->p++) {
        if (*y->p == '\n') { y->line++; y->line_start = y->p + 1; }
        else if (*y->p == '#') {
            while (y->p + 1 < y->end && y->p[1] != '\n') y->p++;
        } else if (*y->p != ' ' && *y->p != '\r' && *y->p != '\t') return;
    }
}

static bool yquoted(Yaml *y) {
    char q = *y->p++;
    const char *s = y->p;
    bool twice = false;
    for (; y->p < y->end; y->p++) {
        if (q == '"' && *y->p == '\\') return ybad(y, "escape in a quoted name");
        if (*y->p != q) continue;
        if (q == '\'' && y->p + 1 < y->end && y->p[1] == q) { twice = true; y->p++; continue; }
        y->text = sv_make(s, (uint32_t)(y->p - s));
        y->p++;
        return !twice || ybad(y, "quote in a quoted name");
    }
    return ybad(y, "open quote");
}

static bool yends(const Yaml *y, const char *p) {
    return p >= y->end || *p == ' ' || *p == '\n' || *p == '\r' || *p == '\t';
}

/* A name without quotes may have spaces inside: "LATester macOS". */
static bool yplain_ends(const Yaml *y, const char *p) {
    const char *word = p;
    while (word < y->end && *word == ' ') word++;
    if (yends(y, word) || *word == ',' || *word == ']' || (word > p && *word == '#')) return true;
    return *p == ':' && yends(y, p + 1);
}

static void ynext(Yaml *y) {
    if (y->tok == Y_BAD) return;
    yspace(y);
    y->col = (uint32_t)(y->p - y->line_start);
    if (y->p >= y->end) { y->tok = Y_END; return; }
    size_t left = (size_t)(y->end - y->p);
    if (y->col == 0 && left >= 3 && memcmp(y->p, "---", 3) == 0) {
        while (y->p < y->end && *y->p != '\n') y->p++;
        y->tok = Y_DOC;
        return;
    }
    if (y->col == 0 && left >= 3 && memcmp(y->p, "...", 3) == 0) { y->p += 3; y->tok = Y_STOP; return; }
    char ch = *y->p;
    if (ch == '[' || ch == ']' || ch == ',') {
        y->p++;
        y->tok = ch == '[' ? Y_OPEN : ch == ']' ? Y_CLOSE : Y_COMMA;
        return;
    }
    if (ch == '-' && yends(y, y->p + 1)) { y->p++; y->tok = Y_DASH; return; }
    if (ch == '\'' || ch == '"') {
        if (!yquoted(y)) return;
    } else {
        const char *s = y->p;
        while (!yplain_ends(y, y->p)) y->p++;
        y->text = sv_make(s, (uint32_t)(y->p - s));
    }
    y->tok = Y_SCALAR;
    if (y->p < y->end && *y->p == ':' && yends(y, y->p + 1)) { y->p++; y->tok = Y_KEY; }
}

/* Calls back for each entry of a list, or for a single scalar. */
typedef void (*EachFn)(void *ctx, StrView s);

static bool ylist(Yaml *y, EachFn fn, void *ctx) {
    if (y->tok == Y_SCALAR) { fn(ctx, y->text); ynext(y); return true; }
    if (y->tok != Y_OPEN) return ybad(y, "expected a list");
    ynext(y);
    while (y->tok != Y_CLOSE) {
        if (y->tok != Y_SCALAR) return ybad(y, "expected a name in a list");
        fn(ctx, y->text);
        ynext(y);
        if (y->tok == Y_COMMA) ynext(y);
        else if (y->tok != Y_CLOSE) return ybad(y, "expected , or ]");
    }
    ynext(y);
    return true;
}

typedef struct Match { StrView target, near; bool found, found_near; } Match;
static void match_target(void *ctx, StrView s) {
    Match *m = ctx;
    if (sv_eq(m->target, s)) m->found = true;
    if (m->near.len && sv_eq(m->near, s)) m->found_near = true;
}

static void choose_target(Ctx *c, TbdLibrary *l, const Match *m) {
    c->now = m->found || !m->found_near ? c->target : c->near;
    l->has_target = m->found || m->found_near;
}
static void ignore(void *ctx, StrView s) { (void)ctx; (void)s; }

typedef struct Adder { Ctx *c; TbdLibrary *l; Kind kind; uint32_t flags; bool libraries; } Adder;
static void add_entry(void *ctx, StrView s) {
    Adder *a = ctx;
    if (a->libraries) add_reexport(a->c, a->l, s);
    else add_kind(a->c, a->l, a->kind, s, a->flags);
}

static bool symbol_kind(StrView key, Kind *k) {
    static const struct { const char *name; Kind kind; } kinds[] = {
        { "symbols", K_SYMBOL }, { "weak-symbols", K_WEAK }, { "thread-local-symbols", K_TLS },
        { "objc-classes", K_CLASS }, { "objc-eh-types", K_EH }, { "objc-ivars", K_IVAR },
        { "global", K_SYMBOL }, { "weak", K_WEAK }, { "thread_local", K_TLS },
        { "objc_class", K_CLASS }, { "objc_eh_type", K_EH }, { "objc_ivar", K_IVAR },
    };
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (sv_eq_cstr(key, kinds[i].name)) { *k = kinds[i].kind; return true; }
    return false;
}

typedef enum { S_EXPORTS, S_REEXPORTS, S_LIBRARIES, S_IGNORE } Section;

/* - targets: [ ... ]
 *   symbols: [ ... ] */
static bool ysection(Yaml *y, TbdLibrary *l, Section section) {
    while (y->tok == Y_DASH) {
        ynext(y);
        uint32_t col = y->col;
        Match m = { .target = y->c->now };
        if (y->tok != Y_KEY || !sv_eq_cstr(y->text, "targets")) return ybad(y, "expected targets");
        ynext(y);
        if (!ylist(y, match_target, &m)) return false;
        while (y->tok == Y_KEY && y->col == col) {
            Adder a = { y->c, l, K_NONE, section == S_REEXPORTS ? TBD_REEXPORT : 0, section == S_LIBRARIES };
            bool known = section == S_IGNORE || (a.libraries ? sv_eq_cstr(y->text, "libraries")
                                                             : symbol_kind(y->text, &a.kind));
            if (!known) return ybad(y, "unknown key in a section");
            ynext(y);
            if (!ylist(y, m.found && section != S_IGNORE ? add_entry : ignore, &a)) return false;
        }
    }
    return y->tok != Y_BAD;
}

static bool ydocument(Yaml *y) {
    TbdLibrary *l = add_library(y->c);
    while (y->tok == Y_KEY && y->col == 0) {
        StrView key = y->text;
        ynext(y);
        if (sv_eq_cstr(key, "tbd-version")) {
            if (!sv_eq_cstr(y->text, "4")) return ybad(y, "unsupported version");
            ynext(y);
        } else if (sv_eq_cstr(key, "targets")) {
            Match m = { .target = y->c->target, .near = y->c->near };
            if (!ylist(y, match_target, &m)) return false;
            choose_target(y->c, l, &m);
        } else if (sv_eq_cstr(key, "install-name")) {
            if (y->tok != Y_SCALAR) return ybad(y, "expected a path");
            l->install_name = y->text;
            ynext(y);
        } else if (sv_eq_cstr(key, "exports")) {
            if (!ysection(y, l, S_EXPORTS)) return false;
        } else if (sv_eq_cstr(key, "reexports")) {
            if (!ysection(y, l, S_REEXPORTS)) return false;
        } else if (sv_eq_cstr(key, "reexported-libraries")) {
            if (!ysection(y, l, S_LIBRARIES)) return false;
        } else if (sv_eq_cstr(key, "parent-umbrella") || sv_eq_cstr(key, "allowable-clients") ||
                   sv_eq_cstr(key, "undefineds") || sv_eq_cstr(key, "uuids")) {
            if (y->tok == Y_DASH ? !ysection(y, l, S_IGNORE) : !ylist(y, ignore, NULL)) return false;
        } else if (sv_eq_cstr(key, "current-version") || sv_eq_cstr(key, "compatibility-version") ||
                   sv_eq_cstr(key, "swift-abi-version") || sv_eq_cstr(key, "flags")) {
            if (!ylist(y, ignore, NULL)) return false;
        } else return ybad(y, "unknown key");
    }
    return l->install_name.len != 0 || ybad(y, "no install-name");
}

static bool parse_yaml(Ctx *c, StrView text) {
    Yaml y = { .c = c, .p = text.ptr, .end = text.ptr + text.len, .line_start = text.ptr, .line = 1 };
    ynext(&y);
    while (y.tok == Y_DOC) {
        ynext(&y);
        if (!ydocument(&y)) break;
        if (y.tok == Y_STOP) ynext(&y);
    }
    if (y.tok == Y_END && c->out->count) return true;
    snprintf(c->err, c->err_cap, "line %d: %s", y.line, y.why ? y.why : "bad stub");
    return false;
}

/* ---- Version 5 ---- */

static bool jlist(JsonCursor *j, EachFn fn, void *ctx) {
    if (!json_enter(j, '[')) return false;
    StrView s;
    while (json_next_item(j)) {
        if (!json_string(j, &s)) return false;
        fn(ctx, s);
    }
    return !j->bad;
}

/* The key may stand after what it governs, so it is looked up first. No targets: all. */
static bool jhas_target(Ctx *c, JsonCursor j) {
    StrView key;
    Match m = { .target = c->now };
    if (!json_enter(&j, '{')) return false;
    while (json_next_key(&j, &key)) {
        if (sv_eq_cstr(key, "targets")) return jlist(&j, match_target, &m) && m.found;
        json_skip(&j);
    }
    return !j.bad;
}

static bool jsymbols(Ctx *c, JsonCursor *j, TbdLibrary *l, uint32_t flags, bool wanted) {
    StrView key;
    if (!json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        Adder a = { c, l, K_NONE, flags, false };
        if (!symbol_kind(key, &a.kind)) { j->bad = true; return false; }
        if (!jlist(j, wanted ? add_entry : ignore, &a)) return false;
    }
    return !j->bad;
}

static bool jsection(Ctx *c, JsonCursor *j, TbdLibrary *l, Section section) {
    if (!json_enter(j, '[')) return false;
    while (json_next_item(j)) {
        bool wanted = jhas_target(c, *j);
        StrView key;
        if (!json_enter(j, '{')) return false;
        while (json_next_key(j, &key)) {
            Adder a = { c, l, K_NONE, 0, true };
            bool ok;
            if (section == S_LIBRARIES && sv_eq_cstr(key, "names")) ok = jlist(j, wanted ? add_entry : ignore, &a);
            else if (sv_eq_cstr(key, "targets")) ok = json_skip(j);
            else if (sv_eq_cstr(key, "data") || sv_eq_cstr(key, "text"))
                ok = jsymbols(c, j, l, section == S_REEXPORTS ? TBD_REEXPORT : 0, wanted);
            else ok = false;
            if (!ok) { j->bad = true; return false; }
        }
    }
    return !j->bad;
}

static bool jtargets(Ctx *c, JsonCursor *j, TbdLibrary *l) {
    StrView key, s;
    Match m = { .target = c->target, .near = c->near };
    if (!json_enter(j, '[')) return false;
    while (json_next_item(j)) {
        if (!json_enter(j, '{')) return false;
        while (json_next_key(j, &key)) {
            if (!json_string(j, &s)) return false;
            if (sv_eq_cstr(key, "target")) match_target(&m, s);
        }
    }
    choose_target(c, l, &m);
    return !j->bad;
}

/* The targets may stand after what they govern. */
static bool jfind_targets(Ctx *c, JsonCursor j, TbdLibrary *l) {
    StrView key;
    if (!json_enter(&j, '{')) return false;
    while (json_next_key(&j, &key)) {
        if (sv_eq_cstr(key, "target_info")) return jtargets(c, &j, l);
        json_skip(&j);
    }
    return !j.bad;
}

static bool jinstall_name(Ctx *c, JsonCursor *j, TbdLibrary *l) {
    if (!json_enter(j, '[')) return false;
    while (json_next_item(j)) {
        bool wanted = jhas_target(c, *j);
        StrView key;
        if (!json_enter(j, '{')) return false;
        while (json_next_key(j, &key)) {
            StrView s;
            if (!sv_eq_cstr(key, "name")) json_skip(j);
            else if (json_string(j, &s) && wanted) l->install_name = s;
        }
    }
    return !j->bad;
}

static bool jlibrary(Ctx *c, JsonCursor *j) {
    static const char *const other[] = {
        "tapi_tbd_version", "flags", "current_versions", "compatibility_versions", "swift_abi",
        "parent_umbrellas", "allowable_clients", "rpaths", "undefined_symbols", "target_info",
    };
    TbdLibrary *l = add_library(c);
    StrView key;
    if (!jfind_targets(c, *j, l) || !json_enter(j, '{')) return false;
    while (json_next_key(j, &key)) {
        if (sv_eq_cstr(key, "install_names")) jinstall_name(c, j, l);
        else if (sv_eq_cstr(key, "exported_symbols")) jsection(c, j, l, S_EXPORTS);
        else if (sv_eq_cstr(key, "reexported_symbols")) jsection(c, j, l, S_REEXPORTS);
        else if (sv_eq_cstr(key, "reexported_libraries")) jsection(c, j, l, S_LIBRARIES);
        else {
            bool known = false;
            for (size_t i = 0; i < sizeof(other) / sizeof(other[0]); i++) known |= sv_eq_cstr(key, other[i]);
            if (!known) j->bad = true;
            json_skip(j);
        }
    }
    return !j->bad && (l->install_name.len || !l->has_target);
}

static bool parse_json(Ctx *c, StrView text) {
    JsonCursor j = json_cursor(c->arena, text.ptr, text.len);
    StrView key, version = sv_empty();
    bool ok = json_enter(&j, '{'), main_seen = false;
    while (ok && json_next_key(&j, &key)) {
        if (sv_eq_cstr(key, "tapi_tbd_version")) ok = json_scalar(&j, &version);
        else if (sv_eq_cstr(key, "main_library") && c->out->count == 0) ok = main_seen = jlibrary(c, &j);
        else if (sv_eq_cstr(key, "libraries") && main_seen) {
            ok = json_enter(&j, '[');
            while (ok && json_next_item(&j)) ok = jlibrary(c, &j);
        } else ok = false;
    }
    if (ok && !j.bad && main_seen && sv_eq_cstr(version, "5")) return true;
    snprintf(c->err, c->err_cap, "offset %zu: bad stub", (size_t)(j.p - text.ptr));
    return false;
}

bool tbd_parse(Arena *arena, StrView text, StrView target, TbdFile *out, char *err, size_t err_cap) {
    Ctx c = { .arena = arena, .target = target, .now = target, .out = out, .err = err, .err_cap = err_cap };
    if (sv_eq_cstr(target, "arm64-macos")) c.near = sv_from_cstr("arm64e-macos");
    else if (sv_eq_cstr(target, "arm64-ios")) c.near = sv_from_cstr("arm64e-ios");
    else if (sv_eq_cstr(target, "arm64-tvos")) c.near = sv_from_cstr("arm64e-tvos");
    memset(out, 0, sizeof(*out));
    uint32_t i = 0;
    while (i < text.len && (text.ptr[i] == ' ' || text.ptr[i] == '\n')) i++;
    return i < text.len && text.ptr[i] == '{' ? parse_json(&c, text) : parse_yaml(&c, text);
}

bool tbd_read(Arena *arena, const char *path, StrView target, TbdFile *out, char *err, size_t err_cap) {
    FILE *f = fopen(path, "rb");
    struct stat st;
    if (!f || fstat(fileno(f), &st) != 0 || st.st_size > UINT32_MAX) {
        if (f) fclose(f);
        snprintf(err, err_cap, "%s: cannot be read", path);
        return false;
    }
    size_t n = (size_t)st.st_size;
    char *text = arena_alloc(arena, n + 1, 1);
    size_t got = fread(text, 1, n, f);
    fclose(f);
    char why[256];
    if (got == n && tbd_parse(arena, sv_make(text, (uint32_t)n), target, out, why, sizeof(why))) return true;
    snprintf(err, err_cap, "%s: %s", path, got == n ? why : "short read");
    return false;
}

StrView tbd_target(Arena *arena, const char *triple) {
    char *out = arena_alloc(arena, strlen(triple) + 1, 1), *o = out;
    const char *p = triple;
    while (*p && *p != '-') *o++ = *p++;
    if (*p) p++;
    while (*p && *p != '-') p++;     /* vendor */
    for (; *p; p++)
        if (!((*p >= '0' && *p <= '9') || *p == '.')) *o++ = *p;
    *o = 0;
    return sv_make(out, (uint32_t)(o - out));
}
