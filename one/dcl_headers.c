/* dcl_headers.c: the declarations of bridging headers and module maps.
 *
 * A header becomes the interface text that the stock importer shows for it, one declaration per line, and is entered
 * like any other interface. Beside each declaration stands what Swift cannot say: its C name, layout, value, and how
 * it is reached (DclImageOps.foreign and .reach of DclMod.over). What is not understood gets no line; the module is
 * then open, and whoever asks for a name that is not there hears why instead of "no such thing".
 *
 * Names and types follow the stock compiler as measured with swift-synthesize-interface (tests/one/P06/headers). */
#include "c_options.h"
#include "c_reader.h"
#include "c_search.h"
#include "cbody.h"
#include "dcl_headers_int.h"
#include "dcl_image.h"
#include "dcl_in.h"
#include "module_image.h"
#include "../sdk/target.h"

#include "parser.h"

#include "../sdk/sdk_image.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- What a header leaves ---- */

/* ---- Text ---- */

/* The words that cannot be a name without backticks. */
bool hd_is_reserved(StrView s) {
    static const char *const words[] = {
        "Any", "Self", "as", "associatedtype", "break", "case", "catch", "class", "continue", "default", "defer", "deinit", "do",
        "else", "enum", "extension", "fallthrough", "false", "fileprivate", "for", "func", "guard", "if", "import", "in", "init",
        "inout", "internal", "is", "let", "nil", "operator", "precedencegroup", "private", "protocol", "public", "repeat",
        "rethrows", "return", "self", "static", "struct", "subscript", "super", "switch", "throw", "throws", "true", "try",
        "typealias", "var", "where", "while"};
    for (size_t low = 0, high = sizeof words / sizeof words[0]; low < high;) {
        const size_t middle = (low + high) / 2;
        const int order = strncmp(words[middle], s.ptr, s.len);
        if (!order && !words[middle][s.len]) return true;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return false;
}

/* Of a parameter every other word can be the name. */
const char *hd_quoted_parameter(Arena *arena, StrView name) {
    return one_printf(arena, sv_eq_cstr(name, "inout") ? "`%.*s`" : "%.*s", (int)name.len, name.ptr);
}

const char *hd_quoted(Arena *arena, StrView name) {
    const char *tick = hd_is_reserved(name) ? "`" : "";
    return one_printf(arena, "%s%.*s%s", tick, (int)name.len, name.ptr, tick);
}

bool hd_no(Draft *d, const char *why) {
    if (!d->why) d->why = why;
    return false;
}

HeaderFact *hd_fact(Draft *d, SdkForeignKind kind, StrView c_name, DclReach reach) {
    HeaderFact *f = ONE_NEW(d->h->arena, HeaderFact);
    f->f = (SdkForeign){.kind = kind, .c_name = one_printf(d->h->arena, "%.*s", (int)c_name.len, c_name.ptr), .selector = "",
                        .setter = "", .encoding = "", .setter_encoding = "", .c_type = "", .str_value = "", .error_param = UINT32_MAX,
                        .handler_param = UINT32_MAX};
    f->reach = reach;
    *ONE_PUSH(d->h->arena, &d->facts) = f;
    return f;
}

void hd_nothing(Draft *d) { *ONE_PUSH(d->h->arena, &d->facts) = NULL; }

HeaderFact *hd_open_fact(Draft *d) {
    HeaderFact *f = ONE_NEW(d->h->arena, HeaderFact);
    f->reach = DCL_NOWHERE;
    *ONE_PUSH(d->h->arena, &d->facts) = f;
    return f;
}

void hd_leave_out(Header *h, StrView name, const char *why) {
    *ONE_PUSH(h->arena, &h->left) = (LeftOut){name, why};
    if (!h->open) {
        h->open = one_printf(h->arena, "a header has declarations that are not imported, first `%.*s`: %s", (int)name.len,
                             name.ptr, why);
    }
}

bool hd_finish(Draft *d, StrView name) {
    if (d->why) {
        hd_leave_out(d->h, name, d->why);
        return false;
    }
    one_text_sv(&d->h->out, sv_make(d->text.items, d->text.count));
    for (uint32_t i = 0; i < d->facts.count; i++) *ONE_PUSH(d->h->arena, &d->h->facts) = d->facts.items[i];
    return true;
}

/* ---- C types as clang prints them ---- */

static const char *c_arguments(Header *h, const CrType *f) {
    OneText out = {.arena = h->arena};
    for (uint32_t i = 0; i < f->param_count; i++) one_text(&out, "%s%s", i ? ", " : "", hd_c_type(h, f->params[i].type));
    if (f->variadic) one_text(&out, ", ...");
    if (!f->param_count && !f->no_prototype) one_text(&out, "void");
    return one_printf(h->arena, "%.*s", (int)out.count, out.items ? out.items : "");
}

static bool is_int128_type(const CrType *t) {
    t = cr_plain(t);
    return t->kind == CR_BAD && t->count == 16 &&
           (sv_eq_cstr(t->name, "__int128") || sv_eq_cstr(t->name, "unsigned __int128"));
}

static bool is_unnamed(const CrRecord *rec) { return !rec->tag.len && !rec->alias; }

enum { MAX_ARRAY_TUPLE = 4096 };

static bool is_omitted_field(const CrType *t) {
    if (t->is_atomic) return true;
    t = cr_plain(t);
    /* A field that cannot be spelled as a tuple still contributes to the
     * size and alignment of its container. Keep the rest of the record. */
    if (t->kind == CR_ARRAY) {
        do {
            if (t->count > MAX_ARRAY_TUPLE) return true;
            t = cr_plain(t->to);
        } while (t->kind == CR_ARRAY);
        if (t->kind == CR_RECORD && is_unnamed(t->record)) return true;
    }
    return is_int128_type(t);
}

/* `inner` is what stands where the name would. */
static const char *c_type_around(Header *h, const CrType *t, const char *inner) {
    static const char *const numbers[] = {"char", "signed char", "unsigned char", "short", "unsigned short", "int", "unsigned int",
                                          "long", "unsigned long", "long long", "unsigned long long", "_Float16", "float", "double",
                                          "long double"};
    Arena *a = h->arena;
    if (t->is_atomic) {
        CrType bare = *t;
        bare.is_atomic = false;
        return one_printf(a, "_Atomic(%s)%s%s", c_type_around(h, &bare, ""), inner[0] && inner[0] != '[' ? " " : "", inner);
    }
    bool is_const = t->is_const, is_volatile = t->is_volatile;
    for (; t->kind == CR_ALIAS; t = t->to) { is_const |= t->to->is_const; is_volatile |= t->to->is_volatile; }
    const char *quals = is_const && is_volatile ? "const volatile " : is_const ? "const " : is_volatile ? "volatile " : "";
    const char *space = inner[0] && inner[0] != '[' ? " " : "", *name = "?";
    switch (t->kind) {
        case CR_POINTER: case CR_BLOCK: {
            const CrType *to = cr_plain(t->to);
            const char *star = t->kind == CR_BLOCK ? "^" : "*";
            const char *own = is_const ? one_printf(a, "%sconst%s", star, inner[0] ? " " : "") : star;
            const bool wrap = to->kind == CR_FUNCTION || to->kind == CR_ARRAY;
            return c_type_around(h, t->to, one_printf(a, wrap ? "(%s%s)" : "%s%s", own, inner));
        }
        case CR_FUNCTION: return c_type_around(h, t->to, one_printf(a, "%s(%s)", inner, c_arguments(h, t)));
        case CR_ARRAY: return c_type_around(h, t->to, one_printf(a, "%s[%llu]", inner, (unsigned long long)t->count));
        case CR_VECTOR:
            return one_printf(a, "%s%s __attribute__((ext_vector_type(%llu)))%s%s", quals,
                              c_type_around(h, t->to, ""), (unsigned long long)t->count, space, inner);
        case CR_VOID: name = "void"; break;
        case CR_BOOL: name = "_Bool"; break;
        case CR_INTEGER: case CR_FLOATING: name = numbers[t->number]; break;
        case CR_OBJECT: name = one_printf(a, "%.*s", (int)t->name.len, t->name.ptr); break;
        case CR_RECORD: case CR_ENUM: {
            const bool record = t->kind == CR_RECORD;
            const StrView tag = record ? t->record->tag : t->tag->tag;
            const CrEntity *alias = record ? t->record->alias : t->tag->alias;
            const char *word = !record ? "enum" : t->record->is_union ? "union" : "struct";
            if (tag.len) name = one_printf(a, "%s %.*s", word, (int)tag.len, tag.ptr);
            else if (alias) name = one_printf(a, "%.*s", (int)alias->name.len, alias->name.ptr);
            else if (!record && t->tag->raw) return c_type_around(h, t->tag->raw, inner);
            else name = one_printf(a, "%s (unnamed)", word);
            break;
        }
        case CR_BAD:
            if (is_int128_type(t)) name = one_printf(a, "%.*s", (int)t->name.len, t->name.ptr);
            break;
        case CR_ALIAS: break;
    }
    return one_printf(a, "%s%s%s%s", quals, name, space, inner);
}

const char *hd_c_type(Header *h, const CrType *t) { return c_type_around(h, t, ""); }

static void set_layout(Draft *d, HeaderFact *f, const CrType *t) {
    uint64_t size;
    uint32_t align;
    if (!cr_layout(d->h->reader, t, &size, &align) || size > UINT32_MAX) { hd_no(d, "the layout of a type is not known"); return; }
    f->f.size = (uint32_t)size;
    f->f.align = align;
}

/* ---- C types as Swift sees them ---- */

static const char *record_name(Draft *d, CrRecord *rec);

/* Defined in dcl_header_objc.c. */
const char *hd_record_encoding(Header *h, CrRecord *rec);
const char *hd_type_encoding(Header *h, const CrType *t);
bool hd_split_swift_name(Arena *arena, const char *name, const char **outer, const char **inner);

static bool valid_swift_ident(StrView s) {
    if (!s.len) return false;
    for (uint32_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (!isalnum(c) && c != '_') return false;
    }
    return !isdigit((unsigned char)s.ptr[0]);
}

bool hd_split_swift_name(Arena *arena, const char *name, const char **outer, const char **inner) {
    *outer = NULL;
    *inner = NULL;
    if (!name || !*name || strpbrk(name, "(:=")) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) {
        if (!valid_swift_ident(sv_from_cstr(name))) return false;
        *inner = name;
        return true;
    }
    const char *p = name;
    for (;;) {
        const char *next = strchr(p, '.');
        const uint32_t len = (uint32_t)((next ? next : p + strlen(p)) - p);
        if (!valid_swift_ident(sv_make(p, len))) return false;
        if (!next) break;
        p = next + 1;
    }
    *outer = one_printf(arena, "%.*s", (int)(dot - name), name);
    *inner = dot + 1;
    return true;
}

static const char *open_nested(Draft *d, const char *swift_name) {
    const char *outer = NULL, *inner = NULL;
    if (!hd_split_swift_name(d->h->arena, swift_name, &outer, &inner)) return NULL;
    if (outer) {
        one_text(&d->text, "extension %s {\n", outer);
        hd_open_fact(d);
    }
    return inner;
}

static StrView error_domain_name(const CrEnum *e) {
    const StrView text = e->decl ? e->decl->text : sv_empty();
    static const char attr[] = "ns_error_domain";
    const char *at = text.len ? memmem(text.ptr, text.len, attr, sizeof attr - 1) : NULL;
    if (!at) return sv_empty();
    const char *p = at + sizeof attr - 1, *end = text.ptr + text.len;
    while (p < end && isspace((unsigned char)*p)) p++;
    if (p >= end || *p++ != '(') return sv_empty();
    while (p < end && isspace((unsigned char)*p)) p++;
    const char *start = p;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_')) p++;
    return p > start ? sv_make(start, (uint32_t)(p - start)) : sv_empty();
}

static bool is_ns_error_enum(Header *h, const CrEnum *e, StrView *domain_out) {
    if (!e->attrs.error_domain) return false;
    const StrView domain = error_domain_name(e);
    if (!domain.len) return false;
    if (domain_out) *domain_out = domain;
    const CrEntity *dom = cr_entity(h->reader, domain);
    const CrType *plain = dom && dom->type ? cr_plain(dom->type) : NULL;
    return plain && plain->kind == CR_OBJECT && sv_eq_cstr(plain->name, "NSString");
}

static const char *error_struct_name(Draft *d, const CrEnum *e) {
    const CrEntity *alias = e->alias;
    const char *renamed = e->attrs.swift_name ? e->attrs.swift_name : alias ? alias->attrs.swift_name : NULL;
    if (renamed) {
        const char *outer, *inner;
        return hd_split_swift_name(d->h->arena, renamed, &outer, &inner) ? renamed : NULL;
    }
    const StrView c_name = e->tag.len ? e->tag : alias ? alias->name : sv_empty();
    if (c_name.len > 4 && !memcmp(c_name.ptr + c_name.len - 4, "Code", 4)) {
        return one_printf(d->h->arena, "%.*s", (int)(c_name.len - 4), c_name.ptr);
    }
    return c_name.len ? one_printf(d->h->arena, "%.*s", (int)c_name.len, c_name.ptr) : NULL;
}

static bool newtype_is_extensible(const CrEntity *e) {
    const StrView text = e->decl ? e->decl->text : sv_empty();
    if (!text.len) return false;
    static const char k_newtype[] = "swift_newtype", k_wrapper[] = "swift_wrapper", k_ext[] = "EXTENSIBLE";
    if (memmem(text.ptr, text.len, k_ext, sizeof k_ext - 1)) return true;
    const char *at = memmem(text.ptr, text.len, k_newtype, sizeof k_newtype - 1);
    size_t skip = sizeof k_newtype - 1;
    if (!at) {
        at = memmem(text.ptr, text.len, k_wrapper, sizeof k_wrapper - 1);
        skip = sizeof k_wrapper - 1;
    }
    if (!at) return false;
    const char *p = at + skip, *end = text.ptr + text.len;
    while (p < end && isspace((unsigned char)*p)) p++;
    if (p >= end || *p++ != '(') return false;
    while (p < end && isspace((unsigned char)*p)) p++;
    return (size_t)(end - p) >= 6 && !memcmp(p, "struct", 6) && (p + 6 == end || !isalnum((unsigned char)p[6]));
}

bool hd_is_project(const Header *h, const CrDecl *decl) { return decl && h->project[decl->file]; }
static const char *hd_external_module(const Header *h, const CrDecl *decl) {
    return decl && h->owners ? h->owners[decl->file] : NULL;
}

CrNull hd_null_of(const CrType *t) {
    while (t->null == CR_NULL_NONE && t->kind == CR_ALIAS) t = t->to;
    return t->null;
}

static bool is_const_type(const CrType *t) {
    for (; t->kind == CR_ALIAS || t->kind == CR_ARRAY; t = t->to) if (t->is_const) return true;
    return t->is_const;
}

bool hd_converts(Place at) {
    return at == AT_PARAM || at == AT_RESULT || at == AT_PROPERTY || at == AT_REFERENCE || at == AT_BLOCK;
}

/* Names that the stock compiler maps, whatever they stand for. */
static const char *hd_mapped_name(StrView name) {
    static const char *const map[][2] = {
        {"int8_t", "Int8"}, {"int16_t", "Int16"}, {"int32_t", "Int32"}, {"int64_t", "Int64"}, {"uint8_t", "UInt8"},
        {"uint16_t", "UInt16"}, {"uint32_t", "UInt32"}, {"uint64_t", "UInt64"}, {"intptr_t", "Int"}, {"uintptr_t", "UInt"},
        {"NSInteger", "Int"}, {"size_t", "Int"}, {"rsize_t", "Int"}, {"ssize_t", "Int"}, {"ptrdiff_t", "Int"}, {"CGFloat", "CGFloat"}};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) if (sv_eq_cstr(name, map[i][0])) return map[i][1];
    return NULL;
}

/* A name made for a record or enum that has none, `typedef struct {} A, B;`: Swift knows the first one only. */
static bool is_extra_name(const CrEntity *alias) {
    const CrType *to = alias->type;
    if (to->kind == CR_RECORD) return !to->record->tag.len && to->record->alias != alias;
    return to->kind == CR_ENUM && !to->tag->tag.len && to->tag->alias != alias;
}

static bool hd_in_system(const Draft *d, const CrEntity *alias) { return !hd_is_project(d->h, alias->decl); }

/* A type that Swift writes with the name of its alias, unlike all other aliases of the SDK, which are looked through. */
static bool is_odd_alias(StrView name) {
    static const char *const odd[] = {"va_list", "__builtin_va_list", "wchar_t", "char16_t", "char32_t", "Boolean", "NSZone"};
    for (size_t i = 0; i < sizeof odd / sizeof odd[0]; i++) if (sv_eq_cstr(name, odd[i])) return true;
    return false;
}

static const char *alias_name(Draft *d, const CrEntity *alias) {
    const CrAttrs *a = &alias->attrs;
    if (a->odd || a->unavailable || a->newtype || a->bridged || a->swift_private) return NULL;
    if (a->swift_name) {
        const char *outer, *inner;
        return hd_split_swift_name(d->h->arena, a->swift_name, &outer, &inner) ? a->swift_name : NULL;
    }
    return one_printf(d->h->arena, "%.*s", (int)alias->name.len, alias->name.ptr);
}

static const char *newtype_name(Draft *d, const CrEntity *alias) {
    const CrAttrs *a = &alias->attrs;
    if (a->odd || a->unavailable || a->bridged || a->swift_private) return NULL;
    if (a->swift_name) {
        const char *outer, *inner;
        return hd_split_swift_name(d->h->arena, a->swift_name, &outer, &inner) ? a->swift_name : NULL;
    }
    return one_printf(d->h->arena, "%.*s", (int)alias->name.len, alias->name.ptr);
}

/* An enum of a project, under the name that Swift gives it. NULL: none that is understood. */
static const char *enum_name(Draft *d, CrEnum *e) {
    (void)cr_complete_enum(d->h->reader, e);                          /* the name may stand behind its body */
    const CrEntity *alias = e->alias;
    const char *renamed = e->attrs.swift_name ? e->attrs.swift_name : alias ? alias->attrs.swift_name : NULL;
    if (renamed) {
        const char *outer, *inner;
        return hd_split_swift_name(d->h->arena, renamed, &outer, &inner) ? renamed : NULL;
    }
    return e->tag.len ? one_printf(d->h->arena, "%.*s", (int)e->tag.len, e->tag.ptr) : alias ? alias_name(d, alias) : NULL;
}

static bool hd_function(Draft *d, OneText *out, const CrType *f, Place inside) {
    if (f->variadic) return hd_no(d, "a pointer to a function with any arguments");
    one_text(out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        const CrType *t = f->params[i].type;
        if (i) one_text(out, ", ");
        /* `noescape` says nothing in here. */
        if (cr_plain(t)->kind == CR_BLOCK && hd_null_of(t) == CR_NONNULL) one_text(out, "@escaping ");
        if (!hd_type(d, out, t, inside)) return false;
    }
    one_text(out, ") -> ");
    if (f->to->kind == CR_BLOCK && f->to->null == CR_NULL_NONE) return hd_no(d, "a block that gives a block");
    return cr_plain(f->to)->kind == CR_VOID ? (one_text(out, "Void"), true) : hd_type(d, out, f->to, inside);
}

/* Header imports are opened before the file scopes are settled. Only use a
 * definition from a system module that the source actually imports. */
static bool imports_record_module(const Header *h, SdkModuleId module) {
    const OneModule *m = h->cx->module;
    for (uint32_t i = 0; i < m->file_count; i++) {
        const SourceFile *file = m->files[i].source;
        for (uint32_t j = 0; file && j < file->decl_count; j++) {
            const AstDecl *d = file->decls[j];
            if (d->kind != DECL_IMPORT || d->as.import_decl.import_kind.len) continue;
            const SdkModuleId id = sdk_find_module(h->sdk, d->as.import_decl.path);
            if (!id) continue;
            const SdkIds reach = sdk_module_reach(h->sdk, id);
            for (uint32_t k = 0; k < reach.count; k++) if (reach.ids[k] == module) return true;
        }
    }
    return false;
}

/* A tag and its kind identify a forward declaration. Never guess between
 * definitions, or complete a pointer with a typedef of another tag. */
static SdkDeclId imported_record(Header *h, const CrRecord *rec) {
    if (!h->sdk || !rec->tag.len) return SDK_NONE;
    const SdkIds ids = sdk_by_c_name(h->sdk, rec->tag);
    const SdkForeignKind kind = rec->is_union ? SDK_FOREIGN_UNION : SDK_FOREIGN_STRUCT;
    SdkDeclId found = SDK_NONE;
    for (uint32_t i = 0; i < ids.count; i++) {
        SdkForeign f;
        SdkDecl d;
        if (!sdk_foreign(h->sdk, ids.ids[i], &f) || f.kind != kind || !f.align ||
            !sdk_decl(h->sdk, ids.ids[i], &d) || d.kind != DECL_STRUCT || !imports_record_module(h, d.module)) continue;
        const char *prefix = rec->is_union ? "union " : "struct ";
        if (strncmp(f.c_type, prefix, strlen(prefix)) || !sv_eq_cstr(rec->tag, f.c_type + strlen(prefix))) continue;
        if (found && found != ids.ids[i]) return SDK_NONE;
        found = ids.ids[i];
    }
    return found;
}

static const char *external_complete_record(Draft *d, const CrRecord *rec);

/* Without the mark for null. */
static bool swift_pointer(Draft *d, OneText *out, const CrType *pointer, Place at) {
    const CrType *to = pointer->to, *plain = cr_plain(to);
    const bool is_const = is_const_type(to);
    if (plain->kind == CR_FUNCTION) {
        one_text(out, "@convention(c) ");
        return hd_function(d, out, plain, AT_C_FUNCTION);
    }
    if (plain->kind == CR_VOID) {
        one_text(out, is_const ? "UnsafeRawPointer" : "UnsafeMutableRawPointer");
        return true;
    }
    if (plain->kind == CR_OBJECT) return hd_object_pointer(d, out, to, at);
    if (plain->kind == CR_BLOCK) return hd_no(d, "a pointer to a block");
    /* The one pointer that Swift wraps in a struct of its own. */
    if (d->h->sdk && to->kind == CR_ALIAS && sv_eq_cstr(to->alias->name, "NSZone") && plain->kind == CR_RECORD && !cr_complete(d->h->reader, plain->record)) {
        one_text(out, "ObjectiveC.NSZone");
        return true;
    }
    if (plain->kind == CR_RECORD && is_unnamed(plain->record)) {
        one_text(out, "OpaquePointer");
        return true;
    }
    if (plain->kind == CR_RECORD && !cr_complete(d->h->reader, plain->record)) {
        if (cr_unread(d->h->reader, plain->record)) return hd_no(d, "a record that is not understood");
        const char *ext_name = external_complete_record(d, plain->record);
        if (ext_name) {
            one_text(out, "%s<%s>", is_const ? "UnsafePointer" : "UnsafeMutablePointer", ext_name);
            return true;
        }
        one_text(out, "OpaquePointer");
        return true;
    }
    if (is_int128_type(plain)) {
        one_text(out, "OpaquePointer");
        return true;
    }
    one_text(out, is_const ? "UnsafePointer<" : "UnsafeMutablePointer<");
    if (!hd_type(d, out, to, AT_INSIDE)) return false;
    one_text(out, ">");
    return true;
}

static bool swift_array(Draft *d, OneText *out, const CrType *t) {
    if (t->no_count || !t->count || t->count > MAX_ARRAY_TUPLE) return hd_no(d, "an array without a size, or one that is too large");
    OneText element = {.arena = d->h->arena};
    if (!hd_type(d, &element, t->to, AT_INSIDE)) return false;
    one_text(out, "(");
    for (uint64_t i = 0; i < t->count; i++) one_text(out, "%s%.*s", i ? ", " : "", (int)element.count, element.items);
    one_text(out, ")");
    return true;
}

static bool swift_block(Draft *d, OneText *out, const CrType *block, Place at) {
    const bool native = hd_converts(at) || at == AT_ALIAS;
    if (!native) one_text(out, "@convention(block) ");
    return hd_function(d, out, cr_plain(block->to), native ? AT_BLOCK : AT_C_FUNCTION);
}

