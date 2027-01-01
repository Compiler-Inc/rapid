/* build_clang.c: the declarations that importing the headers of one module gives.
 *
 * The trees come from <M>.clang.swift. Each is matched by path, kind and declaration text with a
 * row of <M>.clang.tsv, which says what it is: a header declaration, one that importing adds, or
 * one of the module's Swift part, which <M>.swiftinterface already gave. <M>.facts.tsv adds what
 * only the header says. Two things the text leaves out get trees too, parsed from text that is
 * written here: rows without a declaration, such as those of names that start with `__`, and
 * members that importing adds. */
#include "sdk_build.h"
#include "target.h"
#include "../compiler/parser.h"

#include <stdlib.h>
#include <unistd.h>

typedef enum { ROW_CLANG, ROW_IMPORT, ROW_SWIFT } RowOrigin;

typedef struct Row {
    StrView path, kind, usr, decl, mangled, conformances, generics, module, available, inherits, mode6;
    uint32_t next;               /* another row with the same key, plus 1 */
    uint32_t uses;
    SdkDeclId decl_id;           /* the last declaration that was matched with it */
    RowOrigin origin;
    bool is_static;
} Row;

typedef struct FactRow { SdkForeign f; StrView usr, noescape_params; bool used; } FactRow;

typedef struct Buf { char *data; uint32_t len, cap; } Buf;

/* What a declaration takes from the one that contains it. */
typedef struct Outer {
    SdkDeclId id;                /* SDK_NONE at top level */
    StrView path;
    uint32_t introduced, deprecated;
    bool unavailable, main_actor, constrained, in_protocol, in_extension;
    SdkBuildGenerics *generics;  /* NULL: not generic, or not known */
} Outer;

/* A type that gets members which the text does not show. */
typedef struct Implicit { SdkDeclId type; Outer outer; StrView text; } Implicit;

/* A row without a declaration in the text; numbers are indices plus 1 into the same table. */
typedef struct Missing { uint32_t row, first, last, next; bool inside; } Missing;

/* A piece of written text: members of `type`, or a declaration or extension of its own (0). */
typedef struct Piece { SdkDeclId type; StrView path; } Piece;

typedef struct Loader {
    SdkBuild *b;
    SdkModuleId module;
    Arena scratch;
    Row *rows;
    uint32_t row_count, row_cap;
    SdkMap row_index;            /* path, kind, static: first row */
    FactRow *facts;
    uint32_t fact_count, fact_cap;
    SdkMap fact_index, fact_names;   /* by usr; by C name, UINT32_MAX when several have it */
    SdkMap types;                /* path of a type: its declaration */
    SdkMap overlay;              /* path and kind of declarations of the Swift part */
    SdkMap elsewhere;            /* usrs of the modules in `owners` */
    uint32_t *owners;            /* modules that have a type of this one */
    uint32_t owner_count, owner_cap;
    Buf text_sig, row_sig;
    Implicit *implicit;
    uint32_t implicit_count, implicit_cap;
    Buf implicit_text;
    Buf row_text;                /* declarations written from rows */
    Missing *missing;
    uint32_t missing_count, missing_cap;
    Piece *pieces;
    uint32_t piece_count, piece_cap;
    StrView text;                /* that the declarations being loaded were parsed from */
    uint32_t text_base;          /* where it starts in the text of the module */
    uint32_t target_version;
    bool mixed;                  /* the module has a Swift part as well */
    uint32_t read, joined, from_overlay, no_row, text_differs, repeated, added, written, wrappers, bare_aliases, no_facts, shared;
} Loader;

/* With this line the parser takes declarations without bodies. It is put in front of the text, so
 * its offsets and lines are those of the text with it. */
static const char interface_header[] = "// swift-interface-format-version: 1.0\n";

/* ---- Containers ---- */

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 64;
    while (n < need) {
        if (n > UINT32_MAX / 2) { fprintf(stderr, "sdk build: table too large\n"); exit(2); }
        n *= 2;
    }
    void *q = realloc(p, (size_t)n * size);
    if (!q) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    *cap = n;
    return q;
}

static void buf_add(Buf *b, const char *s, size_t n) {
    if (n > UINT32_MAX / 2 - b->len) { fprintf(stderr, "sdk build: text too large\n"); exit(2); }
    b->data = grow(b->data, &b->cap, b->len + (uint32_t)n + 1, 1);
    memcpy(b->data + b->len, s, n);
    b->len += (uint32_t)n;
    b->data[b->len] = 0;
}

static void buf_sv(Buf *b, StrView s) { buf_add(b, s.ptr, s.len); }
static void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static const char *keep(Loader *l, StrView s) {
    return s.len ? arena_copy_bytes(&l->b->arena, s.ptr, s.len) : "";
}

static StrView make_key(Loader *l, StrView path, StrView kind, bool is_static) {
    char *s = arena_alloc(&l->scratch, (size_t)path.len + kind.len + 3, 1);
    memcpy(s, path.ptr, path.len);
    s[path.len] = '\t';
    memcpy(s + path.len + 1, kind.ptr, kind.len);
    s[path.len + 1 + kind.len] = is_static ? '1' : '0';
    return sv_make(s, path.len + kind.len + 2);
}

/* ---- Reading the tables ---- */

enum { COLUMNS_MAX = 64 };

typedef struct Header { StrView names[COLUMNS_MAX]; int count; } Header;

static bool read_header(Loader *l, SdkTsv *t, Header *h) {
    h->count = sdk_tsv_row(t, &l->scratch, h->names, COLUMNS_MAX);
    if (h->count <= 0 || !h->names[0].len || h->names[0].ptr[0] != '#')
        return sdk_build_fail(l->b, "%s: no header line", t->path);
    h->names[0].ptr++;
    h->names[0].len--;
    return true;
}

static int column(const Header *h, const char *name) {
    for (int i = 0; i < h->count; i++)
        if (sv_eq_cstr(h->names[i], name)) return i;
    return -1;
}

static bool read_rows(Loader *l, SdkTsv *t) {
    static const char *const names[] = { "path", "kind", "static", "usr", "declaration", "mangled",
                                         "origin", "conformances", "generics", "module", "available", "inherits", "mode6" };
    enum { PATH, KIND, STATIC, USR, DECL, MANGLED, ORIGIN, CONFORMANCES, GENERICS, MODULE, AVAILABLE, INHERITS, MODE6, COUNT };
    Header h;
    int at[COUNT];
    if (!read_header(l, t, &h)) return false;
    for (int i = 0; i < COUNT; i++)
        if ((at[i] = column(&h, names[i])) < 0)
            return sdk_build_fail(l->b, "%s: no column '%s'", t->path, names[i]);
    StrView f[COLUMNS_MAX];
    for (int n; (n = sdk_tsv_row(t, &l->b->arena, f, COLUMNS_MAX)) != 0;) {
        if (n != h.count) return sdk_build_fail(l->b, "%s:%u: %d fields, not %d", t->path, t->line, n, h.count);
        StrView o = f[at[ORIGIN]];
        bool clang = sv_eq_cstr(o, "clang"), import = sv_eq_cstr(o, "import");
        if (!clang && !import && !sv_eq_cstr(o, "swift"))
            return sdk_build_fail(l->b, "%s:%u: unknown origin", t->path, t->line);
        l->rows = grow(l->rows, &l->row_cap, l->row_count + 1, sizeof(*l->rows));
        l->rows[l->row_count++] = (Row){
            .path = f[at[PATH]], .kind = f[at[KIND]], .usr = f[at[USR]], .decl = f[at[DECL]],
            .mangled = f[at[MANGLED]], .conformances = f[at[CONFORMANCES]], .generics = f[at[GENERICS]],
            .module = f[at[MODULE]], .available = f[at[AVAILABLE]], .inherits = f[at[INHERITS]],
            .mode6 = f[at[MODE6]],
            .is_static = sv_eq_cstr(f[at[STATIC]], "1"),
            .origin = clang ? ROW_CLANG : import ? ROW_IMPORT : ROW_SWIFT };
        l->mixed = l->mixed || (!clang && !import);
    }
    for (uint32_t i = l->row_count; i-- > 0;) {          /* chains keep the order of the file */
        Row *r = &l->rows[i];
        StrView key = make_key(l, r->path, r->kind, r->is_static);
        uint32_t next;
        if (sdk_map_get(&l->row_index, key, &next)) r->next = next + 1;
        sdk_map_put(&l->row_index, key, i);
    }
    return true;
}

typedef enum { F_TEXT, F_U32, F_I64, F_DOUBLE, F_U8 } FieldType;
typedef struct Field { const char *name; FieldType type; size_t offset; } Field;

static const Field fact_fields[] = {
#define TEXT(n) { #n, F_TEXT, offsetof(SdkForeign, n) }
#define NUM(n) { #n, F_U32, offsetof(SdkForeign, n) }
    NUM(flags), TEXT(c_name), TEXT(selector), TEXT(setter), TEXT(encoding), TEXT(setter_encoding),
    TEXT(c_type), NUM(size), NUM(align), NUM(offset), NUM(bits),
    { "int_value", F_I64, offsetof(SdkForeign, int_value) },
    { "float_value", F_DOUBLE, offsetof(SdkForeign, float_value) }, TEXT(str_value),
    { "value_kind", F_U8, offsetof(SdkForeign, value_kind) }, NUM(error_param), NUM(handler_param),
    TEXT(c_body), TEXT(c_params),
#undef TEXT
#undef NUM
};
enum { FACT_FIELDS = sizeof(fact_fields) / sizeof(fact_fields[0]) };

static void empty_foreign(SdkForeign *f) {
    memset(f, 0, sizeof(*f));
    f->c_name = f->selector = f->setter = f->encoding = f->setter_encoding = f->c_type = f->str_value = "";
}

static bool set_field(Loader *l, SdkForeign *f, const Field *d, StrView v) {
    char *at = (char *)f + d->offset;
    if (d->type == F_TEXT) { *(const char **)(void *)at = keep(l, v); return true; }
    if (!v.len) return true;
    char num[64], *end = num;
    if (v.len >= sizeof(num)) return false;
    memcpy(num, v.ptr, v.len);
    num[v.len] = 0;
    if (d->type == F_DOUBLE) *(double *)(void *)at = strtod(num, &end);
    else if (d->type == F_I64) *(int64_t *)(void *)at =
        num[0] == '-' ? strtoll(num, &end, 10) : (int64_t)strtoull(num, &end, 10);
    else {
        unsigned long long x = strtoull(num, &end, 10);
        if (x > (d->type == F_U8 ? 255u : UINT32_MAX)) return false;
        if (d->type == F_U8) *(uint8_t *)(void *)at = (uint8_t)x;
        else *(uint32_t *)(void *)at = (uint32_t)x;
    }
    return *end == 0;
}

static bool read_facts(Loader *l, SdkTsv *t) {
    Header h;
    int at[FACT_FIELDS], kind, usr, noescape;
    if (!read_header(l, t, &h)) return false;
    if ((usr = column(&h, "usr")) < 0 || (kind = column(&h, "kind")) < 0)
        return sdk_build_fail(l->b, "%s: no column 'usr' or 'kind'", t->path);
    for (int i = 0; i < FACT_FIELDS; i++)
        if ((at[i] = column(&h, fact_fields[i].name)) < 0)
            return sdk_build_fail(l->b, "%s: no column '%s'", t->path, fact_fields[i].name);
    noescape = column(&h, "noescape_params");
    StrView f[COLUMNS_MAX];
    for (int n; (n = sdk_tsv_row(t, &l->b->arena, f, COLUMNS_MAX)) != 0;) {
        if (n != h.count) return sdk_build_fail(l->b, "%s:%u: %d fields, not %d", t->path, t->line, n, h.count);
        l->facts = grow(l->facts, &l->fact_cap, l->fact_count + 1, sizeof(*l->facts));
        FactRow *r = &l->facts[l->fact_count];
        r->used = false;
        r->usr = f[usr];
        r->noescape_params = noescape >= 0 ? f[noescape] : sv_empty();
        empty_foreign(&r->f);
        uint32_t k = 0;
        for (uint32_t i = 0; i < f[kind].len; i++) k = k * 10 + (uint32_t)(f[kind].ptr[i] - '0');
        if (k < SDK_FOREIGN_OBJC_CLASS || k > SDK_FOREIGN_CF_CLASS || f[kind].len > 3)
            return sdk_build_fail(l->b, "%s:%u: unknown kind", t->path, t->line);
        r->f.kind = (SdkForeignKind)k;
        for (int i = 0; i < FACT_FIELDS; i++)
            if (!set_field(l, &r->f, &fact_fields[i], f[at[i]]))
                return sdk_build_fail(l->b, "%s:%u: bad %s", t->path, t->line, fact_fields[i].name);
        StrView name = sv_from_cstr(r->f.c_name);
        if (name.len) sdk_map_put(&l->fact_names, name, sdk_map_get(&l->fact_names, name, NULL) ? UINT32_MAX : l->fact_count);
        sdk_map_put(&l->fact_index, f[usr], l->fact_count++);
    }
    return true;
}

static char *file_path(Loader *l, const char *suffix) {
    const char *name = l->b->modules[l->module].info.name;
    size_t n = strlen(l->b->dir) + strlen(name) + strlen(suffix) + 2;
    char *s = arena_alloc(&l->b->arena, n, 1);
    snprintf(s, n, "%s/%s%s", l->b->dir, name, suffix);
    return s;
}

static bool read_table(Loader *l, const char *suffix, bool required, bool (*read)(Loader *, SdkTsv *)) {
    SdkTsv t;
    const char *path = file_path(l, suffix);
    if (!sdk_tsv_open(&t, path)) {
        if (required) return sdk_build_fail(l->b, "%s: cannot read", path);
        sdk_build_report(l->b, l->module, "module", suffix, "no such file");
        return true;
    }
    /* Fields without escapes point into the mapping, which goes away: read from a copy. */
    char *copy = arena_copy_bytes(&l->b->arena, t.text, t.size);
    SdkTsv c = t;
    c.text = copy;
    bool ok = read(l, &c);
    sdk_tsv_close(&t);
    return ok;
}

