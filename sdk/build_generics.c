/* build_generics.c: parameters and requirements of generic declarations, from the stock compiler's
 * signatures. They are mangled, so the names come from the declarations that introduce them. It
 * runs when all modules are loaded: an extended type is often of another module. */
#include "sdk_build.h"
#include "sdk_demangle.h"

#include <stdlib.h>

typedef struct Param { const char *name; uint32_t depth, index; bool is_pack; } Param;

/* `T: ~Copyable` as written */
typedef struct Suppressed { const AstType *subject; bool escapable, answered; } Suppressed;

typedef struct Scope {
    SdkBuild *b;
    const SdkMap *types;
    Param *params;
    uint32_t param_count, param_cap;
    Suppressed *suppressed;
    uint32_t suppressed_count, suppressed_cap;
    const char *why;
    uint32_t asked_depth, asked_index;   /* the last parameter that a mangled type named */
} Scope;

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    *cap = need * 2;
    p = realloc(p, *cap * size);
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    return p;
}

static void add_param(Scope *s, const char *name, uint32_t depth, uint32_t index, bool is_pack) {
    s->params = grow(s->params, &s->param_cap, s->param_count + 1, sizeof(*s->params));
    s->params[s->param_count++] = (Param){ name, depth, index, is_pack };
}

static const char *name_of(const void *context, uint32_t depth, uint32_t index) {
    Scope *s = (Scope *)(uintptr_t)context;
    s->asked_depth = depth;
    s->asked_index = index;
    for (uint32_t i = 0; i < s->param_count; i++)
        if (s->params[i].depth == depth && s->params[i].index == index) return s->params[i].name;
    return NULL;
}

/* ---- What is written ---- */

static bool is_named(const AstType *t, const char *name) {
    return t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, name);
}

static void add_suppressed(Scope *s, const AstType *subject, const AstType *constraint) {
    if (!constraint) return;
    if (constraint->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < constraint->as.comp.type_count; i++) add_suppressed(s, subject, constraint->as.comp.types[i]);
        return;
    }
    if (constraint->kind != TYPE_SUPPRESSED) return;
    const AstType *what = constraint->as.unary.inner;
    if (!is_named(what, "Copyable") && !is_named(what, "Escapable")) return;    /* ~Sendable, ~BitwiseCopyable */
    s->suppressed = grow(s->suppressed, &s->suppressed_cap, s->suppressed_count + 1, sizeof(*s->suppressed));
    s->suppressed[s->suppressed_count++] = (Suppressed){ subject, is_named(what, "Escapable"), false };
}

static AstType *make_named(Scope *s, const AstType *base, StrView name) {
    AstType *t = ARENA_ALLOC(&s->b->arena, AstType);
    t->kind = TYPE_NAMED;
    t->as.named.base = (AstType *)(uintptr_t)base;
    t->as.named.name.name = name;
    return t;
}

static AstType *make_self(Scope *s) {
    AstType *t = ARENA_ALLOC(&s->b->arena, AstType);
    t->kind = TYPE_SELF;
    return t;
}

static void suppress_where(Scope *s, const AstWhereClause *w) {
    for (uint32_t i = 0; i < w->req_count; i++)
        if (w->reqs[i].kind == REQ_CONFORM) add_suppressed(s, w->reqs[i].lhs, w->reqs[i].rhs);
}

static uint32_t next_depth(const Scope *s) { return s->param_count ? s->params[s->param_count - 1].depth + 1 : 0; }

static void add_clause(Scope *s, const AstGenericClause *g, uint32_t depth, bool with_suppressed) {
    for (uint32_t i = 0; i < g->param_count; i++) {
        const AstGenericParam *p = &g->params[i];
        add_param(s, arena_copy_bytes(&s->b->arena, p->name.name.ptr, p->name.name.len), depth, i, p->is_pack);
        if (with_suppressed && p->constraint) add_suppressed(s, make_named(s, NULL, p->name.name), p->constraint);
    }
}