/* How Swift calls a type of C that the SDK has. NULL: Swift does not see it. */
static const char *sdk_type(Draft *d, StrView c_name, uint32_t kinds) {
    const char *path = hd_sdk_path(d->h, hd_sdk_find(d->h, c_name, kinds));
    if (!path) hd_no(d, one_printf(d->h->arena, "a type that the SDK does not show to Swift, `%.*s`", (int)c_name.len, c_name.ptr));
    return path;
}

/* `enum { A } x;`: x is a number. */
static bool is_plain_unnamed(const CrEnum *e) {
    const CrAttrs *a = &e->attrs;
    return !e->tag.len && !e->alias && !a->open && !a->closed && !a->flags && !a->unavailable;
}

static bool swift_plain(Draft *d, OneText *out, const CrType *t, Place at) {
    static const char *const numbers[] = {"CChar", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int", "UInt", "Int64",
                                          "UInt64", "Float16", "Float", "Double", "Double"};
    const char *name = NULL;
    switch (t->kind) {
        case CR_BAD: return hd_no(d, t->why);
        case CR_VOID: return hd_no(d, "`void` where a value is needed");
        case CR_BOOL: name = "Bool"; break;
        case CR_INTEGER: case CR_FLOATING: name = numbers[t->number]; break;
        case CR_POINTER: return swift_pointer(d, out, t, at);
        case CR_BLOCK: return swift_block(d, out, t, at);
        case CR_FUNCTION:
            if (at != AT_ALIAS) return hd_no(d, "a function type without a pointer");
            return hd_function(d, out, t, AT_C_FUNCTION);
        case CR_ARRAY: return swift_array(d, out, t);
        case CR_VECTOR: {
            static const char *const scalars[] = {
                "Int8", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int64", "UInt64",
                "Int64", "UInt64", "Float16", "Float", "Double", NULL
            };
            const CrType *elem = cr_plain(t->to);
            const char *scalar = (elem->kind == CR_INTEGER || elem->kind == CR_FLOATING) ? scalars[elem->number] : NULL;
            if (!scalar) return hd_no(d, "a vector element type that is not supported");
            name = one_printf(d->h->arena, "SIMD%llu<%s>", (unsigned long long)t->count, scalar);
            break;
        }
        case CR_RECORD: name = record_name(d, t->record); break;
        case CR_ENUM:
            (void)cr_complete_enum(d->h->reader, t->tag);
            if (d->h->sdk && t->tag->decl && !hd_is_project(d->h, t->tag->decl) &&
                !hd_external_module(d->h, t->tag->decl) && !is_plain_unnamed(t->tag)) {
                name = sdk_type(d, t->tag->tag.len ? t->tag->tag : t->tag->alias ? t->tag->alias->name : sv_empty(),
                                1u << SDK_FOREIGN_ENUM | 1u << SDK_FOREIGN_OPTION_SET | 1u << SDK_FOREIGN_ERROR_ENUM);
                if (!name) return false;
                break;
            }
            if (!cr_complete_enum(d->h->reader, t->tag) || t->tag->attrs.swift_private ||
                t->tag->attrs.odd) return hd_no(d, "an enum that is not understood");
            if (is_plain_unnamed(t->tag)) return hd_type(d, out, t->tag->raw, at);
            if (is_ns_error_enum(d->h, t->tag, NULL)) {
                const char *err = error_struct_name(d, t->tag);
                if (!err) return hd_no(d, "an error enum without a name");
                name = one_printf(d->h->arena, "%s.Code", err);
                break;
            }
            if (t->tag->attrs.error_domain && !error_domain_name(t->tag).len) {
                return hd_no(d, "an enum that is not understood");
            }
            name = enum_name(d, t->tag);
            const char *ext = name ? hd_external_module(d->h, t->tag->decl) : NULL;
            if (ext) name = one_printf(d->h->arena, "%s.%s", ext, name);
            break;
        case CR_OBJECT: return hd_object(d, out, t, at);
        case CR_ALIAS: break;
    }
    if (!name) return hd_no(d, "a type without a name");
    one_text(out, "%s", name);
    return true;
}

bool hd_is_bool_alias(const CrType *t) {
    for (; t->kind == CR_ALIAS; t = t->to) if (sv_eq_cstr(t->alias->name, "BOOL")) return true;
    return false;
}

static bool is_project_newtype(const Draft *d, const CrEntity *alias) {
    return alias->attrs.newtype && !alias->attrs.bridged && !hd_in_system(d, alias);
}

/* A pointer that Swift sees as a class. The SDK does not mark all of its own. */
static bool hd_is_core_type(Draft *d, const CrEntity *alias) {
    if (is_project_newtype(d, alias)) return false;
    const CrType *plain = cr_plain(alias->type);
    if (plain->kind != CR_POINTER) return false;
    const CrType *to = cr_plain(plain->to);
    if (to->kind == CR_RECORD && to->record->attrs.bridged) return true;
    const StrView n = alias->name;
    const bool unmarked = hd_in_system(d, alias) && !hd_external_module(d->h, alias->decl) &&
                          n.len > 3 && !memcmp(n.ptr + n.len - 3, "Ref", 3);
    return unmarked && (to->kind == CR_VOID || (to->kind == CR_RECORD && !cr_complete(d->h->reader, to->record)));
}

/* A typedef of the SDK that Swift sees as a type of its own: `NSNotificationName`, `CGColorRef`. False: it is none, or it
 * is refused. */
static bool wrapper(Draft *d, OneText *out, const CrEntity *alias, Place at) {
    const bool core = hd_is_core_type(d, alias);
    if (!d->h->sdk || !hd_in_system(d, alias) || hd_external_module(d->h, alias->decl) || !(core || alias->attrs.newtype)) return false;
    /* What a C function gives back may be ours to release or not. */
    const bool plain = core ? at == AT_PARAM || at == AT_PROPERTY || at == AT_ELEMENT : hd_converts(at) || at == AT_ELEMENT;
    const uint32_t kinds = core
        ? (1u << SDK_FOREIGN_CF_CLASS) | (alias->type->kind == CR_ALIAS ? 1u << SDK_FOREIGN_TYPEDEF : 0u)
        : 1u << SDK_FOREIGN_NEWTYPE;
    const char *name = plain ? sdk_type(d, alias->name, kinds) : NULL;
    if (name) one_text(out, "%s", name);
    return name != NULL;
}

/* `NSTimeInterval` is an alias in Swift too. False: the image has none, or the alias stands for something of its own. */
static bool sdk_alias(Draft *d, OneText *out, const CrEntity *alias) {
    const CrKind kind = cr_plain(alias->type)->kind;
    if (!d->h->sdk || !hd_in_system(d, alias) || hd_external_module(d->h, alias->decl) ||
        kind == CR_RECORD || kind == CR_ENUM || sv_eq_cstr(alias->name, "NSUInteger")) return false;
    const char *path = hd_sdk_path(d->h, hd_sdk_find(d->h, alias->name, 1u << SDK_FOREIGN_TYPEDEF));
    if (path) one_text(out, "%s", path);
    return path != NULL;
}

/* An alias of an object: where Swift sees a value instead of the object, the alias is looked through. */
static bool object_alias(Draft *d, OneText *out, const CrType *t, Place at) {
    const CrType *plain = cr_plain(t);
    if ((hd_converts(at) || at == AT_ELEMENT) && hd_is_bridged(d, plain)) return hd_object(d, out, plain, at);
    if (sdk_alias(d, out, t->alias)) return true;
    if (hd_in_system(d, t->alias)) return hd_object(d, out, plain, at);
    const char *name = alias_name(d, t->alias);
    OneText check = {.arena = d->h->arena};
    if (!name) return hd_no(d, "an alias that is not imported");
    if (!hd_type(d, &check, t->to, AT_ALIAS)) return false;
    one_text(out, "%s", name);
    return true;
}

static bool swift_alias(Draft *d, OneText *out, const CrType *t, Place at) {
    const CrEntity *alias = t->alias;
    const char *mapped = hd_mapped_name(alias->name);
    if (mapped) { one_text(out, "%s", mapped); return true; }
    if (sv_eq_cstr(alias->name, "dispatch_block_t") && hd_converts(at)) return swift_plain(d, out, cr_plain(t), at);
    if (is_odd_alias(alias->name)) return hd_no(d, one_printf(d->h->arena, "the type `%.*s`", (int)alias->name.len, alias->name.ptr));
    if (hd_is_bool_alias(t) && hd_converts(at)) { one_text(out, "Bool"); return true; }
    if (sv_eq_cstr(alias->name, "BOOL")) { one_text(out, "ObjCBool"); return true; }
    if (is_extra_name(alias)) return swift_plain(d, out, t->to, at);
    const CrType *plain = cr_plain(t);
    if (plain->kind == CR_BLOCK && ((!hd_converts(at) && at != AT_ALIAS) || t->noescape || t->send == CR_SENDABLE)) {
        return swift_plain(d, out, plain, at);
    }
    if (wrapper(d, out, alias, at)) return true;
    if (alias->attrs.newtype && !alias->attrs.bridged && !hd_is_core_type(d, alias) && !hd_in_system(d, alias)) {
        const char *name = newtype_name(d, alias);
        OneText raw = {.arena = d->h->arena};
        if (!name) return hd_no(d, "a type with a Swift wrapper");
        if (!hd_type(d, &raw, t->to, AT_ELEMENT)) return false;
        one_text(out, "%s", name);
        return true;
    }
    if (alias->attrs.bridged || alias->attrs.newtype || hd_is_core_type(d, alias)) return hd_no(d, "a type with a Swift wrapper");
    if (alias->attrs.odd) return hd_no(d, alias->attrs.odd);
    if (plain->kind == CR_OBJECT) return object_alias(d, out, t, at);
    if (sdk_alias(d, out, alias)) return true;
    if (hd_in_system(d, alias)) {
        const char *ext = hd_external_module(d->h, alias->decl);
        if (!ext && sv_eq_cstr(alias->name, "NSUInteger")) { one_text(out, "UInt"); return true; }
        if (!ext && t->to->kind == CR_ALIAS && sv_eq_cstr(t->to->alias->name, "NSUInteger")) return hd_no(d, "an SDK alias of NSUInteger");
        const bool named = !ext && (t->to->kind == CR_RECORD || ((t->to->kind == CR_ENUM || t->to->kind == CR_VECTOR) && !d->h->sdk));
        if (!named) return t->to->kind == CR_ALIAS ? swift_alias(d, out, t->to, at) : swift_plain(d, out, t->to, at);
    }
    if (plain->kind == CR_RECORD && !record_name(d, plain->record)) return hd_no(d, "a record that is not imported");
    CrRecord *own_rec = t->to->kind == CR_RECORD && (t->to->record->alias == alias || sv_eq(t->to->record->tag, alias->name)) ? t->to->record : NULL;
    CrEnum *own = t->to->kind == CR_ENUM && (t->to->tag->alias == alias || sv_eq(t->to->tag->tag, alias->name)) ? t->to->tag : NULL;
    const char *name = NULL;
    if (own_rec) {
        name = record_name(d, own_rec);
    } else if (own && is_ns_error_enum(d->h, own, NULL)) {
        const char *err = error_struct_name(d, own);
        name = err ? one_printf(d->h->arena, "%s.Code", err) : NULL;
    } else {
        name = own ? enum_name(d, own) : alias_name(d, alias);
    }
    if (!name) return hd_no(d, "an alias that is not imported");
    /* The alias itself has to be one that gets a line. */
    OneText check = {.arena = d->h->arena};
    if (plain->kind != CR_RECORD && plain->kind != CR_ENUM && !hd_type(d, &check, t->to, AT_ALIAS)) return false;
    one_text(out, "%s", name);
    return true;
}

bool hd_is_noescape_block(const CrType *t) {
    bool noescape = false;
    for (; t; t = t->kind == CR_ALIAS ? t->to : NULL) {
        noescape |= t->noescape;
        if (t->kind == CR_BLOCK) return noescape;
    }
    return false;
}

bool hd_type(Draft *d, OneText *out, const CrType *t, Place at) {
    if (t->is_atomic) return hd_no(d, "an atomic type");
    const CrType *plain = cr_plain(t);
    const bool is_newtype = t->kind == CR_ALIAS && t->alias->attrs.newtype && !t->alias->attrs.bridged && !hd_is_core_type(d, t->alias);
    const bool nullable = !is_newtype && (plain->kind == CR_POINTER || plain->kind == CR_BLOCK || plain->kind == CR_OBJECT);
    const CrNull null = hd_null_of(t);
    /* A constant string is taken for one that is there. */
    const bool text = at == AT_STORAGE && plain->kind == CR_OBJECT && sv_eq_cstr(plain->name, "NSString");
    const bool marked = nullable && null != CR_NONNULL && at != AT_ALIAS && at != AT_ELEMENT && at != AT_ARGUMENT && !text;
    const char *mark = !marked ? "" : null == CR_NULLABLE || at >= AT_INSIDE ? "?" : "!";
    OneText inner = {.arena = d->h->arena};
    if (!(t->kind == CR_ALIAS ? swift_alias(d, &inner, t, at) : swift_plain(d, &inner, t, at))) return false;
    const bool any = inner.count > 4 && !memcmp(inner.items, "any ", 4);
    const bool arrow = any || (inner.count && (inner.items[0] == '(' || inner.items[0] == '@') && plain->kind != CR_ARRAY);
    const bool callable = plain->kind == CR_BLOCK || (arrow && cr_is_function_pointer(plain));
    const char *send = callable && t->send == CR_SENDABLE ? "@Sendable " : "";
    if (at == AT_PARAM && plain->kind == CR_BLOCK && !marked && !t->noescape) one_text(out, "@escaping ");
    one_text(out, marked && arrow ? "(%s%.*s)%s" : "%s%.*s%s", send, (int)inner.count, inner.items, mark);
    return true;
}

/* ---- Records ---- */

/* A record with a block in it cannot be copied byte by byte, and is not imported. */
/* Each record is looked at once, however deep it lies in others. */
static bool holds_object(CrReader *r, const CrType *t) {
    t = cr_plain(t);
    if (t->kind == CR_ARRAY) return holds_object(r, t->to);
    if (t->kind == CR_BLOCK || t->kind == CR_OBJECT) return true;
    if (t->kind != CR_RECORD || !cr_complete(r, t->record)) return false;
    CrRecord *rec = t->record;
    if (rec->objects) return rec->objects == CR_OBJECTS;
    rec->objects = CR_NO_OBJECTS; /* a record inside itself is an error of the header, and must end here */
    for (uint32_t i = 0; i < rec->field_count; i++)
        if (holds_object(r, rec->fields[i].type)) { rec->objects = CR_OBJECTS; return true; }
    return false;
}



/* Stock lets it be used behind `#available`. */
bool hd_is_newer(const Header *h, const CrAttrs *a) { return a->introduced > h->cx->options->min_os; }
const char hd_newer[] = "newer than the oldest system that is supported", hd_hidden[] = "not for Swift";

/* A record of ours has a name only if all of it can be written: whoever mentions one that has none is left out too. */
static const char *record_name(Draft *d, CrRecord *rec) {
    if (rec->refused) { hd_no(d, rec->refused); return NULL; }
    if (rec->swift) return rec->swift;
    if (!cr_complete(d->h->reader, rec)) { hd_no(d, "a record without a definition"); return NULL; }
    if (d->h->sdk && !hd_is_project(d->h, rec->decl) && !hd_external_module(d->h, rec->decl)) {
        const StrView c_name = rec->tag.len ? rec->tag : rec->alias ? rec->alias->name : sv_empty();
        return rec->swift = sdk_type(d, c_name, 1u << SDK_FOREIGN_STRUCT | 1u << SDK_FOREIGN_UNION);
    }
    const CrAttrs *alias = rec->alias ? &rec->alias->attrs : &rec->attrs;
    const char *renamed = rec->attrs.swift_name ? rec->attrs.swift_name : alias->swift_name;
    const char *why = rec->attrs.odd ? rec->attrs.odd : alias->odd ? alias->odd : NULL;
    if (rec->attrs.unavailable || alias->unavailable || rec->attrs.swift_private || alias->swift_private) why = "not for Swift";
    if (renamed) {
        const char *outer, *inner;
        if (!hd_split_swift_name(d->h->arena, renamed, &outer, &inner)) why = "a Swift name inside another type";
    }
    if (is_unnamed(rec)) why = "a record without a name";
    if (hd_is_newer(d->h, &rec->attrs) || hd_is_newer(d->h, alias)) why = hd_newer;
    const StrView name = rec->tag.len ? rec->tag : rec->alias ? rec->alias->name : sv_empty();
    const char *ext = hd_external_module(d->h, rec->decl);
    const char *base = renamed ? renamed : one_printf(d->h->arena, "%.*s", (int)name.len, name.ptr);
    rec->swift = ext ? one_printf(d->h->arena, "%s.%s", ext, base) : base;
    /* Set before the fields are looked at: they may point back. */
    if (hd_is_project(d->h, rec->decl) && (rec->attrs.sendable || alias->sendable)) why = "an attribute about Sendable";
    if (!why && hd_is_project(d->h, rec->decl)) {
        Draft fields = {.h = d->h, .text = {.arena = d->h->arena}};
        for (uint32_t i = 0; i < rec->field_count && !fields.why; i++) {
            const CrType *t = rec->fields[i].type, *plain = cr_plain(t);
            if (holds_object(d->h->reader, t)) (void)hd_no(&fields, "a record that holds objects");
            else if (rec->fields[i].attrs.odd) (void)hd_no(&fields, rec->fields[i].attrs.odd);
            else if (is_omitted_field(t) || (plain->kind == CR_ARRAY && plain->no_count)) continue;
            else if (!(plain->kind == CR_RECORD && is_unnamed(plain->record))) (void)hd_type(&fields, &fields.text, t, AT_STORAGE);
        }
        why = fields.why;
    }
    if (why) {
        rec->refused = why;
        hd_no(d, why);
        return NULL;
    }
    return rec->swift;
}

static bool write_record(Draft *d, CrRecord *rec, const char *path, const char *name);

typedef struct FieldText { const char *name, *label, *type; bool hidden; } FieldText;

static bool write_field(Draft *d, const CrField *f, uint32_t index, const char *path, FieldText *out) {
    Arena *a = d->h->arena;
    const CrType *plain = cr_plain(f->type);
    OneText type = {.arena = a};
    if (hd_is_newer(d->h, &f->attrs)) return hd_no(d, hd_newer);
    if (f->attrs.swift_name && strpbrk(f->attrs.swift_name, ".(:")) return hd_no(d, "a field with a Swift name that is not plain");
    out->hidden = !f->name.len;
    if (f->attrs.swift_name) out->name = f->attrs.swift_name;
    else if (f->name.len) out->name = one_printf(a, "%s%.*s", f->attrs.swift_private ? "__" : "", (int)f->name.len, f->name.ptr);
    else out->name = one_printf(a, "__Anonymous_field%u", index);
    out->label = f->name.len ? out->name : one_printf(a, "_ %s", out->name);
    if (strchr(out->name, '$')) return hd_no(d, "a name with `$`");
    if (plain->kind == CR_RECORD && is_unnamed(plain->record)) {
        const char *inner = one_printf(a, "__Unnamed_%s_%s", plain->record->is_union ? "union" : "struct", out->name);
        if (f->type->kind != CR_RECORD || !write_record(d, plain->record, one_printf(a, "%s.%s", path, inner), inner)) return false;
        one_text(&type, "%s.%s", path, inner);
    } else if (!hd_type(d, &type, f->type, AT_STORAGE)) {
        return false;
    }
    out->type = one_printf(a, "%.*s", (int)type.count, type.items);
    return true;
}

/* Behind a dot, `Type` and `Protocol` mean something else. */
const char *hd_quoted_member(Arena *arena, const char *name) {
    const bool special = !strcmp(name, "Type") || !strcmp(name, "Protocol");
    return special ? one_printf(arena, "`%s`", name) : hd_quoted(arena, sv_from_cstr(name));
}

static bool encode_record_or_128(Header *h, OneText *out, CrRecord *rec, uint32_t depth);

static bool encode_field_or_128(Header *h, OneText *out, const CrField *f, uint32_t depth) {
    if (depth > 32 || out->count > 16384) return false;
    if (f->is_bits) { one_text(out, "b%u", f->bits); return true; }
    const CrType *p = cr_plain(f->type);
    if (is_omitted_field(f->type)) {
        uint64_t size = 0;
        uint32_t align = 0;
        if (!cr_layout(h->reader, f->type, &size, &align)) return false;
        one_text(out, "b%llu", (unsigned long long)(size * 8));
        return true;
    }
    if (p->kind == CR_POINTER && is_int128_type(p->to)) {
        one_text(out, "^?");
        return true;
    }
    if (p->kind == CR_RECORD) return encode_record_or_128(h, out, p->record, depth + 1);
    if (p->kind == CR_ARRAY && !p->no_count) {
        const char *enc = hd_type_encoding(h, f->type);
        if (enc && *enc) { one_text(out, "%s", enc); return true; }
        one_text(out, "[%llu", (unsigned long long)p->count);
        CrField elem = {.type = p->to};
        if (!encode_field_or_128(h, out, &elem, depth + 1)) return false;
        one_text(out, "]");
        return true;
    }
    const char *enc = hd_type_encoding(h, f->type);
    if (!enc || !*enc) return false;
    one_text(out, "%s", enc);
    return true;
}

static bool encode_record_or_128(Header *h, OneText *out, CrRecord *rec, uint32_t depth) {
    if (depth > 32 || out->count > 16384) return false;
    const char *ends = rec->is_union ? "()" : "{}";
    const StrView tag = rec->tag.len ? rec->tag : sv_from_cstr("?");
    one_text(out, "%c%.*s=", ends[0], (int)tag.len, tag.ptr);
    if (!cr_complete(h->reader, rec)) {
        if (cr_unread(h->reader, rec)) return false;
        one_text(out, "%c", ends[1]);
        return true;
    }
    for (uint32_t i = 0; i < rec->field_count; i++) {
        if (!encode_field_or_128(h, out, &rec->fields[i], depth + 1)) return false;
    }
    one_text(out, "%c", ends[1]);
    return true;
}

static void write_var(Draft *d, const CrField *f, uint64_t base, const FieldText *text, bool with_enc, bool shared) {
    if (f->attrs.unavailable) one_text(&d->text, "@available(*, unavailable) ");
    one_text(&d->text, "public var %s: %s\n", hd_quoted_member(d->h->arena, text->name), text->type);
    HeaderFact *fact = hd_fact(d, SDK_FOREIGN_FIELD, f->name, DCL_C);
    fact->f.c_type = hd_c_type(d->h, f->type);
    if (with_enc) {
        const char *enc = f->is_bits ? one_printf(d->h->arena, "b%u", f->bits) : hd_type_encoding(d->h, f->type);
        if (!enc || !*enc) {
            OneText buf = {.arena = d->h->cx && d->h->cx->scratch ? d->h->cx->scratch : d->h->arena};
            if (encode_field_or_128(d->h, &buf, f, 0) && buf.count) {
                enc = one_printf(d->h->arena, "%.*s", (int)buf.count, buf.items);
            } else {
                enc = "";
            }
        }
        fact->f.encoding = enc;
    }
    set_layout(d, fact, f->type);
    const uint64_t at = base + f->offset;
    fact->f.offset = (uint32_t)(f->is_bits ? at : at / 8);
    fact->f.bits = f->bits;
    if (f->is_bits) fact->f.flags |= SDK_FOREIGN_BITFIELD;
    fact->shared = shared;
}