/* ---- Comparing declarations ----
 * The interface writes `Module.Type` and attributes, the table does not. Both are reduced to
 * the words that tell two overloads apart. */

static bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == '$' || (unsigned char)c >= 0x80;
}

static uint32_t skip_string(StrView s, uint32_t i) {
    for (i++; i < s.len && s.ptr[i] != '"'; i++)
        if (s.ptr[i] == '\\') i++;
    return i < s.len ? i + 1 : s.len;
}

static uint32_t skip_parens(StrView s, uint32_t i) {
    int depth = 0;
    while (i < s.len) {
        char c = s.ptr[i];
        if (c == '"') { i = skip_string(s, i); continue; }
        i++;
        if (c == '(') depth++;
        else if (c == ')' && --depth == 0) break;
    }
    return i;
}

static uint32_t skip_attribute(StrView s, uint32_t i) {
    for (i++; i < s.len && (is_word(s.ptr[i]) || s.ptr[i] == '.'); i++) continue;
    return i < s.len && s.ptr[i] == '(' ? skip_parens(s, i) : i;
}

static uint32_t skip_comment(StrView s, uint32_t i) {
    bool block = s.ptr[i + 1] == '*';
    for (i += 2; i < s.len; i++) {
        if (!block && s.ptr[i] == '\n') return i;
        if (block && s.ptr[i] == '*' && i + 1 < s.len && s.ptr[i + 1] == '/') return i + 2;
    }
    return s.len;
}

static bool is_dropped_word(StrView w) {
    static const char *const words[] = { "public", "open", "internal", "private", "fileprivate", "nonisolated",
        "dynamic", "final", "override", "optional", "required", "weak", "unowned", "any", "mutating" };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
        if (sv_eq_cstr(w, words[i])) return true;
    return false;
}

static uint32_t word_end(StrView s, uint32_t i) {
    while (i < s.len && is_word(s.ptr[i])) i++;
    return i;
}

/* `A.B.C` gives `C`, but `A.B.Type` gives `B.Type`. */
static uint32_t add_name(Buf *out, StrView s, uint32_t i) {
    StrView before = sv_empty(), w;
    bool quoted;
    for (;;) {
        quoted = s.ptr[i] == '`';
        uint32_t start = i + quoted, end = word_end(s, start);
        w = sv_make(s.ptr + start, end - start);
        i = end + (quoted && end < s.len);
        if (i + 1 >= s.len || s.ptr[i] != '.' || !(is_word(s.ptr[i + 1]) || s.ptr[i + 1] == '`')) break;
        before = w;
        i++;
    }
    if (is_dropped_word(w)) return i < s.len && s.ptr[i] == '(' ? skip_parens(s, i) : i;
    if (out->len && is_word(out->data[out->len - 1])) buf_add(out, " ", 1);
    if (before.len && !quoted && (sv_eq_cstr(w, "Type") || sv_eq_cstr(w, "Protocol"))) {
        buf_sv(out, before);
        buf_add(out, ".", 1);
    }
    buf_sv(out, w);
    return i;
}

static void reduce(Buf *out, StrView s) {
    out->len = 0;
    buf_add(out, "", 0);
    for (uint32_t i = 0; i < s.len;) {
        char c = s.ptr[i];
        if (c == '{') return;
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') i++;
        else if (c == '/' && i + 1 < s.len && (s.ptr[i + 1] == '*' || s.ptr[i + 1] == '/')) i = skip_comment(s, i);
        else if (c == '@') i = skip_attribute(s, i);
        else if (is_word(c) || (c == '`' && i + 1 < s.len && is_word(s.ptr[i + 1]))) i = add_name(out, s, i);
        else { buf_add(out, &c, 1); i++; }
    }
}

static bool same_text(Loader *l, const Row *r) {
    reduce(&l->row_sig, r->decl);
    return l->row_sig.len == l->text_sig.len && !memcmp(l->row_sig.data, l->text_sig.data, l->row_sig.len);
}

static bool is_type_word(const char *kind) {
    return !strcmp(kind, "class") || !strcmp(kind, "struct") || !strcmp(kind, "enum") || !strcmp(kind, "protocol");
}

/* The row of a declaration with this path. One of several is chosen by its text, and a row that
 * is not taken yet goes before one that is. */
static Row *find_row(Loader *l, StrView path, const char *kind, bool is_static, bool in_extension, StrView text,
                     bool *differs) {
    uint32_t at;
    *differs = false;
    if (!sdk_map_get(&l->row_index, make_key(l, path, sv_from_cstr(kind), is_static), &at)) return NULL;
    Row *first = &l->rows[at], *same = NULL;
    if (!strcmp(kind, "case") || is_type_word(kind)) return first;   /* written in another way there */
    reduce(&l->text_sig, text);
    int best = -1;
    for (uint32_t i = at + 1; i; i = l->rows[i - 1].next) {
        Row *r = &l->rows[i - 1];
        if (!same_text(l, r)) continue;
        /* Members of the Swift part stand in extensions, and so does a C function that a header names into a type. The init
         * that takes the fields of a struct can have the same text; it stands in the struct. */
        bool outside = r->origin == ROW_SWIFT || sv_starts_with_cstr(r->usr, "c:@F@");
        int score = (outside == in_extension) * 2 + !r->uses;
        if (score > best) { best = score; same = r; }
    }
    if (same) return same;
    *differs = true;
    return first->next || first->uses ? NULL : first;
}

/* ---- Names ---- */

static const char *kind_word(AstDeclKind k) {
    switch (k) {
        case DECL_STRUCT: return "struct";
        case DECL_CLASS: case DECL_ACTOR: return "class";
        case DECL_ENUM: return "enum";
        case DECL_PROTOCOL: return "protocol";
        case DECL_ENUM_CASE: return "case";
        case DECL_FUNC: return "func";
        case DECL_INIT: return "init";
        case DECL_DEINIT: return "deinit";
        case DECL_SUBSCRIPT: return "subscript";
        case DECL_VAR: case DECL_LET: return "var";
        case DECL_TYPEALIAS: return "typealias";
        case DECL_ASSOCIATEDTYPE: return "associatedtype";
        case DECL_EXTENSION: return "extension";
        default: return NULL;
    }
}

static bool is_type(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL;
}

static bool is_function(AstDeclKind k) { return k == DECL_FUNC || k == DECL_INIT || k == DECL_SUBSCRIPT; }

static StrView decl_name(const AstDecl *d, uint32_t element) {
    if (d->kind == DECL_ENUM_CASE) return d->as.enum_case.elems[element].name.name;
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        const AstPattern *p = d->as.var_decl.bindings[element].pattern;
        while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
        return p && p->kind == PAT_IDENT ? p->as.ident.name : sv_empty();
    }
    if (d->kind == DECL_INIT) return sv_from_cstr("init");
    if (d->kind == DECL_DEINIT) return sv_from_cstr("deinit");
    if (d->kind == DECL_SUBSCRIPT) return sv_from_cstr("subscript");
    if (d->kind == DECL_FUNC) return d->as.func_decl.name.name;
    if (d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE) return d->as.alias_decl.name.name;
    return is_type(d->kind) ? d->as.type_decl.name.name : sv_empty();
}

static StrView param_label(const AstDecl *d, const AstParam *p) {
    /* One word names both the label and the parameter, but a subscript has no label then. */
    if (!p->label.len || (d->kind == DECL_SUBSCRIPT && p->label.ptr == p->name.name.ptr)) return sv_from_cstr("_");
    return p->label;
}

static StrView full_name(Loader *l, const AstDecl *d, StrView name) {
    if (!is_function(d->kind)) return name;
    size_t n = (size_t)name.len + 2;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++)
        n += (size_t)param_label(d, &d->as.func_decl.params[i]).len + 1;
    char *s = arena_alloc(&l->b->arena, n + 1, 1), *p = s;
    memcpy(p, name.ptr, name.len);
    p += name.len;
    *p++ = '(';
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        StrView label = param_label(d, &d->as.func_decl.params[i]);
        memcpy(p, label.ptr, label.len);
        p += label.len;
        *p++ = ':';
    }
    *p++ = ')';
    *p = 0;
    return sv_make(s, (uint32_t)(p - s));
}

static StrView join_path(Loader *l, StrView outer, StrView name) {
    if (!outer.len) return name;
    char *s = arena_alloc(&l->scratch, (size_t)outer.len + name.len + 1, 1);
    memcpy(s, outer.ptr, outer.len);
    s[outer.len] = '.';
    memcpy(s + outer.len + 1, name.ptr, name.len);
    return sv_make(s, outer.len + name.len + 1);
}

/* The path of a type that is written `Module.A.B`: "A.B". */
static StrView type_path(Loader *l, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return sv_empty();
    const AstType *base = t->as.named.base;
    if (!base) return t->as.named.name.name;
    if (base->kind != TYPE_NAMED) return sv_empty();
    if (!base->as.named.base && sdk_build_find_module(l->b, base->as.named.name.name)) return t->as.named.name.name;
    return join_path(l, type_path(l, base), t->as.named.name.name);
}

static StrView last_name(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t && t->kind == TYPE_NAMED ? t->as.named.name.name : sv_empty();
}

/* ---- The Swift part of the module ---- */

static StrView conformance_key(Loader *l, StrView path, StrView protocol) {
    return make_key(l, path, protocol, true);
}

static void note_overlay_extension(Loader *l, const AstDecl *d, StrView path) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++)
        sdk_map_put(&l->overlay, conformance_key(l, path, last_name(d->as.type_decl.inherits[i])), 1);
}

/* Only declarations of this module are visited. */
static void index_swift_decl(Loader *l, SdkDeclId id, StrView outer) {
    const SdkBuildDecl *d = &l->b->decls[id];
    const char *kind = d->ast ? kind_word(d->kind) : NULL;
    if (!kind || d->from_clang_text) return;
    bool extension = d->kind == DECL_EXTENSION;
    StrView path = extension ? type_path(l, d->ast->as.type_decl.ext_type) :
                   join_path(l, outer, sv_from_cstr(d->full_name));
    if (extension) note_overlay_extension(l, d->ast, path);
    else sdk_map_put(&l->overlay, make_key(l, path, sv_from_cstr(kind), false), id);
    for (uint32_t i = 0; i < d->member_count; i++) index_swift_decl(l, d->members[i], path);
}

static void index_overlay(Loader *l) {
    const SdkBuildModule *m = &l->b->modules[l->module];
    for (uint32_t i = 0; i < m->decl_count; i++) index_swift_decl(l, m->decls[i], sv_empty());
}

static bool in_overlay(const Loader *l, StrView key) { return l->mixed && sdk_map_get(&l->overlay, key, NULL); }

/* An extension without members only states conformances: is it one of the Swift part? */
static bool overlay_extension(Loader *l, const AstDecl *d, StrView path) {
    if (!l->mixed) return false;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++)
        if (!in_overlay(l, conformance_key(l, path, last_name(d->as.type_decl.inherits[i])))) return false;
    return true;
}

/* ---- Availability ---- */

enum { NEVER_DEPRECATED = 1000 };                /* 100000 stands for "some day" */

static uint32_t read_version(StrView s) {
    uint32_t part[3] = { 0, 0, 0 }, n = 0;
    for (uint32_t i = 0; i < s.len && n < 3; i++) {
        if (s.ptr[i] == '.' || s.ptr[i] == '_') n++;
        else if (s.ptr[i] < '0' || s.ptr[i] > '9') break;
        else if (part[n] < 1000000) part[n] = part[n] * 10 + (uint32_t)(s.ptr[i] - '0');
    }
    if (part[0] >= NEVER_DEPRECATED || part[1] > 255 || part[2] > 255) return UINT32_MAX;
    return part[0] << 16 | part[1] << 8 | part[2];
}

static StrView trim(StrView s) {
    while (s.len && (s.ptr[0] == ' ' || s.ptr[0] == '\n' || s.ptr[0] == '\t')) { s.ptr++; s.len--; }
    while (s.len && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\t')) s.len--;
    return s;
}

/* The next part up to a comma outside of a string. */
static bool next_part(StrView *rest, StrView *part) {
    if (!rest->len) return false;
    bool quoted = false;
    uint32_t i = 0;
    for (; i < rest->len; i++) {
        char c = rest->ptr[i];
        if (quoted && c == '\\') i++;
        else if (c == '"') quoted = !quoted;
        else if (c == ',' && !quoted) break;
    }
    if (i > rest->len) i = rest->len;
    *part = trim(sv_make(rest->ptr, i));
    uint32_t used = i < rest->len ? i + 1 : i;
    rest->ptr += used;
    rest->len -= used;
    return true;
}

static bool after(StrView s, const char *word, StrView *rest) {
    size_t n = strlen(word);
    if (!sv_starts_with_cstr(s, word)) return false;
    *rest = trim(sv_make(s.ptr + n, s.len - (uint32_t)n));
    return true;
}

typedef struct Availability { uint32_t introduced, deprecated; bool unavailable, is_deprecated; } Availability;

static void read_available(const Loader *l, StrView args, Availability *a) {
    if (args.len >= 2 && args.ptr[0] == '(') args = sv_make(args.ptr + 1, args.len - 2);
    const char *platform = sdk_target_platform(l->b->target);
    StrView part, v, rest = args;
    if (!next_part(&rest, &part)) return;
    bool all = sv_eq_cstr(part, "*"), ours = sv_eq_cstr(part, platform);
    if (!all && !ours) {                                 /* `iOS 9.0, tvOS 9.0, *` */
        rest = args;
        while (next_part(&rest, &part))
            if (after(part, platform, &v) && part.ptr[strlen(platform)] == ' ') a->introduced = read_version(v);
        return;
    }
    while (next_part(&rest, &part)) {
        if (sv_eq_cstr(part, "unavailable")) a->unavailable = true;
        else if (sv_eq_cstr(part, "deprecated")) a->is_deprecated = true;
        else if (after(part, "introduced:", &v)) a->introduced = read_version(v);
        else if (after(part, "obsoleted:", &v)) a->unavailable = a->unavailable || read_version(v) <= l->target_version;
        else if (after(part, "deprecated:", &v)) {
            uint32_t at = read_version(v);
            a->deprecated = at == UINT32_MAX ? 0 : at;
            a->is_deprecated = at <= l->target_version;
        }
    }
}

static void set_availability(Loader *l, SdkBuildDecl *d, const Outer *o, const Row *row) {
    Availability a = { o->introduced, 0, o->unavailable, false };
    const AstAttrList *attrs = &d->ast->attrs;
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (!sv_eq_cstr(attrs->items[i].name, "@available")) continue;
        StrView args = attrs->items[i].raw_args;
        /* A platform by itself in the printed interface can still have
         * a deprecation or an introduction version in the matched row. */
        if (row && row->available.len && args.len > 2 &&
            sv_eq_cstr(trim(sv_make(args.ptr + 1, args.len - 2)), sdk_target_platform(l->b->target)))
            args = row->available;
        read_available(l, args, &a);
    }
    d->introduced = a.introduced > o->introduced ? a.introduced : o->introduced;
    d->deprecated = a.deprecated ? a.deprecated : o->deprecated;
    if (a.unavailable) d->flags |= SDK_DECL_UNAVAILABLE;
    if (a.is_deprecated || (o->deprecated && o->deprecated <= l->target_version)) d->flags |= SDK_DECL_DEPRECATED;
}