/* `some P` in a parameter is a type parameter after the written ones: "$0", "$1", ... */
static void add_opaque(Scope *s, const AstType *t, uint32_t depth, uint32_t first, uint32_t *count) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_OPAQUE: {
            char name[16];
            snprintf(name, sizeof(name), "$%u", *count);
            const char *kept = arena_copy_cstr(&s->b->arena, name);
            add_param(s, kept, depth, first + (*count)++, false);
            add_suppressed(s, make_named(s, NULL, sv_from_cstr(kept)), t->as.unary.inner);
            return;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            add_opaque(s, t->as.unary.inner, depth, first, count);
            return;
        case TYPE_DICT:
            add_opaque(s, t->as.dict.key, depth, first, count);
            add_opaque(s, t->as.dict.value, depth, first, count);
            return;
        case TYPE_INLINE_ARRAY: add_opaque(s, t->as.inline_array.elem_type, depth, first, count); return;
        case TYPE_ATTRIBUTED: add_opaque(s, t->as.attributed.inner, depth, first, count); return;
        case TYPE_METATYPE: add_opaque(s, t->as.metatype.base, depth, first, count); return;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) add_opaque(s, t->as.tuple.elems[i].type, depth, first, count);
            return;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) add_opaque(s, t->as.func.params[i], depth, first, count);
            add_opaque(s, t->as.func.ret_type, depth, first, count);
            return;
        case TYPE_NAMED:
            add_opaque(s, t->as.named.base, depth, first, count);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) add_opaque(s, t->as.named.generic_args[i], depth, first, count);
            return;
        default: return;
    }
}

/* What a protocol says about its associated types is part of its requirements. */
static void suppress_associated(Scope *s, const SdkBuildDecl *d) {
    for (uint32_t i = 0; i < d->member_count; i++) {
        const SdkBuildDecl *m = &s->b->decls[d->members[i]];
        if (m->kind != DECL_ASSOCIATEDTYPE) continue;
        const AstType *subject = make_named(s, make_self(s), m->ast->as.alias_decl.name.name);
        for (uint32_t k = 0; k < m->ast->as.alias_decl.inherit_count; k++) add_suppressed(s, subject, m->ast->as.alias_decl.inherits[k]);
        suppress_where(s, &m->ast->as.alias_decl.where_clause);
    }
}

static void add_own(Scope *s, SdkDeclId id, bool with_suppressed) {
    const SdkBuildDecl *d = &s->b->decls[id];
    const AstDecl *a = d->ast;
    uint32_t depth = next_depth(s), opaque = 0;
    switch (d->kind) {
        case DECL_PROTOCOL:
            add_param(s, "Self", 0, 0, false);
            for (uint32_t i = 0; with_suppressed && i < a->as.type_decl.inherit_count; i++)
                add_suppressed(s, make_self(s), a->as.type_decl.inherits[i]);
            if (with_suppressed) suppress_where(s, &a->as.type_decl.where_clause);
            return;
        case DECL_EXTENSION: if (with_suppressed) suppress_where(s, &a->as.type_decl.where_clause); return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM:
            add_clause(s, &a->as.type_decl.generics, depth, with_suppressed);
            if (with_suppressed) suppress_where(s, &a->as.type_decl.where_clause);
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            add_clause(s, &a->as.func_decl.generics, depth, with_suppressed);
            for (uint32_t i = 0; i < a->as.func_decl.param_count; i++)
                add_opaque(s, a->as.func_decl.params[i].type, depth, a->as.func_decl.generics.param_count, &opaque);
            if (with_suppressed) suppress_where(s, &a->as.func_decl.where_clause);
            return;
        case DECL_TYPEALIAS:
            add_clause(s, &a->as.alias_decl.generics, depth, with_suppressed);
            if (with_suppressed) suppress_where(s, &a->as.alias_decl.where_clause);
            return;
        case DECL_MACRO:
            add_clause(s, &a->as.macro_decl.generics, depth, with_suppressed);
            if (with_suppressed) suppress_where(s, &a->as.macro_decl.where_clause);
            return;
        default: return;
    }
}

static SdkDeclId extended_type(Scope *s, const SdkBuildDecl *d) {
    const char *key = d->extended_usr ? d->extended_usr + 2 : NULL;
    for (int i = 0; key && i < 8; i++) {
        uint32_t id = SDK_NONE;
        if (!sdk_map_get(s->types, sv_from_cstr(key), &id)) { s->why = "extended type not in the image"; return SDK_NONE; }
        const SdkBuildDecl *type = &s->b->decls[id];
        if (type->kind != DECL_TYPEALIAS) return id;
        StrView of = type->interface_type ? sdk_demangle_metatype(&s->b->arena, sv_from_cstr(type->interface_type)) : sv_empty();
        key = of.len ? of.ptr + 2 : NULL;
    }
    s->why = "extended type not known";
    return SDK_NONE;
}

/* The parameters in force at `id`, outermost first. In an extension a parameter is copyable unless
 * the extension itself says otherwise. */
