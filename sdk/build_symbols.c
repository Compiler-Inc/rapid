/* build_symbols.c: gives declarations and conformances the symbols that the SDK's libraries
 * export, and sets the flags that depend on that. A symbol is only stored if it is exported. */
#include "build_resolve.h"
#include "build_symbols.h"
#include "target.h"

#include <stdlib.h>

typedef struct Sym {
    StrView name;                /* with its underscore; points into the file */
    const char *copy;            /* zero-terminated, once something uses it */
    StrView about;
    uint32_t file;
    bool claimed;
} Sym;

typedef struct Binder {
    SdkBuild *b;
    Sym *syms;
    uint32_t count, cap;
    SdkMap by_name;              /* every exported symbol */
    SdkMap by_usr;
    SdkMap nominals;             /* "$s7SwiftUI4TextV" to the type */
    SdkMap protocols;            /* "SwiftUI.View", as the demangler writes it, to its id */
    SdkMap conformances;         /* "<nominal>:<protocol>" to the index of the first conformance + 1 */
    uint32_t *same;              /* per conformance: the next one with the same pair, or 0 */
    SdkTsv *files, *name_files;
    SdkMap true_names;           /* the compiler's identifier to an index in `names` */
    StrView *names, *stored;     /* the name, and "3", "+" or "": see SDK_IMAGE.md */
    uint32_t name_count, name_cap;
    StrView *moved;              /* "17RealityFoundation": modules that symbols of some types do not name */
    uint32_t moved_count, moved_cap;
    SdkMap moved_types;          /* "14CoreFoundation7CGFloatV" to an index in `names`: "$s12CoreGraphics7CGFloatV" */
    uint32_t longest_moved;      /* the length of the longest such name */
    char *buf;                   /* the name that is looked up */
    size_t buf_cap;
    SdkSymbolCounts n;
} Binder;

/* ---- The symbol files ---- */

static void add_sym(Binder *x, StrView name, StrView about, uint32_t file) {
    if (sdk_map_get(&x->by_name, name, NULL)) return;      /* a library that two modules link */
    if (x->count == x->cap) {
        x->cap = x->cap ? x->cap * 2 : 1u << 16;
        Sym *p = realloc(x->syms, x->cap * sizeof(*p));
        if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
        x->syms = p;
    }
    x->syms[x->count] = (Sym){ name, NULL, about, file, false };
    sdk_map_put(&x->by_name, name, x->count++);
    x->n.exported += sv_starts_with_cstr(name, "_$s");
}

static bool ends(StrView s, const char *end) {
    size_t n = strlen(end);
    return s.len >= n && memcmp(s.ptr + s.len - n, end, n) == 0;
}

/* "M.T: M.Q": where the colon is, or the length when there is none */
static uint32_t colon_in(StrView s) {
    for (uint32_t i = 0; i + 1 < s.len; i++) if (s.ptr[i] == ':' && s.ptr[i + 1] == ' ') return i;
    return s.len;
}