/* The fields of a record without a name are also fields of the one around it. */
static bool write_promoted(Draft *d, const CrRecord *rec, uint64_t base, bool with_enc, bool shared) {
    shared |= rec->is_union;
    for (uint32_t i = 0; i < rec->field_count; i++) {
        const CrField *f = &rec->fields[i];
        OneText type = {.arena = d->h->arena};
        if (!f->name.len && f->is_bits) continue;
        if (is_omitted_field(f->type)) continue;
        if (cr_plain(f->type)->kind == CR_RECORD && is_unnamed(cr_plain(f->type)->record)) {
            if (!write_promoted(d, cr_plain(f->type)->record, base + f->offset, with_enc, shared)) return false;
            continue;
        }
        if (!f->name.len) {
            return hd_no(d, "records without names in one another");
        }
        if (!hd_type(d, &type, f->type, AT_STORAGE)) return false;
        const FieldText text = {.name = one_printf(d->h->arena, "%.*s", (int)f->name.len, f->name.ptr),
                                .type = one_printf(d->h->arena, "%.*s", (int)type.count, type.items)};
        write_var(d, f, base, &text, with_enc, shared);
    }
    return true;
}

static bool starts_as_zero(const CrRecord *rec) {
    for (uint32_t i = 0; i < rec->field_count; i++) {
        const CrType *t = rec->fields[i].type;
        if (is_omitted_field(t)) continue;
        if (cr_plain(t)->kind == CR_POINTER && hd_null_of(t) == CR_NONNULL) return false;
    }
    return true;
}

static void write_inits(Draft *d, const CrRecord *rec, const FieldText *fields, bool flexible, bool omitted) {
    if (starts_as_zero(rec)) {
        one_text(&d->text, "public init()\n");
        hd_nothing(d);
    }
    if (flexible || omitted) return;
    OneText all = {.arena = d->h->arena};
    uint32_t count = 0;
    for (uint32_t i = 0; i < rec->field_count; i++) {
        if (!fields[i].name) continue;
        if (rec->is_union && !rec->fields[i].is_bits) {
            one_text(&d->text, "public init(%s: %s)\n", fields[i].label, fields[i].type);
            hd_nothing(d);
        }
        one_text(&all, "%s%s: %s", count++ ? ", " : "", fields[i].label, fields[i].type);
    }
    if (!count || rec->is_union) return;
    one_text(&d->text, "public init(%.*s)\n", (int)all.count, all.items);
    hd_nothing(d);
}

static bool write_record(Draft *d, CrRecord *rec, const char *path, const char *name) {
    const char *outer = NULL, *inner = name;
    const bool nested = hd_split_swift_name(d->h->arena, name, &outer, &inner) && outer != NULL;
    const char *shown = hd_quoted(d->h->arena, sv_from_cstr(nested ? inner : name));
    const StrView c_name = rec->tag.len ? rec->tag : rec->alias ? rec->alias->name : sv_empty();
    CrType self = {.kind = CR_RECORD, .record = rec};
    if (!cr_complete(d->h->reader, rec)) return hd_no(d, "a record without a definition");
    if (nested) {
        one_text(&d->text, "extension %s {\n", outer);
        hd_open_fact(d);
    }
    one_text(&d->text, "public struct %s {\n", shown);
    HeaderFact *fact = hd_fact(d, rec->is_union ? SDK_FOREIGN_UNION : SDK_FOREIGN_STRUCT, c_name, DCL_C);
    fact->f.c_type = hd_c_type(d->h, &self);
    fact->f.encoding = hd_record_encoding(d->h, rec);
    if (!*fact->f.encoding) {
        OneText buf = {.arena = d->h->cx && d->h->cx->scratch ? d->h->cx->scratch : d->h->arena};
        if (encode_record_or_128(d->h, &buf, rec, 0) && buf.count) {
            fact->f.encoding = one_printf(d->h->arena, "%.*s", (int)buf.count, buf.items);
        }
    }
    const bool with_enc = *fact->f.encoding != '\0';
    set_layout(d, fact, &self);
    if (d->why) return false;
    /* The inits come first and need the types, so the fields are written aside. */
    Draft body = {.h = d->h, .text = {.arena = d->h->arena}};
    FieldText *fields = ONE_NEW_N(d->h->arena, FieldText, rec->field_count + 1);
    bool flexible = false, omitted = false;
    for (uint32_t i = 0; i < rec->field_count; i++) {
        const CrField *f = &rec->fields[i];
        if (!f->name.len && f->is_bits) continue;
        if (is_omitted_field(f->type)) { omitted = true; continue; }
        if (cr_plain(f->type)->kind == CR_ARRAY && cr_plain(f->type)->no_count) { flexible = true; continue; }
        if (!write_field(&body, f, i, path, &fields[i])) return hd_no(d, body.why);
        if (!fields[i].hidden) write_var(&body, f, 0, &fields[i], with_enc, rec->is_union);
        else if (!write_promoted(&body, cr_plain(f->type)->record, f->offset, with_enc, rec->is_union)) return hd_no(d, body.why);
    }
    if (body.why) return hd_no(d, body.why);
    write_inits(d, rec, fields, flexible, omitted);
    one_text_sv(&d->text, sv_make(body.text.items, body.text.count));
    for (uint32_t i = 0; i < body.facts.count; i++) *ONE_PUSH(d->h->arena, &d->facts) = body.facts.items[i];
    one_text(&d->text, nested ? "}\n}\n" : "}\n");
    return true;
}

/* Repeated definitions of a C tag describe one Swift type. Check the
 * record layout and each named field before sharing the imported identity. */
static const char *same_record(Header *h, const CrRecord *rec, const SdkForeign *local) {
    const SdkDeclId id = imported_record(h, rec);
    SdkDecl d;
    SdkForeign f;
    if (!id || !sdk_decl(h->sdk, id, &d) || !sdk_foreign(h->sdk, id, &f) || f.kind != local->kind ||
        strcmp(d.name, rec->swift) || f.size != local->size || f.align != local->align ||
        !*f.encoding || !local->encoding || strcmp(f.encoding, local->encoding)) return NULL;
    uint32_t fields = 0;
    for (uint32_t i = 0; i < d.members.count; i++) {
        SdkForeign field;
        if (!sdk_foreign(h->sdk, d.members.ids[i], &field) || field.kind != SDK_FOREIGN_FIELD) continue;
        bool matches = false;
        for (uint32_t j = 0; j < rec->field_count; j++) {
            const CrField *here = &rec->fields[j];
            if (here->is_bits || !sv_eq_cstr(here->name, field.c_name)) continue;
            matches = here->offset == 8ull * field.offset && !strcmp(hd_c_type(h, here->type), field.c_type);
            break;
        }
        if (!matches) return NULL;
        fields++;
    }
    return fields && fields == rec->field_count ? hd_sdk_path(h, id) : NULL;
}

static void add_record(Header *h, CrRecord *rec) {
    if (is_unnamed(rec) || rec->seen) return;
    rec->seen = true;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const StrView name = rec->tag.len ? rec->tag : rec->alias->name;
    if (record_name(&d, rec) && write_record(&d, rec, rec->swift, rec->swift) &&
        !d.why && d.facts.count && d.facts.items[0]) {
        const SdkForeign *local = &d.facts.items[0]->f;
        const char *shared = same_record(h, rec, local);
        if (shared) {
            d = (Draft){.h = h, .text = {.arena = h->arena}};
            one_text(&d.text, "public typealias %s = %s\n", hd_quoted(h->arena, name), shared);
            HeaderFact *alias = hd_fact(&d, SDK_FOREIGN_TYPEDEF, name, DCL_C);
            alias->f.c_type = local->c_type;
            alias->f.size = local->size;
            alias->f.align = local->align;
        }
    }
    if (d.why && !rec->refused) rec->refused = d.why;
    (void)hd_finish(&d, name);
}

/* ---- Names of constants ---- */

/* The end of the word at `at`: "HTTPServer" is "HTTP", "Server"; digits belong to the word in front of them. */
static uint32_t word_end(StrView s, uint32_t at) {
    uint32_t i = at;
    if (i < s.len && !isalnum((unsigned char)s.ptr[i])) return i + 1;
    if (i < s.len && isupper((unsigned char)s.ptr[i])) {
        while (i < s.len && isupper((unsigned char)s.ptr[i])) i++;
        if (i - at > 1 && i < s.len && islower((unsigned char)s.ptr[i])) return i - 1;
    }
    while (i < s.len && isalnum((unsigned char)s.ptr[i]) && !isupper((unsigned char)s.ptr[i])) i++;
    return i > at ? i : at + 1;
}

/* Whether something that can be a name is left behind the first `at` characters. */
static bool leaves_name(StrView s, uint32_t at) { return at < s.len && !isdigit((unsigned char)s.ptr[at]); }

/* The length of the words that both start with, within the first `limit` characters. A prefix that would leave something
 * that is no name is one word shorter, unless it is for a `whole` name. */
static uint32_t common_words(StrView a, StrView b, uint32_t limit, bool whole) {
    uint32_t common = 0;
    for (uint32_t at = 0; at < limit && at < a.len && at < b.len;) {
        const uint32_t ea = word_end(a, at), eb = word_end(b, at);
        if (ea != eb || memcmp(a.ptr + at, b.ptr + at, ea - at) != 0) break;
        at = ea;
        if (whole || (leaves_name(a, at) && leaves_name(b, at))) common = at;
    }
    return common;
}

static bool ends_with(StrView s, StrView with) {
    return s.len >= with.len && !memcmp(s.ptr + s.len - with.len, with.ptr, with.len);
}

/* The words that a constant has in common with the name of its enum, which may be the plural: `Statuses`, `StatusOK`. */
static uint32_t common_with_enum(StrView constant, StrView name) {
    const uint32_t common = common_words(constant, name, name.len, true);
    if (common == constant.len || !name.len || name.ptr[name.len - 1] != 's') return common;
    const uint32_t end = word_end(constant, common), more = end < constant.len ? end : constant.len;
    StrView word = sv_make(constant.ptr + common, more - common), one = sv_make(name.ptr, name.len - 1);
    if (ends_with(one, word)) return more;
    if (!one.len || one.ptr[one.len - 1] != 'e') return common;
    one.len--;
    if (ends_with(one, word)) return more;
    if (!one.len || one.ptr[one.len - 1] != 'i' || word.ptr[word.len - 1] != 'y') return common;
    one.len--;
    word.len--;
    return ends_with(one, word) ? more : common;
}

/* How much of the front of every constant repeats the name of the enum. UINT32_MAX: not known. */
static uint32_t shared_prefix(const CrEnum *e, StrView name) {
    StrView common = sv_empty(), first = sv_empty();
    bool any = false;
    for (uint32_t i = 0; i < e->case_count; i++) {
        if (e->cases[i]->attrs.swift_name) continue;
        if (e->cases[i]->attrs.unavailable || e->cases[i]->attrs.odd) return UINT32_MAX;
        const StrView c = e->cases[i]->name;
        if (!any) common = first = c;
        else common.len = common_words(first, c, common.len, false);
        any = true;
    }
    if (!any || !common.len) return 0;
    /* The `k` of `kConstant` goes in any case. */
    const uint32_t k = common.ptr[0] == 'k' && common.len > 1 && isupper((unsigned char)common.ptr[1]);
    return k + common_with_enum(sv_make(common.ptr + k, common.len - k), name);
}

static bool is_plural(const char *p, uint32_t left) {                     /* "IDs", "URLs" */
    return left && p[0] == 's' && (left == 1 || !islower((unsigned char)p[1]));
}

/* "HTTPServer" -> "httpServer", "First" -> "first", "IDs" -> "ids"; what has no lower case at all stays. */
static const char *lower_first(Arena *arena, StrView s) {
    char *out = one_printf(arena, "%.*s", (int)s.len, s.ptr);
    bool any_lower = false;
    for (uint32_t i = 0; i < s.len; i++) any_lower |= islower((unsigned char)s.ptr[i]) != 0;
    if (!any_lower || !isupper((unsigned char)out[0])) return out;
    out[0] = (char)tolower((unsigned char)out[0]);
    for (uint32_t i = 1; i < s.len && isupper((unsigned char)s.ptr[i]); i++) {
        const bool last = i + 1 < s.len && isalpha((unsigned char)s.ptr[i + 1]) && !isupper((unsigned char)s.ptr[i + 1]);
        if (last && !is_plural(s.ptr + i + 1, s.len - i - 1)) break;
        out[i] = (char)tolower((unsigned char)out[i]);
    }
    return out;
}

/* Whether stripping leading underscores from every case after `prefix` leaves an identifier (not empty or digit-led). */
static bool strip_prefix_underscore(const CrEnum *e, uint32_t prefix) {
    if (!e || !prefix) return false;
    for (uint32_t i = 0; i < e->case_count; i++) {
        const CrEntity *c = e->cases[i];
        if (c->attrs.swift_name || prefix >= c->name.len) continue;
        StrView left = sv_make(c->name.ptr + prefix, c->name.len - prefix);
        if (!left.len || left.ptr[0] != '_') continue;
        while (left.len && left.ptr[0] == '_') left = sv_make(left.ptr + 1, left.len - 1);
        if (!left.len || isdigit((unsigned char)left.ptr[0])) return false;
    }
    return true;
}

/* NULL: not known. */
static const char *constant_name(Draft *d, const CrEnum *e, const CrEntity *c, uint32_t prefix) {
    Arena *a = d->h->arena;
    if (hd_is_newer(d->h, &c->attrs)) { hd_no(d, hd_newer); return NULL; }
    if (c->attrs.swift_private || prefix == UINT32_MAX) { hd_no(d, "the names of its constants"); return NULL; }
    if (c->attrs.swift_name) {
        if (strpbrk(c->attrs.swift_name, ".(:")) { hd_no(d, "a constant that is named into another type"); return NULL; }
        return hd_quoted(a, sv_from_cstr(c->attrs.swift_name));
    }
    StrView left = sv_make(c->name.ptr + prefix, c->name.len - prefix);
    if (prefix && left.len > 1 && left.ptr[0] == '_' && strip_prefix_underscore(e, prefix)) {
        left = sv_make(left.ptr + 1, left.len - 1);
    }
    if (prefix && (!left.len || isdigit((unsigned char)left.ptr[0]))) { hd_no(d, "the names of its constants"); return NULL; }
    return hd_quoted(a, sv_from_cstr(prefix ? lower_first(a, left) : one_printf(a, "%.*s", (int)left.len, left.ptr)));
}

/* ---- Enums ---- */

static const char *const number_names[] = {"CChar", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int", "UInt",
                                           "Int64", "UInt64", "Float16", "Float", "Double", "Double"};

static HeaderFact *constant_fact(Draft *d, const CrEntity *c, SdkForeignKind kind) {
    HeaderFact *f = hd_fact(d, kind, c->name, DCL_C);
    f->f.c_type = hd_c_type(d->h, c->of->raw);
    set_layout(d, f, c->of->raw);
    f->f.value_kind = 1;
    f->f.int_value = (int64_t)c->value.bits;
    f->entity = c;
    return f;
}

/* By constant: an earlier one has the same value. */
static const bool *repeated_values(Arena *arena, const CrEnum *e) {
    uint32_t cap = 16;
    while (cap < (uint64_t)e->case_count * 2) cap *= 2;
    uint32_t *slots = ONE_NEW_N(arena, uint32_t, cap);                /* index + 1 */
    bool *repeated = ONE_NEW_N(arena, bool, e->case_count);
    for (uint32_t i = 0; i < e->case_count; i++) {
        const uint64_t bits = e->cases[i]->value.bits;
        uint32_t at = (uint32_t)(bits * UINT64_C(0x9E3779B97F4A7C15) >> 32) & (cap - 1);
        while (slots[at] && e->cases[slots[at] - 1]->value.bits != bits) at = (at + 1) & (cap - 1);
        repeated[i] = slots[at] != 0;
        if (!slots[at]) slots[at] = i + 1;
    }
    return repeated;
}

static void write_value(Draft *d, const CrValue *v) {
    if (cr_is_signed(v->type)) one_text(&d->text, "%lld", (long long)v->bits);
    else one_text(&d->text, "%llu", (unsigned long long)v->bits);
}

static void write_cases(Draft *d, const CrEnum *e, const char *name, const char *raw, uint32_t prefix) {
    one_text(&d->text, HD_MIRRORED "public init?(rawValue: %s)\n" HD_MIRRORED "public var rawValue: %s { get }\n", raw, raw);
    hd_nothing(d);
    hd_nothing(d);
    const bool *repeated = repeated_values(d->h->arena, e);
    for (uint32_t i = 0; i < e->case_count && !d->why; i++) {
        const char *own = constant_name(d, e, e->cases[i], prefix);
        if (!own) return;
        if (repeated[i]) {
            one_text(&d->text, "public static var %s: %s { get }\n", own, name);
        } else {
            one_text(&d->text, "case %s = ", own);
            write_value(d, &e->cases[i]->value);
            one_text(&d->text, "\n");
        }
        (void)constant_fact(d, e->cases[i], SDK_FOREIGN_ENUM_CASE);
    }
}

static void write_options(Draft *d, const CrEnum *e, const char *name, const char *raw, uint32_t prefix) {
    one_text(&d->text, "public init(rawValue: %s)\n" HD_MIRRORED "public let rawValue: %s\n", raw, raw);
    hd_nothing(d);
    hd_nothing(d);
    for (uint32_t i = 0; i < e->case_count && !d->why; i++) {
        if (!e->cases[i]->value.bits) continue;                         /* `[]` in Swift */
        const char *own = constant_name(d, e, e->cases[i], prefix);
        if (!own) return;
        one_text(&d->text, "public static var %s: %s { get }\n", own, name);
        (void)constant_fact(d, e->cases[i], SDK_FOREIGN_CONSTANT);
    }
}

static void write_loose_constants(Header *h, const CrEnum *e, const char *type) {
    const CrType *raw = cr_plain(e->raw);
    if (raw->kind != CR_INTEGER) {
        for (uint32_t i = 0; i < e->case_count; i++) hd_leave_out(h, e->cases[i]->name, "the type of an enum");
        return;
    }
    for (uint32_t i = 0; i < e->case_count; i++) {
        const CrEntity *c = e->cases[i];
        Draft d = {.h = h, .text = {.arena = h->arena}};
        const char *own = constant_name(&d, e, c, 0);
        const bool any = c->value.type == CR_INT && !e->fixed && e->alone;
        const char *swift = type ? type : any ? "Int" : number_names[raw->number];
        if (own) one_text(&d.text, "public var %s: %s { get }\n", own, swift);
        (void)constant_fact(&d, c, SDK_FOREIGN_CONSTANT);
        if (c->attrs.unavailable || c->attrs.odd) hd_no(&d, "a constant that is not for Swift");
        (void)hd_finish(&d, c->name);
    }
}

static void add_ns_error_enum(Header *h, CrEnum *e, StrView c_name, StrView domain) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const CrEntity *alias = e->alias;
    const CrType *raw = cr_plain(e->raw);
    const char *own = error_struct_name(&d, e);
    const CrAttrs *a = &e->attrs;
    if (!own || a->swift_private || a->flags || a->odd || a->unavailable || a->sendable ||
        (alias && (alias->attrs.odd || alias->attrs.swift_private || alias->attrs.unavailable ||
                   alias->attrs.sendable))) {
        hd_no(&d, "an enum with attributes that are not understood");
    } else if (raw->kind != CR_INTEGER) {
        hd_no(&d, "the type of an enum");
    } else if (hd_is_newer(h, a) || (alias && hd_is_newer(h, &alias->attrs))) {
        hd_no(&d, hd_newer);
    }
    if (d.why) {
        (void)hd_finish(&d, c_name);
        for (uint32_t i = 0; i < e->case_count; i++) hd_leave_out(h, e->cases[i]->name, d.why);
        return;
    }
    OneText number = {.arena = h->arena};
    (void)hd_type(&d, &number, e->raw, AT_INSIDE);
    const char *raw_name = one_printf(h->arena, "%.*s", (int)number.count, number.items ? number.items : "");
    const uint32_t prefix = shared_prefix(e, c_name);
    const char *outer = NULL, *inner = own;
    const bool nested = hd_split_swift_name(h->arena, own, &outer, &inner) && outer != NULL;
    const char *decl_name = hd_quoted(h->arena, sv_from_cstr(nested ? inner : own));
    const char *full_name = own;
    const char *code_type = one_printf(h->arena, "%s.Code", full_name);
    const char *dom_str = one_printf(h->arena, "%.*s", (int)domain.len, domain.ptr);
    if (nested) {
        one_text(&d.text, "extension %s {\n", outer);
        hd_open_fact(&d);
    }
    one_text(&d.text, "public struct %s : Foundation._BridgedStoredNSError {\n", decl_name);
    HeaderFact *sf = hd_fact(&d, SDK_FOREIGN_ERROR_ENUM, c_name, DCL_C);
    sf->f.c_type = hd_c_type(h, e->raw);
    sf->f.str_value = dom_str;
    set_layout(&d, sf, e->raw);
    one_text(&d.text, "public init(_nsError: Foundation.NSError)\npublic let _nsError: Foundation.NSError\npublic static var errorDomain: String { get }\n");
    hd_nothing(&d);
    hd_nothing(&d);
    const CrEntity *dom_ent = cr_entity(h->reader, domain);
    if (dom_ent && dom_ent->what == CR_VAR && dom_ent->type) {
        HeaderFact *df = hd_fact(&d, SDK_FOREIGN_GLOBAL, dom_ent->name, DCL_C);
        if (dom_ent->attrs.symbol) df->f.c_name = dom_ent->attrs.symbol;
        df->f.c_type = hd_c_type(h, dom_ent->type);
        set_layout(&d, df, dom_ent->type);
        if (dom_ent->attrs.weak) df->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    } else {
        hd_nothing(&d);
    }
    one_text(&d.text, "%spublic enum Code : %s, Foundation._ErrorCodeProtocol, " HD_NATURAL "@unchecked Sendable {\n", a->closed ? "@frozen " : "", raw_name);
    HeaderFact *cf = hd_fact(&d, SDK_FOREIGN_ERROR_ENUM, c_name, DCL_C);
    cf->f.c_type = hd_c_type(h, e->raw);
    cf->f.str_value = dom_str;
    set_layout(&d, cf, e->raw);
    if (a->closed) cf->f.flags |= SDK_FOREIGN_FROZEN_ENUM;
    if (e->tag.len) cf->f.flags |= SDK_FOREIGN_TAGGED;
    one_text(&d.text, "public typealias _ErrorType = %s\n", full_name);
    hd_nothing(&d);
    write_cases(&d, e, code_type, raw_name, prefix);
    one_text(&d.text, "}\n");
    for (uint32_t i = 0; i < e->case_count && !d.why; i++) {
        const char *case_name = constant_name(&d, e, e->cases[i], prefix);
        if (!case_name) break;
        one_text(&d.text, "public static var %s: %s { get }\n", case_name, code_type);
        (void)constant_fact(&d, e->cases[i], SDK_FOREIGN_ENUM_CASE);
    }
    one_text(&d.text, nested ? "}\n}\n" : "}\n");
    (void)hd_finish(&d, c_name);
}

