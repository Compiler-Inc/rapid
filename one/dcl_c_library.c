/*
 * dcl_c_library.c: C text of the declarations of a library, for the bodies of its inline functions (cbody.h).
 *
 * An image keeps the body of an inline function as it is written, but of the types, constants and functions around it
 * only facts: the canonical C type, size, alignment and offsets. The declaration is written again from those. A struct
 * is written only if its fields, laid out like C does, come to lie where the facts say, and if none is missing.
 */
#include "cbody.h"
#include "dcl_image.h"
#include "one.h"

#include <stdlib.h>
#include <string.h>

static bool no_text(OneCx *cx, const Dcl *near, OneWhy why, const char *text) {
    return one_refuse(cx, ONE_DECLS, why, ONE_CAP_INLINE_C, near->loc, "%s", text);
}

/* Numbers that importing gives a type of Swift: no declaration of the image has these names. */
typedef struct NumberName { const char *name, *type; } NumberName;
static const NumberName number_names[] = {
    {"BOOL", "_Bool"}, {"Boolean", "unsigned char"}, {"Byte", "unsigned char"}, {"SignedByte", "signed char"},
    {"int8_t", "signed char"}, {"uint8_t", "unsigned char"}, {"int16_t", "short"}, {"uint16_t", "unsigned short"},
    {"int32_t", "int"}, {"uint32_t", "unsigned int"}, {"int64_t", "long long"}, {"uint64_t", "unsigned long long"},
    {"u_int8_t", "unsigned char"}, {"u_int16_t", "unsigned short"}, {"u_int32_t", "unsigned int"},
    {"u_int64_t", "unsigned long long"}, {"SInt8", "signed char"}, {"UInt8", "unsigned char"}, {"SInt16", "short"},
    {"UInt16", "unsigned short"}, {"SInt32", "int"}, {"UInt32", "unsigned int"}, {"SInt64", "long long"},
    {"UInt64", "unsigned long long"}, {"Float32", "float"}, {"Float64", "double"}, {"CGFloat", "double"},
    {"NSInteger", "long"}, {"NSUInteger", "unsigned long"}, {"intptr_t", "long"}, {"uintptr_t", "unsigned long"},
    {"ptrdiff_t", "long"},
};

/* ---- Which declaration has a C name ---- */

typedef enum Group { G_NONE = 0, G_TYPE_OF_TAG, G_CLASS, G_ALIAS, G_VALUE } Group;    /* a later one hides an earlier one */

static Group group_of(const SdkForeign *f) {
    switch (f->kind) {
        case SDK_FOREIGN_FUNCTION: case SDK_FOREIGN_GLOBAL: case SDK_FOREIGN_CONSTANT: case SDK_FOREIGN_ENUM_CASE:
            return G_VALUE;
        case SDK_FOREIGN_TYPEDEF: case SDK_FOREIGN_NEWTYPE: case SDK_FOREIGN_CF_CLASS: return G_ALIAS;
        case SDK_FOREIGN_OBJC_CLASS: return G_CLASS;
        case SDK_FOREIGN_STRUCT: case SDK_FOREIGN_UNION: case SDK_FOREIGN_ENUM: case SDK_FOREIGN_OPTION_SET:
        case SDK_FOREIGN_ERROR_ENUM: return G_TYPE_OF_TAG;
        case SDK_FOREIGN_OBJC_METHOD: case SDK_FOREIGN_OBJC_PROPERTY: case SDK_FOREIGN_OBJC_PROTOCOL: case SDK_FOREIGN_FIELD:
            return G_NONE;
    }
    return G_NONE;
}

typedef struct Found { SdkDeclId id; SdkForeign f; Group group; bool differs; } Found;

/* An accessor shares the image record of its property. */
static const Dcl *entity_of(const Dcl *d) { return d && d->kind == DCL_ACCESSOR ? d->parent : d; }

/* The one of the highest group. `differs`: two of that group say different things. */
static SdkModuleId home_of(const SdkImage *image, uint32_t id) {
    SdkDecl d;
    return id && sdk_decl(image, id, &d) ? d.module : 0;
}