static bool load_file(Binder *x, SdkModuleId m) {
    SdkBuild *b = x->b;
    const char *name = b->modules[m].info.name;
    size_t n = strlen(b->dir) + strlen(name) + sizeof("/.symbols.tsv");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/%s.symbols.tsv", b->dir, name);
    if (!sdk_tsv_open(&x->files[m], path)) {
        if (b->modules[m].links && b->modules[m].links[0]) sdk_build_report(b, m, "symbols", name, "no symbols file");
        return true;
    }
    StrView f[4];
    for (int got; (got = sdk_tsv_row(&x->files[m], &b->arena, f, 4)) != 0;) {
        if (got > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        if (got != 4) return sdk_build_fail(b, "%s:%u: expected 4 columns", path, x->files[m].line);
        if (sv_eq_cstr(f[2], "ld") || sv_eq_cstr(f[2], "reexport")) continue;
        if (f[3].len && (ends(f[0], "Mc") || ends(f[0], "WP")) && colon_in(f[3]) == f[3].len)
            return sdk_build_fail(b, "%s:%u: a conformance without its type, extract the symbols again", path, x->files[m].line);
        add_sym(x, f[0], f[3], m);
    }
    return true;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* The identifier "3Old" at `i`: its text and where it ends. False when it is none, or uses words by letter. */
static bool plain_ident(StrView s, uint32_t i, StrView *text, uint32_t *end) {
    uint32_t n = 0;
    if (i >= s.len || s.ptr[i] == '0') return false;
    while (i < s.len && is_digit(s.ptr[i]) && n < s.len) n = n * 10 + (uint32_t)(s.ptr[i++] - '0');
    if (!n || n > s.len - i) return false;
    *text = sv_make(s.ptr + i, n);
    *end = i + n;
    return true;
}

/* The end of "3Old1CC" at `i`, a type that is in no other; 0 when there is none. */
static uint32_t plain_type(StrView s, uint32_t i) {
    StrView text;
    if (!plain_ident(s, i, &text, &i) || !plain_ident(s, i, &text, &i) || i >= s.len || !strchr("CVOP", s.ptr[i])) return 0;
    return i + 1;
}

/* "s:17RealityFoundation6EntityC" is "$s10RealityKit6EntityC" in symbols. */
static void note_moved(Binder *x, StrView usr, StrView name) {
    uint32_t i = 2, n = 0;
    if (usr.len < 4 || usr.ptr[2] == '0' || !strchr("CVOP", usr.ptr[usr.len - 1])) return;
    while (i < usr.len && usr.ptr[i] >= '0' && usr.ptr[i] <= '9' && n < usr.len) n = n * 10 + (uint32_t)(usr.ptr[i++] - '0');
    if (!n || n > usr.len - i) return;
    StrView module = sv_make(usr.ptr + 2, i - 2 + n);
    if (name.len >= module.len + 2 && !memcmp(name.ptr + 2, module.ptr, module.len)) return;
    if (plain_type(usr, 2) == usr.len && plain_type(name, 2) == name.len) {
        sdk_map_put(&x->moved_types, sv_make(usr.ptr + 2, usr.len - 2), x->name_count - 1);
        if (name.len > x->longest_moved) x->longest_moved = name.len;
    }
    for (uint32_t k = 0; k < x->moved_count; k++) if (sv_eq(x->moved[k], module)) return;
    if (x->moved_count == x->moved_cap) {
        x->moved_cap = x->moved_cap ? x->moved_cap * 2 : 16;
        x->moved = realloc(x->moved, x->moved_cap * sizeof(*x->moved));
        if (!x->moved) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    }
    x->moved[x->moved_count++] = module;
}

/* What the digester says a declaration is called in symbols. Files may be missing: then the
 * name made from the identifier stays, and is right unless a type in it has moved: see set_unlisted. */
static bool load_names(Binder *x, SdkModuleId m) {
    SdkBuild *b = x->b;
    const char *module = b->modules[m].info.name;
    size_t n = strlen(b->dir) + strlen(module) + sizeof("/.mangled.tsv");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/%s.mangled.tsv", b->dir, module);
    if (!sdk_tsv_open(&x->name_files[m], path)) {
        if (b->modules[m].info.flags & SDK_MOD_SWIFT) sdk_build_report(b, m, "symbols", module, "no file of mangled names");
        return true;
    }
    StrView f[3];
    for (int got; (got = sdk_tsv_row(&x->name_files[m], &b->arena, f, 3)) != 0;) {
        if (got > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        if (got != 3) return sdk_build_fail(b, "%s:%u: expected 3 columns", path, x->name_files[m].line);
        if (x->name_count == x->name_cap) {
            x->name_cap = x->name_cap ? x->name_cap * 2 : 1u << 16;
            x->names = realloc(x->names, x->name_cap * sizeof(*x->names));
            x->stored = realloc(x->stored, x->name_cap * sizeof(*x->stored));
            if (!x->names || !x->stored) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
        }
        x->names[x->name_count] = f[1];
        x->stored[x->name_count] = f[2];
        sdk_map_put(&x->true_names, f[0], x->name_count++);
        note_moved(x, f[0], f[1]);
    }
    return true;
}

static bool set(Binder *x, SdkBuildDecl *d, SdkSymbolKind kind, const char *symbol);

/* Rows "usr, type" of <M>.opaque.tsv. The table is small: the declaration is found by its usr. */
static bool load_opaque(Binder *x, SdkModuleId m) {
    SdkBuild *b = x->b;
    const char *module = b->modules[m].info.name;
    size_t n = strlen(b->dir) + strlen(module) + sizeof("/.opaque.tsv");
    char *path = arena_alloc(&b->arena, n, 1);
    snprintf(path, n, "%s/%s.opaque.tsv", b->dir, module);
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return true;
    StrView f[2];
    for (int got; (got = sdk_tsv_row(&t, &b->arena, f, 2)) != 0;) {
        if (got > 0 && f[0].len && f[0].ptr[0] == '#') continue;
        if (got != 2) { sdk_tsv_close(&t); return sdk_build_fail(b, "%s:%u: expected 2 columns", path, t.line); }
        uint32_t id;
        x->n.opaque++;
        if (!sdk_map_get(&x->by_usr, f[0], &id)) {
            sdk_build_report(b, m, "opaque", arena_copy_bytes(&b->arena, f[0].ptr, f[0].len), "no declaration has this usr");
            continue;
        }
        if (!f[1].len) { x->n.opaque_differs++; continue; }
        set(x, &b->decls[id], SDK_SYM_OPAQUE_UNDERLYING, arena_copy_bytes(&b->arena, f[1].ptr, f[1].len));
        x->n.opaque_known++;
    }
    sdk_tsv_close(&t);
    return true;
}

static void set_name(Binder *x, SdkBuildDecl *d) {
    uint32_t i;
    if (!d->usr || !sdk_map_get(&x->true_names, sv_from_cstr(d->usr), &i)) return;
    StrView n = x->names[i];
    x->n.named += !d->foreign;
    if (d->mangled && sv_eq_cstr(n, d->mangled)) return;
    x->n.renamed += d->mangled != NULL;
    d->mangled = arena_copy_bytes(&x->b->arena, n.ptr, n.len);
}

static bool contains(StrView s, StrView part) {
    for (uint32_t i = 0; i + part.len <= s.len; i++) if (!memcmp(s.ptr + i, part.ptr, part.len)) return true;
    return false;
}

static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }

/* The length of the word of `s` at `i`: "Core" in "CoreGraphics". */
static uint32_t word_at(StrView s, uint32_t i) {
    uint32_t e = i;
    while (e < s.len && s.ptr[e] != '_' && (e == i || is_upper(s.ptr[e - 1]) || !is_upper(s.ptr[e]))) e++;
    return e - i;
}

/* "0A10Foundation" at `i`: words that the text has had already, by letter, and own text. The last
 * letter is a capital. Can it stand for `name`? Gives the end in `end`. */
static bool may_stand_for(StrView s, uint32_t i, StrView name, uint32_t *end) {
    uint32_t start = i++, at = 0;
    bool words = true, fits = true;
    while (words && i < s.len) {
        while (words && i < s.len && (is_lower(s.ptr[i]) || is_upper(s.ptr[i]))) {
            uint32_t n = at < name.len ? word_at(name, at) : 0;
            fits = fits && n && contains(sv_make(s.ptr, start), sv_make(name.ptr + at, n));
            at += n;
            words = !is_upper(s.ptr[i++]);
        }
        if (i < s.len && s.ptr[i] == '0') { i++; break; }
        uint32_t n = 0;
        while (i < s.len && is_digit(s.ptr[i]) && n < s.len) n = n * 10 + (uint32_t)(s.ptr[i++] - '0');
        if (!n || n > s.len - i) break;
        fits = fits && n <= name.len - at && !memcmp(s.ptr + i, name.ptr + at, n);
        if (fits) at += n;
        i += n;
    }
    *end = i;
    return fits && at == name.len;
}

/* Does the identifier or name, from `from` on, name a module with types that symbols call otherwise? */
static bool names_moved(const Binder *x, StrView usr, uint32_t from) {
    for (uint32_t k = 0; k < x->moved_count; k++) if (contains(sv_make(usr.ptr + from, usr.len - from), x->moved[k])) return true;
    for (uint32_t i = from; x->moved_count && i + 1 < usr.len; i++) {
        if (usr.ptr[i] != '0' || usr.ptr[i + 1] == '_' || usr.ptr[i + 1] == '0' || is_digit(usr.ptr[i - 1])) continue;
        uint32_t end = i;
        for (uint32_t k = 0; k < x->moved_count; k++) {
            uint32_t skip = 0;
            while (is_digit(x->moved[k].ptr[skip])) skip++;
            if (may_stand_for(usr, i, sv_make(x->moved[k].ptr + skip, x->moved[k].len - skip), &end)) return true;
        }
        if (end > i) i = end - 1;
    }
    return false;
}

/* ---- Names with the module that a moved type has in symbols ----
 * Only the module changes in the text, unless something else in the name refers to it: words of identifiers by letter
 * ("0A10Foundation") or the module itself by number ("AE5OtherV"). Then the name stays as it is and is not used. */

enum { MAX_WORDS = 26 };         /* a name has no letters for more */

typedef struct Remangle {
    StrView s;
    uint32_t pos, copied, count;
    StrView words[MAX_WORDS], old[MAX_WORDS];    /* the same, unless a module has changed */
    char *out;
    uint32_t len;
    bool changed;
} Remangle;

static uint32_t split(StrView s, StrView *words, uint32_t count) {
    for (uint32_t i = 0; i < s.len;) {
        if (is_digit(s.ptr[i]) || s.ptr[i] == '_') { i++; continue; }
        uint32_t n = word_at(s, i);
        if (n >= 2 && count < MAX_WORDS) words[count++] = sv_make(s.ptr + i, n);
        i += n;
    }
    return count;
}

/* Text that stands in the name. A word of a new module in it would be a letter, there or here. */
static bool add_words(Remangle *r, StrView text) {
    StrView words[MAX_WORDS];
    uint32_t n = split(text, words, 0);
    for (uint32_t i = 0; i < n; i++)
        for (uint32_t k = 0; k < r->count; k++) if (!sv_eq(r->words[k], r->old[k]) && sv_eq(r->words[k], words[i])) return false;
    for (uint32_t i = 0; i < n && r->count < MAX_WORDS; i++) { r->old[r->count] = words[i]; r->words[r->count++] = words[i]; }
    return true;
}

/* "0A10Foundation", "0dE5Pixel": the text counts for the words that later letters stand for. */
static bool pass_words(Remangle *r, Arena *arena) {
    const StrView s = r->s;
    char *text = arena_alloc(arena, (size_t)s.len * MAX_WORDS + 1, 1);
    uint32_t n = 0;
    r->pos++;
    for (bool more = true; more;) {
        while (more && r->pos < s.len && (is_lower(s.ptr[r->pos]) || is_upper(s.ptr[r->pos]))) {
            const char c = s.ptr[r->pos++];
            const uint32_t k = (uint32_t)(is_upper(c) ? c - 'A' : c - 'a');
            more = is_lower(c);
            if (k >= r->count || !sv_eq(r->words[k], r->old[k]) || r->words[k].len > s.len) return false;
            memcpy(text + n, r->words[k].ptr, r->words[k].len);
            n += r->words[k].len;
        }
        if (r->pos < s.len && s.ptr[r->pos] == '0') { r->pos++; break; }
        StrView part;
        if (!plain_ident(s, r->pos, &part, &r->pos)) return false;
        memcpy(text + n, part.ptr, part.len);
        n += part.len;
    }
    return add_words(r, sv_make(text, n));
}

/* The module at the position is the old one of a moved type: writes the new one. */
static bool replace_module(Remangle *r, StrView name) {
    StrView was, now, words[MAX_WORDS], had[MAX_WORDS];
    uint32_t end, name_end;
    if (!plain_ident(r->s, r->pos, &was, &end) || !plain_ident(name, 2, &now, &name_end)) return false;
    const uint32_t n = split(now, words, 0);
    if (split(was, had, 0) != n || r->count + n > MAX_WORDS) return false;
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t k = 0; k < r->count; k++) if (sv_eq(r->words[k], words[i])) return false;
        r->old[r->count + i] = had[i];
        r->words[r->count + i] = words[i];
    }
    r->count += n;
    memcpy(r->out + r->len, r->s.ptr + r->copied, r->pos - r->copied);
    r->len += r->pos - r->copied;
    memcpy(r->out + r->len, name.ptr + 2, name_end - 2);
    r->len += name_end - 2;
    r->pos = r->copied = end;
    return r->changed = true;
}

