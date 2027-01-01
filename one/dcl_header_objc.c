/* dcl_header_objc.c: classes, categories and protocols of a header as Swift sees them.
 *
 * Each member is written by itself: one that is not understood is left out by name and the class stays. Types of the SDK
 * are named by its image; which class is bridged to which Swift type is read from the API notes beside the headers. */
#include "dcl_headers_int.h"

#include "desugar.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct Categories { StrView class; ONE_VEC(const CrDecl *) items; } Categories;
typedef struct BridgeSlot { StrView class; const char *swift; } BridgeSlot;      /* swift NULL: none */
typedef struct Notes { StrView file; ONE_VEC(BridgeSlot) bridges; } Notes;       /* of one framework */
typedef struct ProtocolSlot { StrView c_name; SdkDeclId id; } ProtocolSlot;

typedef struct ObjcIndex {
    Categories *categories;                  /* open addressing, by class */
    uint32_t cap;
    ONE_VEC(Notes) notes;
    ProtocolSlot *protocols;                 /* of the SDK, by C name */
    uint32_t protocol_cap;
    const CrObjc *around;                    /* the class whose members are being written */
    HdNameSet gone[2];                       /* classes and protocols of ours that are left out as a whole */
} ObjcIndex;

/* ---- What there is ---- */

static ObjcIndex *index_of(Header *h) {
    if (h->objc) return h->objc;
    ObjcIndex *x = h->objc = ONE_NEW(h->arena, ObjcIndex);
    uint32_t count = 0;
    StrView class;
    for (uint32_t i = 0; i < cr_count(h->reader); i++) count += cr_category(h->reader, i, &class);
    for (x->cap = 16; x->cap < count * 2;) x->cap *= 2;
    x->categories = ONE_NEW_N(h->arena, Categories, x->cap);
    for (uint32_t i = 0; i < cr_count(h->reader); i++) {
        if (!cr_category(h->reader, i, &class)) continue;
        uint32_t at = sv_hash(class) & (x->cap - 1);
        while (x->categories[at].class.len && !sv_eq(x->categories[at].class, class)) at = (at + 1) & (x->cap - 1);
        x->categories[at].class = class;
        *ONE_PUSH(h->arena, &x->categories[at].items) = cr_at(h->reader, i);
    }
    return x;
}

uint32_t hd_categories(Header *h, StrView class, const CrDecl *const **out) {
    const ObjcIndex *x = index_of(h);
    for (uint32_t at = sv_hash(class) & (x->cap - 1); x->categories[at].class.len; at = (at + 1) & (x->cap - 1)) {
        if (!sv_eq(x->categories[at].class, class)) continue;
        *out = x->categories[at].items.items;
        return x->categories[at].items.count;
    }
    *out = NULL;
    return 0;
}

/* The image has no index of protocols by their C names. */
static SdkDeclId find_protocol(Header *h, StrView c_name) {
    ObjcIndex *x = index_of(h);
    if (!x->protocols) {
        ONE_VEC(ProtocolSlot) all = {0};
        for (SdkDeclId id = 1, end = sdk_decl_count(h->sdk); id <= end; id++) {
            SdkDecl s;
            SdkForeign f;
            if (!sdk_decl(h->sdk, id, &s) || s.kind != DECL_PROTOCOL || !(s.flags & SDK_DECL_FROM_CLANG)) continue;
            if (sdk_foreign(h->sdk, id, &f) && f.kind == SDK_FOREIGN_OBJC_PROTOCOL) *ONE_PUSH(h->arena, &all) = (ProtocolSlot){sv_from_cstr(f.c_name), id};
        }
        for (x->protocol_cap = 16; x->protocol_cap < all.count * 2;) x->protocol_cap *= 2;
        x->protocols = ONE_NEW_N(h->arena, ProtocolSlot, x->protocol_cap);
        for (uint32_t i = 0; i < all.count; i++) {
            uint32_t at = sv_hash(all.items[i].c_name) & (x->protocol_cap - 1);
            while (x->protocols[at].id) at = (at + 1) & (x->protocol_cap - 1);
            x->protocols[at] = all.items[i];
        }
    }
    for (uint32_t at = sv_hash(c_name) & (x->protocol_cap - 1); x->protocols[at].id; at = (at + 1) & (x->protocol_cap - 1)) {
        if (sv_eq(x->protocols[at].c_name, c_name)) return x->protocols[at].id;
    }
    return SDK_NONE;
}

SdkDeclId hd_sdk_find(Header *h, StrView c_name, uint32_t kinds) {
    if (!h->sdk || !c_name.len) return SDK_NONE;
    if (kinds & 1u << SDK_FOREIGN_OBJC_PROTOCOL) return find_protocol(h, c_name);
    const SdkIds ids = sdk_by_c_name(h->sdk, c_name);
    for (uint32_t i = 0; i < ids.count; i++) {
        SdkForeign f;
        if (sdk_foreign(h->sdk, ids.ids[i], &f) && (kinds >> f.kind & 1)) return ids.ids[i];
    }
    return SDK_NONE;
}

static void import_module(Header *h, const char *name) {
    for (uint32_t i = 0; i < h->imports.count; i++) if (!strcmp(h->imports.items[i], name)) return;
    *ONE_PUSH(h->arena, &h->imports) = name;
}

const char *hd_sdk_path(Header *h, SdkDeclId id) {
    SdkDecl s;
    SdkModule m;
    if (!id || !sdk_decl(h->sdk, id, &s)) return NULL;
    const char *name = hd_quoted_member(h->arena, sdk_name_in_mode(h->sdk, id, h->cx->options->language_mode));
    if (s.nominal && s.kind != DECL_EXTENSION) {
        const char *outer = hd_sdk_path(h, s.nominal);
        return outer ? one_printf(h->arena, "%s.%s", outer, name) : NULL;
    }
    if (!sdk_module(h->sdk, s.module, &m)) return NULL;
    import_module(h, m.name);
    return one_printf(h->arena, "%s.%s", m.name, name);
}

/* ---- Bridging ---- */

/* The value behind `key:` in a line of YAML; NULL: the line is another one. */
static const char *yaml_value(Arena *arena, const char *line, size_t len, const char *key) {
    const size_t n = strlen(key);
    if (len <= n || strncmp(line, key, n) != 0) return NULL;
    const char *p = line + n, *end = line + len;
    while (p < end && (*p == ' ' || *p == '\'' || *p == '"')) p++;
    while (end > p && (isspace((unsigned char)end[-1]) || end[-1] == '\'' || end[-1] == '"')) end--;
    return one_printf(arena, "%.*s", (int)(end - p), p);
}

/* `Classes:` of the notes that hold for every version of Swift. A name without a module is one of the framework. */
static void read_notes(Header *h, Notes *notes, const char *path, StrView framework) {
    FILE *f = fopen(path, "r");
    char *line = NULL;
    size_t cap = 0;
    bool classes = false;
    const char *class = NULL;
    for (ssize_t n; f && (n = getline(&line, &cap, f)) > 0;) {
        if (isalpha((unsigned char)line[0])) classes = !strncmp(line, "Classes:", 8);
        if (!classes) continue;
        const char *name = yaml_value(h->arena, line, (size_t)n, "- Name:");
        const char *to = yaml_value(h->arena, line, (size_t)n, "  SwiftBridge:");
        if (name) class = name;
        if (!to || !class || !*to) continue;
        if (!strchr(to, '.')) to = one_printf(h->arena, "%.*s.%s", (int)framework.len, framework.ptr, to);
        *ONE_PUSH(h->arena, &notes->bridges) = (BridgeSlot){sv_from_cstr(class), to};
    }
    free(line);
    if (f) fclose(f);
}

/* "Foundation.URL" for NSURL; NULL: Swift sees the class. */
static const char *bridge_of(Header *h, StrView class) {
    static const char mark[] = ".framework/";
    const CrDecl *d = cr_find(h->reader, class, false);
    const CrObjc *c = d ? cr_objc(h->reader, d) : NULL;
    if (c && c->attrs.swift_bridge) return c->attrs.swift_bridge;
    if (!d || hd_is_project(h, d)) return NULL;
    const StrView file = cr_file(h->reader, d->file);
    const char *at = memmem(file.ptr, file.len, mark, sizeof mark - 1), *from = at;
    if (!at) return NULL;
    while (from > file.ptr && from[-1] != '/') from--;
    const StrView folder = sv_make(file.ptr, (uint32_t)(at - file.ptr)), framework = sv_make(from, (uint32_t)(at - from));
    ObjcIndex *x = index_of(h);
    Notes *notes = NULL;
    for (uint32_t i = 0; i < x->notes.count; i++) if (sv_eq(x->notes.items[i].file, folder)) notes = &x->notes.items[i];
    if (!notes) {
        notes = ONE_PUSH(h->arena, &x->notes);
        *notes = (Notes){.file = folder};
        read_notes(h, notes, one_printf(h->arena, "%.*s.framework/Headers/%.*s.apinotes", (int)folder.len, folder.ptr,
                                        (int)framework.len, framework.ptr), framework);
    }
    for (uint32_t i = 0; i < notes->bridges.count; i++) if (sv_eq(notes->bridges.items[i].class, class)) return notes->bridges.items[i].swift;
    return NULL;
}