static void add_enum(Header *h, CrEnum *e) {
    const CrEntity *alias = e->alias;
    const StrView c_name = e->tag.len ? e->tag : alias ? alias->name : sv_empty();
    if (!c_name.len) { write_loose_constants(h, e, NULL); return; }
    StrView domain = sv_empty();
    if (is_ns_error_enum(h, e, &domain)) { add_ns_error_enum(h, e, c_name, domain); return; }
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const CrType *raw = cr_plain(e->raw);
    const char *own = enum_name(&d, e), *shown = own ? hd_quoted(h->arena, sv_from_cstr(own)) : "";
    const CrAttrs *a = &e->attrs;
    if (!own || a->swift_private || (a->error_domain && !error_domain_name(e).len) || a->odd || a->unavailable || a->sendable ||
        (alias && (alias->attrs.odd || alias->attrs.swift_private || alias->attrs.unavailable ||
                   alias->attrs.sendable))) {
        hd_no(&d, "an enum with attributes that are not understood");
    } else if (raw->kind != CR_INTEGER) {
        hd_no(&d, "the type of an enum");
    } else if (hd_is_newer(h, a) || (alias && hd_is_newer(h, &alias->attrs))) {
        hd_no(&d, hd_newer);
    }
    if (d.why) {
        (void)hd_finish(&d, c_name);
        for (uint32_t i = 0; i < e->case_count; i++) hd_leave_out(h, e->cases[i]->name, d.why);
        return;
    }
    OneText number = {.arena = h->arena};
    (void)hd_type(&d, &number, e->raw, AT_INSIDE);
    const char *raw_name = one_printf(h->arena, "%.*s", (int)number.count, number.items ? number.items : "");
    const bool cases = (a->open || a->closed || a->error_domain) && !a->flags;
    const uint32_t prefix = cases || a->flags ? shared_prefix(e, c_name) : 0;
    const char *outer = NULL, *inner = own;
    const bool nested = hd_split_swift_name(h->arena, own, &outer, &inner) && outer != NULL;
    const char *decl_name = nested ? hd_quoted(h->arena, sv_from_cstr(inner)) : shown;
    if (nested) {
        one_text(&d.text, "extension %s {\n", outer);
        hd_open_fact(&d);
    }
    if (cases) one_text(&d.text, "%spublic enum %s : %s, " HD_NATURAL "@unchecked Sendable {\n", a->closed ? "@frozen " : "", decl_name, raw_name);
    else if (a->flags) one_text(&d.text, "public struct %s : OptionSet, @unchecked Sendable {\n", decl_name);
    else one_text(&d.text, "public struct %s : Hashable, Equatable, RawRepresentable {\n", decl_name);
    HeaderFact *f = hd_fact(&d, a->flags ? SDK_FOREIGN_OPTION_SET : SDK_FOREIGN_ENUM, c_name, DCL_C);
    f->f.c_type = hd_c_type(h, e->raw);
    set_layout(&d, f, e->raw);
    if (a->closed) f->f.flags |= SDK_FOREIGN_FROZEN_ENUM;
    if (e->tag.len) f->f.flags |= SDK_FOREIGN_TAGGED;
    if (cases) write_cases(&d, e, shown, raw_name, prefix);
    else if (a->flags) write_options(&d, e, shown, raw_name, prefix);
    else {
        one_text(&d.text, "public init(_ rawValue: %s)\npublic init(rawValue: %s)\npublic var rawValue: %s\n", raw_name, raw_name,
                 raw_name);
        for (int i = 0; i < 3; i++) hd_nothing(&d);
    }
    one_text(&d.text, nested ? "}\n}\n" : "}\n");
    if (hd_finish(&d, c_name) && !cases && !a->flags) write_loose_constants(h, e, shown);
}

/* ---- Aliases, functions, variables ---- */

static bool swiftcall_c_abi_ok(const CrEntity *e);

static bool may_import(Draft *d, const CrEntity *e) {
    if (e->attrs.odd) return hd_no(d, e->attrs.odd);
    if (e->attrs.swiftcall && e->what != CR_FUNC &&
        !((e->what == CR_TYPEDEF || e->what == CR_VAR) && swiftcall_c_abi_ok(e)))
        return hd_no(d, "the attribute `swiftcall`");
    if (e->attrs.unavailable) return hd_no(d, "not for Swift");
    if (e->attrs.sendable) {
        const CrType *value = e->what == CR_FUNC ? cr_plain(e->type)->to : e->type;
        if (e->attrs.sendable != CR_SENDABLE || !cr_is_function_pointer(value))
            return hd_no(d, "an attribute about Sendable");
    }
    if (hd_is_newer(d->h, &e->attrs)) return hd_no(d, hd_newer);
    if (memchr(e->name.ptr, '$', e->name.len)) return hd_no(d, "a name with `$`");
    return true;
}

static bool says_the_same(const CrAttrs *a, const CrAttrs *b) {
    const bool same_name = a->swift_name && b->swift_name ? !strcmp(a->swift_name, b->swift_name) : a->swift_name == b->swift_name;
    return same_name && !a->odd == !b->odd && a->aligned == b->aligned && a->swift_private == b->swift_private &&
           a->newtype == b->newtype && a->unavailable == b->unavailable && a->bridged == b->bridged && a->sendable == b->sendable &&
           a->swiftcall == b->swiftcall;
}

/* C allows the same typedef again. False: `e` is not the first one, and there is nothing to do. */
static bool is_first_alias(Draft *d, const CrEntity *e) {
    uint32_t at = 0;
    const char *why = NULL;
    const CrEntity *first = cr_next(d->h->reader, e->name, &at, &why);
    if (first && first != e) {
        if (hd_is_project(d->h, first->decl)) return false;
        return hd_no(d, "a declaration of the SDK that is repeated"), true;
    }
    for (const CrEntity *next = first; next; next = cr_next(d->h->reader, e->name, &at, &why)) {
        if (next->what != CR_TYPEDEF || !says_the_same(&e->attrs, &next->attrs)) (void)hd_no(d, "declarations that differ");
    }
    if (why) (void)hd_no(d, why);
    return true;
}

static void add_alias(Header *h, const CrEntity *e) {
    const CrType *to = e->type;
    if (is_extra_name(e)) return;
    if (to->kind == CR_RECORD && (to->record->alias == e || sv_eq(to->record->tag, e->name))) return;
    if (to->kind == CR_ENUM && (to->tag->alias == e || sv_eq(to->tag->tag, e->name))) return;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    if (!is_first_alias(&d, e)) return;
    if (e->attrs.newtype && !e->attrs.bridged && !hd_is_core_type(&d, e)) {
        const char *name = may_import(&d, e) ? newtype_name(&d, e) : NULL;
        OneText raw = {.arena = h->arena};
        if (!name) (void)hd_no(&d, "an alias with a Swift wrapper");
        else if (!hd_type(&d, &raw, to, AT_ELEMENT)) { }
        else {
            const char *inner = open_nested(&d, name);
            const bool nested = inner && inner != name;
            const char *raw_s = one_printf(h->arena, "%.*s", (int)raw.count, raw.items ? raw.items : "");
            one_text(&d.text, "public struct %s : Hashable, Equatable, RawRepresentable, @unchecked Sendable {\n",
                     hd_quoted(h->arena, sv_from_cstr(inner ? inner : name)));
            HeaderFact *f = hd_fact(&d, SDK_FOREIGN_NEWTYPE, e->name, DCL_C);
            f->f.c_type = hd_c_type(h, to);
            set_layout(&d, f, to);
            if (newtype_is_extensible(e)) {
                one_text(&d.text, "public init(_ rawValue: %s)\n", raw_s);
                hd_nothing(&d);
            }
            const bool bridged_obj = hd_is_bridged(&d, cr_plain(to));
            one_text(&d.text, bridged_obj ? "public init(rawValue: %s)\npublic var rawValue: %s { get }\n%s"
                                          : "public init(rawValue: %s)\npublic let rawValue: %s\n%s",
                     raw_s, raw_s, nested ? "}\n}\n" : "}\n");
            hd_nothing(&d);
            hd_nothing(&d);
        }
        (void)hd_finish(&d, e->name);
        return;
    }
    const char *name = may_import(&d, e) && !hd_is_core_type(&d, e) ? alias_name(&d, e) : NULL;
    if (!name) (void)hd_no(&d, "an alias with a Swift wrapper");
    else {
        const char *inner = open_nested(&d, name);
        const bool nested = inner && inner != name;
        one_text(&d.text, "public typealias %s = ", hd_quoted(h->arena, sv_from_cstr(inner ? inner : name)));
        if (e->attrs.sendable == CR_SENDABLE && to->kind == CR_POINTER) one_text(&d.text, "@Sendable ");
        if (hd_type(&d, &d.text, to, AT_ALIAS)) one_text(&d.text, nested ? "\n}\n" : "\n");
        HeaderFact *f = hd_fact(&d, SDK_FOREIGN_TYPEDEF, e->name, DCL_C);
        f->f.c_type = hd_c_type(h, to);
        if (cr_plain(to)->kind != CR_VOID && cr_plain(to)->kind != CR_FUNCTION) set_layout(&d, f, to);
    }
    (void)hd_finish(&d, e->name);
}

typedef struct Labels { const char *outer, *base; StrView *items; uint32_t count, self_at; } Labels;

/* `thing(a:_:)`, `Type.make()`, or `Type.use(self:)`; without a name of its own every argument goes without a label. */
static bool read_labels(Draft *d, const CrEntity *e, uint32_t params, Labels *out) {
    Arena *a = d->h->arena;
    const char *renamed = e->attrs.swift_name;
    out->outer = NULL;
    out->self_at = UINT32_MAX;
    out->items = ONE_NEW_N(a, StrView, params + 1);
    out->count = params;
    for (uint32_t i = 0; i < params; i++) out->items[i] = sv_from_cstr("_");
    if (!renamed) {
        out->base = one_printf(a, "%s%.*s", e->attrs.swift_private ? "__" : "", (int)e->name.len, e->name.ptr);
        return true;
    }
    const char *open = strchr(renamed, '('), *p = open ? open + 1 : NULL;
    if (!open || strpbrk(renamed, "=") || memchr(renamed, ':', (size_t)(open - renamed))) {
        return hd_no(d, "a function that is named into another type");
    }
    const char *head = one_printf(a, "%.*s", (int)(open - renamed), renamed);
    if (strchr(head, '.')) {
        const char *outer = NULL, *inner = NULL;
        if (!hd_split_swift_name(a, head, &outer, &inner) || !outer || !inner || !strcmp(inner, "init")) {
            return hd_no(d, "a function that is named into another type");
        }
        out->outer = outer;
        out->base = inner;
    } else {
        out->base = head;
    }
    uint32_t count = 0;
    for (const char *colon; (colon = strchr(p, ':')); p = colon + 1) {
        StrView label = sv_make(p, (uint32_t)(colon - p));
        if (out->outer && sv_eq_cstr(label, "self")) {
            if (out->self_at != UINT32_MAX) return hd_no(d, "a Swift name with more than one self");
            if (count < params && cr_plain(e->type->params[count].type)->kind == CR_POINTER) {
                return hd_no(d, "a Swift name with a pointer self parameter");
            }
            out->self_at = count;
        }
        if (count < params) out->items[count] = label;
        count++;
    }
    return (count == params && !strcmp(p, ")")) || hd_no(d, "a Swift name with another number of labels");
}

static void inline_body(Header *h, const CrEntity *e, SdkForeign *f) {
    const StrView text = e->decl->text;
    const char *open = text.ptr, *end = text.ptr + text.len;
    int depth = 0;
    for (; open < end && !(depth == 0 && *open == '{'); open++) depth += (*open == '(') - (*open == ')');
    f->c_body = one_printf(h->arena, "%.*s", (int)(end - open), open);
    OneText names = {.arena = h->arena};
    for (uint32_t i = 0; i < e->type->param_count; i++) {
        one_text(&names, "%s%.*s", i ? "," : "", (int)e->type->params[i].name.len, e->type->params[i].name.ptr);
    }
    f->c_params = one_printf(h->arena, "%.*s", (int)names.count, names.items ? names.items : "");
}

/* What an attribute of the function says about one of its pointers. */
static const CrType *never_null(Arena *arena, const CrType *t) {
    if (hd_null_of(t) != CR_NULL_NONE || cr_plain(t)->kind != CR_POINTER) return t;
    CrType *copy = ONE_NEW(arena, CrType);
    *copy = *t;
    copy->null = CR_NONNULL;
    return copy;
}

static bool write_params(Draft *d, const CrEntity *e, const Labels *labels) {
    const CrType *f = e->type;
    uint32_t written = 0;
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (i == labels->self_at) continue;
        const CrParam *p = &f->params[i];
        const bool nonnull = e->attrs.all_nonnull || (i < 64 && e->attrs.nonnull >> i & 1);
        const CrType *type = nonnull ? never_null(d->h->arena, p->type) : p->type;
        const bool named = p->name.len && !memchr(p->name.ptr, '$', p->name.len);
        if (written++) one_text(&d->text, ", ");
        if (hd_is_noescape_block(type) && hd_null_of(type) != CR_NONNULL) one_text(&d->text, "@_implicitSelfCapture ");
        one_text(&d->text, "%s", hd_quoted_parameter(d->h->arena, labels->items[i]));
        if (named && !sv_eq(labels->items[i], p->name)) {
            one_text(&d->text, " %s", hd_quoted_parameter(d->h->arena, p->name));
        } else if (!named && !sv_eq_cstr(labels->items[i], "_")) {
            one_text(&d->text, " _");
        }
        one_text(&d->text, ": ");
        if (hd_is_error_out(type)) one_text(&d->text, "Foundation.NSErrorPointer");
        else if (!hd_type(d, &d->text, type, AT_PARAM)) return false;
    }
    return true;
}

static void merge_attributes(CrAttrs *to, const CrAttrs *from) {
    if (!to->swift_name) to->swift_name = from->swift_name;
    if (!to->symbol) to->symbol = from->symbol;
    if (!to->odd) to->odd = from->odd;
    to->swift_private |= from->swift_private;
    to->unavailable |= from->unavailable;
    if (from->introduced > to->introduced) to->introduced = from->introduced;
    to->noreturn |= from->noreturn;
    to->returns_nonnull |= from->returns_nonnull;
    to->all_nonnull |= from->all_nonnull;
    to->nonnull |= from->nonnull;
    to->weak |= from->weak;
    if (!to->sendable) to->sendable = from->sendable;
    to->retained |= from->retained;
    to->not_retained |= from->not_retained;
    to->swiftcall |= from->swiftcall;
}

/* On arm64, a non-inline extern `swiftcall` function matches the C calling convention when all
 * parameters and the result are plain scalars or pointers passed in argument registers (special
 * swiftcall parameter attributes remain rejected via `attrs.odd`). */
static bool swiftcall_scalar_or_pointer(const CrType *t, uint32_t *int_regs, uint32_t *fp_regs, bool is_result) {
    const CrType *p = cr_plain(t);
    switch (p->kind) {
        case CR_VOID: return is_result;
        case CR_BOOL: case CR_INTEGER: case CR_ENUM:
            if (p->kind == CR_INTEGER && p->number > CR_ULLONG) return false;
            if (!is_result) (*int_regs)++;
            return true;
        case CR_FLOATING:
            if (p->number == CR_LDOUBLE) return false;
            if (!is_result) (*fp_regs)++;
            return true;
        case CR_POINTER: case CR_OBJECT:
            if (!is_result) (*int_regs)++;
            return true;
        default:
            return false;
    }
}

static bool swiftcall_fn_ok(const CrType *f) {
    if (!f || f->kind != CR_FUNCTION || f->variadic || f->no_prototype) return false;
    uint32_t int_regs = 0, fp_regs = 0;
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (!swiftcall_scalar_or_pointer(f->params[i].type, &int_regs, &fp_regs, false)) return false;
    }
    if (int_regs > 8 || fp_regs > 8) return false;
    return swiftcall_scalar_or_pointer(f->to, &int_regs, &fp_regs, true);
}

static bool swiftcall_c_abi_ok(const CrEntity *e) {
    if (e->what == CR_FUNC) return swiftcall_fn_ok(e->type);
    const CrType *p = e->type ? cr_plain(e->type) : NULL;
    return p && p->kind == CR_POINTER && swiftcall_fn_ok(cr_plain(p->to));
}

/* The type, which all declarations of a name must agree on; the names of parameters may differ. */
static const char *type_text(Draft *d, const CrEntity *e) {
    OneText out = {.arena = d->h->arena};
    const bool function = e->type->kind == CR_FUNCTION;
    for (uint32_t i = 0; function && i < e->type->param_count; i++) {
        if (!hd_type(d, &out, e->type->params[i].type, AT_PARAM)) return NULL;
        one_text(&out, ", ");
    }
    const CrType *t = function ? e->type->to : e->type;
    if (cr_plain(t)->kind != CR_VOID && !hd_type(d, &out, t, function ? AT_RESULT : AT_STORAGE)) return NULL;
    return one_printf(d->h->arena, "%.*s", (int)out.count, out.items ? out.items : "");
}

/* What all declarations of a function or variable say together: names come from the last one, the body from the one that
 * has it. False: `e` is not the first one, and there is nothing to do. */
static bool merge(Draft *d, const CrEntity *e, CrEntity *out) {
    CrReader *r = d->h->reader;
    uint32_t at = 0, count = 0;
    const char *why = NULL, *type = NULL;
    const CrEntity *first = cr_next(r, e->name, &at, &why);
    *out = *e;
    if (first && first != e) {
        if (hd_is_project(d->h, first->decl)) return false;
        return hd_no(d, "a declaration of the SDK that is repeated"), true;
    }
    for (const CrEntity *next = first; next; next = cr_next(r, e->name, &at, &why), count++) {
        CrEntity merged = *next;
        if (next->what != e->what) return hd_no(d, "a name of two kinds"), true;
        if (next->attrs.overloadable.len) return hd_no(d, "a mixture of ordinary and overloaded declarations"), true;
        if (count) {
            merge_attributes(&merged.attrs, &out->attrs);
            if (!type) type = type_text(d, e);
            const char *other = type ? type_text(d, next) : NULL;
            if (!other || strcmp(type, other) != 0) return hd_no(d, "declarations that differ"), true;
            merged.is_static |= out->is_static;
            merged.is_inline |= out->is_inline;
            if (out->has_body) { merged.has_body = true; merged.decl = out->decl; }
            if (out->has_init) { merged.has_init = true; merged.value = out->value; }
        }
        *out = merged;
    }
    if (why) (void)hd_no(d, why);
    return true;
}

/* Parse swift_name("getter:..." / "setter:...") on a C function into a HeaderProp entry. */
static bool try_record_accessor(Header *h, const CrEntity *e) {
    const char *renamed = e->attrs.swift_name;
    if (!renamed) return false;
    bool is_setter = false;
    if (!strncmp(renamed, "getter:", 7)) renamed += 7;
    else if (!strncmp(renamed, "setter:", 7)) { is_setter = true; renamed += 7; }
    else return false;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const char *open = strchr(renamed, '(');
    if (!open || strpbrk(renamed, "=") || memchr(renamed, ':', (size_t)(open - renamed))) {
        (void)hd_no(&d, "a function that is named into another type");
        (void)hd_finish(&d, e->name);
        return true;
    }
    const char *head = one_printf(h->arena, "%.*s", (int)(open - renamed), renamed);
    const char *outer = NULL, *name = head;
    if (strchr(head, '.')) {
        if (!hd_split_swift_name(h->arena, head, &outer, &name) || !outer || !name) {
            (void)hd_no(&d, "a function that is named into another type");
            (void)hd_finish(&d, e->name);
            return true;
        }
    }
    const char *args = open + 1;
    const uint32_t nparams = e->type->param_count;
    bool is_static = false, ok = false;
    if (outer && !is_setter) {
        if (!strcmp(args, "self:)") && nparams == 1) { ok = true; is_static = false; }
        else if (!strcmp(args, ")") && nparams == 0) { ok = true; is_static = true; }
    } else if (outer && is_setter) {
        if ((!strcmp(args, "self:newValue:)") || !strcmp(args, "self:_:)")) && nparams == 2) { ok = true; is_static = false; }
        else if ((!strcmp(args, "newValue:)") || !strcmp(args, "_:)")) && nparams == 1) { ok = true; is_static = true; }
    } else if (!outer && !is_setter) {
        if (!strcmp(args, ")") && nparams == 0) { ok = true; }
    } else {
        if ((!strcmp(args, "newValue:)") || !strcmp(args, "_:)")) && nparams == 1) { ok = true; }
    }
    if (!ok) {
        (void)hd_no(&d, "a Swift property accessor name with unexpected labels");
        (void)hd_finish(&d, e->name);
        return true;
    }
    const bool self_ptr = outer && !is_static && cr_plain(e->type->params[0].type)->kind == CR_POINTER;
    HeaderProp *prop = NULL;
    for (uint32_t i = 0; i < h->props.count; i++) {
        HeaderProp *cand = &h->props.items[i];
        const bool same_outer = (!outer && !cand->outer) || (outer && cand->outer && !strcmp(outer, cand->outer));
        if (same_outer && cand->is_static == is_static && !strcmp(cand->name, name)) { prop = cand; break; }
    }
    if (!prop) {
        prop = ONE_PUSH(h->arena, &h->props);
        *prop = (HeaderProp){.outer = outer, .name = name, .is_static = is_static};
    }
    if (is_setter) { prop->setter = e; prop->set_self_ptr = self_ptr; }
    else { prop->getter = e; prop->get_self_ptr = self_ptr; }
    return true;
}

static bool write_prop_helper(Header *h, const CrEntity *e, const char *helper_name) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const bool is_inline = e->has_body && (e->is_static || e->is_inline);
    Labels labels = {.count = e->type->param_count, .self_at = UINT32_MAX,
                     .base = helper_name, .items = ONE_NEW_N(h->arena, StrView, e->type->param_count + 1)};
    for (uint32_t i = 0; i < e->type->param_count; i++) labels.items[i] = sv_from_cstr("_");
    one_text(&d.text, "public func %s(", helper_name);
    if (write_params(&d, e, &labels)) {
        const CrType *result = e->attrs.returns_nonnull ? never_null(h->arena, e->type->to) : e->type->to;
        one_text(&d.text, ")");
        if (e->attrs.noreturn) one_text(&d.text, " -> Never");
        else if (cr_plain(result)->kind != CR_VOID) {
            one_text(&d.text, " -> ");
            (void)hd_type(&d, &d.text, result, AT_RESULT);
        }
        one_text(&d.text, "\n");
    }
    HeaderFact *f = hd_fact(&d, SDK_FOREIGN_FUNCTION, e->name, is_inline ? DCL_INLINE_C : DCL_C);
    f->f.c_name = e->attrs.symbol ? e->attrs.symbol : one_printf(h->arena, "%.*s", (int)e->name.len, e->name.ptr);
    f->f.c_type = hd_c_type(h, e->type);
    f->entity = e;
    if (e->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    if (is_inline) { f->f.flags |= SDK_FOREIGN_INLINE_ONLY; inline_body(h, e, &f->f); }
    return hd_finish(&d, e->name);
}

static void flush_props(Header *h) {
    for (uint32_t i = 0; i < h->props.count; i++) {
        const HeaderProp *p = &h->props.items[i];
        if (!p->getter) {
            Draft d = {.h = h, .text = {.arena = h->arena}};
            (void)hd_no(&d, "a Swift property setter without a getter");
            (void)hd_finish(&d, p->setter->name);
            continue;
        }
        const char *g_name = one_printf(h->arena, "__c_prop_fn_%.*s", (int)p->getter->name.len, p->getter->name.ptr);
        if (!write_prop_helper(h, p->getter, g_name)) continue;
        const char *s_name = NULL;
        if (p->setter) {
            s_name = one_printf(h->arena, "__c_prop_fn_%.*s", (int)p->setter->name.len, p->setter->name.ptr);
            if (!write_prop_helper(h, p->setter, s_name)) s_name = NULL;
        }
        Draft d = {.h = h, .text = {.arena = h->arena}};
        const CrType *result = p->getter->attrs.returns_nonnull ? never_null(h->arena, p->getter->type->to) : p->getter->type->to;
        if (p->outer) {
            one_text(&d.text, "extension %s {\n", p->outer);
            hd_open_fact(&d);
        }
        one_text(&d.text, "@_alwaysEmitIntoClient public %svar %s: ", p->outer && p->is_static ? "static " : "",
                 hd_quoted_member(h->arena, p->name));
        if (!hd_type(&d, &d.text, result, AT_RESULT)) {
            (void)hd_finish(&d, p->getter->name);
            continue;
        }
        one_text(&d.text, " {\n");
        if (!p->outer || p->is_static) {
            one_text(&d.text, "  get { return %s() }\n", g_name);
            if (s_name) one_text(&d.text, "  set { %s(newValue) }\n", s_name);
        } else {
            if (p->get_self_ptr) one_text(&d.text, "  get { var _s = self; return %s(&_s) }\n", g_name);
            else one_text(&d.text, "  get { return %s(self) }\n", g_name);
            if (s_name) {
                if (p->set_self_ptr) one_text(&d.text, "  set { %s(&self, newValue) }\n", s_name);
                else one_text(&d.text, "  nonmutating set { %s(self, newValue) }\n", s_name);
            }
        }
        one_text(&d.text, p->outer ? "}\n}\n" : "}\n");
        (void)hd_fact(&d, (SdkForeignKind)0, sv_empty(), DCL_CLIENT);
        (void)hd_finish(&d, p->getter->name);
    }
}