/* One operator that is no identifier. Those that are not here are not known. */
static bool pass_operator(Remangle *r) {
    const StrView s = r->s;
    static const struct { char first; const char *second; } pairs[] =
        { { 'f', "cCdD" }, { 'X', "CEBlpu" }, { 'Y', "abcK" }, { 'o', "ipP" } };
    const char c = s.ptr[r->pos++];
    if (c == 'A' || c == 'q') {                          /* "A3I", "AbC", "A_"; "q_", "q0_" */
        while (r->pos < s.len && (is_digit(s.ptr[r->pos]) || (c == 'A' && is_lower(s.ptr[r->pos])))) r->pos++;
        if (r->pos >= s.len || (s.ptr[r->pos] != '_' && (c == 'q' || !is_upper(s.ptr[r->pos])))) return false;
        r->pos++;
        return c == 'q' || !r->changed || r->pos >= s.len || !is_digit(s.ptr[r->pos]);
    }
    if (c == 'S') {                                      /* "Si", "S2i", "So", "ScA" */
        while (r->pos < s.len && is_digit(s.ptr[r->pos])) r->pos++;
        if (r->pos < s.len && s.ptr[r->pos] == 'c') r->pos++;
        return r->pos++ < s.len;
    }
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++)
        if (c == pairs[i].first) return r->pos < s.len && s.ptr[r->pos] && strchr(pairs[i].second, s.ptr[r->pos++]);
    return c && strchr("y_tdzGxsVCOPavpFDcKimhnEZl", c) != NULL;
}

/* The name of a declaration whose types have moved; NULL when it cannot be made from the text. */
static const char *moved_name(Binder *x, StrView name) {
    Arena *arena = &x->b->arena;
    Remangle r = { .s = name, .pos = 2 };
    r.out = arena_alloc(arena, (size_t)name.len * (x->longest_moved + 1) + 1, 1);
    while (r.pos < name.len) {
        StrView text;
        uint32_t i, end = plain_type(name, r.pos);
        const bool moved = end && sdk_map_get(&x->moved_types, sv_make(name.ptr + r.pos, end - r.pos), &i);
        if (moved ? !replace_module(&r, x->names[i]) : name.ptr[r.pos] == '0' ? !pass_words(&r, arena) :
            plain_ident(name, r.pos, &text, &end) ? (r.pos = end, !add_words(&r, text)) : !pass_operator(&r)) return NULL;
    }
    memcpy(r.out + r.len, name.ptr + r.copied, name.len - r.copied);
    r.len += name.len - r.copied;
    r.out[r.len] = 0;
    return r.changed && !names_moved(x, sv_make(r.out, r.len), 2) ? r.out : NULL;
}

static bool is_listed(const Binder *x, const char *usr) { return sdk_map_get(&x->true_names, sv_from_cstr(usr), NULL); }

/* Is the name made from the identifier? */
static bool is_made(const Binder *x, const SdkBuildDecl *d) {
    return d->mangled && d->usr && !strncmp(d->usr, "s:", 2) && !is_listed(x, d->usr);
}

static bool is_unlisted(const Binder *x, const SdkBuildDecl *d) { return !d->foreign && is_made(x, d); }

static bool has_moved(const Binder *x, const SdkBuildDecl *d) {
    const StrView platform = sv_from_cstr(sdk_target_platform(x->b->target));
    for (uint32_t i = 0; d->ast && i < d->ast->attrs.count; i++) {
        const AstAttr *a = &d->ast->attrs.items[i];
        if (sv_eq_cstr(attr_name(a), "_originallyDefinedIn") && contains(a->raw_args, platform)) return true;
    }
    return false;
}

/* An extension that has not moved with its type is another module's for the symbols, and they name it. The identifier
 * does not, so that nothing in the extension can be named from it. */
static bool is_in_unmoved_extension(const Binder *x, const SdkBuildDecl *d) {
    const SdkBuild *b = x->b;
    while (d->parent) {
        const SdkBuildDecl *in = &b->decls[d->parent];
        if (in->kind == DECL_EXTENSION) {
            if (!d->nominal) return true;
            const SdkBuildDecl *type = &b->decls[d->nominal];
            if (type->module == in->module && !has_moved(x, in)) return true;
            in = type;
        }
        d = in;
    }
    return false;
}

/* What importing adds, such as an init with all fields, is in no list and no library has a symbol for it. */
static void set_moved(Binder *x, SdkBuildDecl *d) {
    if (!is_made(x, d) || !names_moved(x, sv_from_cstr(d->mangled), 2)) return;
    const StrView was = sv_from_cstr(d->mangled);
    const uint32_t end = plain_type(was, 2);
    if (end && sdk_map_get(&x->moved_types, sv_make(was.ptr + 2, end - 2), NULL) && is_in_unmoved_extension(x, d)) return;
    const char *name = moved_name(x, was);
    x->n.moved += name != NULL;
    if (name) d->mangled = name;
}

/* "A" and what follows it stand for a type or module that the text has had. A number before "_" is a
 * place in a list or the length of a name: such a name is looked at, too. */
static bool refers_back(StrView s) {
    for (uint32_t i = 0; i < s.len;) {
        uint32_t n = 0;
        if (s.ptr[i] == 'A') return true;
        if (!is_digit(s.ptr[i])) { i++; continue; }
        while (i < s.len && is_digit(s.ptr[i]) && n < s.len) n = n * 10 + (uint32_t)(s.ptr[i++] - '0');
        if (i < s.len && s.ptr[i] != '_' && n <= s.len - i) i += n;
    }
    return false;
}

/* The digester leaves out each deinit. Its name is that of the type and "fd", of a value type "fD". A condition of the
 * type's parameters stands between them, as in "s:3Mod3BoxVAARi_zrlEfd": the module once more, then the condition.
 * Empty: the name is made in another way. */
static StrView deinit_part(const Binder *x, const SdkBuildDecl *d) {
    const SdkBuildDecl *t = d->nominal ? &x->b->decls[d->nominal] : NULL;
    if (d->kind != DECL_DEINIT || !t || !t->usr || !t->mangled || !is_listed(x, t->usr)) return sv_empty();
    const size_t n = strlen(t->usr);
    if (strncmp(d->usr, t->usr, n) != 0) return sv_empty();
    const StrView rest = sv_from_cstr(d->usr + n);
    if (sv_eq_cstr(rest, "fd")) return rest;
    if (rest.len < 6 || memcmp(rest.ptr, "AA", 2) != 0 || memcmp(rest.ptr + rest.len - 3, "Efd", 3) != 0) return sv_empty();
    return refers_back(sv_make(rest.ptr + 2, rest.len - 2)) ? sv_empty() : rest;
}

static void set_deinit(Binder *x, SdkBuildDecl *d) {
    const StrView part = is_unlisted(x, d) ? deinit_part(x, d) : sv_empty();
    if (!part.len) return;
    const SdkBuildDecl *t = &x->b->decls[d->nominal];
    const bool of_swift = !strncmp(t->mangled, "$ss", 3);      /* its module is "s" each time */
    const uint32_t skip = part.len > 2 && of_swift ? 2 : 0;
    const size_t k = strlen(t->mangled), size = k + part.len + 2;
    char *name = arena_alloc(&x->b->arena, size, 1);
    snprintf(name, size, "%s%s%.*s%s", t->mangled, skip ? "s" : "", (int)(part.len - skip - 1), part.ptr + skip,
             t->kind == DECL_CLASS || t->kind == DECL_ACTOR ? "d" : "D");
    d->mangled = name;
}