/* ---- Fallback index for `_Z` C overloads (renamed in Swift) and `$`-suffixed asm aliases ---- */

static bool unmangle_c_overload(const char *m, StrView *out) {
    if (!m || m[0] != '_' || m[1] != 'Z') return false;
    const char *p = m + 2;
    if (*p == 'L') p++;
    if (*p < '1' || *p > '9') return false;
    uint32_t len = 0;
    while (*p >= '0' && *p <= '9') {
        if (len > 10000) return false;
        len = len * 10 + (uint32_t)(*p++ - '0');
    }
    for (uint32_t i = 0; i < len; i++) if (!p[i]) return false;
    *out = sv_make(p, len);
    return true;
}

static bool strip_asm_suffix(const char *c_name, StrView *out) {
    if (!c_name || (c_name[0] == '_' && c_name[1] == 'Z')) return false;
    const char *dollar = strchr(c_name, '$');
    if (!dollar || dollar == c_name) return false;
    *out = sv_make(c_name, (uint32_t)(dollar - c_name));
    return true;
}

typedef struct LibEntry {
    StrView key;
    SdkDeclId id;
    uint32_t next;
    bool is_overload;
} LibEntry;

typedef struct LibIndex {
    const SdkImage *image;
    uint32_t decl_count, mod_count;
    const char *target;
    LibEntry *entries;
    uint32_t count, cap;
    uint32_t *buckets;
    uint32_t bucket_count;
} LibIndex;

static _Thread_local LibIndex lib_index;

static void lib_index_push(LibIndex *idx, StrView key, SdkDeclId id, bool is_overload) {
    if (idx->count == idx->cap) {
        const uint32_t cap = idx->cap ? idx->cap * 2 : 1024;
        LibEntry *more = realloc(idx->entries, cap * sizeof *more);
        if (!more) return;
        idx->entries = more;
        idx->cap = cap;
    }
    idx->entries[idx->count++] = (LibEntry){.key = key, .id = id, .is_overload = is_overload};
}

static const LibIndex *lib_index_for(const SdkImage *image) {
    const uint32_t decls = sdk_decl_count(image), mods = sdk_module_count(image);
    const char *target = sdk_image_target(image);
    if (decls <= 1024) return NULL;                    /* small synthetic images are scanned directly */
    if (lib_index.image == image && lib_index.decl_count == decls && lib_index.mod_count == mods &&
        lib_index.target == target) return &lib_index;
    free(lib_index.entries);
    free(lib_index.buckets);
    lib_index = (LibIndex){.image = image, .decl_count = decls, .mod_count = mods, .target = target};
    for (uint32_t id = 1; id < decls; id++) {
        SdkForeign f;
        if (!sdk_foreign(image, id, &f) || f.kind != SDK_FOREIGN_FUNCTION || !f.c_name) continue;
        StrView key;
        if (unmangle_c_overload(f.c_name, &key)) lib_index_push(&lib_index, key, id, true);
        else if (strip_asm_suffix(f.c_name, &key)) lib_index_push(&lib_index, key, id, false);
    }
    uint32_t buckets = 64;
    while (buckets < lib_index.count * 2) buckets *= 2;
    lib_index.buckets = calloc(buckets, sizeof *lib_index.buckets);
    if (!lib_index.buckets) { free(lib_index.entries); lib_index = (LibIndex){0}; return NULL; }
    lib_index.bucket_count = buckets;
    for (uint32_t i = lib_index.count; i-- > 0;) {
        uint32_t *b = &lib_index.buckets[sv_hash(lib_index.entries[i].key) & (buckets - 1)];
        lib_index.entries[i].next = *b;
        *b = i + 1;
    }
    return &lib_index;
}