bool hd_is_bridged(Draft *d, const CrType *t) {
    if (t->kind != CR_OBJECT || t->protocol_count) return false;
    return t->is_class ? bridge_of(d->h, t->name) != NULL : sv_eq_cstr(t->name, "id");
}

/* ---- Types ---- */

static bool not_there(Draft *d, const char *what, StrView name) {
    return hd_no(d, one_printf(d->h->arena, "%s `%.*s`", what, (int)name.len, name.ptr));
}

/* Defined in dcl_headers.c. */
bool hd_split_swift_name(Arena *arena, const char *name, const char **outer, const char **inner);

static const char *plain_name(Draft *d, StrView c_name, const CrAttrs *a) {
    if (a->odd) { hd_no(d, a->odd); return NULL; }
    if (a->unavailable) { not_there(d, "not for Swift:", c_name); return NULL; }
    if (hd_is_newer(d->h, a)) { hd_no(d, hd_newer); return NULL; }
    if (a->swift_name) {
        const char *outer, *inner;
        if (!hd_split_swift_name(d->h->arena, a->swift_name, &outer, &inner)) {
            hd_no(d, "a Swift name inside another type");
            return NULL;
        }
        return a->swift_name;
    }
    return one_printf(d->h->arena, "%s%.*s", a->swift_private ? "__" : "", (int)c_name.len, c_name.ptr);
}

static const CrObjc *definition(Header *h, StrView name, bool is_protocol, const CrDecl **where) {
    const CrDecl *d = is_protocol ? cr_find_protocol(h->reader, name) : cr_find(h->reader, name, false);
    const CrObjc *c = d ? cr_objc(h->reader, d) : NULL;
    *where = d;
    if (c && h->is_underlying && h->skip_header && d && !hd_is_project(h, d)) {
        const StrView file = cr_file(h->reader, d->file);
        const size_t n = strlen(h->skip_header);
        if (file.len >= n && !memcmp(file.ptr + file.len - n, h->skip_header, n) &&
            (file.len == n || file.ptr[file.len - n - 1] == '/'))
            return NULL;
    }
    return c && cr_is_definition(d) ? c : NULL;
}

static const char *class_name(Draft *d, StrView name) {
    const CrDecl *where;
    const CrObjc *c = definition(d->h, name, false, &where);
    /* No header defines the class of `@protocol(P)`; the compiler knows it. */
    const bool built_in = !c && !where && sv_eq_cstr(name, "Protocol");
    if (!c && !built_in && d->h->is_underlying && d->h->cx->options->module_name) {
        const OneModule *mod = d->h->cx->module;
        for (uint32_t fi = 0; fi < mod->file_count; fi++) {
            const SourceFile *src = mod->files[fi].source;
            for (uint32_t di = 0; src && di < src->decl_count; di++) {
                const AstDecl *ad = src->decls[di];
                if (!ad || ad->kind != DECL_CLASS) continue;
                const StrView cname = ad->as.type_decl.name.name;
                bool match = sv_eq(cname, name);
                const AstAttr *objc = !match ? dcl_get_attr(ad->attrs, "@objc") : NULL;
                if (objc && objc->raw_args.len) {
                    OneText rn = {.arena = d->h->cx->scratch};
                    for (uint32_t k = 0; k < objc->raw_args.len; k++) {
                        const char ch = objc->raw_args.ptr[k];
                        if (!isspace((unsigned char)ch) && ch != '(' && ch != ')' && ch != '`' && ch != '"') one_text(&rn, "%c", ch);
                    }
                    match = rn.count && sv_eq(sv_make(rn.items, rn.count), name);
                }
                if (match) return one_printf(d->h->arena, "%s.%.*s", d->h->cx->options->module_name, (int)cname.len, cname.ptr);
            }
        }
    }
    if (!c && !built_in) { not_there(d, where && where->why ? where->why : "a class without a definition,", name); return NULL; }
    if (hd_set_has(&index_of(d->h)->gone[0], name)) { not_there(d, "a class that is left out,", name); return NULL; }
    if (c && (hd_is_project(d->h, where) || !d->h->sdk)) return plain_name(d, name, &c->attrs);
    const StrView runtime = c && c->attrs.runtime_name ? sv_from_cstr(c->attrs.runtime_name) : name;
    const char *path = hd_sdk_path(d->h, hd_sdk_find(d->h, runtime, 1u << SDK_FOREIGN_OBJC_CLASS));
    if (!path) not_there(d, "a class that the SDK does not show to Swift,", name);
    return path;
}

/* A protocol with the name of a class is called `NameProtocol`. */
static const char *protocol_name(Draft *d, StrView name) {
    const CrDecl *where, *other;
    const CrObjc *c = definition(d->h, name, true, &where);
    if (!c) { not_there(d, where && where->why ? where->why : "a protocol without a definition,", name); return NULL; }
    if (hd_set_has(&index_of(d->h)->gone[1], name)) { not_there(d, "a protocol that is left out,", name); return NULL; }
    if (hd_is_project(d->h, where) || !d->h->sdk) {
        const char *own = plain_name(d, name, &c->attrs);
        const bool same = own && !c->attrs.swift_name && definition(d->h, name, false, &other);
        return same ? one_printf(d->h->arena, "%sProtocol", own) : own;
    }
    const char *path = hd_sdk_path(d->h, hd_sdk_find(d->h, name, 1u << SDK_FOREIGN_OBJC_PROTOCOL));
    if (!path) not_there(d, "a protocol that the SDK does not show to Swift,", name);
    return path;
}

static const char *last_part(const char *path) { return strrchr(path, '.') ? strrchr(path, '.') + 1 : path; }

/* `P & Q`, by name */
static bool protocols_of(Draft *d, OneText *out, const StrView *names, uint32_t count) {
    const char **all = ONE_NEW_N(d->h->arena, const char *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        const char *name = protocol_name(d, names[i]);
        uint32_t at = i;
        if (!name) return false;
        for (; at && strcmp(last_part(all[at - 1]), last_part(name)) > 0; at--) all[at] = all[at - 1];
        all[at] = name;
    }
    for (uint32_t i = 0; i < count; i++) one_text(out, "%s%s", i ? " & " : "", all[i]);
    return true;
}

/* `NSArray` has type parameters in its header and none in Swift: there one stands for its bound. */
static bool has_params_in_swift(Header *h, const CrObjc *class) {
    const CrDecl *where;
    (void)definition(h, class->name, false, &where);
    if (hd_is_project(h, where) || !h->sdk) return true;
    const StrView runtime = class->attrs.runtime_name ? sv_from_cstr(class->attrs.runtime_name) : class->name;
    const AstDecl *ast = sdk_ast(h->sdk, hd_sdk_find(h, runtime, 1u << SDK_FOREIGN_OBJC_CLASS));
    return ast && ast->as.type_decl.generics.param_count;
}

static bool sees_values(Place at) {
    return at == AT_PARAM || at == AT_RESULT || at == AT_PROPERTY || at == AT_ELEMENT || at == AT_BLOCK;
}

static bool can_be_key(OneText key) {
    static const char *const not[] = {"[", "any ", "(", "AnyObject", "Any", "AnyClass", "Swift.AnyObject", "Swift.Any"};
    const StrView s = sv_make(key.items, key.count);
    for (size_t i = 0; i < sizeof not / sizeof *not; i++) {
        const uint32_t n = (uint32_t)strlen(not[i]);
        if (i < 3 ? s.len >= n && !memcmp(s.ptr, not[i], n) : sv_eq_cstr(s, not[i])) return false;
    }
    return true;
}

/* `[String : Any]` for `NSDictionary<NSString *, id> *`. */
static bool bridged_collection(Draft *d, OneText *out, const CrType *t, const char *to) {
    const bool array = !strcmp(to, "Swift.Array"), set = !strcmp(to, "Swift.Set");
    const uint32_t count = array || set ? 1 : 2;
    OneText args[2] = {{.arena = d->h->arena}, {.arena = d->h->arena}};
    if (t->arg_count && t->arg_count != count) return hd_no(d, "the type arguments of a collection");
    for (uint32_t i = 0; i < count; i++) {
        if (!t->arg_count) one_text(&args[i], "Any");
        else if (!hd_type(d, &args[i], t->args[i], AT_ELEMENT)) return false;
    }
    const bool parameter = t->arg_count && cr_plain(t->args[0])->kind == CR_OBJECT && !cr_plain(t->args[0])->name.len;
    if (!array && (parameter || !can_be_key(args[0]))) {
        args[0].count = 0;
        one_text(&args[0], "Swift.AnyHashable");
    }
    if (array) one_text(out, "[%.*s]", (int)args[0].count, args[0].items);
    else if (set) one_text(out, "Swift.Set<%.*s>", (int)args[0].count, args[0].items);
    else one_text(out, "[%.*s : %.*s]", (int)args[0].count, args[0].items, (int)args[1].count, args[1].items);
    return true;
}