/* How much of the name made from the identifier is that of the type around it, when the digester says that
 * no type in this part has moved; at least the "$s". */
static uint32_t unmoved_start(const Binder *x, const SdkBuildDecl *d) {
    const SdkBuildDecl *t = d->nominal ? &x->b->decls[d->nominal] : NULL;
    uint32_t at;
    if (!t || !t->usr || strncmp(t->usr, "s:", 2) != 0 || !sdk_map_get(&x->true_names, sv_from_cstr(t->usr), &at)) return 2;
    size_t n = strlen(t->usr);
    StrView name = x->names[at];
    bool same = name.len == n && !memcmp(name.ptr + 2, t->usr + 2, n - 2);
    if (!same || strncmp(d->mangled + 2, t->usr + 2, n - 2) != 0 || refers_back(sv_from_cstr(d->mangled + n))) return 2;
    return (uint32_t)n;
}

/* A name made from the identifier stays when a library has it, or when nothing in it can have moved.
 * What is left cannot be named by a program (not available here), has no symbol, or is emitted by its users. */
static void set_unlisted(Binder *x, SdkBuildDecl *d) {
    if (d->symbols || !is_made(x, d) || deinit_part(x, d).len || !names_moved(x, sv_from_cstr(d->mangled), unmoved_start(x, d))) return;
    sdk_build_report(x->b, d->module, "name not known", d->usr, "a type in it may have moved");
    d->mangled = NULL;
    x->n.unnamed++;
    x->n.unsure++;
}

static Sym *find(Binder *x, StrView name) {
    uint32_t i;
    return sdk_map_get(&x->by_name, name, &i) ? &x->syms[i] : NULL;
}

static const char *claim(Binder *x, Sym *s) {
    if (!s->copy) s->copy = arena_copy_bytes(&x->b->arena, s->name.ptr, s->name.len);
    x->n.claimed += !s->claimed && sv_starts_with_cstr(s->name, "_$s");
    s->claimed = true;
    return s->copy;
}

/* ---- Names ---- */

typedef struct Name {
    StrView stem;                /* what the endings are added to */
    const char *end;             /* "Z" for a static accessor, after the letter */
} Name;

static const char *lookup(Binder *x, StrView stem, const char *a, const char *z, const char *c) {
    size_t n = strlen(a), m = strlen(z), k = strlen(c), need = 1 + (size_t)stem.len + n + m + k;
    if (need > x->buf_cap) {
        x->buf_cap = need * 2;
        x->buf = realloc(x->buf, x->buf_cap);
        if (!x->buf) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    }
    char *p = x->buf;
    *p++ = '_';
    memcpy(p, stem.ptr, stem.len);
    memcpy(p + stem.len, a, n);
    memcpy(p + stem.len + n, z, m);
    memcpy(p + stem.len + n + m, c, k);
    Sym *s = find(x, sv_make(x->buf, (uint32_t)need));
    return s ? claim(x, s) : NULL;
}

/* The generator of the first default argument ends in "fA_", then come "fA0_", "fA1_". Set here
 * because the signatures come from build_resolve.c, which has run. */
static void bind_defaults(Binder *x, SdkBuildDecl *d, StrView stem, const char *fa) {
    SdkBuildSignature *s = d->signature;
    for (uint32_t i = 0; s && i < s->param_count; i++) {
        if (!(s->params[i].flags & SDK_PARAM_HAS_DEFAULT)) continue;
        char end[16];
        if (i) snprintf(end, sizeof(end), "%u_", i - 1); else memcpy(end, "_", 2);
        s->params[i].default_symbol = lookup(x, stem, fa, end, "");
    }
}

static bool set(Binder *x, SdkBuildDecl *d, SdkSymbolKind kind, const char *symbol) {
    if (!symbol) return false;
    if (!d->symbols) d->symbols = ARENA_ALLOC_N(&x->b->arena, const char *, SDK_SYM_KIND_COUNT);
    if (!d->symbols[kind]) d->symbols[kind] = symbol;
    return true;
}

typedef struct Ending { const char *text; SdkSymbolKind kind; } Ending;

static void endings(Binder *x, SdkBuildDecl *d, Name n, const Ending *e, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const char *star = strchr(e[i].text, '*');         /* where the "Z" of a static accessor goes */
        if (!star) { set(x, d, e[i].kind, lookup(x, n.stem, e[i].text, "", "")); continue; }
        char head[8];
        size_t k = (size_t)(star - e[i].text);
        memcpy(head, e[i].text, k);
        head[k] = 0;
        set(x, d, e[i].kind, lookup(x, n.stem, head, n.end, star + 1));
    }
}
#define ENDINGS(x, d, n, list) endings(x, d, n, list, sizeof(list) / sizeof((list)[0]))

static StrView cut(StrView s, uint32_t n) { return sv_make(s.ptr, s.len - n); }

static void bind_function(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending list[] = {
        { "", SDK_SYM_ENTITY }, { "Tj", SDK_SYM_DISPATCH_THUNK }, { "Tq", SDK_SYM_METHOD_DESCRIPTOR },
        { "Tu", SDK_SYM_ASYNC_POINTER }, { "TjTu", SDK_SYM_DISPATCH_THUNK_ASYNC_POINTER },
        { "QOMQ", SDK_SYM_OPAQUE_DESCRIPTOR },
    };
    ENDINGS(x, d, ((Name){ m, "" }), list);
    bind_defaults(x, d, m, "fA");
}

static void bind_init(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending list[] = {
        { "C", SDK_SYM_ALLOC_INIT }, { "c", SDK_SYM_INIT }, { "CTj", SDK_SYM_DISPATCH_THUNK_ALLOC },
        { "CTq", SDK_SYM_METHOD_DESCRIPTOR }, { "CTu", SDK_SYM_ASYNC_POINTER },
        { "CTjTu", SDK_SYM_DISPATCH_THUNK_ASYNC_POINTER }, { "cTu", SDK_SYM_INIT_ASYNC_POINTER },
    };
    if (ends(m, "fc") || ends(m, "fC")) {
        ENDINGS(x, d, ((Name){ cut(m, 1), "" }), list);
        bind_defaults(x, d, cut(m, 1), "cfA");         /* never named after "fC" */
    }
}

static void bind_deinit(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending list[] = { { "d", SDK_SYM_DEINIT }, { "D", SDK_SYM_DEALLOCATOR } };
    if (ends(m, "fd") || ends(m, "fD")) ENDINGS(x, d, ((Name){ cut(m, 1), "" }), list);
}

/* "...vp", "...vpZ", "...ip", "...ipZ" */
static void bind_storage(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending whole[] = {
        { "", SDK_SYM_ENTITY }, { "MV", SDK_SYM_PROPERTY_DESCRIPTOR }, { "Wvd", SDK_SYM_FIELD_OFFSET },
        { "QOMQ", SDK_SYM_OPAQUE_DESCRIPTOR },
    };
    static const Ending parts[] = {
        { "g*", SDK_SYM_GETTER }, { "s*", SDK_SYM_SETTER }, { "M*", SDK_SYM_MODIFY }, { "r*", SDK_SYM_READ },
        { "au*", SDK_SYM_ADDRESSOR },
        { "g*Tj", SDK_SYM_DISPATCH_THUNK }, { "s*Tj", SDK_SYM_DISPATCH_THUNK_SETTER },
        { "M*Tj", SDK_SYM_DISPATCH_THUNK_MODIFY }, { "r*Tj", SDK_SYM_DISPATCH_THUNK_READ },
        { "g*Tq", SDK_SYM_METHOD_DESCRIPTOR }, { "s*Tq", SDK_SYM_METHOD_DESCRIPTOR_SETTER },
        { "M*Tq", SDK_SYM_METHOD_DESCRIPTOR_MODIFY }, { "r*Tq", SDK_SYM_METHOD_DESCRIPTOR_READ },
        { "g*Tu", SDK_SYM_ASYNC_POINTER }, { "g*TjTu", SDK_SYM_DISPATCH_THUNK_ASYNC_POINTER },
    };
    bool is_static = ends(m, "pZ");
    if (!is_static && !ends(m, "p")) return;
    if (d->kind == DECL_SUBSCRIPT) bind_defaults(x, d, m, "fA");
    ENDINGS(x, d, ((Name){ m, "" }), whole);
    ENDINGS(x, d, ((Name){ cut(m, is_static ? 2 : 1), is_static ? "Z" : "" }), parts);
}