static void consider(const SdkImage *image, SdkModuleId home, SdkDeclId id, Group most, bool callable, bool *at_home, Found *out) {
    SdkForeign f;
    if (!sdk_foreign(image, id, &f)) return;
    const Group g = group_of(&f);
    if (!g || g > most) return;
    if (callable && f.kind != SDK_FOREIGN_FUNCTION && f.kind != SDK_FOREIGN_GLOBAL) return;
    const bool here = home && home_of(image, id) == home;
    if (here < *at_home || (here == *at_home && g < out->group)) return;
    const bool better = here > *at_home || g > out->group;
    *at_home = here;
    if (better) *out = (Found){.id = id, .f = f, .group = g};
    else if (f.kind != out->f.kind || strcmp(f.c_type, out->f.c_type) || f.int_value != out->f.int_value) out->differs = true;
}

/* `near` is the inline function that says the name. What its own module declares comes first: a header may declare a function
 * of another library as `void f(void)`, only to take its address. */
static bool find(const SdkImage *image, const Dcl *near, StrView name, Group most, bool callable, Found *out) {
    const Dcl *entity = entity_of(near);
    const SdkModuleId home = entity ? home_of(image, entity->image_id) : 0;
    bool at_home = false;
    *out = (Found){0};
    const SdkIds ids = sdk_by_c_name(image, name);
    for (uint32_t i = 0; i < ids.count; i++) consider(image, home, ids.ids[i], most, callable, &at_home, out);
    if (out->group != G_NONE || most < G_VALUE) return out->group != G_NONE;
    const LibIndex *idx = lib_index_for(image);
    if (idx) {
        for (uint32_t at = idx->buckets[sv_hash(name) & (idx->bucket_count - 1)]; at; at = idx->entries[at - 1].next) {
            const LibEntry *e = &idx->entries[at - 1];
            if (!e->is_overload && sv_eq(e->key, name)) consider(image, home, e->id, most, callable, &at_home, out);
        }
    } else {
        const uint32_t decls = sdk_decl_count(image);
        for (uint32_t id = 1; id < decls; id++) {
            SdkForeign f;
            StrView key;
            if (!sdk_foreign(image, id, &f) || f.kind != SDK_FOREIGN_FUNCTION || !strip_asm_suffix(f.c_name, &key)) continue;
            if (sv_eq(key, name)) consider(image, home, id, most, callable, &at_home, out);
        }
    }
    return out->group != G_NONE;
}

const Dcl *dcl_library_c_decl(OneCx *cx, const Dcl *near, StrView name) {
    const SdkImage *image = dcl_sdk_image(cx);
    Found found;
    if (!image || !find(image, near, name, G_VALUE, true, &found) || found.differs) return NULL;
    const Dcl *d = dcl_image_decl(cx, found.id);
    return d && d->kind == DCL_VAR && found.f.kind == SDK_FOREIGN_FUNCTION ? dcl_accessor(cx, d, DCL_GET) : d;
}

typedef ONE_VEC(StrView) StrViewVec;

static void push_unique_name(Arena *arena, StrViewVec *list, const char *c_name) {
    const StrView s = sv_from_cstr(c_name);
    for (uint32_t i = 0; i < list->count; i++) if (sv_eq(list->items[i], s)) return;
    *ONE_PUSH(arena, list) = s;
}

/* C mangles their names like C++ does: `_ZL8simd_dotDv3_fS_`. */
uint32_t dcl_library_c_overloads(OneCx *cx, StrView name, const StrView **names) {
    const SdkImage *image = dcl_sdk_image(cx);
    StrViewVec list = {0};
    if (!image) return 0;
    const SdkIds ids = sdk_lookup(image, name);
    for (uint32_t i = 0; i < ids.count; i++) {
        SdkForeign f;
        if (!sdk_foreign(image, ids.ids[i], &f) || f.kind != SDK_FOREIGN_FUNCTION || !f.c_name) continue;
        if (!strncmp(f.c_name, "_Z", 2)) push_unique_name(cx->arena, &list, f.c_name);
    }
    const LibIndex *idx = lib_index_for(image);
    if (idx) {
        for (uint32_t at = idx->buckets[sv_hash(name) & (idx->bucket_count - 1)]; at; at = idx->entries[at - 1].next) {
            const LibEntry *e = &idx->entries[at - 1];
            SdkForeign f;
            if (e->is_overload && sv_eq(e->key, name) && sdk_foreign(image, e->id, &f) && f.c_name)
                push_unique_name(cx->arena, &list, f.c_name);
        }
    } else {
        const uint32_t decls = sdk_decl_count(image);
        for (uint32_t id = 1; id < decls; id++) {
            SdkForeign f;
            StrView key;
            if (!sdk_foreign(image, id, &f) || f.kind != SDK_FOREIGN_FUNCTION || !unmangle_c_overload(f.c_name, &key)) continue;
            if (sv_eq(key, name)) push_unique_name(cx->arena, &list, f.c_name);
        }
    }
    *names = list.items;
    return list.count;
}