/* How many type parameters Swift gives the class; the bounds of those that nobody states go into `bounds`. */
static bool class_params(Draft *d, StrView name, uint32_t *count, OneText *bounds) {
    const CrDecl *where;
    const CrObjc *c = definition(d->h, name, false, &where);
    *count = 0;
    if (!c) return true;
    if (hd_is_project(d->h, where) || !d->h->sdk) {
        *count = c->type_param_count;
        for (uint32_t i = 0; i < *count; i++) {
            if (i) one_text(bounds, ", ");
            if (!c->type_params[i].bound) one_text(bounds, "AnyObject");
            else if (!hd_type(d, bounds, c->type_params[i].bound, AT_ARGUMENT)) return false;
        }
        return true;
    }
    const StrView runtime = c->attrs.runtime_name ? sv_from_cstr(c->attrs.runtime_name) : name;
    const AstDecl *ast = sdk_ast(d->h->sdk, hd_sdk_find(d->h, runtime, 1u << SDK_FOREIGN_OBJC_CLASS));
    if (!ast) return hd_no(d, "a class of the SDK that cannot be read");
    const AstGenericClause *g = &ast->as.type_decl.generics;
    *count = g->param_count;
    /* The header says the same bounds; one that is none is `AnyObject`. */
    for (uint32_t i = 0; i < *count; i++) {
        if (i) one_text(bounds, ", ");
        if (i >= c->type_param_count) return hd_no(d, "a class with type parameters that its header does not have");
        if (!c->type_params[i].bound) one_text(bounds, "AnyObject");
        else if (!hd_type(d, bounds, c->type_params[i].bound, AT_ARGUMENT)) return false;
    }
    return true;
}

static bool class_type(Draft *d, OneText *out, const CrType *t) {
    const char *name = class_name(d, t->name);
    OneText bounds = {.arena = d->h->arena};
    uint32_t count;
    if (!name || !class_params(d, t->name, &count, &bounds)) return false;
    one_text(out, "%s", name);
    if (!count) return true;
    if (t->arg_count && t->arg_count != count) return hd_no(d, "the type arguments of a class");
    one_text(out, "<");
    if (!t->arg_count) one_text_sv(out, sv_make(bounds.items, bounds.count));
    for (uint32_t i = 0; i < t->arg_count; i++) {
        if (i) one_text(out, ", ");
        if (!hd_type(d, out, t->args[i], AT_ARGUMENT)) return false;
    }
    one_text(out, ">");
    return true;
}

/* `AnyObject`, `any P`, `AnyClass`. */
static bool untyped(Draft *d, OneText *out, const CrType *t, Place at) {
    const bool class = sv_eq_cstr(t->name, "Class");
    if (sv_eq_cstr(t->name, "SEL")) { one_text(out, "ObjectiveC.Selector"); return true; }
    if (!class && !sv_eq_cstr(t->name, "id")) return not_there(d, "the type", t->name);
    if (!t->protocol_count) {
        one_text(out, class ? "AnyClass" : sees_values(at) ? "Any" : "AnyObject");
        return true;
    }
    const bool several = class && t->protocol_count > 1;
    if (at == AT_ALIAS && !class && t->protocol_count == 1) {
        return protocols_of(d, out, t->protocols, t->protocol_count);
    }
    one_text(out, several ? "any (" : "any ");
    if (!protocols_of(d, out, t->protocols, t->protocol_count)) return false;
    if (class) one_text(out, several ? ").Type" : ".Type");
    return true;
}

bool hd_object(Draft *d, OneText *out, const CrType *t, Place at) {
    const ObjcIndex *x = index_of(d->h);
    if (!t->name.len) {
        if (!x->around || t->param >= x->around->type_param_count) return hd_no(d, "a type parameter of another class");
        const CrTypeParam *param = &x->around->type_params[t->param];
        const CrType any = {.kind = CR_OBJECT, .name = sv_from_cstr("id")};
        if (!has_params_in_swift(d->h, x->around)) return hd_object(d, out, param->bound ? cr_plain(param->bound) : &any, at);
        const StrView name = param->name;
        one_text(out, "%.*s", (int)name.len, name.ptr);
        return true;
    }
    if (!t->is_class) return untyped(d, out, t, at);
    if (t->protocol_count) {
        one_text(out, "any ");
        if (!sv_eq_cstr(t->name, "NSObject")) {
            if (!class_type(d, out, t)) return false;
            one_text(out, " & ");
            return protocols_of(d, out, t->protocols, t->protocol_count);
        }
        if (!protocols_of(d, out, t->protocols, t->protocol_count)) return false;
        one_text(out, " & ObjectiveC.NSObjectProtocol");
        return true;
    }
    const char *to = sees_values(at) || (at == AT_STORAGE && sv_eq_cstr(t->name, "NSString")) ? bridge_of(d->h, t->name) : NULL;
    if (!to) return class_type(d, out, t);
    if (!class_name(d, t->name)) return false;
    if (!strcmp(to, "Swift.Array") || !strcmp(to, "Swift.Set") || !strcmp(to, "Swift.Dictionary")) return bridged_collection(d, out, t, to);
    if (!strcmp(to, "Swift.Error")) { one_text(out, "any Swift.Error"); return true; }
    const CrDecl *where;
    if (definition(d->h, t->name, false, &where)->type_param_count) return not_there(d, "a bridged class with type parameters,", t->name);
    one_text(out, "%s", to);
    return true;
}

bool hd_object_pointer(Draft *d, OneText *out, const CrType *to, Place at) {
    const CrType *plain = cr_plain(to);
    if (at != AT_PARAM || plain->kind != CR_OBJECT) return hd_no(d, "a pointer to an object");
    OneText inner = {.arena = d->h->arena};
    if (!hd_type(d, &inner, to, AT_INSIDE)) return false;
    one_text(out, "%s<%.*s>", to->is_const ? "UnsafePointer" : "AutoreleasingUnsafeMutablePointer", (int)inner.count, inner.items);
    return true;
}

bool hd_is_error_out(const CrType *t) {
    t = cr_plain(t);
    const CrType *to = t->kind == CR_POINTER ? cr_plain(t->to) : t;
    return t->kind == CR_POINTER && !t->to->is_const && to->kind == CR_OBJECT && sv_eq_cstr(to->name, "NSError");
}

/* ---- Encodings, as clang writes them ---- */

typedef struct Encode { bool outermost, pointed, inside; } Encode;      /* expand records behind a pointer; at this level */

static bool encode(Header *h, OneText *out, const CrType *t, Encode e);

static bool encode_record(Header *h, OneText *out, CrRecord *r, Encode e) {
    if (out->count > 16384) return false;
    const char *ends = r->is_union ? "()" : "{}";
    const StrView tag = r->tag.len ? r->tag : sv_from_cstr("?");
    one_text(out, "%c%.*s", ends[0], (int)tag.len, tag.ptr);
    if (e.inside) {
        one_text(out, "=");
        if (!cr_complete(h->reader, r)) { if (cr_unread(h->reader, r)) return false; }
        else for (uint32_t i = 0; i < r->field_count; i++) {
            if (r->fields[i].is_bits) one_text(out, "b%u", r->fields[i].bits);
            else if (r->fields[i].type->is_atomic) {
                uint64_t size = 0;
                uint32_t align = 0;
                if (!cr_layout(h->reader, r->fields[i].type, &size, &align)) return false;
                one_text(out, "b%llu", (unsigned long long)(size * 8));
            }
            else if (!encode(h, out, r->fields[i].type, (Encode){.inside = true})) return false;
        }
    }
    one_text(out, "%c", ends[1]);
    return true;
}

static bool encode_pointer(Header *h, OneText *out, const CrType *written, const CrType *t, Encode e) {
    const CrType *to = cr_plain(t->to), *last = t->to;
    bool is_const = false;
    if (written->kind == CR_ALIAS) is_const = written->is_const;
    else {
        while (cr_plain(last)->kind == CR_POINTER) last = cr_plain(last)->to;
        for (; ; last = last->to) { is_const |= last->is_const; if (last->kind != CR_ALIAS) break; }
    }
    if (e.outermost && is_const) one_text(out, "r");
    if (to->kind == CR_INTEGER && to->number <= CR_UCHAR && !hd_is_bool_alias(t->to)) { one_text(out, "*"); return true; }
    one_text(out, "^");
    return encode(h, out, t->to, (Encode){.inside = e.pointed});
}