static void bind_nominal(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending list[] = {
        { "N", SDK_SYM_METADATA }, { "Ma", SDK_SYM_METADATA_ACCESSOR }, { "Mn", SDK_SYM_NOMINAL_DESCRIPTOR },
        { "WV", SDK_SYM_VALUE_WITNESSES }, { "Mm", SDK_SYM_METACLASS }, { "Mo", SDK_SYM_METADATA_BASE_OFFSET },
        { "Mu", SDK_SYM_METHOD_LOOKUP }, { "fd", SDK_SYM_DEINIT }, { "fD", SDK_SYM_DEALLOCATOR },
    };
    /* A class that states no deinit still exports one: it is kept with the class. */
    size_t n = sizeof(list) / sizeof(list[0]) - (d->kind == DECL_CLASS || d->kind == DECL_ACTOR ? 0 : 2);
    endings(x, d, (Name){ m, "" }, list, n);
}

static void bind_protocol(Binder *x, SdkBuildDecl *d, StrView m) {
    static const Ending list[] = { { "Mp", SDK_SYM_PROTOCOL_DESCRIPTOR }, { "TL", SDK_SYM_PROTOCOL_BASE } };
    if (ends(m, "P")) ENDINGS(x, d, ((Name){ cut(m, 1), "" }), list);
    ENDINGS(x, d, ((Name){ m, "" }), list);                /* those with a short name: "$sST" */
}

/* @_silgen_name("symbol"), also written @_cdecl("symbol") */
static const AstAttr *attr(const AstAttrList *l, const char *name) {
    for (uint32_t i = 0; i < l->count; i++) {
        StrView n = l->items[i].name;            /* "@frozen", "@Swift::frozen" */
        uint32_t start = n.len && n.ptr[0] == '@';
        for (uint32_t k = start; k < n.len; k++) if (n.ptr[k] == ':') start = k + 1;
        if (sv_eq_cstr(sv_make(n.ptr + start, n.len - start), name)) return &l->items[i];
    }
    return NULL;
}

/* The last word in the brackets: @_silgen_name("name"), @c(name), @_extern(c, "name") */
static StrView written_name(const AstAttr *a) {
    StrView s = a->raw_args;
    uint32_t end = s.len, start;
    while (end && (s.ptr[end - 1] == ')' || s.ptr[end - 1] == ' ')) end--;
    if (end && s.ptr[end - 1] == '"') end--;
    for (start = end; start && !strchr("\"(, ", s.ptr[start - 1]); start--) {}
    return sv_make(s.ptr + start, end - start);
}

static bool bind_silgen_name(Binder *x, SdkBuildDecl *d) {
    const AstAttr *a = d->ast ? attr(&d->ast->attrs, "_silgen_name") : NULL;
    StrView name = a ? written_name(a) : sv_empty();
    if (name.len) bind_function(x, d, name);
    return name.len != 0;
}

/* A C function: its name, or the one written. */
static void bind_c_name(Binder *x, SdkBuildDecl *d) {
    static const char *const names[] = { "c", "_cdecl", "_extern" };
    for (size_t i = 0; i < 3 && d->ast && !d->symbols; i++) {
        const AstAttr *a = attr(&d->ast->attrs, names[i]);
        if (!a) continue;
        StrView name = written_name(a);
        bind_function(x, d, name.len && !sv_eq_cstr(name, "c") ? name : sv_from_cstr(d->name));
    }
}

static void bind_mangled(Binder *x, SdkBuildDecl *d);

/* Escaping blocks are "XL" in the compiler's identifiers and "XB" in symbols. */
static void bind_blocks(Binder *x, SdkBuildDecl *d) {
    if (d->symbols || !strstr(d->mangled, "XL")) return;
    const char *old = d->mangled;
    char *name = (char *)(uintptr_t)arena_copy_bytes(&x->b->arena, old, (uint32_t)strlen(old));
    for (char *p = name; (p = strstr(p, "XL")) != NULL; p += 2) p[1] = 'B';
    d->mangled = name;
    bind_mangled(x, d);
    if (d->symbols) x->n.renamed++; else d->mangled = old;
}

static void bind_mangled(Binder *x, SdkBuildDecl *d) {
    StrView m = sv_from_cstr(d->mangled);
    switch (d->kind) {
    case DECL_FUNC: bind_function(x, d, m); break;
    case DECL_INIT: bind_init(x, d, m); break;
    case DECL_DEINIT: bind_deinit(x, d, m); break;
    case DECL_VAR: case DECL_LET: case DECL_SUBSCRIPT: bind_storage(x, d, m); break;
    case DECL_ENUM_CASE:
        set(x, d, SDK_SYM_CASE_TAG, lookup(x, m, "WC", "", ""));
        bind_defaults(x, d, m, "fA");
        break;
    case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: bind_nominal(x, d, m); break;
    case DECL_PROTOCOL: bind_protocol(x, d, m); break;
    default: break;
    }
}

static bool on_accessor(const SdkBuildDecl *d, const char *name) {
    const AstAccessor *a = NULL;
    uint32_t n = 0;
    if (d->kind == DECL_SUBSCRIPT) {
        a = d->ast->as.func_decl.accessors;
        n = d->ast->as.func_decl.accessor_count;
    } else if ((d->kind == DECL_VAR || d->kind == DECL_LET) && d->element < d->ast->as.var_decl.binding_count) {
        const AstPatternBinding *v = &d->ast->as.var_decl.bindings[d->element];
        a = v->accessors;
        n = v->accessor_count;
    }
    for (uint32_t i = 0; i < n; i++) if (attr(&a[i].attrs, name)) return true;
    return false;
}

static bool has_attr(const SdkBuildDecl *d, const char *name) {
    return d->ast && (attr(&d->ast->attrs, name) || on_accessor(d, name));
}

/* An extension `where T: ~Copyable` is in the compiler's identifiers. Members that are older than
 * it keep the symbols that they had without. A library exports none for a member that every
 * user compiles: what has the old name there is an older declaration. */
static void bind_older(Binder *x, SdkBuildDecl *d) {
    static const char *const without[] = { "sRi_zrlE", "sRi__rlE" };
    if (has_attr(d, "_alwaysEmitIntoClient")) return;
    for (size_t i = 0; i < 2 && !d->symbols; i++) {
        const char *old = d->mangled, *at = strstr(old, without[i]);
        if (!at) continue;
        size_t head = (size_t)(at - old), tail = strlen(at + 8) + 1;
        char *name = arena_alloc(&x->b->arena, head + tail, 1);
        memcpy(name, old, head);
        memcpy(name + head, at + 8, tail);
        d->mangled = name;
        bind_mangled(x, d);
        if (d->symbols) x->n.renamed++; else d->mangled = old;
    }
}

/* With @_preInverseGenerics `any (~Copyable & ~Escapable).Type` is `Any.Type` in symbols. The digester does not say
 * so: the name without the conditions is used when a library has it. */