/* ---- Actors ---- */

static bool has_main_actor(const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++) {
        StrView n = attrs->items[i].name;
        if (n.len >= 9 && !memcmp(n.ptr + n.len - 9, "MainActor", 9) &&
            (n.ptr[n.len - 10] == '@' || n.ptr[n.len - 10] == '.' || n.ptr[n.len - 10] == ':')) return true;
    }
    return false;
}

static bool is_action(const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++) if (sv_eq_cstr(attrs->items[i].name, "@IBAction")) return true;
    return false;
}

/* An action method is on the main actor whatever its class is. */
static bool on_main_actor(const AstDecl *d, const Outer *o) {
    if (has_main_actor(&d->attrs)) return true;
    if ((d->mods & MOD_NONISOLATED) || is_type(d->kind)) return false;
    if (d->kind == DECL_FUNC && is_action(&d->attrs)) return true;
    return o->main_actor && d->kind != DECL_TYPEALIAS && d->kind != DECL_ENUM_CASE;
}

/* ---- What the header says ---- */

static bool states(const AstDecl *d, const char *protocol) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++)
        if (sv_eq_cstr(last_name(d->as.type_decl.inherits[i]), protocol)) return true;
    return false;
}

static bool has_part(StrView usr, const char *part) {
    size_t n = strlen(part);
    for (uint32_t i = 0; i + n <= usr.len; i++)
        if (!memcmp(usr.ptr + i, part, n)) return true;
    return false;
}

/* The kind that the Clang identity and the Swift declaration show; 0 for what importing adds. */
static SdkForeignKind foreign_kind(const AstDecl *d, StrView usr) {
    if (d->kind == DECL_STRUCT && states(d, "OptionSet")) return SDK_FOREIGN_OPTION_SET;
    if (d->kind == DECL_STRUCT && states(d, "CustomNSError")) return SDK_FOREIGN_ERROR_ENUM;
    if (!sv_starts_with_cstr(usr, "c:")) return (SdkForeignKind)0;
    if (d->kind == DECL_TYPEALIAS) return SDK_FOREIGN_TYPEDEF;
    if (sv_starts_with_cstr(usr, "c:objc")) {
        if (has_part(usr, "(im)") || has_part(usr, "(cm)")) return SDK_FOREIGN_OBJC_METHOD;
        if (has_part(usr, "(py)") || has_part(usr, "(cpy)")) return SDK_FOREIGN_OBJC_PROPERTY;
        return d->kind == DECL_PROTOCOL ? SDK_FOREIGN_OBJC_PROTOCOL : SDK_FOREIGN_OBJC_CLASS;
    }
    if (has_part(usr, "@macro@")) return SDK_FOREIGN_CONSTANT;
    if (has_part(usr, "@F@")) return SDK_FOREIGN_FUNCTION;
    if (d->kind == DECL_CLASS) return SDK_FOREIGN_CF_CLASS;
    if (d->kind == DECL_ENUM) return SDK_FOREIGN_ENUM;
    if (d->kind == DECL_ENUM_CASE) return SDK_FOREIGN_ENUM_CASE;
    if (has_part(usr, "@FI@")) return SDK_FOREIGN_FIELD;
    bool in_enum = has_part(usr, "@E@") || has_part(usr, "@EA@") || has_part(usr, "@Ea@");
    if (d->kind == DECL_STRUCT) {
        if (has_part(usr, "@T@") && states(d, "RawRepresentable")) return SDK_FOREIGN_NEWTYPE;
        if (in_enum) return SDK_FOREIGN_ENUM;
        return has_part(usr, "@U@") || has_part(usr, "@UA@") ? SDK_FOREIGN_UNION : SDK_FOREIGN_STRUCT;
    }
    return in_enum ? SDK_FOREIGN_ENUM_CASE : SDK_FOREIGN_GLOBAL;
}

static bool literal_value(const AstExpr *e, int64_t *out) {
    bool negative = e && e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-");
    if (negative) e = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
    if (!e || e->kind != EXPR_INT) return false;
    StrView s = e->as.lit;
    if (s.len && s.ptr[0] == '-') { negative = true; s.ptr++; s.len--; }
    uint64_t v = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
        v = v * 10 + (uint64_t)(s.ptr[i] - '0');
    }
    *out = (int64_t)(negative ? 0 - v : v);
    return s.len > 0;
}

/* One header declaration can give two in Swift: the flags that tell them apart come from the
 * Swift side. */
static uint32_t swift_side_flags(const AstDecl *d, StrView usr, const Outer *o, const SdkBuild *b) {
    uint32_t flags = 0;
    bool method = has_part(usr, "(im)") || has_part(usr, "(cm)");
    if (method && (d->mods & MOD_ASYNC)) flags |= SDK_FOREIGN_ASYNC_OF_HANDLER;
    if (method && (d->mods & (MOD_THROWS | MOD_ASYNC)) == MOD_THROWS) flags |= SDK_FOREIGN_ERROR_PARAM;
    if (d->kind == DECL_INIT && has_part(usr, "(cm)")) flags |= SDK_FOREIGN_FACTORY;
    if (d->kind == DECL_INIT && has_part(usr, "(im)") && !(d->mods & MOD_CONVENIENCE) && o->id &&
        (b->decls[o->id].kind == DECL_CLASS || b->decls[o->id].kind == DECL_EXTENSION)) flags |= SDK_FOREIGN_DESIGNATED;
    if (d->mods & MOD_OPTIONAL) flags |= SDK_FOREIGN_OPTIONAL_REQ;
    return flags;
}

/* ---- Fields of unnamed members ----
 * C sees `m00` of an unnamed struct in `union M` as "c:@U@M@m00", the facts have the field itself,
 * "c:@U@M@Sa@FI@m00", with its offset in the unnamed struct. */

static bool is_record(const SdkForeign *f) {
    return f->kind == SDK_FOREIGN_STRUCT || f->kind == SDK_FOREIGN_UNION;
}

static bool is_inside(StrView usr, StrView outer) {
    return usr.len > outer.len && usr.ptr[outer.len] == '@' && !memcmp(usr.ptr, outer.ptr, outer.len);
}

/* Where the unnamed record `inner` is in `outer`. False when it is not there or can be at two places. */
static bool offset_in(const Loader *l, uint32_t outer, uint32_t inner, uint32_t *offset) {
    const SdkForeign *r = &l->facts[inner].f;
    bool found = false;
    for (uint32_t i = outer + 1; i < l->fact_count && is_inside(l->facts[i].usr, l->facts[outer].usr); i++) {
        StrView rest = l->facts[i].usr;
        const SdkForeign *f = &l->facts[i].f;
        rest.ptr += l->facts[outer].usr.len;
        rest.len -= l->facts[outer].usr.len;
        if (!sv_starts_with_cstr(rest, "@FI@#") || f->size != r->size || strcmp(f->encoding, r->encoding) ||
            strcmp(f->c_type, r->c_type)) continue;
        if (found && *offset != f->offset) return false;
        *offset = f->offset;
        found = true;
    }
    return found;
}

/* Adds the offsets of the unnamed records from `outer` down to the field. */
static bool offset_from(const Loader *l, uint32_t outer, uint32_t field, uint32_t *sum) {
    *sum = 0;
    for (uint32_t i = outer + 1; i < field; i++) {
        uint32_t offset;
        if (!is_record(&l->facts[i].f) || !is_inside(l->facts[field].usr, l->facts[i].usr)) continue;
        if (!offset_in(l, outer, i, &offset)) return false;
        *sum += offset;
        outer = i;
    }
    return true;
}

static bool indirect_field(Loader *l, StrView usr, SdkForeign *out) {
    uint32_t cut = usr.len, outer, sum;
    while (cut && usr.ptr[cut - 1] != '@') cut--;
    if (cut < 2 || !sdk_map_get(&l->fact_index, sv_make(usr.ptr, cut - 1), &outer)) return false;
    const StrView record = l->facts[outer].usr, name = sv_make(usr.ptr + cut, usr.len - cut);
    for (uint32_t i = outer + 1; i < l->fact_count && is_inside(l->facts[i].usr, record); i++) {
        const SdkForeign *f = &l->facts[i].f;
        if (f->kind != SDK_FOREIGN_FIELD || !sv_eq_cstr(name, f->c_name) || !offset_from(l, outer, i, &sum)) continue;
        *out = *f;
        out->offset += f->flags & SDK_FOREIGN_BITFIELD ? sum * 8 : sum;
        l->facts[i].used = true;
        return true;
    }
    return false;
}

/* The importer makes constants of the module from an error enum without a name, and the tools show them under a Swift
 * identity, "s:So19NSURLErrorCancelledSivp". The header has them under the C name in it. */
static bool made_constant(Loader *l, const AstDecl *d, StrView usr, SdkForeign *out) {
    uint32_t i = 4, n = 0, at;
    if (d->kind != DECL_VAR || !sv_starts_with_cstr(usr, "s:So")) return false;
    while (i < usr.len && usr.ptr[i] >= '0' && usr.ptr[i] <= '9' && n < usr.len) n = n * 10 + (uint32_t)(usr.ptr[i++] - '0');
    if (!n || n > usr.len - i || !sv_eq(sv_make(usr.ptr + i + n, usr.len - i - n), sv_from_cstr("Sivp"))) return false;
    if (!sdk_map_get(&l->fact_names, sv_make(usr.ptr + i, n), &at) || at == UINT32_MAX) return false;
    if (l->facts[at].f.kind != SDK_FOREIGN_CONSTANT || l->facts[at].f.value_kind != 1) return false;
    *out = l->facts[at].f;
    l->facts[at].used = true;
    return true;
}

static bool noescape_has(StrView list, uint32_t target) {
    for (uint32_t i = 0; i < list.len;) {
        uint32_t v = 0, start = i;
        while (i < list.len && list.ptr[i] >= '0' && list.ptr[i] <= '9') {
            v = v * 10u + (uint32_t)(list.ptr[i++] - '0');
        }
        if (i > start && v == target) return true;
        if (i < list.len && list.ptr[i] == ',') i++;
        else if (i == start) i++;
    }
    return false;
}

static bool is_optional_param_type(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return true;
    return t->kind == TYPE_NAMED && t->as.named.generic_arg_count == 1 &&
           sv_eq_cstr(t->as.named.name.name, "Optional");
}

static void add_implicit_self_capture(Loader *l, AstParam *p) {
    for (uint32_t i = 0; i < p->attrs.count; i++)
        if (sv_eq_cstr(p->attrs.items[i].name, "@_implicitSelfCapture")) return;
    uint32_t n = p->attrs.count;
    AstAttr *items = ARENA_ALLOC_N(&l->b->arena, AstAttr, n + 1);
    if (n) memcpy(items, p->attrs.items, n * sizeof(*items));
    items[n] = (AstAttr){ .name = sv_from_cstr("@_implicitSelfCapture") };
    p->attrs.items = items;
    p->attrs.count = n + 1;
}

static uint32_t selector_colons(const char *sel) {
    uint32_t n = 0;
    for (const char *p = sel; p && *p; p++) n += *p == ':';
    return n;
}

/* Swift drops `noescape` on optional/unspecified block parameters in synthesized interfaces;
 * restore `@_implicitSelfCapture` from the header facts without changing the image format. */
static void apply_noescape(Loader *l, AstDecl *ast, const SdkForeign *f, StrView noescape_params) {
    if (!noescape_params.len || (ast->kind != DECL_FUNC && ast->kind != DECL_INIT)) return;
    const uint32_t self_at = (f->kind == SDK_FOREIGN_FUNCTION && (f->flags & SDK_FOREIGN_SELF_PARAM)) ? f->offset : UINT32_MAX;
    const uint32_t error_at = (f->flags & SDK_FOREIGN_ERROR_PARAM) ? f->error_param : UINT32_MAX;
    const uint32_t handler_at = (f->flags & SDK_FOREIGN_ASYNC_OF_HANDLER) ? f->handler_param : UINT32_MAX;
    if ((f->flags & SDK_FOREIGN_ERROR_PARAM) && error_at == UINT32_MAX) return;
    if ((f->flags & SDK_FOREIGN_ASYNC_OF_HANDLER) && handler_at == UINT32_MAX) return;
    const uint32_t skipped = (uint32_t)(self_at != UINT32_MAX) +
                             (uint32_t)(error_at != UINT32_MAX && error_at != self_at) +
                             (uint32_t)(handler_at != UINT32_MAX && handler_at != self_at && handler_at != error_at);
    const uint32_t param_count = ast->as.func_decl.param_count;
    if (f->kind == SDK_FOREIGN_OBJC_METHOD) {
        if (!f->selector || !*f->selector || selector_colons(f->selector) != param_count + skipped) return;
    } else if (f->kind != SDK_FOREIGN_FUNCTION) return;
    for (uint32_t c_idx = 0, i = 0; i < param_count; c_idx++) {
        if (c_idx == self_at || c_idx == error_at || c_idx == handler_at) continue;
        if (noescape_has(noescape_params, c_idx) && is_optional_param_type(ast->as.func_decl.params[i].type))
            add_implicit_self_capture(l, &ast->as.func_decl.params[i]);
        i++;
    }
}