static bool encode(Header *h, OneText *out, const CrType *written, Encode e) {
    static const char numbers[] = "ccCsSiIqQqQ\0fdD";
    if (out->count > 16384) return false;
    if (written->is_atomic) return false;
    const CrType *t = cr_plain(written);
    if (t->is_atomic) return false;
    switch (t->kind) {
        case CR_VOID: one_text(out, "v"); return true;
        case CR_BOOL: one_text(out, "B"); return true;
        case CR_INTEGER: case CR_FLOATING:
            if (!numbers[t->number]) return false;
            one_text(out, "%c", numbers[t->number]);
            return true;
        case CR_ENUM: return cr_complete_enum(h->reader, t->tag) && t->tag->raw && encode(h, out, t->tag->raw, e);
        case CR_OBJECT: one_text(out, "%s", sv_eq_cstr(t->name, "SEL") ? ":" : sv_eq_cstr(t->name, "Class") ? "#" : "@"); return true;
        case CR_BLOCK: one_text(out, "@?"); return true;
        case CR_FUNCTION: one_text(out, "?"); return true;
        case CR_POINTER: return encode_pointer(h, out, written, t, e);
        case CR_RECORD: return encode_record(h, out, t->record, e);
        case CR_ARRAY:
            one_text(out, "[%llu", (unsigned long long)t->count);
            if (t->no_count || !encode(h, out, t->to, (Encode){.inside = e.inside})) return false;
            one_text(out, "]");
            return true;
        case CR_BAD: case CR_ALIAS: case CR_VECTOR: break;
    }
    return false;
}

/* What a value takes among the arguments. */
static bool passed_size(Header *h, const CrType *t, uint32_t *size) {
    const CrKind kind = cr_plain(t)->kind;
    uint64_t bytes;
    uint32_t align;
    if (!cr_layout(h->reader, t, &bytes, &align) || bytes > UINT32_MAX / 128) return false;
    const bool number = kind == CR_BOOL || kind == CR_INTEGER || kind == CR_ENUM;
    *size = number && bytes < 4 ? 4 : (uint32_t)bytes;
    return true;
}

const char *hd_record_encoding(Header *h, CrRecord *rec);
const char *hd_record_encoding(Header *h, CrRecord *rec) {
    OneText out = {.arena = h->cx && h->cx->scratch ? h->cx->scratch : h->arena};
    if (!encode_record(h, &out, rec, (Encode){.inside = true}) || !out.count) return "";
    return one_printf(h->arena, "%.*s", (int)out.count, out.items);
}

const char *hd_type_encoding(Header *h, const CrType *t);
const char *hd_type_encoding(Header *h, const CrType *t) {
    OneText out = {.arena = h->cx && h->cx->scratch ? h->cx->scratch : h->arena};
    if (!encode(h, &out, t, (Encode){.inside = true}) || !out.count) return "";
    return one_printf(h->arena, "%.*s", (int)out.count, out.items);
}

/* "v24@0:8@16"; "": it is not known. */
static const char *encoding(Header *h, const CrType *result, const CrParam *params, uint32_t count) {
    static const Encode whole = {true, true, true};
    OneText head = {.arena = h->arena}, tail = {.arena = h->arena};
    uint32_t at = 16, size;
    if (!encode(h, &head, result, whole)) return "";
    for (uint32_t i = 0; i < count; i++) {
        if (!passed_size(h, params[i].type, &size) || !encode(h, &tail, params[i].type, whole)) return "";
        one_text(&tail, "%u", at);
        at += size;
    }
    return one_printf(h->arena, "%.*s%u@0:8%.*s", (int)head.count, head.items, at, (int)tail.count, tail.items ? tail.items : "");
}

/* An object in the attributes of a property has the names of its class and its protocols. */
static bool encode_named(Header *h, OneText *out, const CrType *written) {
    if (written->is_atomic) return false;
    const CrType *t = cr_plain(written);
    if (t->is_atomic) return false;
    const bool plain = t->kind != CR_OBJECT || sv_eq_cstr(t->name, "SEL") || sv_eq_cstr(t->name, "Class") || !t->name.len;
    if (plain || (!t->is_class && !t->protocol_count)) return encode(h, out, written, (Encode){true, true, true});
    const CrDecl *where;
    const CrObjc *class = t->is_class ? definition(h, t->name, false, &where) : NULL;
    one_text(out, "@\"");
    if (class && class->attrs.runtime_name) one_text(out, "%s", class->attrs.runtime_name);
    else if (t->is_class) one_text(out, "%.*s", (int)t->name.len, t->name.ptr);
    for (uint32_t i = 0; i < t->protocol_count; i++) {
        const CrObjc *proto = definition(h, t->protocols[i], true, &where);
        const StrView name = proto && proto->attrs.runtime_name ? sv_from_cstr(proto->attrs.runtime_name) : t->protocols[i];
        one_text(out, "<%.*s>", (int)name.len, name.ptr);
    }
    one_text(out, "\"");
    return true;
}

/* `T@"NSString",R,C,N`, as the runtime has them; "": not known. Under ARC a pointer to an object is strong if nothing is
 * said, and only one that can be set shows it. */
static const char *property_attributes(Header *h, const CrMember *m) {
    OneText out = {.arena = h->arena};
    const CrKind kind = cr_plain(m->type)->kind;
    const bool counted = (kind == CR_OBJECT && !sv_eq_cstr(cr_plain(m->type)->name, "SEL")) || kind == CR_BLOCK;
    one_text(&out, "T");
    if (!encode_named(h, &out, m->type)) return "";
    if (!m->setter) one_text(&out, ",R");
    if (m->is_copy) one_text(&out, ",C");
    else if (m->is_weak) one_text(&out, ",W");
    else if (m->is_retain || (m->setter && counted && !m->is_unsafe)) one_text(&out, ",&");
    if (m->is_nonatomic) one_text(&out, ",N");
    if (m->has_getter) one_text(&out, ",G%s", m->selector);
    if (m->has_setter && m->setter) one_text(&out, ",S%s", m->setter);
    return one_printf(h->arena, "%.*s", (int)out.count, out.items);
}

/* ---- Members ---- */

typedef struct Around {
    Header *h;
    HdOwner *owner;
    const CrObjc *c;
    bool in_protocol, in_category, restricted;
    bool mirrored;                           /* the member comes from a protocol that the class adopts */
} Around;

static const CrType *with_null(Arena *arena, const CrType *t, CrNull null) {
    CrType *copy = ONE_NEW(arena, CrType);
    *copy = *t;
    copy->null = null;
    return copy;
}

static bool may_import(Draft *d, const CrAttrs *a) {
    if (a->odd) return hd_no(d, a->odd);
    if (a->unavailable) return hd_no(d, hd_hidden);
    if (hd_is_newer(d->h, a)) return hd_no(d, hd_newer);
    if (a->sendable) return hd_no(d, "an attribute about Sendable");
    return true;
}

static bool on_main_actor(const Around *a, const CrMember *m) {
    return m->attrs.actor || (!m->attrs.nonisolated && !a->in_category && a->c->attrs.actor);
}

/* A completion handler may be called from anywhere, unless its method or the class says that it belongs to an actor. As
 * measured, a category does not ask its class. */
static uint32_t sent_handler(const Around *a, const CrMember *m) {
    HdName n;
    Draft d = {.h = a->h};
    if (on_main_actor(a, m) || !hd_method_name(&d, a->owner, m, true, &n) || !n.has_handler) return UINT32_MAX;
    return n.handler_at;
}

static void isolation(Draft *d, const CrAttrs *a) {
    if (a->actor) one_text(&d->text, "@%s ", a->actor);
    if (a->nonisolated) one_text(&d->text, "nonisolated ");
}

/* Of one that is not an init. */
static void words(Draft *d, const Around *a, const CrMember *m) {
    isolation(d, &m->attrs);
    if (a->in_protocol) one_text(&d->text, "%s%s", m->is_optional ? "@objc optional " : "", m->is_static ? "static " : "");
    else {
        if (hd_overrides(a->h, a->owner, m)) one_text(&d->text, "override ");
        one_text(&d->text, "%s %s", a->restricted ? "public" : "open", m->is_static ? "class " : "");
    }
}


static const CrType *sendable(Arena *arena, const CrType *t) {
    CrType *copy = ONE_NEW(arena, CrType);
    *copy = *t;
    if (!t->send) copy->send = CR_SENDABLE;
    return copy;
}