static void bind_without_inverses(Binder *x, SdkBuildDecl *d) {
    static const char inverses[] = "Ri_s_Ri0_sXP";
    if (!d->ast || !attr(&d->ast->attrs, "_preInverseGenerics") || !d->mangled) return;
    const size_t n = strlen(d->mangled) + 2, k = sizeof(inverses) - 1;
    char *symbol = arena_alloc(&x->b->arena, n, 1), *at;
    snprintf(symbol, n, "_%s", d->mangled);
    if (find(x, sv_from_cstr(symbol))) return;
    while ((at = strstr(symbol, inverses))) memmove(at, at + k, strlen(at + k) + 1);
    if (find(x, sv_from_cstr(symbol))) d->mangled = symbol + 1;
}

/* Takes `Ri_z`, `Ri0__` and the like out of a name: the conditions ~Copyable and ~Escapable on a parameter. With
 * `whole`, a signature of an extension that had no other condition goes too. */
static bool cut_inverses(char *name, bool whole) {
    bool found = false;
    for (char *at = name; (at = strstr(at, "Ri")) != NULL;) {
        char *end = at + 2;
        while (*end >= '0' && *end <= '9') end++;
        if (*end++ != '_') { at += 2; continue; }
        if (*end != 'z') {
            while (*end >= '0' && *end <= '9') end++;
            if (*end != '_') { at += 2; continue; }
        }
        end++;
        const bool last = strncmp(end, "Ri", 2) != 0;
        if (whole && last && !strncmp(end, "rlE", 3)) end += 2;
        memmove(at, end, strlen(end) + 1);
        found = true;
    }
    return found;
}

/* The same for conditions, which the digester keeps too: a library has the name without them. */
static void bind_before_inverses(Binder *x, SdkBuildDecl *d) {
    const char *old = d->mangled;
    if (d->symbols || !has_attr(d, "_preInverseGenerics") || has_attr(d, "_alwaysEmitIntoClient")) return;
    for (int whole = 0; whole < 2; whole++) {
        char *name = arena_copy_cstr(&x->b->arena, old);
        if (!cut_inverses(name, whole)) return;
        d->mangled = name;
        bind_mangled(x, d);
        if (d->symbols) { x->n.renamed++; return; }
    }
    d->mangled = old;
}

static void bind_decl(Binder *x, SdkBuildDecl *d) {
    if (bind_silgen_name(x, d)) return;
    bind_without_inverses(x, d);
    if (d->mangled) { bind_mangled(x, d); bind_blocks(x, d); bind_older(x, d); bind_before_inverses(x, d); }
    bind_c_name(x, d);
}

/* ---- Conformances and associated types ---- */

static void index_types(Binder *x) {
    SdkBuild *b = x->b;
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        bool nominal = d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR ||
                       d->kind == DECL_ENUM || d->kind == DECL_PROTOCOL;
        if (nominal && d->mangled) sdk_map_put(&x->nominals, sv_from_cstr(d->mangled), i);
    }
    /* The descriptor's symbol has the mangled name and, from the demangler, the plain one. */
    for (uint32_t i = 0; i < x->count; i++) {
        Sym *s = &x->syms[i];
        if (!s->about.len || !ends(s->name, "Mp")) continue;
        StrView stem = sv_make(s->name.ptr + 1, s->name.len - 3);
        uint32_t id;
        char *with_p = arena_alloc(&b->arena, (size_t)stem.len + 2, 1);
        memcpy(with_p, stem.ptr, stem.len);
        memcpy(with_p + stem.len, "P", 2);
        if (sdk_map_get(&x->nominals, sv_make(with_p, stem.len + 1), &id) || sdk_map_get(&x->nominals, stem, &id))
            sdk_map_put(&x->protocols, s->about, id);
    }
}

/* The longest type whose name starts `s`. Mangled types that are not nominal have none; `xSg` is T? of an extension. */
static SdkDeclId leading_type(const Binder *x, StrView s) {
    if (sv_starts_with_cstr(s, "$sxSg")) s = sv_from_cstr("$sSq");
    for (uint32_t n = s.len; n > 2; n--) {
        char c = s.ptr[n - 1];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) continue;
        uint32_t id;
        if (sdk_map_get(&x->nominals, sv_make(s.ptr, n), &id)) return id;
    }
    return SDK_NONE;
}

static StrView pair_key(Arena *a, SdkDeclId nominal, SdkDeclId protocol) {
    uint32_t *k = arena_alloc(a, 2 * sizeof(*k), _Alignof(uint32_t));
    k[0] = nominal;
    k[1] = protocol;
    return sv_make((const char *)k, 2 * sizeof(*k));
}

static void index_conformances(Binder *x) {
    SdkBuild *b = x->b;
    x->same = calloc((size_t)b->conformance_count + 1, sizeof(*x->same));
    if (!x->same) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    for (uint32_t i = b->conformance_count; i-- > 0;) {
        const SdkConformance *c = &b->conformances[i];
        StrView key = pair_key(&b->arena, c->nominal, c->protocol);
        uint32_t next = 0;
        sdk_map_get(&x->conformances, key, &next);
        x->same[i] = next;
        sdk_map_put(&x->conformances, key, i + 1);
    }
}

static bool not_given(Binder *x, SdkDeclId nominal, Sym *s, const char *why) {
    sdk_build_report(x->b, x->b->decls[nominal].module, "conformance symbol",
                     arena_copy_bytes(&x->b->arena, s->name.ptr, s->name.len), why);
    return false;
}

/* When two extensions state the same pair, a symbol does not tell which of them it belongs to. */
static bool give(Binder *x, SdkDeclId nominal, SdkDeclId protocol, Sym *s, bool table) {
    uint32_t key[2] = { nominal, protocol }, i = 0;
    if (!sdk_map_get(&x->conformances, sv_make((const char *)key, sizeof(key)), &i))
        return not_given(x, nominal, s, "the interface does not state it");
    if (x->same[i - 1]) return not_given(x, nominal, s, "stated twice");
    SdkConformance *c = &x->b->conformances[i - 1];
    const char **to = table ? &c->witness_table : &c->descriptor;
    if (*to && (*to)[0]) return not_given(x, nominal, s, "a second symbol");
    *to = claim(x, s);
    return true;
}

/* Cuts the last name off "M.T.U". */
static StrView last_name(StrView *path) {
    uint32_t dot = path->len;
    while (dot && path->ptr[dot - 1] != '.') dot--;
    StrView name = sv_make(path->ptr + dot, path->len - dot);
    path->len = dot ? dot - 1 : 0;
    return name;
}

/* Is `path` the type `id`? The symbol of a private type starts with the name of the public type
 * around it, so the start alone does not tell. A type from a header has its C name in symbols and
 * is not nested there. The module is not compared: symbols keep the one a type was first in. */
static bool is_path_of(const SdkBuild *b, SdkDeclId id, StrView path) {
    while (id) {
        const SdkBuildDecl *d = &b->decls[id];
        if (d->kind == DECL_EXTENSION) { id = d->nominal; continue; }
        StrView name = last_name(&path);
        if (d->foreign) break;
        if (!sv_eq_cstr(name, d->name)) return false;
        id = d->parent;
    }
    return path.len && !memchr(path.ptr, '.', path.len);
}

/* about: "M.T.U: M.Q" */
static void bind_conformance(Binder *x, Sym *s, bool table) {
    uint32_t colon = colon_in(s->about), protocol;
    if (!sdk_map_get(&x->protocols, sv_make(s->about.ptr + colon + 2, s->about.len - colon - 2), &protocol)) return;
    SdkDeclId nominal = leading_type(x, sv_make(s->name.ptr + 1, s->name.len - 3));
    if (nominal && is_path_of(x->b, nominal, sv_make(s->about.ptr, colon))) give(x, nominal, protocol, s, table);
}

/* `Self: Q` in the requirement signature of P. */
static void base_requirement(Binder *x, SdkDeclId p, SdkDeclId q, Sym *s) {
    const SdkBuildGenerics *g = x->b->decls[p].generics;
    for (uint32_t i = 0; g && i < g->requirement_count; i++) {
        SdkRequirement *r = &g->requirements[i];
        bool self = r->subject && (r->subject->kind == TYPE_SELF || (r->subject->kind == TYPE_NAMED &&
                    !r->subject->as.named.base && sv_eq_cstr(r->subject->as.named.name.name, "Self")));
        if (r->kind == SDK_REQ_CONFORMS && r->decl == q && self) r->symbol = claim(x, s);
    }
}