static void set_foreign(Loader *l, SdkDeclId id, const Outer *o, StrView usr) {
    SdkBuildDecl *d = &l->b->decls[id];
    SdkForeign *f = ARENA_ALLOC(&l->b->arena, SdkForeign);
    const uint32_t swift_side = SDK_FOREIGN_ASYNC_OF_HANDLER | SDK_FOREIGN_ERROR_PARAM | SDK_FOREIGN_FACTORY |
                                SDK_FOREIGN_DESIGNATED | SDK_FOREIGN_OPTIONAL_REQ | SDK_FOREIGN_HIDES;
    uint32_t at;
    StrView noescape = sv_empty();
    empty_foreign(f);
    if (usr.len && sdk_map_get(&l->fact_index, usr, &at)) {
        *f = l->facts[at].f;
        noescape = l->facts[at].noescape_params;
        l->facts[at].used = true;
    } else if (made_constant(l, d->ast, usr, f)) {
        /* it has its value */
    } else if (l->fact_count && sv_starts_with_cstr(usr, "c:") && !indirect_field(l, usr, f)) {
        l->no_facts++;
        sdk_build_report(l->b, l->module, "no facts", d->full_name, keep(l, usr));
    }
    SdkForeignKind kind = foreign_kind(d->ast, usr);
    /* The header can describe an opaque reference as a plain pointer typedef.
     * The imported declaration distinguishes a reference class from an alias. */
    if (!f->kind || kind == SDK_FOREIGN_TYPEDEF || kind == SDK_FOREIGN_ERROR_ENUM ||
        (kind == SDK_FOREIGN_CF_CLASS && f->kind == SDK_FOREIGN_TYPEDEF)) f->kind = kind;
    const uint32_t shown = swift_side_flags(d->ast, usr, o, l->b);
    /* Swift shows a parameter as `async` or `throws`, and the header did not tell which one: a reader must not take the first. */
    if ((shown & ~f->flags) & SDK_FOREIGN_ASYNC_OF_HANDLER) {
        f->handler_param = UINT32_MAX;
        sdk_build_report(l->b, l->module, "no handler", d->full_name, keep(l, usr));
    }
    if ((shown & ~f->flags) & SDK_FOREIGN_ERROR_PARAM) {
        f->error_param = UINT32_MAX;
        sdk_build_report(l->b, l->module, "no error place", d->full_name, keep(l, usr));
    }
    f->flags = (f->flags & ~swift_side) | shown;
    apply_noescape(l, d->ast, f, noescape);
    int64_t v;
    if (d->kind == DECL_ENUM_CASE && literal_value(d->ast->as.enum_case.elems[d->element].raw_value, &v)) {
        if (f->value_kind == 1 && f->int_value != v)
            sdk_build_report(l->b, l->module, "value", keep(l, usr), "header and interface disagree");
        f->value_kind = 1;
        f->int_value = v;
    }
    d->foreign = f;
}

/* ---- Generic parameters ---- */

/* `superclass T Base` in the row of a declaration: which kind of bound the one on `subject` is. */
static bool bound_kind(StrView generics, StrView subject, SdkRequirementKind *out) {
    static const struct { const char *word; SdkRequirementKind kind; } words[] = {
        { "superclass ", SDK_REQ_SUPERCLASS }, { "conformance ", SDK_REQ_CONFORMS } };
    for (uint32_t i = 0; i < generics.len;) {
        const char *end = memchr(generics.ptr + i, ';', generics.len - i);
        StrView entry = sv_make(generics.ptr + i, end ? (uint32_t)(end - generics.ptr) - i : generics.len - i), rest;
        for (int k = 0; k < 2; k++)
            if (after(entry, words[k].word, &rest) && rest.len > subject.len && rest.ptr[subject.len] == ' ' &&
                !memcmp(rest.ptr, subject.ptr, subject.len)) { *out = words[k].kind; return true; }
        i += entry.len + 1;
    }
    return false;
}

static bool set_requirement(SdkRequirement *q, const AstGenericReq *r, StrView generics) {
    q->subject = r->lhs;
    q->other = r->rhs;
    if (r->kind == REQ_SAME_TYPE) { q->kind = SDK_REQ_SAME_TYPE; return true; }
    if (sv_eq_cstr(last_name(r->rhs), "AnyObject")) {
        q->kind = SDK_REQ_CLASS_BOUND;
        q->other = NULL;
        return true;
    }
    return bound_kind(generics, last_name(r->lhs), &q->kind);
}

static SdkBuildGenerics *make_generics(Loader *l, const AstDecl *d, const Outer *o, StrView row) {
    const bool type = is_type(d->kind);
    const AstGenericClause *own = type ? &d->as.type_decl.generics : &d->as.func_decl.generics;
    const AstWhereClause *where = type ? &d->as.type_decl.where_clause : &d->as.func_decl.where_clause;
    const SdkBuildGenerics *from = o->generics;
    uint32_t before = from ? from->param_count : 0, reqs = from ? from->requirement_count : 0;
    SdkBuildGenerics *g = ARENA_ALLOC(&l->b->arena, SdkBuildGenerics);
    g->params = ARENA_ALLOC_N(&l->b->arena, SdkGenericParam, before + own->param_count);
    g->requirements = ARENA_ALLOC_N(&l->b->arena, SdkRequirement, reqs + where->req_count);
    if (before) memcpy(g->params, from->params, before * sizeof(*g->params));
    if (reqs) memcpy(g->requirements, from->requirements, reqs * sizeof(*g->requirements));
    uint16_t depth = before ? (uint16_t)(from->params[before - 1].depth + 1) : 0;
    for (uint32_t i = 0; i < own->param_count; i++) {
        const AstGenericParam *p = &own->params[i];
        if (p->constraint) return NULL;                  /* the interface writes a where clause */
        g->params[before + i] = (SdkGenericParam){ keep(l, p->name.name), depth, (uint16_t)i, p->is_pack };
    }
    for (uint32_t i = 0; i < where->req_count; i++)
        if (!set_requirement(&g->requirements[reqs + i], &where->reqs[i], row)) return NULL;
    g->param_count = before + own->param_count;
    g->requirement_count = reqs + where->req_count;
    return g;
}

/* The row says whether a declaration is generic, itself or by what contains it. */
static void set_generics(Loader *l, SdkDeclId id, const Row *r, const Outer *o) {
    SdkBuildDecl *d = &l->b->decls[id];
    bool own = (d->flags & SDK_DECL_GENERIC) && (is_type(d->kind) || is_function(d->kind));
    bool generic = own || (r ? r->generics.len > 0 : o->generics != NULL);
    if (!generic) return;
    d->generics = own ? make_generics(l, d->ast, o, r ? r->generics : sv_empty()) : o->generics;
    if (d->generics) return;
    d->flags |= SDK_DECL_GENERICS_UNKNOWN;
    sdk_build_report(l->b, l->module, "generics", d->full_name, "parameters or bounds of the containing type are not known");
}

/* ---- Declarations ---- */

/* The parser keeps where a declaration starts. The interface has each on one line, after the
 * attributes, which can have lines of their own. */
static StrView source_text(const Loader *l, const AstDecl *d) {
    StrView all = l->text;
    if (d->loc.offset >= all.len) return sv_empty();
    StrView s = sv_make(all.ptr + d->loc.offset, all.len - d->loc.offset);
    uint32_t i = 0;
    int depth = 0;
    for (;;) {
        while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\n')) i++;
        if (i >= s.len || s.ptr[i] != '@') break;
        i = skip_attribute(s, i);
    }
    for (; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') depth--;
        else if (depth <= 0 && (c == '\n' || c == '{')) break;
    }
    return sv_make(s.ptr, i);
}

/* The text of a type in a parameter list or an inheritance clause. */
static StrView type_text(StrView all, const AstType *t) {
    uint32_t i = t->loc.offset;
    int depth = 0;
    for (; i < all.len; i++) {
        char c = all.ptr[i];
        if (c == '(' || c == '[' || c == '<') depth++;
        else if (depth && (c == ')' || c == ']' || (c == '>' && all.ptr[i - 1] != '-'))) depth--;
        else if (!depth && (c == ',' || c == ')' || c == '{' || c == '\n')) break;
    }
    return trim(sv_make(all.ptr + t->loc.offset, i - t->loc.offset));
}

static uint32_t decl_flags(const AstDecl *d, const Outer *o) {
    uint32_t f = SDK_DECL_FROM_CLANG;
    if (d->mods & (MOD_STATIC | MOD_CLASS)) f |= SDK_DECL_STATIC;
    if (o->in_protocol) f |= SDK_DECL_PROTOCOL_MEMBER;
    if (o->in_extension) f |= SDK_DECL_EXTENSION_MEMBER;
    if (o->constrained) f |= SDK_DECL_CONSTRAINED;
    if (on_main_actor(d, o)) f |= SDK_DECL_MAIN_ACTOR;
    if (d->kind == DECL_STRUCT || d->kind == DECL_ENUM) f |= SDK_DECL_FIXED_LAYOUT;
    bool generic = false;
    if (is_type(d->kind)) generic = d->as.type_decl.generics.param_count || d->as.type_decl.where_clause.req_count;
    else if (is_function(d->kind)) generic = d->as.func_decl.generics.param_count || d->as.func_decl.where_clause.req_count;
    else if (d->kind == DECL_TYPEALIAS) generic = d->as.alias_decl.generics.param_count != 0;
    return generic ? f | SDK_DECL_GENERIC : f;
}

static SdkDeclId add_decl(Loader *l, AstDecl *ast, uint32_t element, const Outer *o, StrView name, StrView full, const Row *row) {
    SdkDeclId id = sdk_build_add_decl(l->b);
    SdkBuildDecl *d = &l->b->decls[id];
    d->ast = ast;
    d->element = element;
    d->kind = ast->kind;
    d->name = keep(l, name);
    d->full_name = full.ptr == name.ptr ? d->name : keep(l, full);
    d->module = l->module;
    d->parent = o->id;
    d->mods = ast->mods;
    d->flags = decl_flags(ast, o);
    d->src_start = d->src_end = l->text_base + ast->loc.offset;
    d->from_clang_text = true;
    set_availability(l, d, o, row);
    if (o->id) sdk_build_add_member(l->b, o->id, id);
    else {
        SdkBuildModule *m = &l->b->modules[l->module];
        sdk_build_push(&m->decls, &m->decl_count, &m->decl_cap, id);
    }
    return id;
}

/* "s:So6statfsVABycfc" is the mangled entity that importing made; a type has its own column. */
static const char *mangled_name(Loader *l, const Row *r) {
    if (r->mangled.len) return keep(l, r->mangled);
    if (!sv_starts_with_cstr(r->usr, "s:")) return NULL;
    char *s = arena_alloc(&l->b->arena, (size_t)r->usr.len + 1, 1);
    s[0] = '$';
    s[1] = 's';
    memcpy(s + 2, r->usr.ptr + 2, r->usr.len - 2);
    s[r->usr.len] = 0;
    return s;
}

/* The table has the protocols that hold, with those of a superclass, and the superclass itself. */
static const char *conformance_list(Loader *l, StrView usrs) {
    static const char word[] = "explicit:";
    uint32_t words = usrs.len != 0;
    for (uint32_t i = 0; i < usrs.len; i++) words += usrs.ptr[i] == ' ';
    char *s = arena_alloc(&l->b->arena, usrs.len + (size_t)words * sizeof(word) + 1, 1), *p = s;
    for (uint32_t i = 0; i < usrs.len;) {
        uint32_t end = i;
        while (end < usrs.len && usrs.ptr[end] != ' ') end++;
        StrView usr = sv_make(usrs.ptr + i, end - i);
        i = end + 1;
        if (sv_starts_with_cstr(usr, "c:") && !sv_starts_with_cstr(usr, "c:objc(pl)")) continue;
        if (p != s) *p++ = ' ';
        memcpy(p, word, sizeof(word) - 1);
        memcpy(p + sizeof(word) - 1, usr.ptr, usr.len);
        p += sizeof(word) - 1 + usr.len;
    }
    *p = 0;
    return s;
}

/* The graph leaves out a few C declarations, such as aliases of vector types: by name then. */
static StrView usr_by_name(Loader *l, StrView name) {
    uint32_t at;
    if (!sdk_map_get(&l->fact_names, name, &at) || at == UINT32_MAX) return sv_empty();
    return l->facts[at].usr;
}

static StrView usr_of(Loader *l, const Row *r, StrView name, const Outer *o) {
    return r ? r->usr : o->path.len ? sv_empty() : usr_by_name(l, name);
}

/* "__open(withLocalEndpoint:)"; `?`: there is another name, and it is not known. */
static void set_mode_name(Loader *l, SdkBuildDecl *d, StrView name) {
    d->flags |= SDK_DECL_MODE_NAME;
    if (sv_eq_cstr(name, "?")) return;
    d->full_name_6 = keep(l, name);
    d->name_6 = keep(l, sv_make(name.ptr, (uint32_t)strcspn(d->full_name_6, "(")));
}