static bool enter(Scope *s, SdkDeclId id, bool with_suppressed) {
    const SdkBuildDecl *d = &s->b->decls[id];
    if (d->kind == DECL_EXTENSION) {
        SdkDeclId type = extended_type(s, d);    /* not found: an error only if a parameter is needed */
        if (type && !enter(s, type, false)) return false;
    } else if (d->parent && !enter(s, d->parent, with_suppressed)) {
        return false;
    }
    add_own(s, id, with_suppressed);
    return true;
}

/* ---- What the compiler says ---- */

static StrView next_word(StrView *s, char end) {
    uint32_t n = 0;
    while (n < s->len && s->ptr[n] != end) n++;
    StrView w = sv_make(s->ptr, n);
    uint32_t used = n < s->len ? n + 1 : n;
    *s = sv_make(s->ptr + used, s->len - used);
    return w;
}

static bool same_type(const AstType *a, const AstType *b) {
    if (a->kind == TYPE_NAMED && b->kind == TYPE_SELF) return !a->as.named.base && is_named(a, "Self");
    if (a->kind != b->kind) return false;
    if (a->kind == TYPE_SELF) return true;
    if (a->kind != TYPE_NAMED || !sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
    if (!a->as.named.base || !b->as.named.base) return a->as.named.base == b->as.named.base;
    return same_type(a->as.named.base, b->as.named.base);
}

static const AstType *demangle(Scope *s, StrView mangled) {
    const SdkParamNames names = { .name = name_of, .context = s };
    const char *why;
    const AstType *t = sdk_demangle_type(&s->b->arena, mangled, &names, &why);
    if (!t && !s->why) s->why = why;
    return t;
}

/* "s:SQ", "c:objc(pl)NSCopying", and "c:@M@Metal@objc(pl)P" for an @objc protocol of a Swift module */
static const AstType *protocol_type(Scope *s, StrView usr) {
    if (sv_starts_with_cstr(usr, "s:")) {
        char *m = arena_copy_bytes(&s->b->arena, usr.ptr, usr.len);
        m[0] = '$';
        m[1] = 's';
        return demangle(s, sv_make(m, usr.len));
    }
    uint32_t at = usr.len;
    while (at && usr.ptr[at - 1] != ')') at--;
    if (!at || at == usr.len) { s->why = "protocol of a requirement"; return NULL; }
    StrView module = sv_from_cstr("__C");
    if (sv_starts_with_cstr(usr, "c:@M@")) {
        StrView rest = sv_make(usr.ptr + 5, usr.len - 5);
        module = next_word(&rest, '@');
    }
    return make_named(s, make_named(s, NULL, module), sv_make(usr.ptr + at, usr.len - at));
}

/* `T: Copyable` only answers a `T: ~Copyable` that surrounds it, and is not kept. */
static bool answers_suppressed(Scope *s, StrView usr, const AstType *subject) {
    bool escapable = sv_eq_cstr(usr, "s:s9EscapableP");
    if (!escapable && !sv_eq_cstr(usr, "s:s8CopyableP")) return false;
    for (uint32_t i = 0; i < s->suppressed_count; i++)
        if (s->suppressed[i].escapable == escapable && same_type(s->suppressed[i].subject, subject)) s->suppressed[i].answered = true;
    return true;
}

static bool read_requirement(Scope *s, StrView text, SdkRequirement *r, bool *keep) {
    static const struct { const char *name; SdkRequirementKind kind; } kinds[] = {
        { "conforms_to", SDK_REQ_CONFORMS }, { "subclass_of", SDK_REQ_SUPERCLASS }, { "same_type", SDK_REQ_SAME_TYPE },
        { "same_shape", SDK_REQ_SAME_SHAPE }, { "has_layout", SDK_REQ_CLASS_BOUND },
    };
    StrView kind = next_word(&text, ':'), first = next_word(&text, ':');
    *keep = true;
    memset(r, 0, sizeof(*r));
    size_t i = 0, n = sizeof(kinds) / sizeof(kinds[0]);
    while (i < n && !sv_eq_cstr(kind, kinds[i].name)) i++;
    if (i == n) { s->why = "kind of requirement"; return false; }
    r->kind = kinds[i].kind;
    if (!(r->subject = demangle(s, first))) return false;
    if (r->kind == SDK_REQ_CLASS_BOUND) {
        if (!sv_eq_cstr(text, "AnyObject") && !sv_eq_cstr(text, "_NativeClass")) { s->why = "layout requirement"; return false; }
        return true;
    }
    if (r->kind == SDK_REQ_CONFORMS) {
        *keep = !answers_suppressed(s, text, r->subject);
        return !*keep || (r->other = protocol_type(s, text)) != NULL;
    }
    return (r->other = demangle(s, text)) != NULL;
}

/* The requirements of a protocol come without parameters: there is only `Self`. */
static bool read_params(Scope *s, StrView text, bool is_protocol, SdkBuildGenerics *g) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < text.len; i++) count += i == 0 || text.ptr[i] == ' ';
    if (is_protocol) text = sv_from_cstr("$sxD");
    g->params = ARENA_ALLOC_N(&s->b->arena, SdkGenericParam, count + 1);
    while (text.len) {
        const AstType *t = demangle(s, next_word(&text, ' '));
        if (!t) return false;
        const char *name = name_of(s, s->asked_depth, s->asked_index);
        SdkGenericParam *p = &g->params[g->param_count++];
        *p = (SdkGenericParam){ name, (uint16_t)s->asked_depth, (uint16_t)s->asked_index, false };
        for (uint32_t i = 0; i < s->param_count; i++)
            if (s->params[i].depth == s->asked_depth && s->params[i].index == s->asked_index) p->is_pack = s->params[i].is_pack;
    }
    if (g->param_count == s->param_count) return true;
    s->why = "another number of type parameters than written";
    return false;
}