/* ---- Writing ---- */

static bool is_ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* Behind `__attribute__((...))`, or NULL if `p` does not start one. */
static const char *skip_attribute(const char *p) {
    static const char word[] = "__attribute__";
    const size_t n = sizeof word - 1;
    if (strncmp(p, word, n) != 0) return NULL;
    p += n;
    while (*p == ' ') p++;
    if (p[0] != '(' || p[1] != '(') return NULL;
    uint32_t depth = 0;
    for (; *p; p++) {
        if (*p == '(') depth++;
        else if (*p == ')' && --depth == 0) return p + 1;
    }
    return NULL;
}

/* Whether an attribute `[p, end)` turns a scalar type into a vector (`ext_vector_type` or `neon_vector_type`). */
static bool is_vector_attribute(const char *p, const char *end) {
    p = strstr(p, "((");
    if (!p || p + 2 >= end) return false;
    p += 2;
    while (p < end && *p == ' ') p++;
    const char *start = p;
    while (p < end && is_ident_char(*p)) p++;
    StrView name = sv_make(start, (uint32_t)(p - start));
    if (name.len > 4 && !memcmp(name.ptr, "__", 2) && !memcmp(name.ptr + name.len - 2, "__", 2))
        name = sv_make(name.ptr + 2, name.len - 4);
    return sv_eq_cstr(name, "ext_vector_type") || sv_eq_cstr(name, "neon_vector_type");
}

/* Where a trailing top-level vector attribute begins (`double[4] __attribute__((ext_vector_type(3)))`), or NULL.
 * Clang prints `ext_vector_type` behind array brackets and pointer stars; placing it in front applies it to the scalar. */
static const char *trailing_vector_attribute(const char *type) {
    uint32_t depth = 0;
    const char *last = NULL;
    for (const char *p = type; *p;) {
        if (!depth && *p == '_' && (p == type || !is_ident_char(p[-1]))) {
            const char *end = skip_attribute(p);
            if (end) {
                const char *tail = end;
                while (*tail == ' ') tail++;
                if (!*tail && is_vector_attribute(p, end)) last = p;
                p = end;
                continue;
            }
        }
        if (*p == '(') depth++;
        else if (*p == ')' && depth) depth--;
        p++;
    }
    return last;
}

/* Writes `type` with any trailing vector attribute placed in front, where the parser applies it to the scalar element. */
static void write_type_text(OneText *out, const char *type) {
    const char *vec = trailing_vector_attribute(type);
    if (!vec) { one_text(out, "%s", type); return; }
    const char *end = vec;
    while (end > type && end[-1] == ' ') end--;
    one_text(out, "%s %.*s", vec, (int)(end - type), type);
}

/* A name in front of the brackets that belong to its type: `__typeof__` keeps them apart. */
static void declare(OneText *out, const char *type, StrView name) {
    const bool simple = !strpbrk(type, "([");
    if (simple) { one_text(out, "%s %.*s", type, (int)name.len, name.ptr); return; }
    one_text(out, "__typeof__(");
    write_type_text(out, type);
    one_text(out, ") %.*s", (int)name.len, name.ptr);
}