/* about: "M.P: M.Q" */
static void bind_base(Binder *x, Sym *s) {
    for (uint32_t i = 0; i + 1 < s->about.len; i++) {
        if (s->about.ptr[i] != ':' || s->about.ptr[i + 1] != ' ') continue;
        uint32_t p, q;
        if (sdk_map_get(&x->protocols, sv_make(s->about.ptr, i), &p) &&
            sdk_map_get(&x->protocols, sv_make(s->about.ptr + i + 2, s->about.len - i - 2), &q))
            { give(x, p, q, s, false); base_requirement(x, p, q, s); }
        return;
    }
}

/* One step of "M.P.T.M.Q.U": a protocol, a dot and a name. False: it is not that. */
static bool path_step(const Binder *x, StrView s, uint32_t *at, StrView *name, uint32_t *protocol) {
    uint32_t end = 0;
    for (uint32_t i = *at; i < s.len; i++)
        if (s.ptr[i] == '.' && sdk_map_get(&x->protocols, sv_make(s.ptr + *at, i - *at), protocol)) { end = i + 1; break; }
    if (!end) return false;
    uint32_t stop = end;
    while (stop < s.len && s.ptr[stop] != '.') stop++;
    *name = sv_make(s.ptr + end, stop - end);
    *at = stop < s.len ? stop + 1 : stop;
    return true;
}

/* Is `t` the path "M.P.T.M.Q.U", that is `Self.T.U`? Compared from the end. */
static bool same_path(const Binder *x, const AstType *t, StrView path) {
    StrView names[16];
    uint32_t n = 0, at = 0, protocol;
    while (at < path.len && n < 16) if (!path_step(x, path, &at, &names[n++], &protocol)) return false;
    if (at < path.len) return false;
    for (; n; t = t->as.named.base)
        if (!t || t->kind != TYPE_NAMED || !sv_eq(t->as.named.name.name, names[--n])) return false;
    return !t || t->kind == TYPE_SELF || (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "Self"));
}

/* about: "M.P.M.P.T: M.Q", T of P conforms to Q */
static void bind_associated_conformance(Binder *x, Sym *s) {
    uint32_t colon = 0, start = 0, p, q;
    x->n.associated++;
    while (colon + 1 < s->about.len && !(s->about.ptr[colon] == ':' && s->about.ptr[colon + 1] == ' ')) colon++;
    for (uint32_t i = 0; i < colon && !start; i++)
        if (s->about.ptr[i] == '.' && sdk_map_get(&x->protocols, sv_make(s->about.ptr, i), &p)) start = i + 1;
    if (!start || !sdk_map_get(&x->protocols, sv_make(s->about.ptr + colon + 2, s->about.len - colon - 2), &q)) return;
    const SdkBuildGenerics *g = x->b->decls[p].generics;
    for (uint32_t i = 0; g && i < g->requirement_count; i++) {
        SdkRequirement *r = &g->requirements[i];
        if (r->kind != SDK_REQ_CONFORMS || r->decl != q || r->symbol) continue;
        if (!same_path(x, r->subject, sv_make(s->about.ptr + start, colon - start))) continue;
        r->symbol = claim(x, s);
        x->n.associated_bound++;
        return;
    }
}

/* about: "M.P.Element" */
static void bind_associated_type(Binder *x, Sym *s) {
    uint32_t dot = s->about.len, protocol;
    while (dot && s->about.ptr[dot - 1] != '.') dot--;
    if (!dot || !sdk_map_get(&x->protocols, sv_make(s->about.ptr, dot - 1), &protocol)) return;
    StrView name = sv_make(s->about.ptr + dot, s->about.len - dot);
    const SdkBuildDecl *p = &x->b->decls[protocol];
    for (uint32_t i = 0; i < p->member_count; i++) {
        SdkBuildDecl *d = &x->b->decls[p->members[i]];
        if (d->kind == DECL_ASSOCIATEDTYPE && sv_eq_cstr(name, d->name))
            set(x, d, SDK_SYM_ASSOCIATED_TYPE_DESCRIPTOR, claim(x, s));
    }
}

static void bind_joined(Binder *x) {
    for (uint32_t i = 0; i < x->count; i++) {
        Sym *s = &x->syms[i];
        if (!s->about.len) continue;
        if (ends(s->name, "Mc")) bind_conformance(x, s, false);
        else if (ends(s->name, "WP")) bind_conformance(x, s, true);
        else if (ends(s->name, "Tb")) bind_base(x, s);
        else if (ends(s->name, "Tl")) bind_associated_type(x, s);
        else if (ends(s->name, "Tn")) bind_associated_conformance(x, s);
    }
}

/* ---- Flags ---- */