static bool read_generics(Scope *s, StrView text, bool is_protocol, SdkBuildGenerics *g) {
    if (!read_params(s, next_word(&text, '|'), is_protocol, g)) return false;
    uint32_t count = s->suppressed_count;
    for (uint32_t i = 0; i < text.len; i++) count += i == 0 || text.ptr[i] == ' ';
    g->requirements = ARENA_ALLOC_N(&s->b->arena, SdkRequirement, count);
    while (text.len) {
        bool keep;
        if (!read_requirement(s, next_word(&text, ' '), &g->requirements[g->requirement_count], &keep)) return false;
        g->requirement_count += keep;
    }
    for (uint32_t i = 0; i < s->suppressed_count; i++) {
        const Suppressed *x = &s->suppressed[i];
        if (x->answered) continue;
        g->requirements[g->requirement_count++] =
            (SdkRequirement){ .kind = x->escapable ? SDK_REQ_NOT_ESCAPABLE : SDK_REQ_NOT_COPYABLE, .subject = x->subject };
    }
    return true;
}

/* ---- Declarations ---- */

/* A protocol of a header demands a class and what it inherits: `T: NSCopying & AnyObject` has only
 * NSCopying in the signature that the stock compiler gives. */
static void bind_header_protocol(Scope *s, SdkBuildDecl *d) {
    const AstDecl *a = d->ast;
    SdkBuildGenerics *g = ARENA_ALLOC(&s->b->arena, SdkBuildGenerics);
    g->params = ARENA_ALLOC_N(&s->b->arena, SdkGenericParam, 1);
    g->params[g->param_count++] = (SdkGenericParam){ .name = "Self" };
    g->requirements = ARENA_ALLOC_N(&s->b->arena, SdkRequirement, a->as.type_decl.inherit_count + 1);
    g->requirements[g->requirement_count++] = (SdkRequirement){ .kind = SDK_REQ_CLASS_BOUND, .subject = make_self(s) };
    for (uint32_t i = 0; i < a->as.type_decl.inherit_count; i++)
        g->requirements[g->requirement_count++] =
            (SdkRequirement){ .kind = SDK_REQ_CONFORMS, .subject = make_self(s), .other = a->as.type_decl.inherits[i] };
    d->generics = g;
}

static void bind_one(Scope *s, SdkDeclId id) {
    SdkBuildDecl *d = &s->b->decls[id];
    s->param_count = s->suppressed_count = 0;
    s->why = NULL;
    SdkBuildGenerics *g = ARENA_ALLOC(&s->b->arena, SdkBuildGenerics);
    bool ok = enter(s, id, true);
    if (ok && d->kind == DECL_PROTOCOL) suppress_associated(s, d);
    if (ok && read_generics(s, sv_from_cstr(d->generics_text), d->kind == DECL_PROTOCOL, g)) { d->generics = g; return; }
    d->flags |= SDK_DECL_GENERICS_UNKNOWN;
    sdk_build_report(s->b, d->module, "generics", d->full_name, s->why ? s->why : "not understood");
}

/* ---- Members that no text states ---- */