/* Each overload has its own name for the inline C reader. Change the declaration
 * only: calls inside the body still go through ordinary overload resolution. */
static StrView overload_text(Header *h, const CrEntity *e, const char *symbol) {
    const StrView text = e->decl->text, attr = e->attrs.overloadable;
    const char *after = e->name.ptr + e->name.len;
    OneText out = {.arena = h->arena};
    one_text_sv(&out, sv_make(text.ptr, (uint32_t)(e->name.ptr - text.ptr)));
    one_text(&out, "%s", symbol);
    one_text_sv(&out, sv_make(after, (uint32_t)(text.ptr + text.len - after)));
    size_t at = (size_t)(attr.ptr - text.ptr);
    if (attr.ptr > e->name.ptr) at += out.count - text.len;
    memset(out.items + at, ' ', attr.len);
    return sv_make(out.items, out.count);
}

static void write_function(Draft *d, const CrEntity *e, const char *symbol) {
    Header *h = d->h;
    Labels labels;
    const bool is_inline = e->has_body && (e->is_static || e->is_inline);
    if (d->why || !may_import(d, e)) { }
    else if (e->type->variadic) (void)hd_no(d, "a function with any number of arguments");
    else if (e->is_static && !e->has_body) (void)hd_no(d, "a static function without a body");
    else if (e->attrs.swiftcall && (is_inline || !swiftcall_c_abi_ok(e)))
        (void)hd_no(d, "a function with the `swiftcall` calling convention");
    else if (!symbol && try_record_accessor(h, e)) return;
    else if (read_labels(d, e, e->type->param_count, &labels)) {
        const bool nested = labels.outer != NULL;
        if (nested) {
            one_text(&d->text, "extension %s {\n", labels.outer);
            hd_open_fact(d);
        }
        one_text(&d->text, "public %sfunc %s(", nested && labels.self_at == UINT32_MAX ? "static " : "",
                 hd_quoted(h->arena, sv_from_cstr(labels.base)));
        if (write_params(d, e, &labels)) {
            const CrType *result = e->attrs.returns_nonnull ? never_null(h->arena, e->type->to) : e->type->to;
            one_text(&d->text, ")");
            if (e->attrs.noreturn) one_text(&d->text, " -> Never");
            else if (cr_plain(result)->kind != CR_VOID) {
                one_text(&d->text, " -> ");
                (void)hd_type(d, &d->text, result, AT_RESULT);
            }
            one_text(&d->text, "\n");
        }
        if (nested) one_text(&d->text, "}\n");
        HeaderFact *f = hd_fact(d, SDK_FOREIGN_FUNCTION, e->name, is_inline ? DCL_INLINE_C : DCL_C);
        if (symbol) {
            f->f.c_name = symbol;
            f->overload_text = overload_text(h, e, symbol);
        } else if (e->attrs.symbol) f->f.c_name = e->attrs.symbol;
        f->f.c_type = hd_c_type(h, e->type);
        f->entity = e;
        if (labels.self_at != UINT32_MAX) {
            f->f.flags |= SDK_FOREIGN_SELF_PARAM;
            f->f.offset = labels.self_at;
        }
        if (e->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
        if (is_inline) { f->f.flags |= SDK_FOREIGN_INLINE_ONLY; inline_body(h, e, &f->f); }
    }
}

/* Keep complete sets of local definitions. External overloads require their
 * original mangled symbols, and dropping any candidate can change a call. */
static void add_function(Header *h, const CrEntity *one, StrView module) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    if (!one->attrs.overloadable.len) {
        CrEntity *e = ONE_NEW(h->arena, CrEntity);
        if (!merge(&d, one, e)) return;
        write_function(&d, e, NULL);
        (void)hd_finish(&d, one->name);
        return;
    }
    uint32_t at = 0;
    const char *why = NULL;
    const CrEntity *first = cr_next(h->reader, one->name, &at, &why);
    if (first != one) return;
    HeaderOverloads group = {.name = one->name};
    for (const CrEntity *e = first; e && !d.why; e = cr_next(h->reader, one->name, &at, &why)) {
        if (e->what != CR_FUNC || !e->attrs.overloadable.len || !e->is_static || !e->has_body ||
            e->attrs.symbol || !hd_is_project(h, e->decl)) {
            (void)hd_no(&d, "an overload set without local definitions for every function");
            break;
        }
        if (e->attrs.enable_if) {
            (void)hd_no(&d, "a conditional overload");
            break;
        }
        const char *symbol = one_printf(h->arena, "%.*s$%.*s$%u", (int)e->name.len, e->name.ptr,
                                        (int)module.len, module.len ? module.ptr : "", group.symbols.count);
        if (cr_find(h->reader, sv_from_cstr(symbol), false)) {
            (void)hd_no(&d, "an overload with a conflicting symbol");
            break;
        }
        write_function(&d, e, symbol);
        *ONE_PUSH(h->arena, &group.symbols) = sv_from_cstr(symbol);
    }
    if (why) (void)hd_no(&d, why);
    if (hd_finish(&d, one->name)) *ONE_PUSH(h->arena, &h->overloads) = group;
}

static void set_value(SdkForeign *f, const CrValue *v) {
    const bool real = v->type >= CR_HALF;
    f->value_kind = real ? 2 : 1;
    f->float_value = v->real;
    f->int_value = (int64_t)v->bits;
}