/* "CoreLocation.__CLCondition" as a tree. */
static AstType *type_of_path(Loader *l, StrView path, SrcLoc loc) {
    AstType *t = NULL;
    for (uint32_t i = 0, end; i < path.len; i = end + 1) {
        for (end = i; end < path.len && path.ptr[end] != '.'; end++) continue;
        AstType *outer = t;
        t = ARENA_ALLOC(&l->b->arena, AstType);
        *t = (AstType){ .kind = TYPE_NAMED, .loc = loc };
        t->as.named.base = outer;
        t->as.named.name = (AstIdent){ .name = sv_from_cstr(keep(l, sv_make(path.ptr + i, end - i))), .loc = loc };
    }
    return t;
}

/* The interface does not say that a class has a superclass with a name such as `__CLCondition`. The row does, and
 * has the superclass first. */
static void add_hidden_superclass(Loader *l, SdkBuildDecl *d, const Row *r) {
    AstDecl *ast = d->ast;
    const uint32_t n = ast->as.type_decl.inherit_count;
    const StrView name = sv_make(r->inherits.ptr, (uint32_t)strcspn(keep(l, r->inherits), " "));
    uint32_t dot = name.len;
    while (dot && name.ptr[dot - 1] != '.') dot--;
    const StrView last = sv_make(name.ptr + dot, name.len - dot);
    if (!sv_starts_with_cstr(r->conformances, "c:objc(cs)") || !sv_starts_with_cstr(last, "__")) return;
    if (n && sv_eq(last_name(ast->as.type_decl.inherits[0]), last)) return;
    AstType **list = ARENA_ALLOC_N(&l->b->arena, AstType *, n + 1);
    list[0] = type_of_path(l, name, ast->loc);
    if (n) memcpy(list + 1, ast->as.type_decl.inherits, n * sizeof(*list));
    ast->as.type_decl.inherits = list;
    ast->as.type_decl.inherit_count = n + 1;
}

static void set_identity(Loader *l, SdkDeclId id, Row *r, StrView usr, const Outer *o) {
    SdkBuildDecl *d = &l->b->decls[id];
    if (r) {
        r->uses++;
        r->decl_id = id;
        d->usr = keep(l, r->usr);
        d->mangled = mangled_name(l, r);
        if (r->mode6.len) set_mode_name(l, d, r->mode6);
    } else if (usr.len) d->usr = keep(l, usr);
    l->joined += usr.len > 0;
    if (r && is_type(d->kind)) d->conformances = conformance_list(l, r->conformances);
    if (r && d->kind == DECL_CLASS) add_hidden_superclass(l, d, r);
    set_generics(l, id, r, o);
    set_foreign(l, id, o, usr);
}

static void report_unjoined(Loader *l, StrView path, bool differs) {
    l->no_row++;
    sdk_build_report(l->b, l->module, "no usr", keep(l, path),
                     differs ? "no row of this name has this declaration" : "not in the symbol graph");
}

static bool load_members(Loader *l, AstDecl *ast, const Outer *in);
static bool needs_members(const Loader *l, SdkDeclId id);
static void queue_implicit(Loader *l, SdkDeclId id, const Outer *o);

static Outer inside(const Loader *l, SdkDeclId id, StrView path, const Outer *o) {
    const SdkBuildDecl *d = &l->b->decls[id];
    bool extension = d->kind == DECL_EXTENSION;
    return (Outer){ .id = id, .path = path, .introduced = d->introduced, .deprecated = d->deprecated,
        .unavailable = (d->flags & SDK_DECL_UNAVAILABLE) != 0,
        .main_actor = (d->flags & SDK_DECL_MAIN_ACTOR) != 0,
        .in_protocol = d->kind == DECL_PROTOCOL, .in_extension = extension, .generics = d->generics,
        .constrained = extension ? d->ast->as.type_decl.where_clause.req_count > 0 : !is_type(d->kind) && o->constrained };
}

/* The graph leaves out some members of Swift types, such as `==`. */
static bool in_swift_type(Loader *l, StrView type) {
    static const char *const kinds[] = { "struct", "enum", "class", "protocol" };
    uint32_t at;
    for (int i = 0; i < 4 && type.len; i++)
        if (sdk_map_get(&l->row_index, make_key(l, type, sv_from_cstr(kinds[i]), false), &at))
            return l->rows[at].origin == ROW_SWIFT;
    return false;
}

/* The table has the name, but not with this text. When all of its rows are of the Swift part, so is
 * this one. C has one declaration of a name: another text is one that the Swift part adds. */
static bool only_swift_has(Loader *l, StrView path, const char *kind, bool is_static, bool top) {
    uint32_t at, n = 0;
    if (!l->mixed || !sdk_map_get(&l->row_index, make_key(l, path, sv_from_cstr(kind), is_static), &at)) return false;
    for (uint32_t i = at + 1; i; i = l->rows[i - 1].next) n += l->rows[i - 1].origin != ROW_SWIFT;
    return n == 0 || (n == 1 && top);
}

/* Two enumerators can have one Swift name: the value tells them apart. */
static Row *case_by_value(Loader *l, Row *first, const AstExpr *value) {
    int64_t v;
    uint32_t at;
    if (!literal_value(value, &v)) return first;
    for (Row *r = first;; r = &l->rows[r->next - 1]) {
        if (sdk_map_get(&l->fact_index, r->usr, &at) && l->facts[at].f.value_kind == 1 && l->facts[at].f.int_value == v)
            return r;
        if (!r->next) return first;
    }
}

/* A second form of a C function, with buffers for pointers, that a macro makes. No table has it. */
static bool is_wrapper(const Loader *l, const AstDecl *d) {
    static const char note[] = "auto-generated wrapper for safer interop";
    const size_t n = sizeof(note) - 1;
    uint32_t i = d->loc.offset;
    while (i && (l->text.ptr[i - 1] == ' ' || l->text.ptr[i - 1] == '\n')) i--;
    return i >= n && !memcmp(l->text.ptr + i - n, note, n);
}

/* One declaration that is not an extension. Nothing is added for one of the Swift part. */
/* ---- Types that two modules have ----
 *
 * Headers of two modules can declare the same C type or class. It is one type for Swift, so there
 * is one declaration, in the module that is loaded first. The other one gets an alias to it, which
 * makes its name visible there, and of its members only those that the first does not have. */

static void add_owner(Loader *l, SdkModuleId module) {
    SdkBuild *b = l->b;
    for (uint32_t i = 0; i < l->owner_count; i++) if (l->owners[i] == module) return;
    sdk_build_push(&l->owners, &l->owner_count, &l->owner_cap, module);
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].module == module && b->decls[i].from_clang_text && b->decls[i].usr)
            sdk_map_put(&l->elsewhere, sv_from_cstr(b->decls[i].usr), i);
}

static void take_shared_members(Loader *l, StrView type) {
    for (uint32_t i = 0; i < l->row_count; i++) {
        Row *r = &l->rows[i];
        if (r->path.len <= type.len || r->path.ptr[type.len] != '.' || memcmp(r->path.ptr, type.ptr, type.len)) continue;
        if (sdk_map_get(&l->elsewhere, r->usr, NULL)) r->uses++;
    }
}

static const char *type_path_of(Loader *l, SdkDeclId id) {
    const SdkBuildDecl *d = &l->b->decls[id];
    StrView module = sv_from_cstr(l->b->modules[d->module].info.name);
    return keep(l, join_path(l, module, sv_from_cstr(d->name)));
}

static void add_alias(Loader *l, const AstDecl *type, StrView path, Row *r, SdkDeclId to) {
    AstDecl *alias = ARENA_ALLOC(&l->b->arena, AstDecl);
    *alias = (AstDecl){ .kind = DECL_TYPEALIAS, .loc = type->loc, .mods = MOD_PUBLIC };
    alias->as.alias_decl.name = (AstIdent){ .name = sv_from_cstr(keep(l, path)), .loc = type->loc };
    alias->as.alias_decl.aliased_type = type_of_path(l, sv_from_cstr(type_path_of(l, to)), type->loc);
    const Outer top = { 0 };
    add_decl(l, alias, 0, &top, path, path, r);
    add_owner(l, l->b->decls[to].module);
    if (r) r->uses++;
    take_shared_members(l, path);
    sdk_map_put(&l->types, path, to);
    l->shared++;
}

static bool load_element(Loader *l, AstDecl *ast, uint32_t element, const Outer *o) {
    const char *kind = kind_word(ast->kind);
    StrView name = decl_name(ast, element);
    if (!name.len) return sdk_build_fail(l->b, "%s: a declaration without a name at line %u",
                                         l->b->modules[l->module].info.name, ast->loc.line - 1);
    StrView full = full_name(l, ast, name), path = join_path(l, o->path, full);
    bool differs, is_static = (ast->mods & (MOD_STATIC | MOD_CLASS)) != 0;
    l->read++;
    if (is_wrapper(l, ast)) {
        l->wrappers++;
        sdk_build_report(l->b, l->module, "left out", keep(l, path), "a wrapper that a macro makes");
        return true;
    }
    Row *r = find_row(l, path, kind, is_static, o->in_extension, source_text(l, ast), &differs);
    if (r && r->next && ast->kind == DECL_ENUM_CASE) r = case_by_value(l, r, ast->as.enum_case.elems[element].raw_value);
    if (r ? r->origin == ROW_SWIFT : in_overlay(l, make_key(l, path, sv_from_cstr(kind), false)) || in_swift_type(l, o->path)) {
        l->from_overlay++;
        if (r) r->uses++;
        return true;
    }
    if (r && r->uses && !differs && (is_type(ast->kind) || l->b->decls[r->decl_id].parent == o->id)) {
        l->repeated++;                                   /* a header that two submodules include */
        return true;
    }
    if (!r && ((ast->kind == DECL_FUNC && !is_word(name.ptr[0]) && name.ptr[0] != '`') ||   /* an operator: never of a header */
               (differs && only_swift_has(l, path, kind, is_static, !o->path.len)))) {
        l->from_overlay++;
        return true;
    }
    if (r && differs) {
        l->text_differs++;
        sdk_build_report(l->b, l->module, "text differs", keep(l, path), "only row of this name");
    }
    StrView usr = usr_of(l, r, name, o);
    if (!usr.len) {                                      /* of the compiler itself, such as `__builtin_clz` */
        report_unjoined(l, path, differs);
        return true;
    }
    SdkDeclId other;
    if (o->path.len && sdk_map_get(&l->elsewhere, usr, NULL)) {
        if (r) r->uses++;
        return true;
    }
    if (!o->path.len && is_type(ast->kind) && sdk_map_get(&l->b->header_types, usr, &other)) {
        add_alias(l, ast, path, r, other);
        return true;
    }
    SdkDeclId id = add_decl(l, ast, element, o, name, full, r);
    l->b->decls[id].src_end += source_text(l, ast).len;
    set_identity(l, id, r, usr, o);
    if (!is_type(ast->kind)) return true;
    if (!o->path.len) sdk_map_put(&l->b->header_types, sv_from_cstr(l->b->decls[id].usr), id);
    sdk_map_put(&l->types, path, id);
    if (needs_members(l, id)) queue_implicit(l, id, o);
    Outer in = inside(l, id, path, o);
    return load_members(l, ast, &in);
}

static bool load_decl(Loader *l, AstDecl *ast, const Outer *o) {
    uint32_t n = ast->kind == DECL_ENUM_CASE ? ast->as.enum_case.elem_count :
                 ast->kind == DECL_VAR || ast->kind == DECL_LET ? ast->as.var_decl.binding_count : 1;
    for (uint32_t i = 0; i < n; i++)
        if (!load_element(l, ast, i, o)) return false;
    return true;
}

static bool load_members(Loader *l, AstDecl *ast, const Outer *in) {
    for (uint32_t i = 0; i < ast->as.type_decl.member_count; i++) {
        AstDecl *m = ast->as.type_decl.members[i];
        if (!kind_word(m->kind)) return sdk_build_fail(l->b, "%s: unexpected %s at line %u",
            l->b->modules[l->module].info.name, ast_decl_kind_name(m->kind), m->loc.line - 1);
        if (!load_decl(l, m, in)) return false;
    }
    return true;
}

/* An extension of which every member belongs to the Swift part belongs to it as well. */
static bool load_extension(Loader *l, AstDecl *ast) {
    static const Outer top;
    StrView path = type_path(l, ast->as.type_decl.ext_type);
    if (!path.len) return sdk_build_fail(l->b, "%s: extension of an unknown type at line %u",
                                         l->b->modules[l->module].info.name, ast->loc.line - 1);
    l->read++;
    if (!ast->as.type_decl.member_count && overlay_extension(l, ast, path)) {
        l->from_overlay++;
        return true;
    }
    SdkDeclId id = add_decl(l, ast, 0, &top, sv_empty(), sv_empty(), NULL);
    uint32_t type;
    if (sdk_map_get(&l->types, path, &type)) {
        const uint32_t shared = SDK_DECL_MAIN_ACTOR | SDK_DECL_GENERICS_UNKNOWN;
        l->b->decls[id].flags |= l->b->decls[type].flags & shared;
        l->b->decls[id].generics = l->b->decls[type].generics;
    }
    Outer in = inside(l, id, path, &top);
    if (!load_members(l, ast, &in)) return false;
    if (!ast->as.type_decl.member_count || l->b->decls[id].member_count) return true;
    if (id != l->b->decl_count - 1) return sdk_build_fail(l->b, "extension of %.*s lost its members", (int)path.len, path.ptr);
    l->b->decl_count--;                                  /* nothing of it was kept */
    l->b->modules[l->module].decl_count--;
    l->from_overlay++;
    return true;
}

static void add_import(Loader *l, const AstDecl *d) {
    StrView path = d->as.import_decl.path;
    const char *dot = memchr(path.ptr, '.', path.len);
    SdkModuleId id = sdk_build_find_module(l->b, dot ? sv_make(path.ptr, (uint32_t)(dot - path.ptr)) : path);
    SdkBuildModule *m = &l->b->modules[l->module];
    if (!id || id == l->module) return;
    for (uint32_t i = 0; i < m->import_count; i++)
        if (m->imports[i] == id) return;
    sdk_build_push(&m->imports, &m->import_count, &m->import_cap, id);
}