/* `struct R (int, struct P)`: where its parameters begin and end. False: a function that gives a function. A result that is
 * a vector says so in front of its type or behind the parameters: `float (float) __attribute__((ext_vector_type(2)))`.
 * Function attributes like `ns_returns_retained`, `noreturn`, `nonblocking` also stand behind the parameters. */
static bool split_function(const char *type, const char **open, const char **close) {
    const char *p = type, *found = NULL;
    while (*p) {
        if (*p == '_' && (p == type || !is_ident_char(p[-1]))) {
            const char *after = skip_attribute(p);
            if (after) { p = after; continue; }
        }
        if (*p == '(') { found = p; break; }
        p++;
    }
    if (!found || found == type || found[1] == '*' || found[1] == '^') return false;
    *open = found;
    uint32_t depth = 0;
    for (p = found; *p; p++) {
        if (*p == '(') depth++;
        else if (*p == ')' && --depth == 0) break;
    }
    if (*p != ')') return false;
    *close = p;
    for (p++; *p;) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (!(p = skip_attribute(p))) return false;
    }
    return true;
}

static void write_tail_attributes(OneText *out, const char *p, bool want_vector) {
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *end = skip_attribute(p);
        if (!end) break;
        if (is_vector_attribute(p, end) == want_vector) one_text(out, " %.*s", (int)(end - p), p);
        p = end;
    }
}

/* The parameters of `type`, each with its name of the list `names`. */
static void write_parameters(OneText *out, const char *p, const char *end, const char *names) {
    while (p < end) {
        const char *start = p;
        uint32_t depth = 0;
        for (; p < end && (depth || *p != ','); p++) {
            if (*p == '(' || *p == '[') depth++;
            if (*p == ')' || *p == ']') depth--;
        }
        const char *const type = one_printf(out->arena, "%.*s", (int)(p - start), start);
        const size_t name = names ? strcspn(names, ",") : 0;
        if (name) declare(out, type, sv_make(names, (uint32_t)name));
        else write_type_text(out, type);
        if (names) names += name + (names[name] == ',');
        if (p < end) { one_text(out, ","); p++; }
        while (p < end && *p == ' ') p++;
    }
}

static bool write_function(OneText *out, const SdkForeign *f, StrView name, const char *body) {
    const char *open, *close;
    if (!split_function(f->c_type, &open, &close)) return false;
    one_text(out, "%s%.*s", body ? "static inline " : "", (int)(open - f->c_type), f->c_type);
    write_tail_attributes(out, close + 1, true);
    one_text(out, " %.*s(", (int)name.len, name.ptr);
    write_parameters(out, open + 1, close, f->c_params);
    one_text(out, ")");
    write_tail_attributes(out, close + 1, false);
    one_text(out, "%s", body ? body : ";");
    return true;
}

static void write_constant(OneText *out, const SdkForeign *f, StrView name) {
    one_text(out, "static const ");
    declare(out, f->c_type, name);
    if (strstr(f->c_type, "unsigned")) one_text(out, " = %lluULL;", (unsigned long long)f->int_value);
    else if (f->int_value == INT64_MIN) one_text(out, " = -9223372036854775807LL - 1;");
    else one_text(out, " = %lldLL;", (long long)f->int_value);
}

/* ---- Structs ---- */

const char *dcl_skip_encoding(const char *p) {
    while (*p && strchr("rnNoORVA^", *p)) p++;
    if (*p == '{' || *p == '(' || *p == '[') {
        uint32_t depth = 0;
        for (; *p; p++) {
            if (*p == '{' || *p == '(' || *p == '[') depth++;
            if ((*p == '}' || *p == ')' || *p == ']') && --depth == 0) return p + 1;
        }
        return NULL;
    }
    if (*p == '@') {
        if (p[1] == '?') return p + 2;
        if (p[1] != '"') return p + 1;
        p = strchr(p + 2, '"');
        return p ? p + 1 : NULL;
    }
    if (*p == 'b') {
        for (p++; *p >= '0' && *p <= '9';) p++;
        return p;
    }
    return *p && strchr("cislqCISLQfdDBv*#:?tT", *p) ? p + 1 : NULL;
}