/* `extern NSString *const XDidChangeNotification;` is `NSNotification.Name.xDidChange` in Swift. False: it is none. */
static bool notification(Header *h, const CrEntity *e) {
    static const char tail[] = "Notification";
    const uint32_t more = sizeof tail - 1;
    if (!h->sdk || e->is_static || e->name.len <= more || memcmp(e->name.ptr + e->name.len - more, tail, more) != 0) return false;
    const CrType *plain = cr_plain(e->type);
    if (plain->kind != CR_OBJECT || !sv_eq_cstr(plain->name, "NSString") || plain->protocol_count) return false;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    StrView own = sv_make(e->name.ptr, e->name.len - more);
    /* Only a name that loses its `k` begins with a small letter then. */
    const bool k = own.len > 1 && own.ptr[0] == 'k' && isupper((unsigned char)own.ptr[1]);
    if (k) own = sv_from_cstr(lower_first(h->arena, sv_make(own.ptr + 1, own.len - 1)));
    const char *type = sdk_type(&d, sv_from_cstr("NSNotificationName"), 1u << SDK_FOREIGN_NEWTYPE);
    if (type && isalpha((unsigned char)own.ptr[0])) {
        one_text(&d.text, "extension %s {\npublic static let %s: %s\n}\n", type, hd_quoted(h->arena, own), type);
    } else (void)hd_no(&d, "the name of a notification");
    hd_open_fact(&d);
    HeaderFact *f = hd_fact(&d, SDK_FOREIGN_GLOBAL, e->name, DCL_C);
    if (e->attrs.symbol) f->f.c_name = e->attrs.symbol;
    f->f.c_type = hd_c_type(h, e->type);
    f->entity = e;
    set_layout(&d, f, e->type);
    if (e->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    (void)hd_finish(&d, e->name);
    return true;
}

static bool newtype_constant(Header *h, const CrEntity *e) {
    if (e->is_static || e->has_init || !is_const_type(e->type)) return false;
    const CrType *t = e->type;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    if (t->kind != CR_ALIAS || !t->alias->attrs.newtype || t->alias->attrs.bridged || hd_in_system(&d, t->alias)) return false;
    const char *type = newtype_name(&d, t->alias);
    if (!type) return false;
    StrView own = e->name, prefix = t->alias->name;
    const bool k = own.len > 1 && own.ptr[0] == 'k' && isupper((unsigned char)own.ptr[1]);
    if (k) own = sv_make(own.ptr + 1, own.len - 1);
    /* A typed constant can share only the leading words of its type. */
    const uint32_t shared = own.len > prefix.len && !memcmp(own.ptr, prefix.ptr, prefix.len)
                          ? prefix.len : common_with_enum(own, prefix);
    if (shared && shared < own.len && isalpha((unsigned char)own.ptr[shared])) {
        own = sv_from_cstr(lower_first(h->arena, sv_make(own.ptr + shared, own.len - shared)));
    } else if (k) {
        own = sv_from_cstr(lower_first(h->arena, own));
    }
    one_text(&d.text, "extension %s {\npublic static let %s: %s\n}\n", type, hd_quoted(h->arena, own), type);
    hd_open_fact(&d);
    HeaderFact *f = hd_fact(&d, SDK_FOREIGN_GLOBAL, e->name, DCL_C);
    if (e->attrs.symbol) f->f.c_name = e->attrs.symbol;
    f->f.c_type = hd_c_type(h, e->type);
    f->entity = e;
    set_layout(&d, f, e->type);
    if (e->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    (void)hd_finish(&d, e->name);
    return true;
}

static void add_variable(Header *h, const CrEntity *one) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    CrEntity *e = ONE_NEW(h->arena, CrEntity);
    if (!merge(&d, one, e)) return;
    if (!d.why && !e->attrs.swift_name && !e->attrs.swift_private && may_import(&d, e) &&
        (newtype_constant(h, e) || notification(h, e))) return;
    /* `const int limit = 5;` without `static` too: whoever defines it, the header says what it is. */
    const bool constant = is_const_type(e->type) && (e->is_static || e->has_init);
    const CrKind kind = cr_plain(e->type)->kind;
    if (d.why || !may_import(&d, e)) { }
    else if (e->attrs.swift_name || e->attrs.swift_private) (void)hd_no(&d, "a variable with another name in Swift");
    else if (constant && (!e->value.known || (kind != CR_INTEGER && kind != CR_FLOATING && kind != CR_BOOL)))
        (void)hd_no(&d, "a static constant whose value is not understood");
    else if ((e->is_static || e->has_init) && !constant) (void)hd_no(&d, "a variable that the header itself defines");
    else {
        const char *word = !constant && is_const_type(e->type) ? "let" : "var";
        one_text(&d.text, "public %s %s: ", word, hd_quoted(h->arena, e->name));
        if (hd_type(&d, &d.text, e->type, AT_STORAGE)) one_text(&d.text, constant ? " { get }\n" : "\n");
        HeaderFact *f = hd_fact(&d, SDK_FOREIGN_GLOBAL, e->name, DCL_C);
        if (e->attrs.symbol) f->f.c_name = e->attrs.symbol;
        f->f.c_type = hd_c_type(h, e->type);
        f->entity = e;
        set_layout(&d, f, e->type);
        if (e->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
        if (constant) f->f.flags |= SDK_FOREIGN_INLINE_ONLY;
        if (constant) set_value(&f->f, &e->value);
    }
    (void)hd_finish(&d, e->name);
}

/* ---- Macros ---- */

static size_t put_scalar(char *out, uint32_t c) {
    if (c < 0x80) { out[0] = (char)c; return 1; }
    const size_t more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    out[0] = (char)((0xFF00 >> (more + 1) & 0xFF) | c >> 6 * more);
    for (size_t i = 1; i <= more; i++) out[i] = (char)(0x80 | (c >> 6 * (more - i) & 0x3F));
    return more + 1;
}

/* Behind `\`. Returns how many characters that were, 0: not understood. */
static size_t read_escape(const char *p, char *out, size_t *n) {
    static const char known[] = "n\nt\tr\ra\ab\bf\fv\ve\033\\\\\"\"'\'?\?";
    const bool scalar = *p == 'u' || *p == 'U', hex = *p == 'x' || scalar;
    const size_t most = *p == 'u' ? 4 : *p == 'U' ? 8 : hex ? SIZE_MAX : 3;
    size_t digits = 0;
    uint32_t v = 0;
    if (hex || (*p >= '0' && *p <= '7')) {
        for (p += hex; digits < most && (hex ? isxdigit((unsigned char)*p) : *p >= '0' && *p <= '7'); p++, digits++) {
            const uint32_t digit = isdigit((unsigned char)*p) ? (uint32_t)(*p - '0') : (uint32_t)(*p | 32) - 'a' + 10;
            if (v >> 27) return 0;
            v = v * (hex ? 16 : 8) + digit;
        }
        if (!v || (scalar ? digits < most || v > 0x10FFFF : v > 0xFF)) return 0;       /* a zero would end the text */
        if (scalar) *n += put_scalar(out + *n, v);
        else out[(*n)++] = (char)v;
        return digits + hex;
    }
    for (const char *k = known; *p && *k; k += 2) if (*k == *p) { out[(*n)++] = k[1]; return 1; }
    return 0;
}

static bool is_utf8(const char *text) {
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        const uint32_t more = *p < 0x80 ? 0 : *p >> 5 == 6 ? 1 : *p >> 4 == 14 ? 2 : *p >> 3 == 30 ? 3 : 4;
        static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
        if (more == 4) return false;
        uint32_t c = more ? *p & (0x3Fu >> more) : *p;
        p++;
        for (uint32_t i = 0; i < more; i++, p++) {
            if (*p >> 6 != 2) return false;
            c = c << 6 | (*p & 0x3F);
        }
        if (c < least[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return false;
    }
    return true;
}

/* The bytes of a string literal; NULL: it is no text, or not one that ends with its first zero. */
static const char *unescape(Arena *arena, const char *text) {
    char *out = one_printf(arena, "%s", text);                    /* no escape is shorter than what it stands for */
    size_t n = 0;
    for (const char *p = text; *p;) {
        if (*p != '\\') { out[n++] = *p++; continue; }
        const size_t length = read_escape(++p, out, &n);
        if (!length) return NULL;
        p += length;
    }
    out[n] = '\0';
    return is_utf8(out) ? out : NULL;
}


/* Single identifier, optionally wrapped in one layer of parentheses. */
static StrView macro_single_ident(const char *body) {
    if (!body) return sv_empty();
    const char *s = body, *e = body + strlen(body);
    while (s < e && isspace((unsigned char)*s)) s++;
    while (e > s && isspace((unsigned char)e[-1])) e--;
    if (e - s >= 2 && s[0] == '(' && e[-1] == ')') {
        s++;
        e--;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
    }
    if (s == e || !(isalpha((unsigned char)*s) || *s == '_')) return sv_empty();
    for (const char *p = s + 1; p < e; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) return sv_empty();
    }
    return sv_make(s, (uint32_t)(e - s));
}

static const ClangMacro *find_header_macro(const Header *h, StrView name) {
    for (uint32_t i = 0; i < h->text->macro_count; i++) {
        if (sv_eq_cstr(name, h->text->macros[i].name)) return &h->text->macros[i];
    }
    return NULL;
}

static bool merge_target(Draft *d, StrView target, CrWhat what, CrEntity *out) {
    CrReader *r = d->h->reader;
    uint32_t at = 0, count = 0;
    const char *why = NULL, *type = NULL;
    for (const CrEntity *next; (next = cr_next(r, target, &at, &why)); count++) {
        CrEntity merged = *next;
        if (next->what != what) return hd_no(d, "a name of two kinds"), false;
        if (next->attrs.overloadable.len) return hd_no(d, "a macro alias to an overloaded function"), false;
        if (count) {
            merge_attributes(&merged.attrs, &out->attrs);
            if (!type) type = type_text(d, out);
            const char *other = type ? type_text(d, next) : NULL;
            if (!other || strcmp(type, other) != 0) return hd_no(d, "declarations that differ"), false;
            merged.is_static |= out->is_static;
            merged.is_inline |= out->is_inline;
            if (out->has_body) { merged.has_body = true; merged.decl = out->decl; }
            if (out->has_init) { merged.has_init = true; merged.value = out->value; }
        }
        *out = merged;
    }
    if (why) (void)hd_no(d, why);
    return count > 0;
}

static bool same_swift_base(StrView alias, const CrAttrs *attrs) {
    if (!attrs->swift_name) return false;
    const char *open = strchr(attrs->swift_name, '(');
    StrView base = open ? sv_make(attrs->swift_name, (uint32_t)(open - attrs->swift_name)) : sv_from_cstr(attrs->swift_name);
    return sv_eq(alias, base);
}

/* `ImportMacroAliases`: `#define ALIAS target` where `target` names a C function, global variable, or enumerator.
 * Returns true if the macro was handled (imported, ignored per Swift rules, or recorded as left out). */
static bool add_macro_alias(Header *h, const ClangMacro *m) {
    const StrView name = sv_from_cstr(m->name);
    StrView target = macro_single_ident(m->body);
    if (!target.len) return false;
    StrView seen[32];
    uint32_t depth = 0;
    seen[depth++] = name;
    while (depth < 32) {
        const ClangMacro *next = find_header_macro(h, target);
        if (!next) break;
        for (uint32_t i = 0; i < depth; i++) if (sv_eq(seen[i], target)) return true;
        seen[depth++] = target;
        target = macro_single_ident(next->body);
        if (!target.len) return false;
    }
    if (sv_eq(target, name) || cr_find(h->reader, name, false)) return true;
    if (!cr_find(h->reader, target, false)) return false;
    const CrEntity *one = cr_entity(h->reader, target);
    if (!one) { hd_leave_out(h, name, "a macro alias whose target is not understood"); return true; }
    if (one->what == CR_TYPEDEF || one->what == CR_TAG) return true;
    if (one->what == CR_ENUMERATOR) {
        if (!one->of || one->of->attrs.open || one->of->attrs.closed || one->of->attrs.flags) return true;
        if (same_swift_base(name, &one->attrs)) return true;
        Draft d = {.h = h, .text = {.arena = h->arena}};
        const CrType *raw = cr_plain(one->of->raw);
        if (raw->kind != CR_INTEGER || !one->value.known || one->attrs.unavailable || one->attrs.odd) {
            (void)hd_no(&d, "a macro alias to an enumerator that is not understood");
        } else {
            const CrNumber num = one->of->fixed ? raw->number : one->value.type;
            one_text(&d.text, "public var %s: %s { get }\n", hd_quoted(h->arena, name), number_names[num]);
            HeaderFact *f = hd_fact(&d, SDK_FOREIGN_CONSTANT, name, DCL_C);
            f->f.c_type = hd_c_type(h, one->of->raw);
            set_layout(&d, f, one->of->raw);
            f->f.value_kind = 1;
            f->f.int_value = (int64_t)one->value.bits;
        }
        (void)hd_finish(&d, name);
        return true;
    }
    Draft d = {.h = h, .text = {.arena = h->arena}};
    CrEntity merged = {0};
    if (!merge_target(&d, target, one->what, &merged)) { (void)hd_finish(&d, name); return true; }
    if (same_swift_base(name, &merged.attrs)) return true;
    if (one->what == CR_VAR) {
        const bool constant = is_const_type(merged.type) && (merged.is_static || merged.has_init);
        const CrKind kind = cr_plain(merged.type)->kind;
        if (d.why || !may_import(&d, &merged)) { }
        else if (constant && (!merged.value.known || (kind != CR_INTEGER && kind != CR_FLOATING && kind != CR_BOOL)))
            (void)hd_no(&d, "a static constant whose value is not understood");
        else if ((merged.is_static || merged.has_init) && !constant)
            (void)hd_no(&d, "a variable that the header itself defines");
        else {
            const char *word = !constant && is_const_type(merged.type) ? "let" : "var";
            one_text(&d.text, "public %s %s: ", word, hd_quoted(h->arena, name));
            if (hd_type(&d, &d.text, merged.type, AT_STORAGE)) one_text(&d.text, constant ? " { get }\n" : "\n");
            HeaderFact *f = hd_fact(&d, SDK_FOREIGN_GLOBAL, merged.name, DCL_C);
            if (merged.attrs.symbol) f->f.c_name = merged.attrs.symbol;
            f->f.c_type = hd_c_type(h, merged.type);
            set_layout(&d, f, merged.type);
            if (merged.attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
            if (constant) { f->f.flags |= SDK_FOREIGN_INLINE_ONLY; set_value(&f->f, &merged.value); }
        }
        (void)hd_finish(&d, name);
        return true;
    }
    if (one->what == CR_FUNC) {
        if (merged.type->variadic) return true;
        const bool is_inline = merged.has_body && (merged.is_static || merged.is_inline);
        if (d.why || !may_import(&d, &merged)) { }
        else if (merged.is_static && !merged.has_body) (void)hd_no(&d, "a static function without a body");
        else if (merged.attrs.swiftcall && (is_inline || !swiftcall_c_abi_ok(&merged)))
            (void)hd_no(&d, "a function with the `swiftcall` calling convention");
        else {
            Labels labels = {.base = one_printf(h->arena, "%.*s", (int)name.len, name.ptr),
                             .items = ONE_NEW_N(h->arena, StrView, merged.type->param_count + 1),
                             .count = merged.type->param_count,
                             .self_at = UINT32_MAX};
            for (uint32_t i = 0; i < labels.count; i++) labels.items[i] = sv_from_cstr("_");
            one_text(&d.text, "public func %s(", hd_quoted(h->arena, name));
            if (write_params(&d, &merged, &labels)) {
                const CrType *result = merged.attrs.returns_nonnull ? never_null(h->arena, merged.type->to) : merged.type->to;
                one_text(&d.text, ")");
                if (merged.attrs.noreturn) one_text(&d.text, " -> Never");
                else if (cr_plain(result)->kind != CR_VOID) {
                    one_text(&d.text, " -> ");
                    (void)hd_type(&d, &d.text, result, AT_RESULT);
                }
                one_text(&d.text, "\n");
            }
            HeaderFact *f = hd_fact(&d, SDK_FOREIGN_FUNCTION, merged.name, is_inline ? DCL_INLINE_C : DCL_C);
            if (merged.attrs.symbol) f->f.c_name = merged.attrs.symbol;
            f->f.c_type = hd_c_type(h, merged.type);
            if (merged.attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
            if (is_inline) {
                CrEntity *copy = ONE_NEW(h->arena, CrEntity);
                *copy = merged;
                f->entity = copy;
                f->f.flags |= SDK_FOREIGN_INLINE_ONLY;
                inline_body(h, copy, &f->f);
            }
        }
        (void)hd_finish(&d, name);
        return true;
    }
    return false;
}

/* Inner text (without quotes) of a single `@"..."` string literal, optionally wrapped in one layer of parentheses. */
static bool macro_objc_string_literal(const char *body, StrView *out) {
    if (!body) return false;
    const char *s = body, *e = body + strlen(body);
    while (s < e && isspace((unsigned char)*s)) s++;
    while (e > s && isspace((unsigned char)e[-1])) e--;
    if (e - s >= 2 && s[0] == '(' && e[-1] == ')') {
        s++;
        e--;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
    }
    if (s == e || *s != '@') return false;
    s++;
    while (s < e && isspace((unsigned char)*s)) s++;
    if (e - s < 2 || *s != '"') return false;
    const char *start = s + 1, *p = start;
    while (p < e) {
        if (*p == '\\') {
            p++;
            if (p >= e) return false;
            p++;
            continue;
        }
        if (*p == '"') break;
        p++;
    }
    if (p >= e || *p != '"') return false;
    const char *after = p + 1;
    while (after < e && isspace((unsigned char)*after)) after++;
    if (after != e) return false;
    *out = sv_make(start, (uint32_t)(p - start));
    return true;
}

static bool resolve_objc_string_macro(Header *h, const ClangMacro *m, StrView *out) {
    StrView seen[32];
    uint32_t depth = 0;
    const ClangMacro *cur = m;
    while (cur && depth < 32) {
        if (macro_objc_string_literal(cur->body, out)) return true;
        StrView next_name = macro_single_ident(cur->body);
        if (!next_name.len) return false;
        seen[depth++] = sv_from_cstr(cur->name);
        for (uint32_t i = 0; i < depth; i++) {
            if (sv_eq(seen[i], next_name)) return false;
        }
        cur = find_header_macro(h, next_name);
    }
    return false;
}

static void add_macro(Header *h, const ClangMacro *m) {
    const StrView name = sv_from_cstr(m->name);
    CrConstant c;
    bool odd;
    if (!cr_macro(h->reader, m, &c, &odd)) {
        StrView objc_text;
        if (resolve_objc_string_macro(h, m, &objc_text)) {
            c = (CrConstant){.text = one_printf(h->arena, "%.*s", (int)objc_text.len, objc_text.ptr)};
        } else {
            if (one_feature(h->cx->options, "ImportMacroAliases") && add_macro_alias(h, m)) return;
            if (odd) hd_leave_out(h, name, "a macro whose value is not understood");
            return;
        }
    }
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const char *value = c.text ? unescape(h->arena, c.text) : "";
    if (!value) (void)hd_no(&d, "a string that is no text, or has a zero in it");
    if (cr_find(h->reader, name, false)) (void)hd_no(&d, "a macro with the name of a declaration");
    one_text(&d.text, "public var %s: ", hd_quoted(h->arena, name));
    if (c.shown) {
        const CrType *t = c.shown;
        while (t->kind == CR_ALIAS && !hd_mapped_name(t->alias->name)) t = t->to;
        if (t->kind == CR_ALIAS && sv_eq_cstr(t->alias->name, "CGFloat")) (void)hd_no(&d, "a macro of a type that is no plain number");
        (void)hd_type(&d, &d.text, c.shown, AT_INSIDE);
    }
    else one_text(&d.text, "%s", c.text ? "String" : c.value.is_bool ? "Bool" : number_names[c.value.type]);
    one_text(&d.text, " { get }\n");
    HeaderFact *f = hd_fact(&d, SDK_FOREIGN_CONSTANT, name, DCL_C);
    if (c.text) { f->f.value_kind = 3; f->f.str_value = value; }
    else set_value(&f->f, &c.value);
    (void)hd_finish(&d, name);
}

/* ---- A whole header ---- */

static bool is_wanted(const Header *h, const char *file) {
    const uint32_t i = file ? cr_file_named(h->reader, sv_from_cstr(file)) : UINT32_MAX;
    return i != UINT32_MAX && h->project[i];
}

static void add_entity(Header *h, const CrEntity *e, StrView module) {
    switch (e->what) {
        case CR_TAG:
            if (e->type->kind == CR_RECORD) add_record(h, e->type->record);
            else add_enum(h, e->type->tag);
            break;
        case CR_TYPEDEF: add_alias(h, e); break;
        case CR_FUNC: add_function(h, e, module); break;
        case CR_VAR: add_variable(h, e); break;
        case CR_ENUMERATOR: break;
    }
}

/* ---- Where headers come from ---- */

typedef struct ModuleOrigin { StrView name; const char *map; } ModuleOrigin;
typedef struct CategoryMethod { StrView class, selector; bool is_static; } CategoryMethod;
typedef struct FrameworkCategories { const char *module; ONE_VEC(CategoryMethod) methods; } FrameworkCategories;
typedef struct SwiftOverlay {
    const Header *header;
    const SourceFile *source;
    StrView module;
    ONE_VEC(StrView) classes;
} SwiftOverlay;

typedef struct PrefetchedMap {
    StrView name;
    const char *map;
    ClangText *text;
    CrReader *reader;
    bool found;
} PrefetchedMap;

typedef struct HeaderMaps {
    ClangImportConfig config;
    CoOptions given;
    CoDir system[4];
    uint32_t system_count;
    const char *const *base_includes;
    uint32_t base_include_count;
    ONE_VEC(const char *) project_includes, project_frameworks;
    ONE_VEC(const char *) extra_includes, extra_frameworks, extra_maps;
    ONE_VEC(ModuleOrigin) origins;
    ONE_VEC(FrameworkCategories) categories;
    ONE_VEC(SwiftOverlay) overlays;
    bool dirty;
    ONE_VEC(ClangMapHeader) headers;         /* of all module maps, by path */
    ONE_VEC(ClangMapHeader) sdk_headers;     /* of SDK usr/include module maps, lazily loaded, by path */
    const char *sdk_include;                 /* real path of the system include directory */
    bool sdk_headers_loaded;
    ONE_VEC(const char *) paths;             /* the maps that are given, and those in folders for includes */
    const char *described;                   /* the SDK and what lies beside it, if an image says what these modules have; else NULL */
    ONE_VEC(StrView) tried;                  /* modules that are entered, are being entered, or are in no map */
    ONE_VEC(PrefetchedMap) prefetched;       /* parallel clang_import_text + cr_open results */
    const char *trouble;                     /* of a map */
    const char *disobeyed;                   /* an option that a header would need; NULL: none */
} HeaderMaps;

/* The folder that holds the platforms and the toolchain; 0: the SDK stands alone. */
static uint32_t developer_folder(const char *sdk) {
    const char *at = sdk ? strstr(sdk, "/Platforms/") : NULL;
    return at ? (uint32_t)(at - sdk) : 0;
}

static const char **with_more(Arena *arena, const char *first, const char *second, const char *const *rest, uint32_t *count) {
    const uint32_t extra = second ? 2 : 1;
    const char **all = ONE_NEW_N(arena, const char *, *count + extra);
    if (*count) memcpy(all, rest, *count * sizeof *all);
    all[*count] = first;
    if (second) all[*count + 1] = second;
    *count += extra;
    return all;
}

/* As measured with -dump-clang-diagnostics; `__swift__` is 5.10 in the Swift 5 mode, else the version of the compiler. */
static const char *const swift_defines[] = {
    "SWIFT_CLASS_EXTRA=", "SWIFT_SDK_OVERLAY2_SCENEKIT_EPOCH=3", "SWIFT_SDK_OVERLAY_APPKIT_EPOCH=2",
    "SWIFT_SDK_OVERLAY_COREGRAPHICS_EPOCH=0", "SWIFT_SDK_OVERLAY_COREIMAGE_EPOCH=2", "SWIFT_SDK_OVERLAY_DISPATCH_EPOCH=2",
    "SWIFT_SDK_OVERLAY_FOUNDATION_EPOCH=8", "SWIFT_SDK_OVERLAY_GAMEPLAYKIT_EPOCH=1", "SWIFT_SDK_OVERLAY_PTHREAD_EPOCH=1",
    "SWIFT_SDK_OVERLAY_SPRITEKIT_EPOCH=1", "SWIFT_SDK_OVERLAY_UIKIT_EPOCH=2", "_ISO646_H_=1", "__ISO646_H=1",
    "__SWIFT_ATTR_SUPPORTS_SENDABLE_DECLS=1", "__SWIFT_ATTR_SUPPORTS_SENDING=1", "__SWIFT_COMPILER_VERSION=6004004003006"};

/* As the C preprocessor calls it; NULL: it has no such platform. */
static const char *c_platform(uint32_t platform) {
    const SdkPlatform *p = sdk_platform(platform);
    return p ? p->module : NULL;
}

static const char *availability_name(uint32_t platform) { return c_platform(sdk_device_platform(platform)); }

/* The defines of the options come behind those of the compiler, so that the last one counts, as clang has it. */
static void add_defines(Arena *a, ClangImportConfig *c, const CoOptions *given) {
    const char **all = ONE_NEW_N(a, const char *, c->define_count + given->macros.count + 1);
    memcpy(all, c->defines, c->define_count * sizeof *all);
    for (uint32_t i = 0; i < given->macros.count; i++) if (!given->macros.items[i].undefine) all[c->define_count++] = given->macros.items[i].text;
    c->defines = all;
}

static void record_project_dirs(Arena *a, HeaderMaps *maps, const OneOptions *o) {
    const char *sys_hdr = o->sdk_path ? one_printf(a, "%s/usr/include", o->sdk_path) : NULL;
    char sys_real[PATH_MAX];
    const char *sys_canon = sys_hdr ? realpath(sys_hdr, sys_real) : NULL;
    for (uint32_t i = 0; i < o->include_dir_count; i++) {
        const char *dir = o->include_dirs[i];
        char real[PATH_MAX];
        const char *canon = realpath(dir, real);
        if (!canon || (sys_hdr && !strcmp(dir, sys_hdr)) || (sys_canon && !strcmp(canon, sys_canon))) continue;
        *ONE_PUSH(a, &maps->project_includes) = one_printf(a, "%s", canon);
    }
    for (uint32_t i = 0; i < o->framework_dir_count; i++) {
        char real[PATH_MAX];
        const char *canon = realpath(o->framework_dirs[i], real);
        if (canon) *ONE_PUSH(a, &maps->project_frameworks) = one_printf(a, "%s", canon);
    }
    for (uint32_t i = 0; i < maps->given.dirs.count; i++) {
        const CoDir *dir = &maps->given.dirs.items[i];
        if (dir->group == CO_SYSTEM) continue;
        char real[PATH_MAX];
        const char *canon = realpath(dir->path, real);
        if (!canon) continue;
        if (dir->framework) *ONE_PUSH(a, &maps->project_frameworks) = one_printf(a, "%s", canon);
        else *ONE_PUSH(a, &maps->project_includes) = one_printf(a, "%s", canon);
    }
}

/* `*trouble`: an option of which we know that we would not obey it. */
static ClangImportConfig config_of(OneCx *cx, HeaderMaps *maps, const char **trouble) {
    const OneOptions *o = cx->options;
    Arena *a = cx->module->arena;
    ClangImportConfig c;
    CoOptions given;
    OneOptions cs_opts = *o;
    clang_import_config_init(&c);
    c.platform = c_platform(o->platform);
    if (!c.platform) *trouble = "of a platform whose C macros are not known";
    if (!co_read(a, o->c_args, o->c_arg_count, &given, trouble)) given = (CoOptions){0};
    maps->given = given;
    if (given.includes.count) *trouble = "-include is not obeyed yet";
    if (given.not_yet) *trouble = one_printf(a, "not obeyed yet: %s", given.not_yet);
    uint32_t systems = 0;
    c.minos = one_printf(a, "%u.%u", o->min_os >> 16, o->min_os >> 8 & 0xff);
    c.include_dirs = o->include_dirs;
    c.include_dir_count = o->include_dir_count;
    c.framework_dirs = o->framework_dirs;
    c.framework_dir_count = o->framework_dir_count;
    if (o->sdk_path) {
        /* The headers of the compiler itself come before those of the system. */
        const uint32_t folder = developer_folder(o->sdk_path);
        const char *system_headers = one_printf(a, "%s/usr/include", o->sdk_path);
        const char *own = one_printf(a, "%.*s/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/clang/include", (int)folder,
                                     o->sdk_path);
        c.include_dirs = with_more(a, folder ? own : system_headers, folder ? system_headers : NULL, c.include_dirs, &c.include_dir_count);
        c.framework_dirs = with_more(a, one_printf(a, "%s/System/Library/Frameworks", o->sdk_path),
                                      one_printf(a, "%s/System/Library/SubFrameworks", o->sdk_path), c.framework_dirs,
                                      &c.framework_dir_count);
        if (folder) {
            maps->system[systems++] = (CoDir){.path = own};
            /* Driver setup adds `<sdk>/usr/include` to `include_dirs`; exclude it
             * here so the toolchain's own resource headers stay ahead of it. */
            char sys_real[PATH_MAX];
            const char *sys_canon = realpath(system_headers, sys_real);
            uint32_t kept = 0;
            const char **inc = ONE_NEW_N(a, const char *, o->include_dir_count);
            for (uint32_t i = 0; i < o->include_dir_count; i++) {
                const char *dir = o->include_dirs[i];
                char dir_real[PATH_MAX];
                const char *dir_canon = sys_canon ? realpath(dir, dir_real) : NULL;
                if (!strcmp(dir, system_headers) || (sys_canon && dir_canon && !strcmp(dir_canon, sys_canon))) continue;
                inc[kept++] = dir;
            }
            cs_opts.include_dirs = inc;
            cs_opts.include_dir_count = kept;
        }
        maps->system[systems++] = (CoDir){.path = system_headers};
        maps->system[systems++] = (CoDir){.path = one_printf(a, "%s/System/Library/Frameworks", o->sdk_path), .framework = true};
        maps->system[systems++] = (CoDir){.path = one_printf(a, "%s/System/Library/SubFrameworks", o->sdk_path), .framework = true};
    }
    maps->system_count = systems;
    maps->base_includes = cs_opts.include_dirs;
    maps->base_include_count = cs_opts.include_dir_count;
    record_project_dirs(a, maps, o);
    c.find_ctx = cs_open(a, &given, &cs_opts, maps->system, maps->system_count, trouble);
    c.find = c.find_ctx ? cs_find : NULL;
    c.find_next = c.find_ctx ? cs_find_next : NULL;
    c.external = c.find_ctx && given.overlays.count ? cs_external : NULL;
    c.define_count = sizeof swift_defines / sizeof swift_defines[0];
    const char *swift_def = o->language_mode >= 6 ? "__swift__=60404"
                          : o->language_mode == 4 ? (o->language_mode_minor == 2 ? "__swift__=40200" : "__swift__=40150")
                                                  : "__swift__=51000";
    c.defines = with_more(a, swift_def, o->optimize ? "__OPTIMIZE__=1" : NULL,
                          swift_defines, &c.define_count);
    add_defines(a, &c, &given);
    return c;
}

static bool from_sdk(const OneCx *cx, StrView file) {
    const char *sdk = cx->options->sdk_path;
    const uint32_t folder = developer_folder(sdk), n = folder ? folder : sdk ? (uint32_t)strlen(sdk) : 0;
    return file.len == 1 || (n && file.len > n && !memcmp(file.ptr, sdk, n) && file.ptr[n] == '/');
}

static bool is_below(StrView file, const char *folder) {
    const size_t n = strlen(folder);
    return file.len > n && !memcmp(file.ptr, folder, n) && file.ptr[n] == '/';
}

#define MAP_IN_FRAMEWORK "Modules/module.modulemap"

/* The framework of `.../Name.framework/Headers/...`. */
static StrView framework_of(StrView file) {
    static const char mark[] = ".framework/";
    const char *at = memmem(file.ptr, file.len, mark, sizeof mark - 1), *from = at;
    while (from && from > file.ptr && from[-1] != '/') from--;
    return at ? sv_make(from, (uint32_t)(at - from)) : sv_empty();
}

static int by_path(const void *a, const void *b) {
    return strcmp(((const ClangMapHeader *)a)->path, ((const ClangMapHeader *)b)->path);
}

/* The module that a header belongs to; NULL: none, its text is part of whoever includes it. */
static const char *owner_of(const HeaderMaps *maps, Arena *arena, StrView file) {
    char path[PATH_MAX];
    if (file.len >= PATH_MAX) return NULL;
    char *name = strndup(file.ptr, file.len);
    const char *real = name ? realpath(name, path) : NULL;
    free(name);
    if (!real) return NULL;
    const StrView framework = framework_of(file);
    if (framework.len) {
        const char *map = one_printf(arena, "%.*s.framework/" MAP_IN_FRAMEWORK, (int)(framework.ptr + framework.len - file.ptr), file.ptr);
        if (!access(map, R_OK)) return one_printf(arena, "%.*s", (int)framework.len, framework.ptr);
    }
    const ClangMapHeader key = {.path = real};
    const ClangMapHeader *best = maps->headers.count ? bsearch(&key, maps->headers.items, maps->headers.count, sizeof key, by_path) : NULL;
    if (best && !best->folder) return best->module;
    best = NULL;
    for (uint32_t i = 0; i < maps->headers.count; i++) {
        const ClangMapHeader *h = &maps->headers.items[i];
        if (h->folder && is_below(sv_from_cstr(real), h->path) && (!best || strlen(h->path) > strlen(best->path))) best = h;
    }
    return best ? best->module : NULL;
}

static void load_sdk_headers(HeaderMaps *maps, OneCx *cx) {
    if (maps->sdk_headers_loaded) return;
    maps->sdk_headers_loaded = true;
    const char *sdk = cx->options->sdk_path;
    if (!sdk || !*sdk) return;
    Arena *a = dcl_table(cx)->arena;
    const char *inc_dir = one_printf(a, "%s/usr/include", sdk);
    DIR *dp = opendir(inc_dir);
    if (!dp) return;
    char resolved[PATH_MAX];
    if (realpath(inc_dir, resolved)) maps->sdk_include = one_printf(a, "%s", resolved);
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        const size_t nlen = strlen(ent->d_name);
        if (nlen <= 10 || strcmp(ent->d_name + nlen - 10, ".modulemap") != 0) continue;
        const char *map = one_printf(a, "%s/%s", inc_dir, ent->d_name);
        const ClangMapHeader *found = NULL;
        const char *trouble = NULL;
        const uint32_t count = clang_map_headers(a, map, &maps->config, &found, &trouble);
        for (uint32_t k = 0; k < count; k++) *ONE_PUSH(a, &maps->sdk_headers) = found[k];
    }
    closedir(dp);
    if (maps->sdk_headers.count) qsort(maps->sdk_headers.items, maps->sdk_headers.count, sizeof *maps->sdk_headers.items, by_path);
}

static const char *sdk_module_of(HeaderMaps *maps, OneCx *cx, StrView file, bool *textual) {
    char path[PATH_MAX];
    if (file.len >= PATH_MAX) return NULL;
    load_sdk_headers(maps, cx);
    if (!maps->sdk_headers.count) return NULL;
    char *name = strndup(file.ptr, file.len);
    const char *real = name ? realpath(name, path) : NULL;
    free(name);
    if (!real) return NULL;
    const ClangMapHeader key = {.path = real};
    const ClangMapHeader *best = bsearch(&key, maps->sdk_headers.items, maps->sdk_headers.count, sizeof key, by_path);
    if (best && !best->folder) return best->module;
    *textual = maps->sdk_include && is_below(sv_from_cstr(real), maps->sdk_include);
    return NULL;
}

/* `seen`: open addressing, `cap` places. */
static void add_header_import(Header *h, StrView *seen, uint32_t cap, StrView name) {
    uint32_t at = sv_hash(name) & (cap - 1);
    for (; seen[at].len; at = (at + 1) & (cap - 1)) if (sv_eq(seen[at], name)) return;
    seen[at] = name;
    one_text(&h->out, "@_exported import %.*s\n", (int)name.len, name.ptr);
    *ONE_PUSH(h->arena, &h->facts) = NULL;
}


static bool is_skipped_file(StrView file, const char *skip_header) {
    if (!skip_header || !*skip_header) return false;
    const size_t n = strlen(skip_header);
    return file.len >= n && !memcmp(file.ptr + file.len - n, skip_header, n) &&
           (file.len == n || file.ptr[file.len - n - 1] == '/');
}

/* Says which files are ours, and imports the modules of the others: whoever sees the header sees them too. `module` is
 * empty for a bridging header. */
static bool sort_files(Header *h, StrView module, const char *skip_header) {
    const HeaderMaps *maps = dcl_table(h->cx)->header_maps;
    const uint32_t n = cr_file_count(h->reader);
    uint32_t cap = 16;
    while (cap < n * 2) cap *= 2;
    StrView *seen = ONE_NEW_N(h->cx->arena, StrView, cap);
    const char **owners = ONE_NEW_N(h->cx->arena, const char *, n);
    bool *sdk = ONE_NEW_N(h->cx->arena, bool, n);
    bool *textual = ONE_NEW_N(h->cx->arena, bool, n);
    uint32_t *parent = ONE_NEW_N(h->cx->arena, uint32_t, n);
    bool ok = true;
    h->project = ONE_NEW_N(h->arena, bool, n);
    h->owners = ONE_NEW_N(h->arena, const char *, n);
    for (uint32_t i = 1; i < n; i++) {
        const StrView file = cr_file(h->reader, i);
        if (is_skipped_file(file, skip_header)) continue;
        if (from_sdk(h->cx, file)) {
            sdk[i] = true;
            const StrView framework = framework_of(file);
            if (framework.len) {
                add_header_import(h, seen, cap, framework);
            } else if (h->sdk && maps) {
                const char *smod = sdk_module_of((HeaderMaps *)maps, h->cx, file, &textual[i]);
                if (smod) {
                    const char *dot = strchr(smod, '.');
                    const StrView top = dot ? sv_make(smod, (uint32_t)(dot - smod)) : sv_from_cstr(smod);
                    if (sdk_find_module(h->sdk, top) != 0) add_header_import(h, seen, cap, top);
                }
            }
            continue;
        }
        owners[i] = i == 1 ? NULL : owner_of(maps, h->arena, file);
    }
    /* Map each included header to its first includer so transitive headers of
     * another module inherit that module's ownership instead of being re-emitted. */
    for (uint32_t k = 0; k < h->text->include_count; k++) {
        const ClangInclude *inc = &h->text->includes[k];
        if (!inc->file || !inc->parent) continue;
        const uint32_t fi = cr_file_named(h->reader, sv_from_cstr(inc->file));
        const uint32_t pi = cr_file_named(h->reader, sv_from_cstr(inc->parent));
        if (fi != UINT32_MAX && pi != UINT32_MAX && fi > 0 && pi > 0 && !parent[fi]) parent[fi] = pi;
    }
    for (uint32_t i = 1; i < n; i++) {
        const StrView file = cr_file(h->reader, i);
        /* A non-modular system header belongs to the module that
         * includes its text. Stop at the first modular header so that
         * implementation details of SDK modules stay in those modules. */
        uint32_t source = i;
        for (uint32_t steps = 0; textual[source] && steps < n; steps++) source = parent[source];
        if (!source || sdk[source] || is_skipped_file(file, skip_header)) continue;
        const char *owner = owners[i];
        if (!owner && i > 1) {
            uint32_t p = parent[i];
            for (uint32_t steps = 0; p && steps < n; steps++, p = parent[p]) {
                if (sdk[p] && !textual[p]) break;
                if (owners[p]) { owner = owners[p]; break; }
            }
        }
        h->project[i] = !owner || sv_eq_cstr(module, owner);
        if (h->project[i]) continue;
        h->owners[i] = owner;
        add_header_import(h, seen, cap, sv_from_cstr(owner));
        ok &= dcl_add_map_module(h->cx, sv_from_cstr(owner));
    }
    return ok;
}

/* `module`: empty for a bridging header. NULL: refused. */
static Header *write_header(OneCx *cx, const ClangText *text, StrView module, const char *skip_header,
                            CrReader *prefetched_reader) {
    Header *h = ONE_NEW(cx->module->arena, Header);
    h->cx = cx;
    h->arena = cx->module->arena;
    h->text = text;
    h->out.arena = h->arena;
    h->sdk = dcl_sdk_image(cx);
    h->is_underlying = dcl_table(cx)->hidden_module != NULL;
    h->skip_header = skip_header;
    h->reader = prefetched_reader ? prefetched_reader : cr_open(h->arena, text, availability_name(cx->options->platform));
    one_text(&h->out, "// swift-interface-format-version: 1.0\n");
    if (!sort_files(h, module, skip_header)) return NULL;
    if (text->trouble) hd_leave_out(h, sv_empty(), text->trouble);
    for (uint32_t i = 0; i < cr_count(h->reader); i++) {
        if (!h->project[cr_in_file(h->reader, i)]) continue;
        if (is_skipped_file(cr_file(h->reader, cr_in_file(h->reader, i)), skip_header)) continue;
        const CrDecl *d = cr_at(h->reader, i);
        const char *why = d->why ? d->why : d->is_objc && !h->sdk ? "Objective-C without an image of the SDK" : NULL;
        StrView name;
        for (uint32_t k = 0; why && cr_name_in(h->reader, i, k, &name); k++) hd_leave_out(h, name, why);
        if (why && !cr_name_in(h->reader, i, 0, &name)) hd_leave_out(h, sv_empty(), why);
        if (!why && d->is_objc) hd_add_objc(h, d);
        for (uint32_t k = 0; !why && k < d->entity_count; k++) add_entity(h, d->entities[k], module);
    }
    flush_props(h);
    for (uint32_t i = 0; i < text->macro_count; i++) {
        if (is_wanted(h, text->macros[i].file) && !is_skipped_file(sv_from_cstr(text->macros[i].file), skip_header))
            add_macro(h, &text->macros[i]);
    }
    for (uint32_t i = 0; i < h->imports.count; i++) {
        one_text(&h->out, "@_exported import %s\n", h->imports.items[i]);
        *ONE_PUSH(h->arena, &h->facts) = NULL;
    }
    return h;
}

/* ---- Entering it ---- */

static uint32_t hash_pointer(const void *p) { return (uint32_t)(((uintptr_t)p >> 4) * 2654435761u); }

static void index_left_out(Header *h) {
    h->left_cap = 4;
    while (h->left_cap < h->left.count * 2) h->left_cap *= 2;
    h->left_slots = ONE_NEW_N(h->arena, uint32_t, h->left_cap);
    for (uint32_t i = 0; i < h->left.count; i++) {
        uint32_t at = sv_hash(h->left.items[i].name) & (h->left_cap - 1);
        while (h->left_slots[at]) at = (at + 1) & (h->left_cap - 1);
        h->left_slots[at] = i + 1;
    }
}

static void index_facts(Header *h, const ModuleDecls *decls) {
    h->cap = 16;
    while (h->cap < decls->count * 2) h->cap *= 2;
    h->slots = ONE_NEW_N(h->arena, FactSlot, h->cap);
    h->c_names = ONE_NEW_N(h->arena, CNameSlot, h->cap);
    h->classes = ONE_NEW_N(h->arena, StrView, h->cap);
    for (uint32_t i = 0; i < decls->count; i++) {
        const HeaderFact *f = h->facts.items[i];
        if (!f) continue;
        uint32_t at = hash_pointer(decls->items[i]) & (h->cap - 1);
        while (h->slots[at].ast) at = (at + 1) & (h->cap - 1);
        h->slots[at] = (FactSlot){decls->items[i], f};
        if (f->f.kind == SDK_FOREIGN_OBJC_CLASS && f->f.c_name) {
            const StrView name = sv_from_cstr(f->f.c_name);
            for (at = sv_hash(name) & (h->cap - 1); h->classes[at].len; at = (at + 1) & (h->cap - 1)) if (sv_eq(h->classes[at], name)) break;
            h->classes[at] = name;
        }
        if (!f->entity || f->entity->what == CR_ENUMERATOR) continue;
        const StrView key = f->overload_text.len ? sv_from_cstr(f->f.c_name) : f->entity->name;
        at = sv_hash(key) & (h->cap - 1);
        while (h->c_names[at].ast) at = (at + 1) & (h->cap - 1);
        h->c_names[at] = (CNameSlot){key, decls->items[i]};
    }
}

static const HeaderFact *fact_of(const Header *h, const Dcl *d) {
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || !d->ast) return NULL;
    for (uint32_t at = hash_pointer(d->ast) & (h->cap - 1); h->slots[at].ast; at = (at + 1) & (h->cap - 1)) {
        if (h->slots[at].ast == d->ast) return h->slots[at].fact;
    }
    return NULL;
}

static const struct SdkForeign *header_foreign(OneCx *cx, void *ctx, const Dcl *d) {
    (void)cx;
    const HeaderFact *f = fact_of(ctx, d);
    return f && f->f.kind ? &f->f : NULL;
}

/* The raw value of an enum, an option set or a typedef, and its inits: each file that uses one contains it. */
static bool is_raw_value(const Header *h, const Dcl *d) {
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (!d || (d->kind != DCL_INIT && d->kind != DCL_VAR)) return false;
    const HeaderFact *type = fact_of(h, d->parent);
    if (!type) return false;
    if (type->f.kind == SDK_FOREIGN_ERROR_ENUM) return d->parent->kind == DCL_ENUM;
    return type->f.kind == SDK_FOREIGN_ENUM || type->f.kind == SDK_FOREIGN_OPTION_SET || type->f.kind == SDK_FOREIGN_NEWTYPE;
}

static bool is_from_swift_overlay(OneCx *cx, const Header *h, const Dcl *d) {
    const HeaderMaps *maps = dcl_table(cx)->header_maps;
    if (!maps || !maps->overlays.count || !d) return false;
    const DclFile *file = NULL;
    for (const Dcl *cur = d; cur; cur = cur->parent) {
        if (dcl_rec(cur)->in) { file = dcl_rec(cur)->in; break; }
    }
    if (!file || !file->source) return false;
    for (uint32_t i = 0; i < maps->overlays.count; i++) {
        if (maps->overlays.items[i].header == h && maps->overlays.items[i].source == file->source) return true;
    }
    return false;
}

static DclReach reach_in_swift_overlay(OneCx *cx, const Dcl *d) {
    DclReach reach = DCL_EXTERNAL;
    if (d->kind == DCL_MACRO) return DCL_NOWHERE;
    if (d->flags & DCL_F_DYNAMIC) return DCL_OBJC;
    const Ty *up = NULL;
    if (d->kind == DCL_CLASS && (d->flags & DCL_F_OBJC) && dcl_superclass(cx, d, &up) && !up) return DCL_OBJC;
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        if (d->flags & DCL_F_UNAVAILABLE) return DCL_NOWHERE;
        if (dcl_has_attr(dcl_attrs(d), "@_alwaysEmitIntoClient")) reach = DCL_CLIENT;
    }
    return reach;
}

/* An init of a C record is in no header: whoever calls it makes it, see lw_imported.c. */
static DclReach header_reach(OneCx *cx, void *ctx, const Dcl *d) {
    if (is_from_swift_overlay(cx, ctx, d)) return reach_in_swift_overlay(cx, d);
    const Dcl *member = d->kind == DCL_ACCESSOR ? d->parent : d;
    const HeaderFact *f = fact_of(ctx, d), *around = d->parent ? fact_of(ctx, d->parent) : NULL;
    if (!f && around && d->kind == DCL_INIT && (around->f.kind == SDK_FOREIGN_STRUCT || around->f.kind == SDK_FOREIGN_UNION)) return DCL_CLIENT;
    const HeaderFact *owner = member && member->parent ? fact_of(ctx, member->parent) : NULL;
    if (owner && owner->f.kind == SDK_FOREIGN_ERROR_ENUM && member->parent->kind == DCL_STRUCT) {
        if (!f && !(member->flags & DCL_F_STATIC) &&
            (member->kind == DCL_INIT || (member->kind == DCL_VAR && sv_eq_cstr(member->name, "_nsError")))) return DCL_CLIENT;
        if (d->kind == DCL_ACCESSOR && d->acc == DCL_GET &&
            (member->flags & DCL_F_STATIC) && member->kind == DCL_VAR && sv_eq_cstr(member->name, "errorDomain") &&
            (!f || !f->f.kind || f->f.kind == SDK_FOREIGN_GLOBAL)) return DCL_CLIENT;
        if (!f && ((member->kind == DCL_VAR && (member->flags & DCL_F_STATIC)) || d->kind == DCL_ACCESSOR)) return DCL_C;
    }
    return f ? f->reach : is_raw_value(ctx, d) ? DCL_CLIENT : DCL_NOWHERE;
}


static const char *header_left_out(void *ctx, StrView name) {
    const Header *h = ctx;
    for (uint32_t at = sv_hash(name) & (h->left_cap - 1); h->left_slots[at]; at = (at + 1) & (h->left_cap - 1)) {
        const LeftOut *l = &h->left.items[h->left_slots[at] - 1];
        if (sv_eq(l->name, name)) return l->why;
    }
    return NULL;
}

static void header_correct(OneCx *cx, void *ctx, const Dcl *d, const AstAccessor *accs, uint32_t count, DclStorage *out) {
    (void)cx;
    (void)accs;
    (void)count;
    const HeaderFact *f = fact_of(ctx, d);
    if (!f || f->f.kind != SDK_FOREIGN_FIELD) return;
    const HeaderFact *around = d->parent && d->parent->kind != DCL_MODULE ? fact_of(ctx, d->parent) : NULL;
    const bool in_union = around && around->f.kind == SDK_FOREIGN_UNION;
    const bool shared = f->shared || in_union || (f->f.flags & SDK_FOREIGN_BITFIELD);
    out->stored = !shared;
    out->maybe_stored = shared;
}

/* Without .isolation: the rules for source hold, for `@MainActor` in the text and for what subclasses take over. */
static const DclImageOps header_ops = {.foreign = header_foreign, .reach = header_reach, .correct = header_correct};

/* When a C module forward-declares `struct tag` from another imported C module
 * that defines the struct completely, import pointers to it as typed pointers. */
static const char *external_complete_record(Draft *d, const CrRecord *rec) {
    if (!rec->tag.len) return NULL;
    const uint32_t nf = d->h->owners ? cr_file_count(d->h->reader) : 0;
    for (uint32_t i = 1; i < nf; i++) {
        const char *owner = d->h->owners[i];
        if (!owner) continue;
        bool seen = false;
        for (uint32_t j = 1; j < i && !seen; j++) seen = d->h->owners[j] && !strcmp(d->h->owners[j], owner);
        if (seen) continue;
        const DclMod *mod = dcl_mod_named(d->h->cx, sv_from_cstr(owner), false);
        if (!mod || mod->over != &header_ops || !mod->files.count) continue;
        const Header *oh = mod->over_ctx;
        const DclVec *top = &mod->files.items[0]->top;
        for (uint32_t k = 0; k < top->count; k++) {
            const Dcl *decl = top->items[k];
            if (decl->kind != DCL_STRUCT) continue;
            const HeaderFact *f = fact_of(oh, decl);
            if (!f || (f->f.kind != SDK_FOREIGN_STRUCT && f->f.kind != SDK_FOREIGN_UNION)) continue;
            if ((f->f.c_name && sv_eq_cstr(rec->tag, f->f.c_name)) || sv_eq(decl->name, rec->tag))
                return one_printf(d->h->arena, "%s.%.*s", owner, (int)decl->name.len, decl->name.ptr);
        }
    }
    return hd_sdk_path(d->h, imported_record(d->h, rec));
}

/* What the text cannot say, or what a file of ours would mean by it in another way. */
static void set_flags(Header *h, const DclVec *members, uint32_t depth) {
    for (uint32_t i = 0; i < members->count; i++) {
        DclRec *r = dcl_rec(members->items[i]);
        const HeaderFact *f = fact_of(h, &r->d);
        if (f && (f->f.kind == SDK_FOREIGN_OBJC_METHOD || f->f.kind == SDK_FOREIGN_OBJC_PROPERTY)) r->d.flags |= DCL_F_OBJC | DCL_F_DYNAMIC;
        if (f && (f->f.kind == SDK_FOREIGN_OBJC_CLASS || f->f.kind == SDK_FOREIGN_OBJC_PROTOCOL)) r->d.flags |= DCL_F_OBJC;
        if (f && f->f.kind == SDK_FOREIGN_OBJC_PROTOCOL) r->d.flags |= DCL_F_CLASS_BOUND;
        if (f && r->d.kind == DCL_INIT && (f->f.flags & SDK_FOREIGN_FACTORY)) r->d.flags |= DCL_F_CONVENIENCE;
        if (f && f->open && r->body) r->body->open = f->open;
        if (depth < 8 && r->body) set_flags(h, &r->body->members, depth + 1);
    }
}

static bool refuse(OneCx *cx, const char *what) {
    return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "a C header: %s", what);
}