/* ---- Members that the text does not show ---- */

static const AstType *raw_type(const Loader *l, SdkDeclId id) {
    const SdkBuildDecl *d = &l->b->decls[id];
    const AstType *unlabeled = NULL;                     /* `init(_ rawValue: UInt32)` of a plain C enum */
    if (d->kind == DECL_ENUM) return d->ast->as.type_decl.inherit_count ? d->ast->as.type_decl.inherits[0] : NULL;
    for (uint32_t i = 0; i < d->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = d->ast->as.type_decl.members[i];
        if (m->kind != DECL_INIT || m->as.func_decl.param_count != 1) continue;
        const AstParam *p = &m->as.func_decl.params[0];
        if (sv_eq_cstr(p->label, "rawValue")) return p->type;
        if (sv_eq_cstr(p->name.name, "rawValue")) unlabeled = p->type;
    }
    return states(d->ast, "RawRepresentable") ? unlabeled : NULL;
}

static bool needs_members(const Loader *l, SdkDeclId id) {
    const AstDecl *d = l->b->decls[id].ast;
    if (d->kind == DECL_STRUCT) return raw_type(l, id) || states(d, "CustomNSError");
    return d->kind == DECL_ENUM && raw_type(l, id) != NULL;
}

static void queue_implicit(Loader *l, SdkDeclId id, const Outer *o) {
    l->implicit = grow(l->implicit, &l->implicit_cap, l->implicit_count + 1, sizeof(*l->implicit));
    l->implicit[l->implicit_count++] = (Implicit){ .type = id, .outer = *o, .text = l->text };
}

static void write_member(Buf *t, const char *a, StrView type, const char *b) {
    buf_str(t, a);
    buf_sv(t, type);
    buf_str(t, b);
}

static void write_type_name(Loader *l, SdkDeclId id, const Outer *o) {
    Buf *t = &l->implicit_text;
    SdkDeclId top = o->id;
    if (!o->path.len) buf_str(t, l->b->modules[l->module].info.name);
    else {
        /* An extension writes its type with the module that owns it. */
        while (top && l->b->decls[top].kind != DECL_EXTENSION && l->b->decls[top].parent) top = l->b->decls[top].parent;
        const AstDecl *d = l->b->decls[top].ast;
        const AstType *e = d->kind == DECL_EXTENSION ? d->as.type_decl.ext_type : NULL;
        while (e && e->kind == TYPE_NAMED && e->as.named.base) e = e->as.named.base;
        if (e && e->kind == TYPE_NAMED) buf_sv(t, e->as.named.name.name);
        else buf_str(t, l->b->modules[l->module].info.name);
        buf_str(t, ".");
        buf_sv(t, o->path);
    }
    buf_str(t, ".");
    buf_str(t, l->b->decls[id].name);
}

static void write_implicit(Loader *l, Implicit *im) {
    Buf *t = &l->implicit_text;
    const AstDecl *d = l->b->decls[im->type].ast;
    const AstType *raw = raw_type(l, im->type);
    buf_str(t, "struct T {\n");
    if (raw) {
        StrView s = type_text(im->text, raw);
        write_member(t, d->kind == DECL_ENUM ? "public init?(rawValue: " : "public init(rawValue: ", s, ")\n");
        write_member(t, d->kind == DECL_ENUM ? "public var rawValue: " : "public let rawValue: ", s,
                     d->kind == DECL_ENUM ? " { get }\n" : "\n");
        write_member(t, "public typealias RawValue = ", s, "\n");
    }
    if (states(d, "CustomNSError")) buf_str(t, "public let _nsError: Foundation.NSError\n");
    if (states(d, "OptionSet")) {
        static const char *const names[] = { "Element", "ArrayLiteralElement" };
        for (int i = 0; i < 2; i++) {
            buf_str(t, "public typealias ");
            buf_str(t, names[i]);
            buf_str(t, " = ");
            write_type_name(l, im->type, &im->outer);
            buf_str(t, "\n");
        }
    }
    buf_str(t, "}\n");
}

static bool has_member(const Loader *l, SdkDeclId type, StrView full) {
    const SdkBuildDecl *d = &l->b->decls[type];
    for (uint32_t i = 0; i < d->member_count; i++)
        if (sv_eq_cstr(full, l->b->decls[d->members[i]].full_name)) return true;
    return false;
}

static void add_implicit(Loader *l, const Implicit *im, AstDecl *m) {
    StrView type_name = sv_from_cstr(l->b->decls[im->type].name);
    StrView path = join_path(l, im->outer.path, type_name);
    StrView name = decl_name(m, 0), full = full_name(l, m, name);
    if (has_member(l, im->type, full)) return;
    Outer in = inside(l, im->type, path, &im->outer);
    bool differs;
    Row *r = find_row(l, join_path(l, path, full), kind_word(m->kind), false, false, sv_empty(), &differs);
    SdkDeclId id = add_decl(l, m, 0, &in, name, full, r);
    SdkBuildDecl *d = &l->b->decls[id];
    d->src_start = d->src_end = l->b->decls[im->type].src_start;
    StrView usr = usr_of(l, r, name, &in);
    set_identity(l, id, r, usr, &in);
    if (!usr.len && m->kind != DECL_TYPEALIAS) report_unjoined(l, join_path(l, path, full), false);
    l->added++;
}

static bool load_implicit(Loader *l) {
    if (!l->implicit_count) return true;
    buf_str(&l->implicit_text, interface_header);
    for (uint32_t i = 0; i < l->implicit_count; i++) write_implicit(l, &l->implicit[i]);
    const char *text = arena_copy_bytes(&l->b->arena, l->implicit_text.data, l->implicit_text.len);
    ParseResult res;
    SourceFile *sf = parse_source_file(&l->b->arena, text, l->implicit_text.len, &res);
    if (!sf || !res.ok || sf->decl_count != l->implicit_count)
        return sdk_build_fail(l->b, "%s: members that importing adds: line %u: %s",
            l->b->modules[l->module].info.name, res.first_error.loc.line, res.first_error.msg ? res.first_error.msg : "?");
    for (uint32_t i = 0; i < sf->decl_count; i++)
        for (uint32_t k = 0; k < sf->decls[i]->as.type_decl.member_count; k++)
            add_implicit(l, &l->implicit[i], sf->decls[i]->as.type_decl.members[k]);
    return true;
}

/* ---- Rows without a declaration ----
 * They are written as Swift, a type with its members inside, and loaded like the interface. The
 * names in them have no module. */

/* `A.B.f(_:)` gives `A.B`. */
static StrView parent_path(StrView path) {
    const char *paren = memchr(path.ptr, '(', path.len);
    uint32_t i = paren ? (uint32_t)(paren - path.ptr) : path.len;
    while (i > 0 && path.ptr[i - 1] != '.') i--;
    return i ? sv_make(path.ptr, i - 1) : sv_empty();
}

static bool is_type_row(const Row *r) {
    return sv_eq_cstr(r->kind, "class") || sv_eq_cstr(r->kind, "struct") || sv_eq_cstr(r->kind, "enum") ||
           sv_eq_cstr(r->kind, "protocol");
}

/* Members without declaration text are left to load_implicit. */
static void collect_missing(Loader *l) {
    SdkMap types = { 0 };
    for (uint32_t i = 0; i < l->row_count; i++) {
        const Row *r = &l->rows[i];
        if (r->uses || r->origin == ROW_SWIFT || !r->decl.len) continue;
        l->missing = grow(l->missing, &l->missing_cap, l->missing_count + 1, sizeof(*l->missing));
        l->missing[l->missing_count++] = (Missing){ .row = i };
        if (is_type_row(r)) sdk_map_put(&types, r->path, l->missing_count);
    }
    for (uint32_t i = 0; i < l->missing_count; i++) {
        uint32_t at;
        StrView outer = parent_path(l->rows[l->missing[i].row].path);
        if (!outer.len || !sdk_map_get(&types, outer, &at)) continue;
        Missing *m = &l->missing[at - 1];
        if (m->last) l->missing[m->last - 1].next = i + 1;
        else m->first = i + 1;
        m->last = i + 1;
        l->missing[i].inside = true;
    }
    sdk_map_free(&types);
}

/* Members of an Objective-C class are open, except for initializers and static ones. */
static bool is_open(const Row *r, StrView rest) {
    return sv_starts_with_cstr(r->usr, "c:objc(cs)") && !sv_eq_cstr(r->kind, "init") &&
           !sv_starts_with_cstr(rest, "static ");
}

/* An enum starts with its raw type, which the row of its initializer has. */
static bool write_raw_type(Loader *l, const Row *r) {
    StrView path = join_path(l, r->path, sv_from_cstr("init(rawValue:)")), type;
    uint32_t at;
    if (!sv_eq_cstr(r->kind, "enum") ||
        !sdk_map_get(&l->row_index, make_key(l, path, sv_from_cstr("init"), false), &at)) return false;
    if (!after(l->rows[at].decl, "init?(rawValue:", &type) || !type.len) return false;
    write_member(&l->row_text, ": ", sv_make(type.ptr, type.len - 1), "");
    return true;
}

static void write_inherits(Loader *l, const Row *r) {
    static const char *const implied[] = { "Swift.Copyable", "Swift.Escapable", "Swift.SendableMetatype",
                                           "Swift.BitwiseCopyable" };
    bool any = write_raw_type(l, r);
    for (uint32_t i = 0, end; i < r->inherits.len; i = end + 1) {
        for (end = i; end < r->inherits.len && r->inherits.ptr[end] != ' '; end++) continue;
        StrView name = sv_make(r->inherits.ptr + i, end - i);
        size_t k = 0;
        while (k < sizeof(implied) / sizeof(implied[0]) && !sv_eq_cstr(name, implied[k])) k++;
        if (k < sizeof(implied) / sizeof(implied[0])) continue;
        write_member(&l->row_text, any ? ", " : ": ", name, "");
        any = true;
    }
}

static uint32_t find_where(StrView s) {
    for (uint32_t i = 0; i + 7 <= s.len; i++)
        if (!memcmp(s.ptr + i, " where ", 7)) return i;
    return s.len;
}

/* The importer makes a variable of C a constant if its type is const, or `NSString *`. The text of a declaration that the tools do
 * not show does not say it. */
static bool can_be_written(const Loader *l, const Row *r) {
    uint32_t at;
    if (!sdk_map_get(&l->fact_index, r->usr, &at) || l->facts[at].f.kind != SDK_FOREIGN_GLOBAL) return false;
    const char *type = l->facts[at].f.c_type, *star = strrchr(type, '*'), *own = star ? star : type;
    return *type && !strchr(type, '(') && strncmp(type, "NSString *", 10) != 0 && !strstr(own, "const");
}

static void write_row(Loader *l, uint32_t index, bool plain) {
    const Row *r = &l->rows[l->missing[index].row];
    Buf *t = &l->row_text;
    if (r->available.len) write_member(t, "@available(", r->available, ")\n");
    uint32_t i = 0;
    while (i < r->decl.len && (r->decl.ptr[i] == '@' || r->decl.ptr[i] == ' '))
        i = r->decl.ptr[i] == '@' ? skip_attribute(r->decl, i) : i + 1;
    StrView rest = sv_make(r->decl.ptr + i, r->decl.len - i);
    buf_add(t, r->decl.ptr, i);
    if (!plain && !sv_eq_cstr(r->kind, "case")) buf_str(t, is_open(r, rest) ? "open " : "public ");
    if (!is_type_row(r)) {
        static const char only_get[] = " { get }";
        const uint32_t n = sizeof only_get - 1;
        if (rest.len > n && !memcmp(rest.ptr + rest.len - n, only_get, n) && can_be_written(l, r)) rest.len -= n;
        buf_sv(t, rest);
        buf_str(t, "\n");
        return;
    }
    uint32_t where = find_where(rest);
    buf_add(t, rest.ptr, where);
    if (!memchr(rest.ptr, ':', where)) write_inherits(l, r);
    buf_add(t, rest.ptr + where, rest.len - where);
    buf_str(t, " {\n");
    for (uint32_t m = l->missing[index].first; m; m = l->missing[m - 1].next)
        write_row(l, m - 1, sv_eq_cstr(r->kind, "protocol"));
    buf_str(t, "}\n");
}

static void add_piece(Loader *l, SdkDeclId type, StrView path) {
    l->pieces = grow(l->pieces, &l->piece_cap, l->piece_count + 1, sizeof(*l->pieces));
    l->pieces[l->piece_count++] = (Piece){ type, path };
}

/* Members of a type go into something of its kind: the rules for members depend on it. */
static bool open_piece(Loader *l, const Row *r, StrView outer) {
    Buf *t = &l->row_text;
    uint32_t type = SDK_NONE;
    bool known = sdk_map_get(&l->types, outer, &type);
    AstDeclKind kind = known ? l->b->decls[type].kind : DECL_EXTENSION;
    add_piece(l, type, outer);
    if (known) {
        buf_str(t, kind == DECL_PROTOCOL ? "protocol T {\n" : kind == DECL_ENUM ? "enum T {\n" : "extension T {\n");
        return kind == DECL_PROTOCOL;
    }
    write_member(t, "extension ", r->module, ".");
    write_member(t, "", outer, " {\n");
    return false;
}

static void write_missing(Loader *l) {
    StrView open = sv_empty(), module = sv_empty();
    bool plain = false;
    buf_str(&l->row_text, interface_header);
    for (uint32_t i = 0; i < l->missing_count; i++) {
        if (l->missing[i].inside) continue;
        const Row *r = &l->rows[l->missing[i].row];
        StrView outer = parent_path(r->path);
        bool same = open.len && sv_eq(open, outer) && sv_eq(module, r->module);
        if (open.len && !same) buf_str(&l->row_text, "}\n");
        if (!same) plain = outer.len && open_piece(l, r, outer);
        if (!outer.len) add_piece(l, SDK_NONE, outer);
        open = outer;
        module = r->module;
        write_row(l, i, plain);
    }
    if (open.len) buf_str(&l->row_text, "}\n");
}