/* How many fields a struct has that its encoding shows. A vector has no encoding. */
static bool count_encoded(const char *encoding, uint32_t *count) {
    const char *p = strchr(encoding, '=');
    const char close = *encoding == '{' ? '}' : ')';
    if ((*encoding != '{' && *encoding != '(') || !p) return false;
    *count = 0;
    for (p++; *p != close; (*count)++) {
        if (!*p || !(p = dcl_skip_encoding(p))) return false;
    }
    return true;
}

static uint32_t round_up(uint32_t n, uint32_t to) { return (n + to - 1) / to * to; }

/* `{ fields }` with what stands behind it. NULL, or why the facts are not enough. */
static const char *write_fields(OneText *out, const SdkImage *image, SdkDeclId id, const SdkForeign *f, uint32_t *pack) {
    static const char *const unlike = "a struct of a library that is laid out in an unusual way";
    const bool is_union = f->kind == SDK_FOREIGN_UNION;
    SdkDecl d;
    uint32_t encoded, shown = 0, end = 0, most = 1, field_count = 0;
    if (!f->size || !f->align || !sdk_decl(image, id, &d) || !count_encoded(f->encoding, &encoded)) return "a struct of a library without its layout";
    SdkForeign *fields = d.members.count ? ONE_NEW_N(out->arena, SdkForeign, d.members.count) : NULL;
    for (uint32_t i = 0; i < d.members.count; i++) {
        SdkForeign m;
        if (!sdk_foreign(image, d.members.ids[i], &m) || m.kind != SDK_FOREIGN_FIELD) continue;
        /* The image stores members in name order; lay out struct fields by byte offset (stable for unions). */
        uint32_t at = field_count++;
        if (!is_union) {
            while (at > 0 && fields[at - 1].offset > m.offset) {
                fields[at] = fields[at - 1];
                at--;
            }
        }
        fields[at] = m;
    }
    one_text(out, "{ ");
    for (uint32_t i = 0; i < field_count; i++) {
        const SdkForeign m = fields[i];
        if ((m.flags & SDK_FOREIGN_BITFIELD) || !m.align) return "a struct of a library with bit-fields";
        if (m.offset > f->size || m.size > f->size - m.offset) return unlike;
        const bool vector = strstr(m.c_type, "vector_type") && !strchr(m.c_type, '[');
        if (!vector) shown++;
        const uint32_t align = m.align < f->align ? m.align : f->align;
        if (align > most) most = align;
        if (m.offset != (is_union ? 0 : round_up(end, align))) return unlike;
        if (!is_union) end = m.offset + m.size;
        else if (m.size > end) end = m.size;
        if (m.align > f->align) *pack = f->align;
        declare(out, m.c_type, sv_from_cstr(m.c_name));
        one_text(out, "; ");
    }
    if (shown != encoded) return "a struct of a library with a field that was not imported";
    if (most != f->align || round_up(end, f->align) != f->size) return unlike;
    one_text(out, "}");
    return NULL;
}

static bool write_type(OneCx *cx, const Dcl *near, const Found *found, StrView name, CbSpace space, OneText *out, uint32_t *pack) {
    const SdkForeign *f = &found->f;
    const int len = (int)name.len;
    if (f->kind != SDK_FOREIGN_STRUCT && f->kind != SDK_FOREIGN_UNION) {
        if (space == CB_TAG) one_text(out, "enum %.*s : %s;", len, name.ptr, f->c_type);
        else one_text(out, "typedef %s %.*s;", f->c_type, len, name.ptr);
        return true;
    }
    const char *const word = f->kind == SDK_FOREIGN_UNION ? "union" : "struct";
    const size_t n = strlen(word);
    const bool tagged = !strncmp(f->c_type, word, n) && f->c_type[n] == ' ';
    if (space == CB_ORDINARY && tagged) {
        one_text(out, "typedef %s %.*s;", f->c_type, len, name.ptr);
        return true;
    }
    if (space == CB_TAG && !tagged) return false;
    if (space == CB_TAG) one_text(out, "%s %.*s ", word, len, name.ptr);
    else one_text(out, "typedef %s ", word);
    const char *const why = write_fields(out, dcl_sdk_image(cx), found->id, f, pack);
    if (why) return no_text(cx, near, ONE_WHY_UNSUPPORTED, why);
    if (space == CB_ORDINARY) one_text(out, " %.*s", len, name.ptr);
    one_text(out, ";");
    return true;
}