/* `label name: Type = default`; `sent`: the block may go to another thread. */
static bool param(Draft *d, const CrMember *m, uint32_t i, StrView label, const HdName *n, uint32_t count, bool sent) {
    Arena *arena = d->h->arena;
    const CrParam *p = &m->params[i];
    const bool nonnull = i < 64 && m->attrs.nonnull >> i & 1;
    const CrType *t = nonnull && hd_null_of(p->type) == CR_NULL_NONE ? with_null(arena, p->type, CR_NONNULL) : p->type;
    if (sent) t = sendable(arena, t);
    const StrView name = p->name.len ? p->name : label.len ? label : sv_from_cstr(one_printf(arena, "arg%u", i));
    if (count) one_text(&d->text, ", ");
    if (hd_is_noescape_block(t) && hd_null_of(t) != CR_NONNULL) one_text(&d->text, "@_implicitSelfCapture ");
    if (!label.len) one_text(&d->text, "_ %s: ", hd_quoted_parameter(arena, name));
    else if (sv_eq(label, name)) one_text(&d->text, "%s: ", hd_quoted_parameter(arena, name));
    else one_text(&d->text, "%s %s: ", hd_quoted_parameter(arena, label), hd_quoted_parameter(arena, name));
    if (hd_is_error_out(t)) one_text(&d->text, "Foundation.NSErrorPointer");
    else if (!hd_type(d, &d->text, t, AT_PARAM)) return false;
    const char *value = hd_default(d->h, m, i, n, label);
    if (value) one_text(&d->text, " = %s", value);
    return true;
}

static bool params(Draft *d, const CrMember *m, const HdName *n, uint32_t sent) {
    uint32_t label = 0, count = 0;
    one_text(&d->text, "(");
    if (n->is_empty_label) one_text(&d->text, "%s: ()", hd_quoted_parameter(d->h->arena, n->labels[0]));
    for (uint32_t i = 0; i < m->param_count; i++) {
        const bool error = n->has_error && i == n->error_at;
        if ((error && !n->error_stays) || (n->has_handler && i == n->handler_at)) continue;
        if (label >= n->label_count) return hd_no(d, "a Swift name with fewer labels than parameters");
        const StrView name = n->labels[label++];
        if (error) one_text(&d->text, "%s%s: ()", count ? ", " : "", name.len ? hd_quoted_parameter(d->h->arena, name) : "_ error");
        else if (!param(d, m, i, name, n, count, i == sent)) return false;
        count++;
    }
    if (label < n->label_count && !n->is_empty_label) return hd_no(d, "a Swift name with more labels than parameters");
    one_text(&d->text, ")");
    return true;
}

static bool null_is_answer(const CrType *t) {
    while (t->null == CR_NULL_NONE && t->kind == CR_ALIAS) t = t->to;
    return t->null_is_answer;
}

/* What the block is called with is what one waits for. */
static bool is_bool_flag_type(const CrType *t) {
    t = cr_plain(t);
    if (t->kind == CR_BOOL) return true;
    return t->kind == CR_INTEGER && (t->number == CR_CHAR || t->number == CR_SCHAR || t->number == CR_UCHAR);
}

static bool async_error_flag_index(const CrMember *m, const HdName *n, const CrType *f, uint32_t *flag_idx_out, bool *unsup_out) {
    *flag_idx_out = UINT32_MAX;
    *unsup_out = false;
    if (m->attrs.async_error_kind == 0) return false;
    /* Parameter index in swift_async_error is 1-based; 0 is ignored by Swift's importer. */
    if (m->attrs.async_error_arg == 0) return false;
    int idx = m->attrs.async_error_arg - 1;
    if (!n->handler_throws || f->param_count < 2 || idx < 0 || (uint32_t)idx >= f->param_count ||
        (uint32_t)idx == n->handler_error || !is_bool_flag_type(f->params[idx].type)) {
        *unsup_out = true;
        return false;
    }
    *flag_idx_out = (uint32_t)idx;
    return true;
}

static bool awaited(Draft *d, const CrMember *m, const HdName *n) {
    const CrType *f = cr_plain(cr_plain(m->params[n->handler_at].type)->to);
    uint32_t flag_idx = UINT32_MAX;
    bool unsup = false;
    const bool flag_bool = async_error_flag_index(m, n, f, &flag_idx, &unsup);
    OneText all = {.arena = d->h->arena};
    uint32_t count = 0;
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (n->handler_throws && i == n->handler_error) continue;
        if (flag_bool && i == flag_idx) continue;
        const CrType *t = f->params[i].type;
        /* With an error beside it, it is only missing when there is one. */
        if (n->handler_throws && hd_null_of(t) != CR_NONNULL && !null_is_answer(t)) t = with_null(d->h->arena, t, CR_NONNULL);
        if (count++) one_text(&all, ", ");
        if (!hd_type(d, &all, t, AT_BLOCK)) return false;
    }
    if (count) one_text(&d->text, count > 1 ? " -> (%.*s)" : " -> %.*s", (int)all.count, all.items);
    return true;
}

static bool is_related(const CrMember *m) {
    const CrType *t = cr_plain(m->type);
    return t->kind == CR_OBJECT && sv_eq_cstr(t->name, "instancetype");
}

static bool result(Draft *d, const CrMember *m, const HdName *n) {
    const CrType *t = m->type;
    if (m->attrs.noreturn) { one_text(&d->text, " -> Never"); return true; }
    if (n->has_handler) return awaited(d, m, n);
    if (cr_plain(t)->kind == CR_VOID) return true;
    if (n->has_error && (n->error == CR_ERROR_NONZERO_RESULT ||
                         (n->error == CR_ERROR_ZERO_RESULT && is_bool_flag_type(t)))) return true;
    if (m->attrs.returns_nonnull || (n->has_error && n->error == CR_ERROR_NULL_RESULT)) t = with_null(d->h->arena, t, CR_NONNULL);
    one_text(&d->text, " -> ");
    if (!is_related(m)) return hd_type(d, &d->text, t, AT_RESULT);
    const CrNull null = hd_null_of(t);
    one_text(&d->text, "Self%s", null == CR_NONNULL ? "" : null == CR_NULLABLE ? "?" : "!");
    return true;
}

/* An odd word for the family of a method would change who owns the result. */
static bool family_is_plain(const CrMember *m) {
    static const char *const families[] = {"alloc", "copy", "mutableCopy", "new"};
    const char *s = m->selector;
    bool named = false;
    if (m->attrs.family == CR_FAMILY_NOT_SAID || m->attrs.family == CR_FAMILY_INIT) return m->attrs.family == CR_FAMILY_NOT_SAID;
    while (*s == '_') s++;
    for (size_t i = 0; i < sizeof families / sizeof *families; i++) {
        const size_t len = strlen(families[i]);
        named |= !strncmp(s, families[i], len) && !islower((unsigned char)s[len]);
    }
    return m->attrs.family == CR_FAMILY_NONE && !named;
}

static void method_fact(Draft *d, const CrMember *m, const HdName *n) {
    HeaderFact *f = hd_fact(d, SDK_FOREIGN_OBJC_METHOD, sv_empty(), DCL_OBJC);
    f->f.selector = m->selector;
    f->f.encoding = encoding(d->h, m->type, m->params, m->param_count);
    f->f.c_type = is_related(m) ? "id" : hd_c_type(d->h, m->type);
    if (!*f->f.encoding) hd_no(d, "a method whose type encoding is not known");
    if (m->attrs.retained) f->f.flags |= SDK_FOREIGN_RETAINED;
    if (m->is_optional) f->f.flags |= SDK_FOREIGN_OPTIONAL_REQ;
    if (m->attrs.designated || n->init == HD_DESIGNATED) f->f.flags |= SDK_FOREIGN_DESIGNATED;
    if (n->init == HD_FACTORY) f->f.flags |= SDK_FOREIGN_FACTORY;
    if (n->has_error) {
        f->f.flags |= SDK_FOREIGN_ERROR_PARAM;
        f->f.error_param = n->error_at;
        if (n->error == CR_ERROR_NONNULL) f->f.flags |= SDK_FOREIGN_ERROR_NONNULL;
        else if (n->error == CR_ERROR_ZERO_RESULT) f->f.flags |= SDK_FOREIGN_ERROR_ZERO;
        else if (n->error == CR_ERROR_NONZERO_RESULT) f->f.flags |= SDK_FOREIGN_ERROR_NONZERO;
    }
    if (n->has_handler) {
        f->f.flags |= SDK_FOREIGN_ASYNC_OF_HANDLER;
        f->f.handler_param = n->handler_at;
        if (n->has_error || cr_plain(m->type)->kind != CR_VOID) {
            f->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
        } else {
            const CrType *bf = cr_plain(cr_plain(m->params[n->handler_at].type)->to);
            if (n->handler_throws && bf->param_count >= 2 && n->handler_error == 0) {
                f->f.flags |= SDK_FOREIGN_HANDLER_ERR_FIRST;
            } else if (n->handler_throws && n->handler_error + 1 != bf->param_count) {
                f->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
            }
            if (m->attrs.async_error_kind != 0 && !(f->f.flags & SDK_FOREIGN_HANDLER_UNSUPPORTED)) {
                uint32_t flag_idx = UINT32_MAX;
                bool unsup = false;
                if (async_error_flag_index(m, n, bf, &flag_idx, &unsup)) {
                    f->f.flags |= SDK_FOREIGN_HANDLER_FLAG_BOOL | SDK_FOREIGN_HANDLER_FLAG_NARG;
                    f->f.error_param = flag_idx;
                    if (m->attrs.async_error_kind == 2) f->f.flags |= SDK_FOREIGN_HANDLER_FLAG_TRUE;
                } else if (unsup) {
                    f->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
                }
            }
        }
    }
}