static bool has_code_symbol(const SdkBuildDecl *d) {
    static const SdkSymbolKind kinds[] = { SDK_SYM_ENTITY, SDK_SYM_GETTER, SDK_SYM_SETTER, SDK_SYM_MODIFY,
        SDK_SYM_READ, SDK_SYM_ALLOC_INIT, SDK_SYM_INIT, SDK_SYM_DISPATCH_THUNK, SDK_SYM_DEINIT, SDK_SYM_DEALLOCATOR };
    for (size_t i = 0; d->symbols && i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (d->symbols[kinds[i]]) return true;
    return false;
}

static bool is_type(const SdkBuildDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM;
}

static void set_flags(Binder *x, SdkBuildDecl *d) {
    if (!d->ast) return;
    const SdkBuildModule *m = &x->b->modules[d->module];
    if (has_attr(d, "_transparent")) d->flags |= SDK_DECL_TRANSPARENT;
    if (has_attr(d, "usableFromInline")) d->flags |= SDK_DECL_USABLE_FROM_INLINE;
    if (has_attr(d, "_disfavoredOverload")) d->flags |= SDK_DECL_DISFAVORED;
    if (has_attr(d, "frozen")) d->flags |= SDK_DECL_FROZEN;
    if (is_type(d) && ((d->flags & SDK_DECL_FROZEN) || !(m->info.flags & SDK_MOD_RESILIENT) ||
                       has_attr(d, "_fixed_layout"))) d->flags |= SDK_DECL_FIXED_LAYOUT;
    if (!d->has_body) return;
    bool always = has_attr(d, "_alwaysEmitIntoClient"), symbol = has_code_symbol(d);
    if (symbol && !always) d->flags |= SDK_DECL_INLINABLE;
    else d->flags |= SDK_DECL_CLIENT_EMITTED;
    /* The symbol may be missing at run time; then the body is used. */
    if (has_attr(d, "backDeployed")) d->flags |= SDK_DECL_CLIENT_EMITTED;
}

/* ---- Explanations ---- */

static bool no_code(AstDeclKind k) {
    return k == DECL_TYPEALIAS || k == DECL_ASSOCIATEDTYPE || k == DECL_EXTENSION || k == DECL_OPERATOR ||
           k == DECL_PRECEDENCEGROUP || k == DECL_MACRO || k == DECL_IMPORT;
}

static bool is_field(const SdkBuild *b, const SdkBuildDecl *d) {
    if ((d->kind != DECL_VAR && d->kind != DECL_LET) || !d->nominal || !d->ast || (d->ast->mods & (MOD_STATIC | MOD_CLASS)))
        return false;
    return (b->decls[d->nominal].flags & SDK_DECL_FIXED_LAYOUT) && d->element < d->ast->as.var_decl.binding_count &&
           (!d->ast->as.var_decl.bindings[d->element].has_accessor_block || has_attr(d, "_hasStorage"));
}

/* The digester says which properties are stored and in which order; for those that it leaves out
 * the text does. */
static void set_stored(Binder *x, SdkBuildDecl *d) {
    if (d->kind != DECL_VAR && d->kind != DECL_LET) return;
    uint32_t i;
    bool rule = is_field(x->b, d), known = d->usr && sdk_map_get(&x->true_names, sv_from_cstr(d->usr), &i);
    bool says = known && x->stored[i].len;
    if (rule || says) d->flags |= SDK_DECL_STORED;
    x->n.fields += rule;
    x->n.fields_confirmed += rule && says;
    if (rule && known && !says) sdk_build_report(x->b, d->module, "stored", d->mangled, "a field by the text, not by the digester");
    if (!rule && says && x->stored[i].ptr[0] != '+')
        sdk_build_report(x->b, d->module, "stored", d->mangled, "a field by the digester, not by the text");
}

/* The members of a type are in the order of the text, which must be that of its fields. */
static void check_order(Binder *x, const SdkBuildDecl *t) {
    int64_t last = -1;
    for (uint32_t k = 0; k < t->member_count; k++) {
        const SdkBuildDecl *d = &x->b->decls[t->members[k]];
        uint32_t i;
        if (!(d->flags & SDK_DECL_STORED) || !d->usr || !sdk_map_get(&x->true_names, sv_from_cstr(d->usr), &i)) continue;
        int64_t at = 0;
        if (!x->stored[i].len || x->stored[i].ptr[0] == '+') continue;
        for (uint32_t c = 0; c < x->stored[i].len; c++) at = at * 10 + (x->stored[i].ptr[c] - '0');
        if (at <= last) sdk_build_report(x->b, t->module, "stored", d->mangled, "fields are not in the order of the text");
        last = at;
    }
}

/* The stock compiler gives such a declaration no symbol, nor what is in it. */
static bool is_unavailable(const SdkBuild *b, const SdkBuildDecl *d) {
    while (!(d->flags & SDK_DECL_UNAVAILABLE) && d->parent) d = &b->decls[d->parent];
    return (d->flags & SDK_DECL_UNAVAILABLE) != 0;
}

static void explain(Binder *x, SdkBuildDecl *d) {
    SdkBuild *b = x->b;
    x->n.decls++;
    if (d->symbols) { x->n.with_symbol++; return; }
    if (no_code(d->kind)) { x->n.no_code++; return; }
    if (d->flags & SDK_DECL_CLIENT_EMITTED) { x->n.emitted++; return; }
    if (d->parent && b->decls[d->parent].kind == DECL_PROTOCOL) { x->n.required++; return; }
    if (is_field(b, d)) { x->n.stored++; return; }
    if (d->kind == DECL_ENUM_CASE && d->nominal && (b->decls[d->nominal].flags & SDK_DECL_FIXED_LAYOUT)) {
        x->n.stored++;
        return;
    }
    if (has_attr(d, "_marker")) { x->n.no_code++; return; }
    /* the tag of a case is its raw value */
    if (d->kind == DECL_ENUM_CASE && d->nominal && has_attr(&b->decls[d->nominal], "objc")) { x->n.objc++; return; }
    if (has_attr(d, "objc") || has_attr(d, "NSManaged")) { x->n.objc++; return; }
    if (d->ast && (d->ast->mods & MOD_OVERRIDE)) { x->n.overrides++; return; }
    if (!d->mangled) { x->n.unnamed++; return; }
    if (is_unavailable(b, d)) { x->n.unavailable++; return; }
    x->n.unexplained++;
    sdk_build_report(b, d->module, "no symbol", d->mangled, ast_decl_kind_name(d->kind));
}

/* A symbol made of the name of a declaration and a short ending that no rule above took. */
static void check_left(Binder *x) {
    SdkBuild *b = x->b;
    SdkMap stems = {0};
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->foreign || !d->mangled) continue;
        StrView m = sv_from_cstr(d->mangled);
        sdk_map_put(&stems, m, i);
        if (d->kind == DECL_INIT || d->kind == DECL_PROTOCOL || ends(m, "p")) sdk_map_put(&stems, cut(m, 1), i);
        else if (ends(m, "pZ")) sdk_map_put(&stems, cut(m, 2), i);
    }
    for (uint32_t i = 0; i < x->count; i++) {
        Sym *s = &x->syms[i];
        if (s->claimed || !sv_starts_with_cstr(s->name, "_$s")) continue;
        StrView name = sv_make(s->name.ptr + 1, s->name.len - 1);
        for (uint32_t k = 0; k <= 5 && k + 3 < name.len; k++) {
            char c = k ? name.ptr[name.len - k] : 0;
            if ((c >= '0' && c <= '9') || !sdk_map_get(&stems, cut(name, k), NULL)) continue;
            x->n.left_over++;
            sdk_build_report(b, s->file, "symbol left over", arena_copy_bytes(&b->arena, s->name.ptr, s->name.len),
                             "it has the name of a declaration");
            break;
        }
    }
    sdk_map_free(&stems);
}

static void write_unclaimed(const Binder *x, FILE *f) {
    for (uint32_t i = 0; i < x->count; i++) {
        const Sym *s = &x->syms[i];
        if (!s->claimed && sv_starts_with_cstr(s->name, "_$s"))
            fprintf(f, "%.*s\t%s\n", (int)s->name.len, s->name.ptr, x->b->modules[s->file].info.name);
    }
}

static bool bind_all(Binder *x) {
    SdkBuild *b = x->b;
    for (uint32_t m = 1; m < b->module_count; m++) if (!load_file(x, m) || !load_names(x, m)) return false;
    for (uint32_t i = 1; i < b->decl_count; i++) set_name(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) set_deinit(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) set_moved(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) if (!b->decls[i].foreign) bind_decl(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];     /* an inherited init has the usr of the one it is made of */
        if (d->usr && !(d->foreign && d->flags & SDK_DECL_IMPLICIT)) sdk_map_put(&x->by_usr, sv_from_cstr(d->usr), i);
    }
    index_types(x);
    index_conformances(x);
    bind_joined(x);
    for (uint32_t i = 1; i < b->decl_count; i++) if (!b->decls[i].foreign) set_flags(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) if (!b->decls[i].foreign) explain(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) if (!b->decls[i].foreign) set_stored(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) if (is_type(&b->decls[i])) check_order(x, &b->decls[i]);
    for (uint32_t i = 1; i < b->decl_count; i++) set_unlisted(x, &b->decls[i]);
    for (uint32_t m = 1; m < b->module_count; m++) if (!load_opaque(x, m)) return false;
    check_left(x);
    x->n.conformances = b->conformance_count;
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        const SdkConformance *c = &b->conformances[i];
        x->n.conformances_with_symbol += (c->descriptor && c->descriptor[0]) || (c->witness_table && c->witness_table[0]);
    }
    return true;
}

bool sdk_bind_symbols_counted(SdkBuild *b, SdkSymbolCounts *counts, FILE *unclaimed) {
    Binder x = { .b = b };
    x.files = calloc(b->module_count, sizeof(*x.files));
    x.name_files = calloc(b->module_count, sizeof(*x.name_files));
    if (!x.files || !x.name_files) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    bool ok = bind_all(&x);
    if (ok && unclaimed) write_unclaimed(&x, unclaimed);
    if (counts) *counts = x.n;
    for (uint32_t m = 1; m < b->module_count; m++) { sdk_tsv_close(&x.files[m]); sdk_tsv_close(&x.name_files[m]); }
    sdk_map_free(&x.by_name);
    sdk_map_free(&x.true_names);
    sdk_map_free(&x.moved_types);
    sdk_map_free(&x.by_usr);
    sdk_map_free(&x.nominals);
    sdk_map_free(&x.protocols);
    sdk_map_free(&x.conformances);
    free(x.files);
    free(x.name_files);
    free(x.names);
    free(x.moved);
    free(x.stored);
    free(x.syms);
    free(x.same);
    free(x.buf);
    return ok;
}

bool sdk_bind_symbols(SdkBuild *b) { return sdk_bind_symbols_counted(b, NULL, NULL); }