static bool write_value(OneCx *cx, const Dcl *near, const SdkForeign *f, StrView name, OneText *out) {
    if (f->kind == SDK_FOREIGN_FUNCTION) {
        return write_function(out, f, name, NULL) || no_text(cx, near, ONE_WHY_UNSUPPORTED, "a function of a library that gives a function");
    }
    if (f->kind == SDK_FOREIGN_GLOBAL) {
        one_text(out, "extern ");
        declare(out, f->c_type, name);
        one_text(out, ";");
        return true;
    }
    if (f->value_kind != 1) return no_text(cx, near, ONE_WHY_UNSUPPORTED, "a constant of a library that is no integer");
    write_constant(out, f, name);
    return true;
}

bool dcl_library_c_text(OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out) {
    const SdkImage *image = dcl_sdk_image(cx);
    OneText text = {.arena = cx->arena};
    *out = (CbText){0};
    if (!image) return false;
    if (!name.len) {
        if (!near || (near->kind == DCL_ACCESSOR && near->acc != DCL_GET)) return false;
        const Dcl *entity = entity_of(near);
        SdkForeign f;
        if (!entity || !sdk_foreign(image, entity->image_id, &f) || !f.c_body) return false;
        if (!write_function(&text, &f, sv_from_cstr(f.c_name), f.c_body)) {
            return no_text(cx, near, ONE_WHY_UNSUPPORTED, "an inline function of a library that gives a function");
        }
        out->text = sv_make(text.items, text.count);
        return true;
    }
    Found found;
    if (!find(image, near, name, space == CB_TAG ? G_TYPE_OF_TAG : G_VALUE, false, &found)) {
        for (size_t i = 0; space == CB_ORDINARY && i < sizeof number_names / sizeof *number_names; i++) {
            if (!sv_eq_cstr(name, number_names[i].name)) continue;
            out->text = sv_from_cstr(one_printf(cx->arena, "typedef %s %s;", number_names[i].type, number_names[i].name));
            return true;
        }
        /* Darwin OS_OBJECT_DECL(foo) defines class OS_foo and typedef OS_foo *foo_t; Swift may drop foo_t when OS_foo is renamed. */
        if (space == CB_ORDINARY && name.len > 2 && !memcmp(name.ptr + name.len - 2, "_t", 2)) {
            const StrView os_name = sv_from_cstr(one_printf(cx->arena, "OS_%.*s", (int)(name.len - 2), name.ptr));
            if (find(image, near, os_name, G_CLASS, false, &found) && found.group == G_CLASS) {
                out->text = sv_from_cstr(one_printf(cx->arena, "typedef %.*s *%.*s;", (int)os_name.len, os_name.ptr, (int)name.len, name.ptr));
                return true;
            }
        }
        return false;
    }
    if (found.differs) return no_text(cx, near, ONE_WHY_UNSUPPORTED, "a C name that two libraries give different meanings");
    bool ok = true;
    if (found.group == G_VALUE) ok = write_value(cx, near, &found.f, name, &text);
    else if (found.group == G_CLASS) one_text(&text, "@class %.*s;", (int)name.len, name.ptr);
    else if (found.group == G_ALIAS) {
        one_text(&text, "typedef ");
        declare(&text, found.f.c_type, name);
        one_text(&text, ";");
    } else ok = write_type(cx, near, &found, name, space, &text, &out->pack);
    out->text = sv_make(text.items, text.count);
    return ok && text.count;
}