/* Whoever conforms to a protocol with an init has it for all subclasses. */
static void init_head(Draft *d, const Around *a, const CrMember *m, const HdName *n) {
    const CrNull null = m->attrs.returns_nonnull ? CR_NONNULL : hd_null_of(m->type);
    isolation(d, &m->attrs);
    if (a->in_protocol && m->is_optional) hd_no(d, "an optional init of a protocol");
    if (a->mirrored) one_text(&d->text, "public required ");
    else if (!a->in_protocol) {
        if (hd_overrides(a->h, a->owner, m)) one_text(&d->text, "override ");
        one_text(&d->text, "public %s", n->init == HD_DESIGNATED ? "" : "convenience ");
    }
    one_text(&d->text, "init%s", n->has_error || null == CR_NONNULL ? "" : null == CR_NULLABLE ? "?" : "!");
}

/* ---- `x[key]` ---- */

static const char *element_text(Draft *d, const CrType *t) {
    OneText out = {.arena = d->h->arena};
    return hd_type(d, &out, with_null(d->h->arena, t, CR_NONNULL), AT_RESULT) ? one_printf(d->h->arena, "%.*s", (int)out.count, out.items) : "";
}

/* What stands for the methods that Objective-C calls for `x[key]` and `x[key] = v`: a subscript, also where one of the two
 * comes from above. False: `m` is a method like others. */
static bool add_subscript(const Around *a, const CrMember *m) {
    Header *h = a->h;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    if (m->is_static || m->why || m->attrs.unavailable || m->attrs.swift_name) return false;
    const bool gets_at = !strcmp(m->selector, "objectAtIndexedSubscript:"), sets_at = !strcmp(m->selector, "setObject:atIndexedSubscript:");
    const bool gets = gets_at || !strcmp(m->selector, "objectForKeyedSubscript:"), sets = sets_at || !strcmp(m->selector, "setObject:forKeyedSubscript:");
    if (!gets && !sets) return false;
    bool own = false;
    const char *other = gets_at ? "setObject:atIndexedSubscript:" : gets ? "setObject:forKeyedSubscript:"
                      : sets_at ? "objectAtIndexedSubscript:" : "objectForKeyedSubscript:";
    const CrMember *beside = hd_method_of(h, a->owner, other, &own), *get = gets ? m : beside, *set = gets ? beside : m;
    if (!get || cr_plain(get->type)->kind == CR_VOID) return false;
    const bool same_key = set && !strcmp(element_text(&d, get->params[0].type), element_text(&d, set->params[1].type));
    const bool pair = same_key && !strcmp(element_text(&d, get->type), element_text(&d, set->params[0].type));
    if (sets && !same_key) return false;
    if (sets && (own || a->mirrored)) return true;                          /* the getter says it all */
    if (a->mirrored) one_text(&d.text, HD_MIRRORED);
    if (d.why || !may_import(&d, &m->attrs)) { }
    else if (same_key && !pair) (void)hd_no(&d, "a subscript that gives something else than it takes");
    else if (get->attrs.swift_name || (set && set->attrs.swift_name)) (void)hd_no(&d, "a subscript whose method has another name in Swift");
    else {
        const CrParam *key = &get->params[0];
        const CrNull null = get->attrs.returns_nonnull ? CR_NONNULL : hd_null_of(get->type);
        const bool alike = !pair || null == hd_null_of(set->params[0].type);
        words(&d, a, get);
        one_text(&d.text, "subscript(%s: ", key->name.len ? hd_quoted_parameter(h->arena, key->name) : "_");
        if (hd_type(&d, &d.text, key->type, AT_PARAM)) one_text(&d.text, ") -> ");
        if (hd_type(&d, &d.text, with_null(h->arena, get->type, alike ? null : CR_NULL_UNSPECIFIED), AT_RESULT)) {
            one_text(&d.text, pair ? " { get set }\n" : " { get }\n");
        }
        method_fact(&d, get, &(HdName){0});
    }
    (void)hd_finish(&d, sv_from_cstr(m->selector));
    return true;
}

/* False: there is no such form, which is no fault. */
static bool add_method(const Around *a, const CrMember *m, bool async) {
    Header *h = a->h;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    HdName n;
    if (a->mirrored) one_text(&d.text, HD_MIRRORED);
    if (m->why) (void)hd_no(&d, m->why);
    else if (!may_import(&d, &m->attrs)) { }
    else if (m->variadic) (void)hd_no(&d, hd_hidden);
    else if (!strncmp(m->selector, "performSelector", 15)) (void)hd_no(&d, "a method that performs a selector");
    else if (!family_is_plain(m)) (void)hd_no(&d, "a method of another family than its name says");
    else if (!hd_method_name(&d, a->owner, m, async, &n)) { if (async && !d.why) return false; }
    else if (n.has_error && n.error != CR_ERROR_ZERO_RESULT && n.error != CR_ERROR_NONZERO_RESULT &&
             n.error != CR_ERROR_NULL_RESULT && n.error != CR_ERROR_NONNULL) (void)hd_no(&d, "an odd way to tell an error");
    else {
        if (n.init) init_head(&d, a, m, &n);
        else {
            words(&d, a, m);
            one_text(&d.text, "func %s", hd_quoted(h->arena, n.base));
        }
        if (params(&d, m, &n, async ? UINT32_MAX : sent_handler(a, m))) {
            if (n.has_handler) one_text(&d.text, " async");
            if (n.has_error || n.handler_throws) one_text(&d.text, " throws");
            if (n.init || result(&d, m, &n)) one_text(&d.text, "\n");
        }
        method_fact(&d, m, &n);
    }
    return hd_finish(&d, m->selector && *m->selector ? sv_from_cstr(m->selector) : a->c->name);
}

static void add_property(const Around *a, const CrMember *m) {
    Header *h = a->h;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    StrView name;
    if (a->mirrored) one_text(&d.text, HD_MIRRORED);
    if (m->why) (void)hd_no(&d, m->why);
    else if (!may_import(&d, &m->attrs)) { }
    else if (hd_property_name(&d, a->owner, m, &name)) {
        const bool object = cr_plain(m->type)->kind == CR_OBJECT || cr_plain(m->type)->kind == CR_BLOCK;
        words(&d, a, m);
        if (m->is_weak) one_text(&d.text, "weak ");
        else if (m->is_unsafe && object) one_text(&d.text, "unowned(unsafe) ");
        one_text(&d.text, "var %s: ", hd_quoted(h->arena, name));
        const CrType *ptype = m->type;
        CrType weak_type;
        if (m->is_weak && object && ptype->null != CR_NULLABLE) {
            weak_type = *ptype;
            weak_type.null = CR_NULLABLE;
            ptype = &weak_type;
        }
        if (hd_type(&d, &d.text, ptype, m->is_weak || m->is_unsafe ? AT_REFERENCE : AT_PROPERTY)) one_text(&d.text, m->setter ? " { get set }\n" : " { get }\n");
        HeaderFact *f = hd_fact(&d, SDK_FOREIGN_OBJC_PROPERTY, m->name, DCL_OBJC);
        const CrType nothing = {.kind = CR_VOID};
        const CrParam value = {.type = m->type};
        f->f.selector = m->selector;
        f->f.encoding = encoding(h, m->type, NULL, 0);
        f->f.c_type = hd_c_type(h, m->type);
        f->f.str_value = property_attributes(h, m);
        if (m->setter) { f->f.setter = m->setter; f->f.setter_encoding = encoding(h, &nothing, &value, 1); }
        if (!*f->f.encoding) hd_no(&d, "a property whose type encoding is not known");
        if (m->is_optional) f->f.flags |= SDK_FOREIGN_OPTIONAL_REQ;
    }
    (void)hd_finish(&d, m->name.len ? m->name : a->c->name);
}

static bool is_accessor(const CrObjc *c, const CrMember *m) {
    for (uint32_t i = 0; i < c->member_count; i++) {
        const CrMember *p = &c->members[i];
        if (!p->is_property || p->why || p->is_static != m->is_static) continue;
        if (!strcmp(p->selector, m->selector) || (p->setter && !strcmp(p->setter, m->selector))) return true;
    }
    return false;
}

/* The first reason why something is missing behind the first `before` entries; NULL: nothing that Swift would see. */
static const char *missing_since(const Header *h, uint32_t before) {
    for (uint32_t i = before; i < h->left.count; i++) if (h->left.items[i].why != hd_hidden) return h->left.items[i].why;
    return NULL;
}

static void add_members(const Around *a, const CrObjc *c) {
    index_of(a->h)->around = a->c;
    for (uint32_t i = 0; i < c->member_count; i++) {
        const CrMember *m = &c->members[i];
        if (m->is_property) { add_property(a, m); continue; }
        if (is_accessor(c, m) || add_subscript(a, m)) continue;
        if (add_method(a, m, false) && m->param_count) (void)add_method(a, m, true);
    }
    index_of(a->h)->around = NULL;
}