static void collect_overlay_classes(Arena *arena, SwiftOverlay *ov, const SourceFile *source) {
    if (!source) return;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        const AstDecl *d = source->decls[i];
        if (!d || d->kind != DECL_CLASS) continue;
        const AstAttr *objc = dcl_get_attr(d->attrs, "@objc");
        if (!objc) continue;
        const char *runtime = NULL;
        if (objc->raw_args.len) {
            OneText name = {.arena = arena};
            for (uint32_t k = 0; k < objc->raw_args.len; k++) {
                const char c = objc->raw_args.ptr[k];
                if (!isspace((unsigned char)c) && c != '(' && c != ')' && c != '`' && c != '"') one_text(&name, "%c", c);
            }
            if (name.count) runtime = name.items;
        }
        if (runtime) {
            *ONE_PUSH(arena, &ov->classes) = sv_from_cstr(runtime);
        } else if (d->as.type_decl.name.name.len) {
            const StrView cname = d->as.type_decl.name.name;
            const char *mangled = one_printf(arena, "_TtC%u%.*s%u%.*s", ov->module.len, (int)ov->module.len, ov->module.ptr,
                                             cname.len, (int)cname.len, cname.ptr);
            *ONE_PUSH(arena, &ov->classes) = sv_from_cstr(mangled);
        }
    }
}

static DclMod *enter_header(OneCx *cx, StrView module, Header *h, SourceFile *swift_source) {
    ParseResult result;
    SourceFile *source = parse_source_file(h->arena, one_printf(h->arena, "%.*s", (int)h->out.count, h->out.items), h->out.count, &result);
    ModuleDecls decls = {0};
    if (!result.ok) {
        refuse(cx, one_printf(cx->arena, "its Swift text, line %u: %s", result.first_error.loc.line, result.first_error.msg));
        return NULL;
    }
    module_image_decls(h->arena, source, &decls);
    if (decls.count != h->facts.count) { refuse(cx, "its facts do not fit its declarations"); return NULL; }
    index_facts(h, &decls);
    index_left_out(h);
    DclMod *m = dcl_mod_named(cx, arena_copy_sv(h->arena, module), true);
    if (!m->image || m->ops || m->files.count) { refuse(cx, "there is another module of its name"); return NULL; }
    /* Generated accessor bodies are checked in the header's module, with the language mode of C imports. */
    static const OneOptions options = {.language_mode = 5};
    m->options = &options;
    m->language_mode = options.language_mode;
    m->evolution = false;                                             /* the layouts of C are fixed */
    m->over = &header_ops;
    m->over_ctx = h;
    m->left_out = header_left_out;
    if (swift_source) {
        HeaderMaps *maps = dcl_table(cx)->header_maps;
        Arena *ma = dcl_table(cx)->arena;
        SwiftOverlay *ov = ONE_PUSH(ma, &maps->overlays);
        *ov = (SwiftOverlay){.header = h, .source = swift_source, .module = arena_copy_sv(ma, module)};
        collect_overlay_classes(ma, ov, swift_source);
    }
    if (!dcl_add_names(cx, source, UINT32_MAX - m->image)) return NULL;
    m->files.items[0]->open = h->open;
    if (swift_source && !dcl_add_names(cx, swift_source, UINT32_MAX - m->image)) return NULL;
    if (!dcl_add_members(cx, source, UINT32_MAX - m->image)) return NULL;
    if (swift_source && !dcl_add_members(cx, swift_source, UINT32_MAX - m->image)) return NULL;
    set_flags(h, &m->files.items[0]->top, 0);
    return m;
}

/* ---- Which headers ---- */

/* The driver looks for headers in the SDK too, but what an image has is not read a second time from them. */
static const char *described_folder(Arena *arena, const OneOptions *o) {
    const char *path = o->sdk_image_path ? dcl_platform_folder(arena, o->sdk_path) : NULL;
    return path ? one_printf(arena, "%s/", path) : NULL;
}

static bool is_described(const HeaderMaps *maps, const char *file) {
    char path[PATH_MAX];
    return maps->described && realpath(file, path) && !strncmp(path, maps->described, strlen(maps->described));
}

static bool has_path_in(const char *const *list, uint32_t count, const char *path) {
    for (uint32_t i = 0; i < count; i++) if (!strcmp(list[i], path)) return true;
    return false;
}

static void add_hint_map(HeaderMaps *maps, Arena *a, const char *path);

static void add_include_dir_maps(HeaderMaps *maps, Arena *a, const char *dir, bool hint) {
    const char *direct = one_printf(a, "%s/module.modulemap", dir);
    if (!access(cs_external(maps->config.find_ctx, direct, NULL), R_OK)) {
        if (hint) add_hint_map(maps, a, direct);
        else if (!has_path_in(maps->paths.items, maps->paths.count, direct)) *ONE_PUSH(a, &maps->paths) = direct;
    }
    if (is_described(maps, dir)) return;
    DIR *dp = opendir(dir);
    if (!dp) return;
    for (const struct dirent *e; (e = readdir(dp)) != NULL;) {
        if (e->d_name[0] == '.' || e->d_type == DT_REG) continue;
        const char *map = one_printf(a, "%s/%s/module.modulemap", dir, e->d_name);
        if (access(cs_external(maps->config.find_ctx, map, NULL), R_OK) != 0) continue;
        if (hint) add_hint_map(maps, a, map);
        else if (!has_path_in(maps->paths.items, maps->paths.count, map)) *ONE_PUSH(a, &maps->paths) = map;
    }
    closedir(dp);
}

static HeaderMaps *open_maps(OneCx *cx) {
    DclTable *t = dcl_table(cx);
    const OneOptions *o = cx->options;
    if (t->header_maps) return t->header_maps;
    HeaderMaps *maps = t->header_maps = ONE_NEW(t->arena, HeaderMaps);
    maps->config = config_of(cx, maps, &maps->disobeyed);
    maps->config.file_cache = clang_file_cache_new(t->arena);
    maps->described = described_folder(t->arena, o);
    for (uint32_t i = 0; i < o->module_map_count; i++) *ONE_PUSH(t->arena, &maps->paths) = o->module_maps[i];
    for (uint32_t i = 0; i < o->include_dir_count; i++) add_include_dir_maps(maps, t->arena, o->include_dirs[i], false);
    for (uint32_t i = 0; i < maps->paths.count; i++) {
        const ClangMapHeader *found = NULL;
        const char *trouble;
        const uint32_t count = clang_map_headers(t->arena, maps->paths.items[i], &maps->config, &found, &trouble);
        for (uint32_t k = 0; k < count; k++) *ONE_PUSH(t->arena, &maps->headers) = found[k];
        if (trouble) maps->trouble = trouble;
    }
    if (maps->headers.count) qsort(maps->headers.items, maps->headers.count, sizeof *maps->headers.items, by_path);
    return maps;
}

/* The image describes a single version of the headers. For an older language
 * mode, ask the same preprocessor as for a bridging header about categories
 * that may have disappeared. Keep just the selectors, once per framework. */
static void read_categories(OneCx *cx, HeaderMaps *maps, FrameworkCategories *out) {
    Arena tmp;
    arena_init(&tmp, 64u * 1024u);
    const char *map = one_printf(&tmp, "%s/System/Library/Frameworks/%s.framework/" MAP_IN_FRAMEWORK,
                                 cx->options->sdk_path, out->module);
    ClangText text;
    if (clang_import_text(&tmp, map, out->module, &maps->config, &text)) {
        CrReader *reader = cr_open(&tmp, &text, availability_name(cx->options->platform));
        Arena *a = cx->module->arena;
        for (uint32_t i = 0; i < cr_count(reader); i++) {
            StrView class;
            if (!cr_category(reader, i, &class) ||
                !sv_eq_cstr(framework_of(cr_file(reader, cr_in_file(reader, i))), out->module)) continue;
            const CrObjc *c = cr_objc(reader, cr_at(reader, i));
            if (!c || c->attrs.unavailable || c->attrs.swift_private) continue;
            class = arena_copy_sv(a, class);
            for (uint32_t j = 0; j < c->member_count; j++) {
                const CrMember *m = &c->members[j];
                if (m->is_property || !m->selector || m->why || m->attrs.unavailable || m->attrs.swift_private) continue;
                *ONE_PUSH(a, &out->methods) = (CategoryMethod){class, arena_copy_sv(a, sv_from_cstr(m->selector)), m->is_static};
            }
        }
    }
    arena_free(&tmp);
}

bool dcl_header_category_method(OneCx *cx, const char *module, const char *class, const char *selector, bool is_static) {
    HeaderMaps *maps = open_maps(cx);
    uint32_t i = 0;
    while (i < maps->categories.count && strcmp(maps->categories.items[i].module, module)) i++;
    if (i == maps->categories.count) {
        FrameworkCategories *entry = ONE_PUSH(cx->module->arena, &maps->categories);
        entry->module = module;
        read_categories(cx, maps, entry);
    }
    const FrameworkCategories *entry = &maps->categories.items[i];
    for (uint32_t j = 0; j < entry->methods.count; j++) {
        const CategoryMethod *m = &entry->methods.items[j];
        if (m->is_static == is_static && sv_eq_cstr(m->class, class) && sv_eq_cstr(m->selector, selector)) return true;
    }
    return false;
}

static void refresh_maps(OneCx *cx, HeaderMaps *maps) {
    if (!maps->dirty) return;
    maps->dirty = false;
    Arena *a = cx->module->arena;
    const OneOptions *o = cx->options;
    const uint32_t inc_n = maps->base_include_count + maps->extra_includes.count;
    const char **inc = ONE_NEW_N(a, const char *, inc_n + 1);
    for (uint32_t i = 0; i < maps->base_include_count; i++) inc[i] = maps->base_includes[i];
    for (uint32_t i = 0; i < maps->extra_includes.count; i++) inc[maps->base_include_count + i] = maps->extra_includes.items[i];
    const uint32_t fw_n = o->framework_dir_count + maps->extra_frameworks.count;
    const char **fw = ONE_NEW_N(a, const char *, fw_n + 1);
    for (uint32_t i = 0; i < o->framework_dir_count; i++) fw[i] = o->framework_dirs[i];
    for (uint32_t i = 0; i < maps->extra_frameworks.count; i++) fw[o->framework_dir_count + i] = maps->extra_frameworks.items[i];
    OneOptions cs_opts = *o;
    cs_opts.include_dirs = inc;
    cs_opts.include_dir_count = inc_n;
    cs_opts.framework_dirs = fw;
    cs_opts.framework_dir_count = fw_n;
    const char *trouble = NULL;
    CSearch *search = cs_open(a, &maps->given, &cs_opts, maps->system, maps->system_count, &trouble);
    if (search) {
        maps->config.find_ctx = search;
        maps->config.find = cs_find;
    }
    const char **cfg_inc = ONE_NEW_N(a, const char *, maps->config.include_dir_count + maps->extra_includes.count + 1);
    memcpy(cfg_inc, maps->config.include_dirs, maps->config.include_dir_count * sizeof *cfg_inc);
    uint32_t cfg_inc_n = maps->config.include_dir_count;
    for (uint32_t i = 0; i < maps->extra_includes.count; i++) {
        if (!has_path_in(cfg_inc, cfg_inc_n, maps->extra_includes.items[i])) cfg_inc[cfg_inc_n++] = maps->extra_includes.items[i];
    }
    maps->config.include_dirs = cfg_inc;
    maps->config.include_dir_count = cfg_inc_n;
    const char **cfg_fw = ONE_NEW_N(a, const char *, maps->config.framework_dir_count + maps->extra_frameworks.count + 1);
    memcpy(cfg_fw, maps->config.framework_dirs, maps->config.framework_dir_count * sizeof *cfg_fw);
    uint32_t cfg_fw_n = maps->config.framework_dir_count;
    for (uint32_t i = 0; i < maps->extra_frameworks.count; i++) {
        if (!has_path_in(cfg_fw, cfg_fw_n, maps->extra_frameworks.items[i])) cfg_fw[cfg_fw_n++] = maps->extra_frameworks.items[i];
    }
    maps->config.framework_dirs = cfg_fw;
    maps->config.framework_dir_count = cfg_fw_n;
}

static void add_hint_map(HeaderMaps *maps, Arena *a, const char *path) {
    if (has_path_in(maps->paths.items, maps->paths.count, path)) return;
    *ONE_PUSH(a, &maps->paths) = path;
    *ONE_PUSH(a, &maps->extra_maps) = path;
    const ClangMapHeader *found = NULL;
    const char *trouble = NULL;
    const uint32_t count = clang_map_headers(a, path, &maps->config, &found, &trouble);
    for (uint32_t k = 0; k < count; k++) *ONE_PUSH(a, &maps->headers) = found[k];
    if (count && maps->headers.count) qsort(maps->headers.items, maps->headers.count, sizeof *maps->headers.items, by_path);
    maps->tried.count = 0;
}

bool dcl_header_add_map_hint(OneCx *cx, const char *hint);
bool dcl_header_add_map_hint(OneCx *cx, const char *hint) {
    if (!hint || (hint[0] != 'M' && hint[0] != 'I' && hint[0] != 'F') || hint[1] != ':') return true;
    const char *raw = hint + 2;
    char real[PATH_MAX];
    const char *canon = realpath(raw, real);
    if (!canon || access(canon, R_OK) != 0) return true;
    HeaderMaps *maps = open_maps(cx);
    Arena *a = dcl_table(cx)->arena;
    const char *copy = one_printf(a, "%s", canon);
    if (hint[0] == 'M') {
        add_hint_map(maps, a, copy);
    } else if (hint[0] == 'I') {
        if (!has_path_in(maps->extra_includes.items, maps->extra_includes.count, copy)) {
            *ONE_PUSH(a, &maps->extra_includes) = copy;
            maps->dirty = true;
            maps->tried.count = 0;
        }
        add_include_dir_maps(maps, a, copy, true);
    } else {
        if (!has_path_in(maps->extra_frameworks.items, maps->extra_frameworks.count, copy)) {
            *ONE_PUSH(a, &maps->extra_frameworks) = copy;
            maps->dirty = true;
            maps->tried.count = 0;
        }
    }
    return true;
}