static bool load_piece(Loader *l, const Piece *p, AstDecl *d) {
    static const Outer top;
    if (!p->type) return d->kind == DECL_EXTENSION ? load_extension(l, d) : load_decl(l, d, &top);
    Outer in = inside(l, p->type, p->path, &top);
    return load_members(l, d, &in);
}

static StrView line_of(StrView s, uint32_t line) {
    uint32_t i = 0;
    for (; line > 1 && i < s.len; i++) line -= s.ptr[i] == '\n';
    uint32_t end = i;
    while (end < s.len && s.ptr[end] != '\n') end++;
    return sv_make(s.ptr + i, end - i);
}

static bool load_missing(Loader *l) {
    SdkBuildModule *m = &l->b->modules[l->module];
    collect_missing(l);
    if (!l->missing_count) return true;
    write_missing(l);
    l->written = l->missing_count;
    l->text_base = m->clang_text.len;
    if (l->row_text.len >= UINT32_MAX - m->clang_text.len)
        return sdk_build_fail(l->b, "%s: too much text", m->info.name);
    char *all = arena_alloc(&l->b->arena, (size_t)l->text_base + l->row_text.len + 1, 1);
    memcpy(all, m->clang_text.ptr, l->text_base);
    memcpy(all + l->text_base, l->row_text.data, (size_t)l->row_text.len + 1);
    m->clang_text = sv_make(all, l->text_base + l->row_text.len);
    l->text = sv_make(all + l->text_base, l->row_text.len);
    ParseResult res;
    SourceFile *sf = parse_source_file(&l->b->arena, l->text.ptr, l->text.len, &res);
    if (!sf || !res.ok || sf->decl_count != l->piece_count) {
        StrView line = line_of(l->text, res.first_error.loc.line);
        return sdk_build_fail(l->b, "%s: written from the table: %s: %.*s", m->info.name,
            res.first_error.msg ? res.first_error.msg : "?", line.len > 200 ? 200 : (int)line.len, line.ptr);
    }
    for (uint32_t i = 0; i < l->piece_count; i++)
        if (!load_piece(l, &l->pieces[i], sf->decls[i])) return false;
    return true;
}

/* ---- C-only helper functions referenced by inline C bodies ----
 * Availability: nonswift omits helpers such as MKMapPointMake from the printed interface, so they
 * remain unused in facts.tsv even when an emitted c_body calls them. Emit them with an empty Swift
 * name so SDK_SEC_H_C_NAME indexes them for cbody compilation while Swift lookups skip them. */

typedef struct UseEdge { uint32_t to, next; } UseEdge;

static bool drop_prefix_word(StrView *s, const char *word) {
    const size_t n = strlen(word);
    if (s->len <= n || memcmp(s->ptr, word, n) != 0 || s->ptr[n] != ' ') return false;
    *s = trim(sv_make(s->ptr + n + 1, s->len - (uint32_t)n - 1));
    return true;
}

static bool drop_suffix_word(StrView *s, const char *word) {
    const size_t n = strlen(word);
    if (s->len <= n || memcmp(s->ptr + s->len - n, word, n) != 0 || s->ptr[s->len - n - 1] != ' ') return false;
    *s = trim(sv_make(s->ptr, s->len - (uint32_t)n - 1));
    return true;
}

static bool c_type_to_swift(Loader *l, StrView t, Buf *out, uint32_t depth) {
    static const struct { const char *c, *swift; } builtins[] = {
        { "void", "Swift.Void" }, { "_Bool", "Swift.Bool" }, { "bool", "Swift.Bool" },
        { "char", "Swift.CChar" }, { "signed char", "Swift.CChar" }, { "unsigned char", "Swift.UInt8" },
        { "short", "Swift.Int16" }, { "unsigned short", "Swift.UInt16" },
        { "int", "Swift.Int32" }, { "unsigned int", "Swift.UInt32" }, { "unsigned", "Swift.UInt32" },
        { "long", "Swift.Int" }, { "unsigned long", "Swift.UInt" },
        { "long long", "Swift.Int64" }, { "unsigned long long", "Swift.UInt64" },
        { "float", "Swift.Float" }, { "double", "Swift.Double" },
        { "int8_t", "Swift.Int8" }, { "SInt8", "Swift.Int8" },
        { "uint8_t", "Swift.UInt8" }, { "UInt8", "Swift.UInt8" }, { "Byte", "Swift.UInt8" }, { "Boolean", "Swift.UInt8" },
        { "int16_t", "Swift.Int16" }, { "SInt16", "Swift.Int16" },
        { "uint16_t", "Swift.UInt16" }, { "UInt16", "Swift.UInt16" },
        { "int32_t", "Swift.Int32" }, { "SInt32", "Swift.Int32" },
        { "uint32_t", "Swift.UInt32" }, { "UInt32", "Swift.UInt32" },
        { "int64_t", "Swift.Int64" }, { "SInt64", "Swift.Int64" },
        { "uint64_t", "Swift.UInt64" }, { "UInt64", "Swift.UInt64" },
        { "size_t", "Swift.UInt" }, { "uintptr_t", "Swift.UInt" }, { "NSUInteger", "Swift.UInt" },
        { "ssize_t", "Swift.Int" }, { "ptrdiff_t", "Swift.Int" }, { "intptr_t", "Swift.Int" }, { "NSInteger", "Swift.Int" },
        { "Float32", "Swift.Float" }, { "Float64", "Swift.Double" },
        { "CGFloat", "CoreFoundation.CGFloat" }, { "BOOL", "Swift.Bool" },
    };
    static const char *const type_kinds[] = { "struct", "enum", "class", "typealias" };
    if (depth > 8) return false;
    t = trim(t);
    for (bool again = true; again && t.len; ) {
        again = drop_suffix_word(&t, "const") || drop_suffix_word(&t, "volatile") ||
                drop_suffix_word(&t, "restrict") || drop_suffix_word(&t, "__restrict") ||
                drop_suffix_word(&t, "_Nonnull") || drop_suffix_word(&t, "_Nullable") ||
                drop_suffix_word(&t, "_Null_unspecified");
    }
    if (!t.len) return false;
    if (t.ptr[t.len - 1] == '*') {
        StrView base = trim(sv_make(t.ptr, t.len - 1));
        bool is_const = false;
        for (bool again = true; again && base.len; ) {
            if (drop_prefix_word(&base, "const") || drop_suffix_word(&base, "const")) { is_const = true; again = true; }
            else again = drop_prefix_word(&base, "volatile") || drop_suffix_word(&base, "volatile");
        }
        if (sv_eq_cstr(base, "void")) {
            buf_str(out, is_const ? "Swift.UnsafeRawPointer?" : "Swift.UnsafeMutableRawPointer?");
            return true;
        }
        buf_str(out, is_const ? "Swift.UnsafePointer<" : "Swift.UnsafeMutablePointer<");
        if (!c_type_to_swift(l, base, out, depth + 1)) return false;
        buf_str(out, ">?");
        return true;
    }
    for (bool again = true; again && t.len; ) {
        again = drop_prefix_word(&t, "const") || drop_prefix_word(&t, "volatile") ||
                drop_prefix_word(&t, "restrict") || drop_prefix_word(&t, "__restrict") ||
                drop_prefix_word(&t, "struct") || drop_prefix_word(&t, "union") || drop_prefix_word(&t, "enum");
    }
    if (!t.len || memchr(t.ptr, '(', t.len) || memchr(t.ptr, '[', t.len) || memchr(t.ptr, '^', t.len)) return false;
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++)
        if (sv_eq_cstr(t, builtins[i].c)) { buf_str(out, builtins[i].swift); return true; }
    for (uint32_t i = 0; i < t.len; i++) if (!is_word(t.ptr[i])) return false;
    for (size_t k = 0; k < sizeof(type_kinds) / sizeof(type_kinds[0]); k++) {
        uint32_t at;
        if (!sdk_map_get(&l->row_index, make_key(l, t, sv_from_cstr(type_kinds[k]), false), &at)) continue;
        const Row *r = &l->rows[at];
        if (!r->uses) continue;
        buf_sv(out, r->module.len ? r->module : sv_from_cstr(l->b->modules[l->module].info.name));
        buf_add(out, ".", 1);
        buf_sv(out, t);
        return true;
    }
    return false;
}

static bool write_cbody_helper_decl(Loader *l, uint32_t idx, const SdkForeign *f, Buf *out) {
    StrView sig = trim(sv_from_cstr(f->c_type));
    const char *lp = sig.len ? memchr(sig.ptr, '(', sig.len) : NULL;
    if (!lp || sig.ptr[sig.len - 1] != ')') return false;
    StrView ret = trim(sv_make(sig.ptr, (uint32_t)(lp - sig.ptr)));
    StrView params = trim(sv_make(lp + 1, (uint32_t)(sig.ptr + sig.len - 1 - (lp + 1))));
    if (!ret.len) return false;
    const uint32_t saved = out->len;
    char head[48];
    snprintf(head, sizeof(head), "public func __cbody_helper_%u(", idx);
    buf_str(out, head);
    uint32_t pcount = 0;
    if (params.len && !sv_eq_cstr(params, "void")) {
        for (uint32_t i = 0; i <= params.len; ) {
            uint32_t start = i, depth = 0;
            for (; i < params.len && (depth || params.ptr[i] != ','); i++) {
                if (params.ptr[i] == '(') depth++;
                else if (params.ptr[i] == ')' && depth) depth--;
            }
            if (depth) { out->len = saved; out->data[saved] = 0; return false; }
            StrView pt = trim(sv_make(params.ptr + start, i - start));
            if (sv_eq_cstr(pt, "...")) { out->len = saved; out->data[saved] = 0; return false; }
            char pname[32];
            snprintf(pname, sizeof(pname), "%s_ p%u: ", pcount ? ", " : "", pcount);
            buf_str(out, pname);
            if (!c_type_to_swift(l, pt, out, 0)) { out->len = saved; out->data[saved] = 0; return false; }
            pcount++;
            i++;
        }
    }
    buf_str(out, ") -> ");
    if (!c_type_to_swift(l, ret, out, 0)) { out->len = saved; out->data[saved] = 0; return false; }
    buf_add(out, "\n", 1);
    return true;
}

static bool load_cbody_helpers(Loader *l) {
    if (!l->fact_count) return true;
    SdkTsv t;
    const char *path = file_path(l, ".facts.report.tsv");
    if (!sdk_tsv_open(&t, path)) return true;
    uint32_t *head = arena_alloc(&l->scratch, (size_t)l->fact_count * sizeof(*head), 4);
    for (uint32_t i = 0; i < l->fact_count; i++) head[i] = UINT32_MAX;
    UseEdge *edges = NULL;
    uint32_t edge_count = 0, edge_cap = 0;
    StrView cols[COLUMNS_MAX];
    for (int n; (n = sdk_tsv_row(&t, &l->scratch, cols, COLUMNS_MAX)) != 0; ) {
        if (n != 3 || !sv_eq_cstr(cols[0], "body uses")) continue;
        uint32_t from, to;
        if (!sdk_map_get(&l->fact_index, cols[1], &from) || !sdk_map_get(&l->fact_index, cols[2], &to)) continue;
        edges = grow(edges, &edge_cap, edge_count + 1, sizeof(*edges));
        edges[edge_count] = (UseEdge){ .to = to, .next = head[from] };
        head[from] = edge_count++;
    }
    sdk_tsv_close(&t);
    if (!edge_count) { free(edges); return true; }
    uint8_t *seen = arena_alloc_zero(&l->scratch, l->fact_count, 1);
    uint8_t *wanted = arena_alloc_zero(&l->scratch, l->fact_count, 1);
    uint32_t *queue = arena_alloc(&l->scratch, (size_t)l->fact_count * sizeof(*queue), 4);
    uint32_t qh = 0, qt = 0;
    for (uint32_t i = 0; i < l->fact_count; i++) {
        const FactRow *fr = &l->facts[i];
        if (fr->used && fr->f.kind == SDK_FOREIGN_FUNCTION && fr->f.c_body[0] && head[i] != UINT32_MAX) {
            seen[i] = 1;
            queue[qt++] = i;
        }
    }
    while (qh < qt) {
        uint32_t u = queue[qh++];
        for (uint32_t e = head[u]; e != UINT32_MAX; e = edges[e].next) {
            uint32_t v = edges[e].to;
            if (seen[v]) continue;
            seen[v] = 1;
            const FactRow *fr = &l->facts[v];
            if (fr->used || fr->f.kind != SDK_FOREIGN_FUNCTION || !fr->f.c_name[0] ||
                (fr->f.flags & SDK_FOREIGN_UNPROTOTYPED_CALL) ||
                sv_starts_with_cstr(sv_from_cstr(fr->f.c_name), "__builtin_") ||
                sdk_map_get(&l->elsewhere, fr->usr, NULL)) continue;
            wanted[v] = 1;
            queue[qt++] = v;
        }
    }
    free(edges);
    Buf helper_text = { 0 };
    buf_str(&helper_text, interface_header);
    uint32_t *emitted = NULL, emitted_count = 0, emitted_cap = 0;
    for (uint32_t i = 0; i < l->fact_count; i++) {
        if (!wanted[i]) continue;
        if (!write_cbody_helper_decl(l, emitted_count, &l->facts[i].f, &helper_text)) continue;
        emitted = grow(emitted, &emitted_cap, emitted_count + 1, sizeof(*emitted));
        emitted[emitted_count++] = i;
    }
    if (!emitted_count) { free(emitted); free(helper_text.data); return true; }
    SdkBuildModule *m = &l->b->modules[l->module];
    l->text_base = m->clang_text.len;
    if (helper_text.len >= UINT32_MAX - m->clang_text.len) {
        free(emitted);
        free(helper_text.data);
        return sdk_build_fail(l->b, "%s: too much text", m->info.name);
    }
    char *all = arena_alloc(&l->b->arena, (size_t)l->text_base + helper_text.len + 1, 1);
    memcpy(all, m->clang_text.ptr, l->text_base);
    memcpy(all + l->text_base, helper_text.data, (size_t)helper_text.len + 1);
    m->clang_text = sv_make(all, l->text_base + helper_text.len);
    l->text = sv_make(all + l->text_base, helper_text.len);
    free(helper_text.data);
    ParseResult res;
    SourceFile *sf = parse_source_file(&l->b->arena, l->text.ptr, l->text.len, &res);
    if (!sf || !res.ok || sf->decl_count != emitted_count) {
        StrView line = line_of(l->text, res.first_error.loc.line);
        free(emitted);
        return sdk_build_fail(l->b, "%s: cbody helper: %s: %.*s", m->info.name,
            res.first_error.msg ? res.first_error.msg : "?", line.len > 200 ? 200 : (int)line.len, line.ptr);
    }
    static const Outer top;
    for (uint32_t k = 0; k < emitted_count; k++) {
        uint32_t fi = emitted[k];
        FactRow *fr = &l->facts[fi];
        SdkDeclId id = add_decl(l, sf->decls[k], 0, &top, sv_empty(), sv_empty(), NULL);
        SdkBuildDecl *d = &l->b->decls[id];
        d->usr = keep(l, fr->usr);
        SdkForeign *f = ARENA_ALLOC(&l->b->arena, SdkForeign);
        *f = fr->f;
        d->foreign = f;
        fr->used = true;
        l->written++;
    }
    free(emitted);
    return true;
}