/* ---- What a class has from the protocols that it adopts ---- */

typedef struct Mirrored { const CrMember *m; const CrDecl *of; } Mirrored;
typedef ONE_VEC(Mirrored) MirroredVec;
typedef ONE_VEC(const CrDecl *) DeclVec;

static bool holds(const DeclVec *list, const CrDecl *d) {
    for (uint32_t i = 0; i < list->count; i++) if (list->items[i] == d) return true;
    return false;
}

/* Those of the list and all that they inherit from, each before its own bases. */
static void adopted(Header *h, const CrObjc *c, DeclVec *out) {
    for (uint32_t i = 0; i < c->protocol_count; i++) {
        const CrDecl *where;
        const CrObjc *proto = definition(h, c->protocols[i], true, &where);
        if (!proto || holds(out, where)) continue;
        *ONE_PUSH(h->arena, out) = where;
        adopted(h, proto, out);
    }
}

static bool declares(const CrObjc *c, const CrMember *m) {
    for (uint32_t i = 0; c && i < c->member_count; i++) {
        const CrMember *own = &c->members[i];
        if (own->is_static != m->is_static || !own->selector) continue;
        if (!strcmp(own->selector, m->selector) || (own->setter && !strcmp(own->setter, m->selector))) return true;
    }
    return false;
}

/* What `c` adopts and the class has not from its superclass; of a category also what the class itself or a category
 * before it does not adopt. */
static void newly_adopted(Header *h, const CrObjc *c, const CrObjc *class, DeclVec *out) {
    DeclVec all = {0}, before = {0};
    const CrDecl *const *more;
    const HdOwner *super = class->super ? hd_owner(h, class->super->name, false) : NULL;
    adopted(h, c, &all);
    if (!all.count) return;
    if (c != class) adopted(h, class, &before);
    const uint32_t count = c != class ? hd_categories(h, class->name, &more) : 0;
    for (uint32_t i = 0; i < count; i++) {
        const CrObjc *category = cr_objc(h->reader, more[i]);
        if (category == c) break;
        if (category) adopted(h, category, &before);
    }
    for (uint32_t i = 0; i < all.count; i++) {
        bool there = holds(&before, all.items[i]);
        for (uint32_t k = 0; super && k < super->above.count && !there; k++) there = super->above.items[k] == all.items[i];
        if (!there) *ONE_PUSH(h->arena, out) = all.items[i];
    }
}

static bool refines(Header *h, const CrDecl *proto, const CrDecl *base) {
    DeclVec above = {0};
    adopted(h, cr_objc(h->reader, proto), &above);
    return holds(&above, base);
}

/* Each selector once, from the protocol that says most, and none that the class or a category declares. */
static void find_mirrored(Header *h, const CrObjc *c, const CrObjc *class, MirroredVec *out) {
    DeclVec protocols = {0};
    const CrDecl *const *more;
    const uint32_t count = hd_categories(h, class->name, &more);
    newly_adopted(h, c, class, &protocols);
    for (uint32_t p = 0; p < protocols.count; p++) {
        const CrDecl *of = protocols.items[p];
        const CrObjc *proto = cr_objc(h->reader, of);
        for (uint32_t i = 0; i < proto->member_count; i++) {
            const CrMember *m = &proto->members[i];
            if (!m->selector || (!m->is_property && is_accessor(proto, m))) continue;
            bool there = declares(class, m);
            for (uint32_t k = 0; k < count && !there; k++) there = declares(cr_objc(h->reader, more[k]), m);
            for (uint32_t k = 0; k < out->count && !there; k++) {
                Mirrored *o = &out->items[k];
                if (o->m->is_static != m->is_static || strcmp(o->m->selector, m->selector) != 0) continue;
                there = true;
                if (refines(h, of, o->of)) *o = (Mirrored){m, of};
            }
            if (!there) *ONE_PUSH(h->arena, out) = (Mirrored){m, of};
        }
    }
}

/* Swift gives a class these members as if its header declared them; a subclass overrides them. */
static void add_mirrored(const Around *a, const CrObjc *c, const CrObjc *class, bool only_inits) {
    Header *h = a->h;
    MirroredVec all = {0};
    Around mine = *a;
    find_mirrored(h, c, class, &all);
    mine.mirrored = true;
    for (uint32_t i = 0; i < all.count; i++) {
        const Mirrored *x = &all.items[i];
        CrMember m = *x->m;
        const bool is_init = !m.is_property && !m.is_static && !m.why && hd_is_init(&m);
        if (only_inits && (!is_init || declares(a->c, &m))) continue;
        if (!hd_is_project(h, x->of) && h->sdk && !hd_sdk_shows(h, x->of, &m)) continue;
        m.is_optional = false;
        m.attrs.designated |= is_init;
        if (m.is_property) add_property(&mine, &m);
        else if (add_subscript(&mine, &m)) continue;
        else if (add_method(&mine, &m, false) && m.param_count) (void)add_method(&mine, &m, true);
    }
}

/* ---- Inits that a class takes over ---- */

static bool states_init(const CrObjc *c, const char *selector, const CrMember **which) {
    for (uint32_t i = 0; i < c->member_count; i++) {
        const CrMember *m = &c->members[i];
        if (m->is_property || strcmp(m->selector, selector) != 0) continue;
        *which = m;
        return true;
    }
    return false;
}

/* The value that a caller may leave out, as importing makes them. NULL: another one. */
static const char *default_text(const AstExpr *e) {
    if (e->kind == EXPR_NIL) return "nil";
    if (e->kind == EXPR_ARRAY) return "[]";
    return e->kind == EXPR_DICT ? "[:]" : NULL;
}

/* `(frame: CoreGraphics.CGRect)` of a declaration of the SDK. */
static bool sdk_params(Draft *d, const AstDecl *ast) {
    Arena *arena = d->h->arena;
    one_text(&d->text, "(");
    for (uint32_t i = 0; i < ast->as.func_decl.param_count; i++) {
        const AstParam *p = &ast->as.func_decl.params[i];
        const char *value = p->default_val ? default_text(p->default_val) : NULL;
        if (p->is_variadic || (p->default_val && !value)) hd_no(d, "a parameter of an init of the SDK");
        const StrView name = p->name.name.len ? p->name.name : p->label;
        one_text(&d->text, i ? ", " : "");
        if (p->label.len && !sv_eq(p->label, name)) one_text(&d->text, "%s ", hd_quoted_parameter(arena, p->label));
        const char *why, *type = ds_print_type(arena, p->type, NULL, &why);
        if (!type) return hd_no(d, why);
        one_text(&d->text, value ? "%s: %s = %s" : "%s: %s", hd_quoted_parameter(arena, name), type, value);
    }
    one_text(&d->text, ")");
    return !d->why;
}

/* The inits of the class of the SDK above it, which the image has with those from further up. */
static void take_sdk_inits(const Around *a, SdkDeclId super, const char *const *hidden, uint32_t hidden_count, bool all_convenience) {
    Header *h = a->h;
    const SdkIds inits = sdk_members(h->sdk, super, sv_from_cstr("init"));
    for (uint32_t i = 0; i < inits.count; i++) {
        SdkDecl s;
        SdkForeign f;
        const AstDecl *ast = sdk_ast(h->sdk, inits.ids[i]);
        if (!sdk_decl(h->sdk, inits.ids[i], &s) || !sdk_foreign(h->sdk, inits.ids[i], &f) || f.kind != SDK_FOREIGN_OBJC_METHOD) continue;
        if ((s.flags & SDK_DECL_UNAVAILABLE) || ((f.flags & SDK_FOREIGN_FACTORY) && strcmp(f.c_type, "id") != 0)) continue;
        bool taken = false;
        for (uint32_t k = 0; k < hidden_count; k++) taken |= !strcmp(hidden[k], f.selector);
        if (taken) continue;
        Draft d = {.h = h, .text = {.arena = h->arena}};
        const bool factory = (f.flags & SDK_FOREIGN_FACTORY) != 0;
        const bool convenience = factory || all_convenience || (s.mods & MOD_CONVENIENCE) != 0;
        const bool required = (s.mods & MOD_REQUIRED) != 0;
        if (!ast || s.introduced > h->cx->options->min_os) (void)hd_no(&d, hd_newer);
        else {
            const StrView fails = ast->as.func_decl.failable;
            one_text(&d.text, "%spublic %sinit%.*s", s.mods & MOD_NONISOLATED ? "nonisolated " : "",
                     required ? "required " : convenience ? "convenience " : "", (int)fails.len, fails.len ? fails.ptr : "");
            if (sdk_params(&d, ast)) one_text(&d.text, "%s\n", s.mods & MOD_THROWS ? " throws" : "");
            HeaderFact *fact = hd_fact(&d, SDK_FOREIGN_OBJC_METHOD, sv_empty(), DCL_OBJC);
            fact->f = f;
            fact->f.flags &= ~(uint32_t)SDK_FOREIGN_DESIGNATED;
            if (!convenience || required) fact->f.flags |= SDK_FOREIGN_DESIGNATED;
        }
        (void)hd_finish(&d, sv_from_cstr(one_printf(h->arena, "%s", f.selector)));
    }
}