typedef ONE_VEC(const char *) PathVec;

static void push_hint_unique(Arena *a, PathVec *out, const char *tag, const char *path) {
    if (!path || !*path) return;
    char real[PATH_MAX];
    const char *canon = realpath(path, real);
    if (!canon) return;
    const char *entry = one_printf(a, "%s:%s", tag, canon);
    if (!has_path_in(out->items, out->count, entry)) *ONE_PUSH(a, out) = entry;
}

uint32_t dcl_header_collect_hints(OneCx *cx, StrView module, const char *const **out);
uint32_t dcl_header_collect_hints(OneCx *cx, StrView module, const char *const **out) {
    *out = NULL;
    const char *dot = module.len ? memchr(module.ptr, '.', module.len) : NULL;
    const StrView name = dot ? sv_make(module.ptr, (uint32_t)(dot - module.ptr)) : module;
    const DclMod *mod = dcl_mod_named(cx, name, false);
    const HeaderMaps *maps = dcl_table(cx)->header_maps;
    if (!mod || mod->over != &header_ops || !maps) return 0;
    PathVec hints = {0};
    Arena *a = cx->arena;
    for (uint32_t i = 0; i < maps->origins.count; i++) {
        if (sv_eq(maps->origins.items[i].name, name)) push_hint_unique(a, &hints, "M", maps->origins.items[i].map);
    }
    for (uint32_t i = 0; i < maps->paths.count; i++) {
        if (!is_described(maps, maps->paths.items[i])) push_hint_unique(a, &hints, "M", maps->paths.items[i]);
    }
    for (uint32_t i = 0; i < maps->project_includes.count; i++) push_hint_unique(a, &hints, "I", maps->project_includes.items[i]);
    for (uint32_t i = 0; i < maps->extra_includes.count; i++) push_hint_unique(a, &hints, "I", maps->extra_includes.items[i]);
    for (uint32_t i = 0; i < maps->project_frameworks.count; i++) push_hint_unique(a, &hints, "F", maps->project_frameworks.items[i]);
    for (uint32_t i = 0; i < maps->extra_frameworks.count; i++) push_hint_unique(a, &hints, "F", maps->extra_frameworks.items[i]);
    *out = hints.items;
    return hints.count;
}

/* Defined in dcl_import.c. */
const char *dcl_framework_swiftinterface(OneCx *cx, const char *fw_dir, StrView name);

static char *read_text_file(Arena *arena, const char *path, uint32_t *len_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 64 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = arena_alloc(arena, (size_t)sz + 1, 1);
    size_t got = sz ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (got != (size_t)sz) return NULL;
    buf[sz] = '\0';
    *len_out = (uint32_t)sz;
    return buf;
}

/* Finds the `header "..."` declared by `module <Name>.Swift { ... }` in a framework module map. */
static const char *swift_header_in_map(Arena *arena, const char *map_path, StrView name) {
    uint32_t len = 0;
    const char *buf = read_text_file(arena, map_path, &len);
    if (!buf) return NULL;
    const char *target = one_printf(arena, "%.*s.Swift", (int)name.len, name.ptr);
    const size_t tlen = strlen(target);
    const char *p = buf, *end = buf + len;
    while (p < end) {
        while (p < end && isspace((unsigned char)*p)) p++;
        if (end - p >= 2 && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
        if (end - p >= 2 && p[0] == '/' && p[1] == '*') {
            p += 2;
            while (end - p >= 2 && !(p[0] == '*' && p[1] == '/')) p++;
            if (end - p >= 2) p += 2;
            continue;
        }
        if (end - p < 6 || memcmp(p, "module", 6) != 0 || (p + 6 < end && (isalnum((unsigned char)p[6]) || p[6] == '_'))) {
            p++;
            continue;
        }
        p += 6;
        while (p < end && isspace((unsigned char)*p)) p++;
        const char *mstart = p;
        while (p < end && (isalnum((unsigned char)*p) || *p == '_' || *p == '.')) p++;
        if ((size_t)(p - mstart) != tlen || memcmp(mstart, target, tlen) != 0) continue;
        while (p < end && *p != '{') p++;
        if (p >= end) break;
        p++;
        uint32_t depth = 1;
        while (p < end && depth) {
            if (*p == '{') { depth++; p++; continue; }
            if (*p == '}') { depth--; p++; continue; }
            if (depth == 1 && end - p >= 6 && memcmp(p, "header", 6) == 0 && (isalnum((unsigned char)p[6]) || p[6] == '_') == 0) {
                p += 6;
                while (p < end && isspace((unsigned char)*p)) p++;
                if (p < end && *p == '"') {
                    const char *hstart = ++p;
                    while (p < end && *p != '"') p++;
                    if (p < end) return one_printf(arena, "%.*s", (int)(p - hstart), hstart);
                }
            }
            p++;
        }
        break;
    }
    return NULL;
}

static SourceFile *load_swiftinterface(OneCx *cx, const char *path) {
    Arena *a = cx->module->arena;
    uint32_t len = 0;
    const char *text = read_text_file(a, path, &len);
    if (!text) { refuse(cx, "cannot read framework .swiftinterface"); return NULL; }
    ParseResult result = {0};
    SourceFile *source = parse_source_file(a, text, len, &result);
    if (!result.ok) {
        refuse(cx, one_printf(cx->arena, "framework .swiftinterface, line %u: %s", result.first_error.loc.line, result.first_error.msg));
        return NULL;
    }
    return source;
}

static bool add_bridging_header(OneCx *cx) {
    ClangText *text = ONE_NEW(cx->module->arena, ClangText);
    if (open_maps(cx)->disobeyed) return refuse(cx, open_maps(cx)->disobeyed);
    if (!clang_import_text(cx->module->arena, cx->options->bridging_header, NULL, &open_maps(cx)->config, text)) {
        return refuse(cx, text->trouble);
    }
    Header *h = write_header(cx, text, sv_empty(), NULL, NULL);
    DclMod *m = h ? enter_header(cx, sv_from_cstr("__ObjC"), h, NULL) : NULL;
    if (!m) return false;
    dcl_rec(dcl_this_module(cx))->mod->bridging = m;
    dcl_table(cx)->import_gen++;
    return true;
}

static const PrefetchedMap *find_prefetched(const HeaderMaps *maps, StrView name, const char *map) {
    for (uint32_t i = 0; i < maps->prefetched.count; i++) {
        const PrefetchedMap *pm = &maps->prefetched.items[i];
        if (pm->found && pm->map && sv_eq(pm->name, name) && !strcmp(pm->map, map)) return pm;
    }
    return NULL;
}

/* `*missing`: why the map has no such module; NULL: it has. False: it is refused. */
static bool add_from_map(OneCx *cx, const char *map, StrView name, const char *swift_iface, const char **missing) {
    HeaderMaps *maps = open_maps(cx);
    refresh_maps(cx, maps);
    const PrefetchedMap *pm = find_prefetched(maps, name, map);
    ClangText *text = pm ? pm->text : ONE_NEW(cx->module->arena, ClangText);
    CrReader *prefetched_reader = pm ? pm->reader : NULL;
    const bool found = pm ? true
                          : clang_import_text(cx->module->arena, map,
                                              one_printf(cx->module->arena, "%.*s", (int)name.len, name.ptr),
                                              &maps->config, text);
    *missing = found ? NULL : text->trouble;
    if (!found) return true;
    if (maps->disobeyed) return refuse(cx, maps->disobeyed);
    const char *skip_header = NULL;
    SourceFile *swift_source = NULL;
    if (dcl_table(cx)->hidden_module) swift_iface = NULL;
    if (swift_iface || dcl_table(cx)->hidden_module) {
        if (swift_iface) {
            swift_source = load_swiftinterface(cx, swift_iface);
            if (!swift_source) return false;
        }
        skip_header = swift_header_in_map(cx->scratch, cs_external(maps->config.find_ctx, map, NULL), name);
        if (!skip_header) skip_header = one_printf(cx->scratch, "%.*s-Swift.h", (int)name.len, name.ptr);
    }
    Header *h = write_header(cx, text, name, skip_header, prefetched_reader);
    if (!h || !enter_header(cx, name, h, swift_source)) return false;
    *ONE_PUSH(dcl_table(cx)->arena, &maps->origins) = (ModuleOrigin){arena_copy_sv(dcl_table(cx)->arena, name),
                                                                      one_printf(dcl_table(cx)->arena, "%s", map)};
    return true;
}

typedef struct MapPrefetchJob {
    const HeaderMaps *maps;
    const OneOptions *opts;
    const char *platform_name;
    const char *const *paths;
    uint32_t path_count;
    StrView name;
    Arena arena;
    PrefetchedMap result;
} MapPrefetchJob;

typedef struct MapPrefetchPool {
    MapPrefetchJob *jobs;
    uint32_t count;
    uint32_t next;
} MapPrefetchPool;

static void *map_prefetch_worker(void *arg) {
    MapPrefetchPool *pool = arg;
    for (;;) {
        const uint32_t idx = __atomic_fetch_add(&pool->next, 1u, __ATOMIC_RELAXED);
        if (idx >= pool->count) break;
        MapPrefetchJob *j = &pool->jobs[idx];
        arena_init(&j->arena, 65536u);
        ClangImportConfig cfg = j->maps->config;
        cfg.find_ctx = cs_clone_thread(&j->arena, j->maps->config.find_ctx);
        /* Reuse the shared thread-safe ClangFileCache so SDK headers are read and stripped once. */
        char mod_buf[256];
        if (j->name.len >= sizeof(mod_buf)) continue;
        memcpy(mod_buf, j->name.ptr, j->name.len);
        mod_buf[j->name.len] = '\0';
        for (uint32_t i = 0; !j->result.found && i < j->path_count; i++) {
            const char *map = j->paths[i];
            if (is_described(j->maps, map)) continue;
            ClangText *text = ARENA_ALLOC(&j->arena, ClangText);
            if (clang_import_text(&j->arena, map, mod_buf, &cfg, text)) {
                j->result = (PrefetchedMap){
                    .name = j->name,
                    .map = map,
                    .text = text,
                    .reader = cr_open(&j->arena, text, j->platform_name),
                    .found = true,
                };
            }
        }
        for (uint32_t pass = 0; !j->result.found && pass < 2u; pass++) {
            const char *const *fdirs = pass == 0 ? j->opts->framework_dirs : j->maps->extra_frameworks.items;
            const uint32_t fcount = pass == 0 ? j->opts->framework_dir_count : j->maps->extra_frameworks.count;
            for (uint32_t i = 0; !j->result.found && i < fcount; i++) {
                const char *map = one_printf(&j->arena, "%s/%s.framework/" MAP_IN_FRAMEWORK, fdirs[i], mod_buf);
                if (access(cs_external(cfg.find_ctx, map, NULL), R_OK) != 0 || is_described(j->maps, map)) continue;
                ClangText *text = ARENA_ALLOC(&j->arena, ClangText);
                if (clang_import_text(&j->arena, map, mod_buf, &cfg, text)) {
                    j->result = (PrefetchedMap){
                        .name = j->name,
                        .map = map,
                        .text = text,
                        .reader = cr_open(&j->arena, text, j->platform_name),
                        .found = true,
                    };
                }
            }
        }
    }
    return NULL;
}

void dcl_prefetch_map_modules(OneCx *cx, const StrView *names, uint32_t count) {
    const OneOptions *o = cx->options;
    if (!o->lazy_bodies || count < 2u || !(o->module_map_count + o->include_dir_count + o->framework_dir_count)) return;
    HeaderMaps *maps = open_maps(cx);
    if (maps->trouble || maps->disobeyed) return;
    refresh_maps(cx, maps);
    if (!maps->paths.count && !o->framework_dir_count && !maps->extra_frameworks.count) return;
    MapPrefetchJob *jobs = calloc(count, sizeof(*jobs));
    if (!jobs) return;
    uint32_t njob = 0;
    for (uint32_t i = 0; i < count; i++) {
        StrView name = names[i];
        if (!name.len || name.len >= 256u) continue;
        const DclMod *known = dcl_mod_named(cx, name, false);
        if (known && (known->ops || known->files.count || !known->image)) continue;
        bool dup = false;
        for (uint32_t k = 0; k < maps->tried.count; k++) if (sv_eq(maps->tried.items[k], name)) { dup = true; break; }
        for (uint32_t k = 0; !dup && k < maps->prefetched.count; k++) if (sv_eq(maps->prefetched.items[k].name, name)) { dup = true; break; }
        for (uint32_t k = 0; !dup && k < njob; k++) if (sv_eq(jobs[k].name, name)) { dup = true; break; }
        if (dup) continue;
        jobs[njob++] = (MapPrefetchJob){
            .maps = maps,
            .opts = o,
            .platform_name = availability_name(o->platform),
            .paths = maps->paths.items,
            .path_count = maps->paths.count,
            .name = name,
        };
    }
    if (njob < 2u) { free(jobs); return; }
    uint32_t nthr = njob < 8u ? njob : 8u;
    MapPrefetchPool pool = {.jobs = jobs, .count = njob, .next = 0};
    pthread_t threads[8];
    pthread_attr_t attr;
    const bool has_attr = pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, 8u * 1024u * 1024u) == 0;
    bool started[8] = {0};
    for (uint32_t t = 0; t < nthr; t++)
        started[t] = pthread_create(&threads[t], has_attr ? &attr : NULL, map_prefetch_worker, &pool) == 0;
    if (has_attr) pthread_attr_destroy(&attr);
    map_prefetch_worker(&pool);
    for (uint32_t t = 0; t < nthr; t++) if (started[t]) pthread_join(threads[t], NULL);
    Arena *dst = cx->module->arena;
    for (uint32_t i = 0; i < njob; i++) {
        if (jobs[i].result.found) {
            if (jobs[i].result.reader) cr_set_arena(jobs[i].result.reader, dst);
            *ONE_PUSH(dcl_table(cx)->arena, &maps->prefetched) = jobs[i].result;
            if (jobs[i].arena.head) {
                ArenaBlock *tail = jobs[i].arena.head;
                while (tail->next) tail = tail->next;
                tail->next = dst->head;
                dst->head = jobs[i].arena.head;
                dst->total_allocated += jobs[i].arena.total_allocated;
                dst->total_used += jobs[i].arena.total_used;
                jobs[i].arena = (Arena){0};
            }
        } else {
            arena_free(&jobs[i].arena);
        }
    }
    free(jobs);
}

bool dcl_add_map_module(OneCx *cx, StrView path) {
    const OneOptions *o = cx->options;
    const char *dot = path.len ? memchr(path.ptr, '.', path.len) : NULL;
    const StrView name = dot ? sv_make(path.ptr, (uint32_t)(dot - path.ptr)) : path;
    const DclMod *known = dcl_mod_named(cx, name, false);
    const HeaderMaps *existing = dcl_table(cx)->header_maps;
    const uint32_t hints = existing ? existing->extra_maps.count + existing->extra_includes.count + existing->extra_frameworks.count : 0;
    if (!(o->module_map_count + o->include_dir_count + o->framework_dir_count + hints) || (known && (known->ops || known->files.count || !known->image))) return true;
    HeaderMaps *maps = open_maps(cx);
    if (maps->trouble) return refuse(cx, maps->trouble);
    for (uint32_t i = 0; i < maps->tried.count; i++) if (sv_eq(maps->tried.items[i], name)) return true;
    *ONE_PUSH(dcl_table(cx)->arena, &maps->tried) = name;
    refresh_maps(cx, maps);
    const char *missing = "";
    bool ok = true;
    for (uint32_t i = 0; missing && i < maps->paths.count; i++) {
        if (!is_described(maps, maps->paths.items[i])) ok = add_from_map(cx, maps->paths.items[i], name, NULL, &missing);
    }
    for (uint32_t i = 0; missing && i < o->framework_dir_count; i++) {
        const char *map = one_printf(cx->module->arena, "%s/%.*s.framework/" MAP_IN_FRAMEWORK, o->framework_dirs[i], (int)name.len, name.ptr);
        if (access(cs_external(maps->config.find_ctx, map, NULL), R_OK) != 0 || is_described(maps, map)) continue;
        const char *swift_iface = dcl_framework_swiftinterface(cx, o->framework_dirs[i], name);
        if (swift_iface && is_described(maps, swift_iface)) swift_iface = NULL;
        ok = add_from_map(cx, map, name, swift_iface, &missing);
        if (missing) return refuse(cx, missing);                          /* a framework with a map of its own is not another one */
    }
    for (uint32_t i = 0; missing && i < maps->extra_frameworks.count; i++) {
        const char *map = one_printf(cx->module->arena, "%s/%.*s.framework/" MAP_IN_FRAMEWORK, maps->extra_frameworks.items[i], (int)name.len, name.ptr);
        if (access(cs_external(maps->config.find_ctx, map, NULL), R_OK) != 0 || is_described(maps, map)) continue;
        const char *swift_iface = dcl_framework_swiftinterface(cx, maps->extra_frameworks.items[i], name);
        if (swift_iface && is_described(maps, swift_iface)) swift_iface = NULL;
        ok = add_from_map(cx, map, name, swift_iface, &missing);
        if (missing) return refuse(cx, missing);
    }
    return ok;
}

bool dcl_add_headers(OneCx *cx) {
    const OneOptions *o = cx->options;
    bool ok = true;
    /* With sibling images, want_imports resolves each import and loads
     * the remaining maps. Opening a framework's map here would give its
     * generated compatibility header the name of the Swift module. */
    for (uint32_t i = 0; !o->module_image_count && i < cx->module->file_count; i++) {
        const SourceFile *source = cx->module->files[i].source;
        for (uint32_t k = 0; source && k < source->decl_count; k++) {
            if (source->decls[k]->kind == DECL_IMPORT) ok &= dcl_add_map_module(cx, source->decls[k]->as.import_decl.path);
        }
    }
    return ok && (!o->bridging_header || add_bridging_header(cx));
}

bool dcl_header_has_class(OneCx *cx, StrView name) {
    const DclTable *t = dcl_table(cx);
    for (uint32_t i = 0; i < t->mods.count; i++) {
        const Header *h = t->mods.items[i]->over == &header_ops ? t->mods.items[i]->over_ctx : NULL;
        for (uint32_t at = h ? sv_hash(name) & (h->cap - 1) : 0; h && h->classes[at].len; at = (at + 1) & (h->cap - 1)) {
            if (sv_eq(h->classes[at], name)) return true;
        }
    }
    const HeaderMaps *maps = t->header_maps;
    for (uint32_t i = 0; maps && i < maps->overlays.count; i++) {
        const SwiftOverlay *ov = &maps->overlays.items[i];
        for (uint32_t k = 0; k < ov->classes.count; k++) {
            if (sv_eq(ov->classes.items[k], name)) return true;
        }
    }
    return false;
}

static bool match_mangled_module(const char *symbol, StrView mod) {
    if (!symbol || !mod.len || symbol[0] != '$' || symbol[1] != 's') return false;
    const char *p = symbol + 2;
    char *end = NULL;
    const unsigned long n = strtoul(p, &end, 10);
    if (end > p && n == mod.len && !strncmp(end, mod.ptr, mod.len)) return true;
    /* Extension on an external type: `<boundary><len><mod>E`. */
    for (const char *q = p; *q; q++) {
        if (!isdigit((unsigned char)*q) || (q > p && isdigit((unsigned char)q[-1]))) continue;
        unsigned long m = strtoul(q, &end, 10);
        if (end > q && m == mod.len && !strncmp(end, mod.ptr, mod.len) && end[mod.len] == 'E') return true;
    }
    return false;
}

bool dcl_header_has_swift_symbol(OneCx *cx, const char *symbol);
bool dcl_header_has_swift_symbol(OneCx *cx, const char *symbol) {
    const HeaderMaps *maps = dcl_table(cx)->header_maps;
    if (!maps || !maps->overlays.count || !symbol) return false;
    for (uint32_t i = 0; i < maps->overlays.count; i++) {
        if (match_mangled_module(symbol, maps->overlays.items[i].module)) return true;
    }
    return false;
}

/* ---- C text, for inline functions ---- */

static const Header *header_of(const Dcl *near) {
    const DclMod *mod = near ? dcl_rec(near)->mod : NULL;
    return mod && mod->over == &header_ops ? mod->over_ctx : NULL;
}

static const AstDecl *c_named(const Header *h, StrView name) {
    for (uint32_t at = sv_hash(name) & (h->cap - 1); h->c_names[at].ast; at = (at + 1) & (h->cap - 1)) {
        if (sv_eq(h->c_names[at].name, name)) return h->c_names[at].ast;
    }
    return NULL;
}

static const HeaderOverloads *overloads_of(const Header *h, StrView name) {
    for (uint32_t i = 0; i < h->overloads.count; i++)
        if (sv_eq(h->overloads.items[i].name, name)) return &h->overloads.items[i];
    return NULL;
}

bool dcl_c_text(OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out) {
    const Header *h = header_of(near);
    if (!h) return dcl_library_c_text(cx, near, name, space, out);
    const HeaderFact *f = name.len ? NULL : fact_of(h, near);
    if (name.len && space == CB_ORDINARY && h->overloads.count) {
        if (overloads_of(h, name)) return false;
        if (memchr(name.ptr, '$', name.len)) {
            const AstDecl *ast = c_named(h, name);
            if (ast) f = fact_of(h, dcl_of_ast(cx, ast, 0));
        }
    }
    const CrDecl *d = f && f->entity ? f->entity->decl : name.len ? cr_find(h->reader, name, space == CB_TAG) : NULL;
    if (!d) return false;
    if (!cr_pack(h->reader, d, &out->pack)) return refuse(cx, "a pragma about layouts that is not understood");
    out->fp = d->fp == CR_FP_FUSED ? CB_FP_FUSED : d->fp == CR_FP_APART ? CB_FP_APART : CB_FP_OTHER;
    out->text = d->is_objc ? sv_from_cstr(one_printf(h->arena, "@class %.*s;", (int)name.len, name.ptr)) : d->text;
    if (f && f->overload_text.len) out->text = f->overload_text;
    return true;
}

uint32_t dcl_c_overloads(OneCx *cx, const Dcl *near, StrView name, const StrView **names) {
    const Header *h = header_of(near);
    if (!h) return dcl_library_c_overloads(cx, name, names);
    const HeaderOverloads *group = overloads_of(h, name);
    if (!group) return 0;
    *names = group->symbols.items;
    return group->symbols.count;
}

const Dcl *dcl_c_decl(OneCx *cx, const Dcl *near, StrView name) {
    const Header *h = header_of(near);
    if (!h) return dcl_library_c_decl(cx, near, name);
    const AstDecl *ast = c_named(h, name);
    if (ast) return dcl_of_ast(cx, ast, 0);
    /* From a module that the header reads. */
    DclVec found = {0};
    (void)dcl_lookup_top(cx, dcl_rec(near)->in, name, false, &found);
    for (uint32_t i = 0; i < found.count; i++) {
        const SdkForeign *f = dcl_foreign(cx, found.items[i]);
        if (f && f->c_name && sv_eq_cstr(name, f->c_name)) return found.items[i];
    }
    return dcl_library_c_decl(cx, near, name);
}

bool dcl_header_text(const DclMod *mod, StrView *text, uint32_t *missing, const char **first) {
    if (!mod || mod->over != &header_ops) return false;
    const Header *h = mod->over_ctx;
    *text = sv_make(h->out.items, h->out.count);
    *missing = h->left.count;
    *first = h->open;
    return true;
}

bool dcl_header_left_out(const DclMod *mod, uint32_t i, StrView *name, const char **why) {
    const Header *h = mod && mod->over == &header_ops ? mod->over_ctx : NULL;
    if (!h || i >= h->left.count) return false;
    *name = h->left.items[i].name;
    *why = h->left.items[i].why;
    return true;
}