/* A class that its header calls unavailable in Swift is in no printed interface. It is a type all the same: members that
 * Swift does see name it, and so do the inits that a subclass inherits. Each gets the row that the table leaves out. */
static void add_unavailable_classes(Loader *l) {
    static const char usr_of_class[] = "c:objc(cs)";
    const StrView module = sv_from_cstr(l->b->modules[l->module].info.name);
    SdkMap seen = { 0 };
    for (uint32_t i = 0; i < l->row_count; i++) sdk_map_put(&seen, l->rows[i].usr, i);
    for (uint32_t i = 0; i < l->fact_count; i++) {
        const FactRow *f = &l->facts[i];
        StrView name;
        if (f->f.kind != SDK_FOREIGN_OBJC_CLASS || !after(f->usr, usr_of_class, &name) || sdk_map_get(&seen, f->usr, NULL)) continue;
        if (sdk_map_get(&l->elsewhere, f->usr, NULL) || sdk_map_get(&l->b->header_types, f->usr, NULL)) continue;
        const StrView super = sv_from_cstr(f->f.c_type), kind = sv_from_cstr("class");
        Buf decl = { 0 }, mangled = { 0 };
        char length[16];
        snprintf(length, sizeof(length), "%u", name.len);
        write_member(&decl, "class ", name, "");
        buf_str(&mangled, "$sSo");
        write_member(&mangled, length, name, "C");
        l->rows = grow(l->rows, &l->row_cap, l->row_count + 1, sizeof(*l->rows));
        l->rows[l->row_count] = (Row){
            .path = name, .kind = kind, .usr = f->usr, .decl = sv_from_cstr(keep(l, sv_make(decl.data, decl.len))),
            .mangled = sv_from_cstr(keep(l, sv_make(mangled.data, mangled.len))), .module = module,
            .available = sv_from_cstr("*, unavailable"), .inherits = super.len ? join_path(l, module, super) : super, .origin = ROW_CLANG };
        sdk_map_put(&l->row_index, make_key(l, name, kind, false), l->row_count++);
        free(decl.data);
        free(mangled.data);
    }
    sdk_map_free(&seen);
}

/* ---- The whole module ---- */

/* What the table has and no declaration of the text took. */
static void report_unused(Loader *l) {
    for (uint32_t i = 0; i < l->row_count; i++) {
        const Row *r = &l->rows[i];
        if (r->uses || r->origin == ROW_SWIFT) continue;
        sdk_build_report(l->b, l->module, "row without declaration", keep(l, r->path), keep(l, r->usr));
    }
    /* Variadic or unavailable, or a factory method with an equal initializer. An alias of a type that
     * importing gives the name of the alias is no loss. */
    for (uint32_t i = 0; i < l->fact_count; i++)
        if (!l->facts[i].used && !sdk_map_get(&l->elsewhere, l->facts[i].usr, NULL) &&
            (l->facts[i].f.kind != SDK_FOREIGN_TYPEDEF || strlen(l->facts[i].f.encoding) == 1))
            sdk_build_report(l->b, l->module, "only in the header", keep(l, l->facts[i].usr), "neither tool shows it");
}

/* For build_inherit.c, which sees the classes of all modules. */
static void note_methods(Loader *l) {
    for (uint32_t i = 0; i < l->fact_count; i++) {
        const SdkForeign *f = &l->facts[i].f;
        const StrView usr = l->facts[i].usr;
        const char *method = f->kind == SDK_FOREIGN_OBJC_METHOD ? strstr(keep(l, usr), "(im)") : NULL;
        if ((f->flags & SDK_FOREIGN_HIDES) && !l->facts[i].used)
            sdk_map_put(&l->b->hidden_methods, sv_from_cstr(keep(l, usr)), 1);
        if (method && (f->flags & SDK_FOREIGN_DESIGNATED))
            sdk_map_put(&l->b->designating, sv_make(method - (usr.len - strlen(method)), usr.len - (uint32_t)strlen(method)), 1);
    }
}

static void set_superfluous(Loader *l, uint32_t *rows, uint32_t *facts) {
    *rows = *facts = 0;
    for (uint32_t i = 0; i < l->row_count; i++) *rows += !l->rows[i].uses && l->rows[i].origin != ROW_SWIFT;
    for (uint32_t i = 0; i < l->fact_count; i++) *facts += !l->facts[i].used;
}

static uint32_t target_version(const char *target) {
    const uint32_t v = sdk_target_version(target);
    return v ? v : UINT32_MAX;
}

/* A C array is a tuple. The interface shortens a long one to its first element and a comment,
 * `(Swift.Int8 "... repeated 1024 times ...")`; here it gets all its elements back. */
static bool expand_arrays(Buf *out, StrView s) {
    static const char open[] = " /* ... repeated ", close[] = " times ... */)";
    uint32_t done = 0;
    const char *end = s.ptr + s.len;
    for (const char *p = s.ptr; (p = memchr(p, '/', (size_t)(end - p))); p++) {
        const size_t n = sizeof(open) - 1;
        if (p == s.ptr || (size_t)(end - p) < n || memcmp(p - 1, open, n)) continue;
        const char *q = p - 1 + n;
        uint32_t times = 0;
        for (; q < end && *q >= '0' && *q <= '9' && times < 100000000; q++) times = times * 10 + (uint32_t)(*q - '0');
        if (!times || (size_t)(end - q) < sizeof(close) - 1 || memcmp(q, close, sizeof(close) - 1)) return false;
        const char *start = p - 1;                       /* back to the parenthesis that opens the tuple */
        for (int depth = 0; start > s.ptr && (depth || start[-1] != '('); start--) {
            if (start[-1] == ')') depth++;
            else if (start[-1] == '(') depth--;
            else if (start[-1] == '\n') return false;
        }
        StrView element = sv_make(start, (uint32_t)(p - 1 - start));
        if ((uint64_t)times * (element.len + 2) > UINT32_MAX / 4) return false;
        buf_add(out, s.ptr + done, (size_t)(p - 1 - s.ptr) - done);
        for (uint32_t i = 1; i < times; i++) {
            buf_add(out, ", ", 2);
            buf_sv(out, element);
        }
        done = (uint32_t)(q - s.ptr) + (uint32_t)sizeof(close) - 2;   /* the parenthesis stays */
        p = q;
    }
    buf_add(out, s.ptr + done, s.len - done);
    return true;
}

/* `typealias Body` alone, with or without an access word. */
static bool is_bare_alias(StrView line, StrView *name) {
    static const char *const access[] = { "public ", "package ", "internal ", "fileprivate ", "private " };
    for (size_t i = 0; i < sizeof(access) / sizeof(access[0]); i++)
        if (after(line, access[i], &line)) break;
    if (!after(line, "typealias ", name)) return false;
    for (uint32_t i = 0; i < name->len; i++)
        if (!is_word(name->ptr[i])) return false;
    return name->len != 0;
}

/* A typealias of the Swift part that is not public is printed without its type, which is no Swift.
 * Its line and the attributes before it are overwritten with spaces, so that no offset changes. */
static void blank_bare_aliases(Loader *l, char *text, uint32_t len) {
    uint32_t attributes = UINT32_MAX;                    /* where those of the next declaration start */
    for (uint32_t line = 0, end; line < len; line = end + 1) {
        const char *stop = memchr(text + line, '\n', len - line);
        end = stop ? (uint32_t)(stop - text) : len;
        StrView rest = trim(sv_make(text + line, end - line)), name;
        if (is_bare_alias(rest, &name)) {
            l->bare_aliases++;
            sdk_build_report(l->b, l->module, "left out", keep(l, name), "a typealias of the Swift part without its type");
            for (uint32_t i = attributes == UINT32_MAX ? line : attributes; i < end; i++)
                if (text[i] != '\n') text[i] = ' ';
        }
        if (!rest.len || rest.ptr[0] != '@') attributes = UINT32_MAX;
        else if (attributes == UINT32_MAX) attributes = line;
    }
}

static bool read_text(Loader *l) {
    SdkTsv t;
    const char *path = file_path(l, ".clang.swift");
    if (!sdk_tsv_open(&t, path)) return sdk_build_fail(l->b, "%s: cannot read", path);   /* it was there */
    bool ok = t.size < UINT32_MAX - sizeof(interface_header);
    Buf out = { 0 };
    if (ok) {
        buf_str(&out, interface_header);
        ok = expand_arrays(&out, sv_make(t.text, (uint32_t)t.size));
    }
    if (ok) blank_bare_aliases(l, out.data, out.len);
    if (ok) l->text = sv_make(arena_copy_bytes(&l->b->arena, out.data, out.len), out.len);
    l->b->modules[l->module].clang_text = l->text;
    free(out.data);
    sdk_tsv_close(&t);
    return ok || sdk_build_fail(l->b, "%s: too large, or an array that is shortened in an unknown way", path);
}

static bool load_text(Loader *l) {
    const char *name = l->b->modules[l->module].info.name;
    ParseResult res;
    static const Outer top;
    SourceFile *sf = parse_source_file(&l->b->arena, l->text.ptr, l->text.len, &res);
    if (!sf || !res.ok)
        return sdk_build_fail(l->b, "%s.clang.swift:%u:%u: %s (%u errors)", name, res.first_error.loc.line - 1,
            res.first_error.loc.col, res.first_error.msg ? res.first_error.msg : "?", res.error_count);
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        AstDecl *d = sf->decls[i];
        bool ok = true;
        if (d->kind == DECL_IMPORT) add_import(l, d);
        else if (d->kind == DECL_EXTENSION) ok = load_extension(l, d);
        else if (kind_word(d->kind)) ok = load_decl(l, d, &top);
        else if (l->mixed && (d->kind == DECL_OPERATOR || d->kind == DECL_PRECEDENCEGROUP || d->kind == DECL_MACRO))
            l->from_overlay++;
        else return sdk_build_fail(l->b, "%s.clang.swift:%u: unexpected %s", name, d->loc.line - 1, ast_decl_kind_name(d->kind));
        if (!ok) return false;
    }
    return load_missing(l) && load_implicit(l) && load_cbody_helpers(l);
}

static void print_counts(Loader *l) {
    uint32_t rows, facts;
    set_superfluous(l, &rows, &facts);
    printf("clang\t%s\tread %u\tjoined %u\tswift part %u\trepeated %u\tadded %u\twritten %u\twrappers %u\tbare aliases %u\t"
           "no usr %u\tno facts %u\tof another module %u\ttext differs %u\trows unused %u of %u\tfacts unused %u of %u\n",
           l->b->modules[l->module].info.name, l->read, l->joined, l->from_overlay, l->repeated, l->added, l->written,
           l->wrappers, l->bare_aliases, l->no_row, l->no_facts, l->shared, l->text_differs, rows, l->row_count, facts, l->fact_count);
}

/* Some modules cannot be built for this SDK or are only for the compiler. */
static bool is_extracted(Loader *l) {
    if (access(file_path(l, ".clang.swift"), F_OK) == 0) return true;
    sdk_build_report(l->b, l->module, "module", l->b->modules[l->module].info.name, "no .clang.swift: nothing is loaded");
    printf("clang\t%s\tnot extracted\n", l->b->modules[l->module].info.name);
    return false;
}

bool sdk_load_clang(SdkBuild *b, SdkModuleId module) {
    Loader l = { .b = b, .module = module, .target_version = target_version(b->target),
                 .mixed = (b->modules[module].info.flags & SDK_MOD_SWIFT) != 0 };
    if (!is_extracted(&l)) return true;
    arena_init(&l.scratch, 1u << 20);
    bool ok = read_text(&l) && read_table(&l, ".clang.tsv", true, read_rows) &&
              read_table(&l, ".facts.tsv", false, read_facts);
    if (ok && l.mixed) index_overlay(&l);
    if (ok) add_unavailable_classes(&l);
    ok = ok && load_text(&l);
    if (ok) {
        report_unused(&l);
        note_methods(&l);
        print_counts(&l);
    }
    sdk_map_free(&l.row_index);
    sdk_map_free(&l.fact_index);
    sdk_map_free(&l.fact_names);
    sdk_map_free(&l.types);
    sdk_map_free(&l.overlay);
    sdk_map_free(&l.elsewhere);
    free(l.owners);
    free(l.rows);
    free(l.facts);
    free(l.implicit);
    free(l.text_sig.data);
    free(l.row_sig.data);
    free(l.implicit_text.data);
    free(l.row_text.data);
    free(l.missing);
    free(l.pieces);
    arena_free(&l.scratch);
    return ok;
}