/* Each selector once: that of the class itself, seen or not, comes before those above. */
static void take_inits(const Around *a) {
    Header *h = a->h;
    const HdOwner *o = a->owner;
    ONE_VEC(const char *) hidden = {0};
    bool all_convenience = false;
    for (uint32_t k = 0; k < o->above.count; k++) {
        const CrObjc *c = cr_objc(h->reader, o->above.items[k]);
        if (!c || c->kind != CR_OBJC_CLASS) continue;
        if (k && hd_is_project(h, o->above.items[k])) add_mirrored(a, c, c, true);
        if (!hd_is_project(h, o->above.items[k])) {
            const SdkDeclId id = hd_sdk_find(h, c->attrs.runtime_name ? sv_from_cstr(c->attrs.runtime_name) : c->name, 1u << SDK_FOREIGN_OBJC_CLASS);
            if (id) take_sdk_inits(a, id, hidden.items, hidden.count, all_convenience);
            return;
        }
        for (uint32_t i = 0; i < c->member_count; i++) {
            const CrMember *m = &c->members[i], *other;
            HdName n;
            Draft d = {.h = h, .text = {.arena = h->arena}};
            all_convenience |= !k && m->attrs.designated;
            if (m->is_property || m->why) continue;
            bool taken = false;
            for (uint32_t t = 0; t < hidden.count; t++) taken |= !strcmp(hidden.items[t], m->selector);
            if (taken) continue;
            const bool may = hd_method_name(&d, (HdOwner *)a->owner, m, false, &n) && n.init;
            if (!may && !(d.why && strstr(m->selector, "init") == m->selector)) continue;
            *ONE_PUSH(h->arena, &hidden) = m->selector;
            if (!k || m->attrs.unavailable || !may || (n.init == HD_FACTORY && !is_related(m))) continue;
            if (states_init(a->c, m->selector, &other)) continue;
            CrMember copy = *m;
            if (all_convenience) copy.attrs.designated = false;
            (void)add_method(a, &copy, false);
        }
    }
}

/* ---- Around the members ---- */

static bool inherits(Draft *d, const CrObjc *c, bool with_super) {
    uint32_t count = 0;
    if (with_super && c->super) {
        one_text(&d->text, " : ");
        if (!class_type(d, &d->text, c->super)) return false;
        count++;
    }
    for (uint32_t i = 0; i < c->protocol_count; i++) {
        const char *name = protocol_name(d, c->protocols[i]);
        if (!name) return false;
        one_text(&d->text, "%s%s", count++ ? ", " : " : ", name);
    }
    return true;
}

static void close_type(Header *h) { one_text(&h->out, "}\n"); }

/* A bound is the protocol, not a value of it: `A : P`. */
static bool write_bound(Draft *d, const CrType *bound) {
    OneText t = {.arena = d->h->arena};
    if (!hd_type(d, &t, bound, AT_ARGUMENT)) return false;
    const uint32_t skip = t.count > 4 && !memcmp(t.items, "any ", 4) ? 4 : 0;
    one_text(&d->text, "%.*s", (int)(t.count - skip), t.items + skip);
    return true;
}

static void add_class(Header *h, const CrObjc *c) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const char *name = plain_name(&d, c->name, &c->attrs);
    const char *outer = NULL, *inner = NULL;
    const bool nested = name && hd_split_swift_name(h->arena, name, &outer, &inner) && outer != NULL;
    if (!c->super) (void)hd_no(&d, "a root class");
    if (name) {
        if (nested) {
            one_text(&d.text, "extension %s {\n", outer);
            hd_open_fact(&d);
        }
        isolation(&d, &c->attrs);
        one_text(&d.text, "%s class %s", c->attrs.restricted ? "public" : "open", hd_quoted(h->arena, sv_from_cstr(nested ? inner : name)));
        index_of(h)->around = c;
        for (uint32_t i = 0; i < c->type_param_count; i++) {
            const CrTypeParam *p = &c->type_params[i];
            one_text(&d.text, "%s%.*s : ", i ? ", " : "<", (int)p->name.len, p->name.ptr);
            if (!p->bound) one_text(&d.text, "AnyObject");
            else if (!write_bound(&d, p->bound)) break;
        }
        if (c->type_param_count) one_text(&d.text, ">");
        if (inherits(&d, c, true)) one_text(&d.text, "%s {\n", c->attrs.sendable == CR_SENDABLE ? ", @unchecked Swift.Sendable" : "");
        index_of(h)->around = NULL;
    }
    HeaderFact *f = hd_fact(&d, SDK_FOREIGN_OBJC_CLASS, c->attrs.runtime_name ? sv_from_cstr(c->attrs.runtime_name) : c->name, DCL_OBJC);
    if (c->attrs.weak) f->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    if (!hd_finish(&d, c->name)) { hd_set_add(h->arena, &index_of(h)->gone[0], c->name); return; }
    const Around a = {.h = h, .owner = hd_owner(h, c->name, false), .c = c, .restricted = c->attrs.restricted};
    const uint32_t before = h->left.count;
    add_members(&a, c);
    add_mirrored(&a, c, c, false);
    take_inits(&a);
    f->open = missing_since(h, before);
    close_type(h);
    if (nested) close_type(h);
}

static void add_category(Header *h, const CrObjc *c) {
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const CrDecl *where;
    const CrObjc *class = definition(h, c->name, false, &where);
    const char *name = class_name(&d, c->name);
    if (name && may_import(&d, &c->attrs)) {                        /* an actor that it names counts for nothing */
        one_text(&d.text, "extension %s", name);
        if (inherits(&d, c, false)) one_text(&d.text, " {\n");
    }
    HeaderFact *f = hd_open_fact(&d);
    if (!hd_finish(&d, c->category.len ? c->category : c->name)) return;
    const Around a = {.h = h, .owner = hd_owner(h, c->name, false), .c = class, .in_category = true, .restricted = class->attrs.restricted};
    const uint32_t before = h->left.count;
    add_members(&a, c);
    add_mirrored(&a, c, class, false);
    f->open = missing_since(h, before);
    close_type(h);
}

/* All of it or nothing: a method of a class of ours that answers to one that is missing would not be seen by
 * Objective-C, and nobody would hear of it. */
static void add_protocol(Header *h, const CrObjc *c) {
    const uint32_t text = h->out.count, facts = h->facts.count, before = h->left.count;
    Draft d = {.h = h, .text = {.arena = h->arena}};
    const char *name = protocol_name(&d, c->name);
    const char *outer = NULL, *inner = NULL;
    const bool nested = name && hd_split_swift_name(h->arena, name, &outer, &inner) && outer != NULL;
    if (name) {
        if (nested) {
            one_text(&d.text, "extension %s {\n", outer);
            hd_open_fact(&d);
        }
        isolation(&d, &c->attrs);
        one_text(&d.text, "@objc public protocol %s", hd_quoted(h->arena, sv_from_cstr(nested ? inner : name)));
        if (inherits(&d, c, false)) {
            const char *send = c->attrs.sendable != CR_SENDABLE ? "" : c->protocol_count ? ", Swift.Sendable" : " : Swift.Sendable";
            one_text(&d.text, "%s {\n", send);
        }
    }
    hd_fact(&d, SDK_FOREIGN_OBJC_PROTOCOL, c->attrs.runtime_name ? sv_from_cstr(c->attrs.runtime_name) : c->name, DCL_OBJC);
    if (!hd_finish(&d, c->name)) { hd_set_add(h->arena, &index_of(h)->gone[1], c->name); return; }
    const Around a = {.h = h, .owner = hd_owner(h, c->name, true), .c = c, .in_protocol = true};
    add_members(&a, c);
    close_type(h);
    if (nested) close_type(h);
    const char *why = missing_since(h, before);
    if (!why) return;
    h->out.count = text;
    h->facts.count = facts;
    hd_leave_out(h, c->name, why);
    hd_set_add(h->arena, &index_of(h)->gone[1], c->name);
}

void hd_add_objc(Header *h, const CrDecl *d) {
    const CrObjc *c = cr_objc(h->reader, d);
    if (!c) { hd_leave_out(h, sv_empty(), d->why ? d->why : "Objective-C"); return; }
    switch (c->kind) {
        case CR_OBJC_CLASS: add_class(h, c); break;
        case CR_OBJC_CATEGORY: add_category(h, c); break;
        case CR_OBJC_PROTOCOL: add_protocol(h, c); break;
        case CR_OBJC_FORWARD: break;                                      /* its users say when the definition is missing */
        case CR_OBJC_IMPORT: hd_leave_out(h, c->name, "@import in a header"); break;
    }
}