/* "label:name:type+inout" */
static bool implicit_param(Scope *s, StrView text, AstParam *p) {
    p->label = next_word(&text, ':');
    p->name.name = next_word(&text, ':');
    StrView type = next_word(&text, '+');
    if (!(p->type = (AstType *)(uintptr_t)demangle(s, type))) return false;
    while (text.len) {
        StrView flag = next_word(&text, '+');
        if (sv_eq_cstr(flag, "variadic")) p->is_variadic = true;
        else if (sv_eq_cstr(flag, "inout") && p->type->kind != TYPE_ATTRIBUTED) {
            AstType *t = ARENA_ALLOC(&s->b->arena, AstType);
            t->kind = TYPE_ATTRIBUTED;
            ast_add_specifier(&s->b->arena, t, "inout");
            t->as.attributed.inner = p->type;
            p->type = t;
        }
    }
    return true;
}

static bool implicit_function(Scope *s, SdkBuildDecl *d, AstDecl *a, const AstType *t) {
    if (d->parent && t->kind == TYPE_FUNC) t = t->as.func.ret_type;   /* the part that takes `self` */
    if (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t->kind != TYPE_FUNC) { s->why = "function type expected"; return false; }
    AstType *result = t->as.func.ret_type;
    if (d->kind == DECL_FUNC) a->as.func_decl.ret_type = result;
    else if (result->kind == TYPE_OPTIONAL) a->as.func_decl.failable = sv_from_cstr("?");
    a->as.func_decl.throws_type = t->as.func.throws_type;
    a->mods |= (t->as.func.is_async ? MOD_ASYNC : 0) | (t->as.func.is_throws ? MOD_THROWS : 0);
    d->mods |= a->mods & (MOD_ASYNC | MOD_THROWS);
    StrView text = sv_from_cstr(d->implicit_params ? d->implicit_params : "");
    uint32_t count = 0;
    for (uint32_t i = 0; i < text.len; i++) count += i == 0 || text.ptr[i] == ' ';
    if (count != t->as.func.param_count) { s->why = "number of parameters"; return false; }
    a->as.func_decl.params = ARENA_ALLOC_N(&s->b->arena, AstParam, count);
    a->as.func_decl.param_count = count;
    for (uint32_t i = 0; i < count; i++)
        if (!implicit_param(s, next_word(&text, ' '), &a->as.func_decl.params[i])) return false;
    return true;
}

static bool complete(Scope *s, SdkBuildDecl *d) {
    if (d->kind == DECL_DEINIT) return true;
    AstDecl *a = d->ast;
    if (!d->interface_type) { s->why = "no type"; return false; }
    const AstType *t = demangle(s, sv_from_cstr(d->interface_type));
    if (!t) return false;
    if (d->kind == DECL_VAR) { a->as.var_decl.bindings[0].type = (AstType *)(uintptr_t)t; return true; }
    if (d->kind != DECL_TYPEALIAS) return implicit_function(s, d, a, t);
    const AstType *of = t->kind == TYPE_EXISTENTIAL && t->as.unary.inner->kind == TYPE_METATYPE ? t->as.unary.inner : t;
    if (of->kind != TYPE_METATYPE) { s->why = "metatype expected"; return false; }
    a->as.alias_decl.aliased_type = of->as.metatype.base;
    return true;
}

/* One that cannot be completed stays out of every lookup. */
static void complete_implicit(Scope *s, SdkDeclId id) {
    SdkBuildDecl *d = &s->b->decls[id];
    s->param_count = s->suppressed_count = 0;
    s->why = NULL;
    if (enter(s, id, false) && complete(s, d)) return;
    d->flags |= SDK_DECL_UNAVAILABLE;
    sdk_build_report(s->b, d->module, "implicit", d->full_name, s->why ? s->why : "not understood");
}

bool sdk_bind_generics(SdkBuild *b) {
    SdkMap types = {0};
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        bool is_type = d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
                       d->kind == DECL_PROTOCOL || d->kind == DECL_TYPEALIAS;
        if (is_type && d->mangled) sdk_map_put(&types, sv_from_cstr(d->mangled + 2), i);
    }
    Scope s = { .b = b, .types = &types };
    for (uint32_t i = 1; i < b->decl_count; i++) {
        SdkBuildDecl *d = &b->decls[i];
        if (d->kind == DECL_PROTOCOL && d->from_clang_text && d->ast && !d->generics) bind_header_protocol(&s, d);
        if (d->generics_text) bind_one(&s, i);
        else if (d->usr && !d->generics && (d->flags & SDK_DECL_GENERIC)) {
            d->flags |= SDK_DECL_GENERICS_UNKNOWN;
            sdk_build_report(b, d->module, "generics", d->full_name, "no signature");
        }
        if (d->flags & SDK_DECL_IMPLICIT) complete_implicit(&s, i);
    }
    free(s.params);
    free(s.suppressed);
    sdk_map_free(&types);
    return true;
}
