/* build_signature.c: signatures, attributes that name a type, typealiases and the declarations
 * in generic requirements. See build_resolve.h. */
#include "build_resolve.h"
#include "../compiler/parser.h"

#include <stdlib.h>

/* ---- Attributes ---- */

static bool word_char(char c) {
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static SdkDeclId attribute_type(Resolver *r, const Ctx *c, const AstAttr *a) {
    const AstType *t = parse_attribute_type(&r->b->arena, a);
    if (!t) return SDK_NONE;
    Ref ref = resolve_type(r, c, t, false);
    SdkDeclId id = ref_nominal(r, ref);
    uint32_t macro = 0;
    if (!id && !sdk_map_get(&r->macros, t->as.named.name.name, &macro))
        sdk_build_report(r->b, c->module, "attribute", arena_copy_sv(&r->b->arena, attr_name(a)).ptr,
                         ref.why ? ref.why : "is not a type");
    return id;
}

static bool is_builder(const Resolver *r, SdkDeclId id) {
    const AstDecl *d = id ? r->b->decls[id].ast : NULL;
    for (uint32_t i = 0; d && i < d->attrs.count; i++)
        if (sv_eq_cstr(attr_name(&d->attrs.items[i]), "_functionBuilder") || sv_eq_cstr(attr_name(&d->attrs.items[i]), "resultBuilder"))
            return true;
    return false;
}

static SdkDeclId builder_of(Resolver *r, const Ctx *c, const AstAttrList *l) {
    for (uint32_t i = 0; i < l->count; i++) {
        SdkDeclId id = attribute_type(r, c, &l->items[i]);
        if (is_builder(r, id)) return id;
    }
    return SDK_NONE;
}

static void set_attribute_types(Resolver *r, SdkDeclId id) {
    const AstDecl *a = r->b->decls[id].ast;
    Ctx c = decl_ctx(r, id);
    IdList l = { 0 };
    for (uint32_t i = 0; i < a->attrs.count; i++) {
        SdkDeclId t = attribute_type(r, &c, &a->attrs.items[i]);
        if (t) sdk_build_push(&l.items, &l.count, &l.cap, t);
    }
    if (!l.count) return;
    uint32_t *ids = ARENA_ALLOC_N(&r->b->arena, uint32_t, l.count);
    memcpy(ids, l.items, l.count * sizeof(*ids));
    r->b->decls[id].attribute_types = (SdkIds){ ids, l.count };
    free(l.items);
}

/* ---- One type ---- */

static void describe(Resolver *r, const Ctx *c, const AstType *t, int depth, SdkParam *p);

static void describe_wrapped(Resolver *r, const Ctx *c, const AstType *inner, int depth, SdkParam *p) {
    if (p->optionals == UINT8_MAX) { fprintf(stderr, "sdk build: too many optionals\n"); exit(2); }
    p->optionals++;
    describe(r, c, inner, depth + 1, p);
}

static void describe_marks(const AstType *t, SdkParam *p) {
    for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
        StrView a = attr_name(&t->as.attributed.attrs.items[i]);
        if (sv_eq_cstr(a, "autoclosure")) p->flags |= SDK_PARAM_AUTOCLOSURE;
        if (sv_eq_cstr(a, "escaping")) p->flags |= SDK_PARAM_ESCAPING;
    }
    if (ast_has_specifier(t, "inout")) p->flags |= SDK_PARAM_INOUT;
}

static void describe_function(const AstType *t, SdkParam *p) {
    uint32_t n = t->as.func.param_count;
    if (n > UINT8_MAX) { fprintf(stderr, "sdk build: too many parameters\n"); exit(2); }
    p->flags |= SDK_PARAM_FUNCTION;
    p->function_params = (uint8_t)n;
}

static void describe_alias(Resolver *r, SdkDeclId alias, int depth, SdkParam *p) {
    const AstDecl *a = r->b->decls[alias].ast;
    if (!a || !a->as.alias_decl.aliased_type) return;
    Scope s = { .generics = &a->as.alias_decl.generics };
    Ctx c = decl_ctx(r, alias);
    c.scope = &s;
    describe(r, &c, a->as.alias_decl.aliased_type, depth + 1, p);
}

static void describe_named(Resolver *r, const Ctx *c, const AstType *t, int depth, SdkParam *p) {
    Ref ref = resolve_type(r, c, t, false);
    if (ref.kind == REF_PARAM || ref.kind == REF_DEPENDENT) p->flags |= SDK_PARAM_GENERIC;
    if (ref.kind == REF_BUILTIN && sv_eq_cstr(t->as.named.name.name, "AnyObject")) p->flags |= SDK_PARAM_EXISTENTIAL;
    if (ref.kind != REF_DECL) return;                   /* the walk over the trees reports errors */
    AstDeclKind k = r->b->decls[ref.id].kind;
    if (k == DECL_TYPEALIAS) { describe_alias(r, ref.id, depth, p); return; }
    if (k == DECL_ASSOCIATEDTYPE) { p->flags |= SDK_PARAM_GENERIC; return; }
    if (ref.id == r->optional && t->as.named.generic_arg_count == 1) {
        describe_wrapped(r, c, t->as.named.generic_args[0], depth, p);
        return;
    }
    p->nominal = ref.id;
    if (k == DECL_PROTOCOL) p->flags |= SDK_PARAM_EXISTENTIAL;
}

/* One protocol or class of a composition is `nominal`, when there is only one. */
static void describe_composition(Resolver *r, const Ctx *c, const AstType *t, SdkParam *p) {
    ConstraintList l = { 0 };
    expand_constraint(r, c, t, false, 0, &l);
    uint32_t n = 0;
    for (uint32_t i = 0; i < l.count; i++) {
        if (l.items[i].suppressed) continue;
        p->nominal = l.items[i].decl;
        n++;
    }
    if (n != 1) p->nominal = SDK_NONE;
    p->flags |= SDK_PARAM_EXISTENTIAL;
    free(l.items);
}

/* `optionals` are those around the metatype: in `String?.Type` the type is Optional. */
static void describe_metatype(Resolver *r, const Ctx *c, const AstType *t, int depth, SdkParam *p) {
    uint8_t around = p->optionals;
    describe(r, c, t->as.metatype.base, depth + 1, p);
    if (p->optionals != around) {
        p->nominal = r->optional;
        p->optionals = around;
        p->flags &= (uint16_t)~(SDK_PARAM_GENERIC | SDK_PARAM_EXISTENTIAL | SDK_PARAM_TUPLE | SDK_PARAM_FUNCTION);
    }
    p->flags |= SDK_PARAM_METATYPE;
}

static void describe(Resolver *r, const Ctx *c, const AstType *t, int depth, SdkParam *p) {
    if (!t || depth > 64) return;
    switch (t->kind) {
        case TYPE_NAMED: describe_named(r, c, t, depth, p); break;
        case TYPE_OPTIONAL: case TYPE_IUO: describe_wrapped(r, c, t->as.unary.inner, depth, p); break;
        case TYPE_ATTRIBUTED:
            describe_marks(t, p);
            describe(r, c, t->as.attributed.inner, depth + 1, p);
            break;
        case TYPE_ARRAY: case TYPE_DICT: case TYPE_INLINE_ARRAY: p->nominal = resolve_type(r, c, t, false).id; break;
        case TYPE_TUPLE: p->flags |= SDK_PARAM_TUPLE; break;
        case TYPE_FUNC: describe_function(t, p); break;
        case TYPE_OPAQUE: p->flags |= SDK_PARAM_GENERIC; break;
        case TYPE_EXISTENTIAL:
            if (t->as.unary.inner && t->as.unary.inner->kind == TYPE_METATYPE) {   /* `any P.Type` */
                describe(r, c, t->as.unary.inner, depth + 1, p);
                p->flags |= SDK_PARAM_EXISTENTIAL;
                break;
            }
            describe_composition(r, c, t, p);
            break;
        case TYPE_COMPOSITION: describe_composition(r, c, t, p); break;
        case TYPE_ANY: p->flags |= SDK_PARAM_EXISTENTIAL; break;
        case TYPE_METATYPE: describe_metatype(r, c, t, depth, p); break;
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            describe(r, c, t->as.unary.inner, depth + 1, p);
            p->flags |= SDK_PARAM_PACK;
            break;
        case TYPE_SELF: {
            Ref ref = resolve_type(r, c, t, false);
            p->flags |= SDK_PARAM_SELF;
            if (ref.kind == REF_DECL) p->nominal = ref.id;
            break;
        }
        case TYPE_SUPPRESSED: case TYPE_ERROR: break;
    }
}

/* ---- One declaration ---- */

static bool is_operator(StrView s) { return s.len && !word_char(s.ptr[0]) && !(s.ptr[0] & 0x80); }

static const char *param_label(Resolver *r, const AstDecl *d, const AstParam *p) {
    StrView l = p->label;
    bool same = l.ptr == p->name.name.ptr;              /* `x: Int`: a subscript and an operator have no label then */
    if (sv_eq_cstr(l, "_")) return "";
    if (same && (d->kind == DECL_SUBSCRIPT || (d->kind == DECL_FUNC && is_operator(d->as.func_decl.name.name)))) return "";
    return l.len ? arena_copy_sv(&r->b->arena, l).ptr : "";
}

static void describe_params(Resolver *r, const Ctx *c, const AstDecl *d, const AstParam *p, uint32_t n, SdkBuildSignature *s) {
    s->param_count = n;
    s->params = n ? ARENA_ALLOC_N(&r->b->arena, SdkParam, n) : NULL;
    for (uint32_t i = 0; i < n; i++) {
        s->params[i].label = param_label(r, d, &p[i]);
        describe(r, c, p[i].type, 0, &s->params[i]);
        s->params[i].builder = builder_of(r, c, &p[i].attrs);
        if (p[i].default_val) s->params[i].flags |= SDK_PARAM_HAS_DEFAULT;
        if (p[i].is_variadic) s->params[i].flags |= SDK_PARAM_VARIADIC;
    }
}

static void self_result(const Resolver *r, SdkDeclId nominal, SdkParam *p) {
    if (nominal && r->b->decls[nominal].kind != DECL_PROTOCOL) p->nominal = nominal;
    p->flags |= SDK_PARAM_SELF;
}

static void set_signature(Resolver *r, SdkDeclId id) {
    SdkBuildDecl *d = &r->b->decls[id];
    const AstDecl *a = d->ast;
    Ctx c = decl_ctx(r, id);
    SdkBuildSignature *s = ARENA_ALLOC(&r->b->arena, SdkBuildSignature);
    s->result.label = "";
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        const AstPatternBinding *b = &a->as.var_decl.bindings[d->element];
        describe(r, &c, b->type, 0, &s->result);
        if (!b->type) sdk_build_report(r->b, d->module, "signature", d->full_name, "a variable without a type");
    } else if (d->kind == DECL_ENUM_CASE) {
        const AstEnumCaseElem *e = &a->as.enum_case.elems[d->element];
        describe_params(r, &c, a, e->assoc_params, e->assoc_count, s);
        self_result(r, d->nominal, &s->result);
        s->result.flags &= (uint16_t)~SDK_PARAM_SELF;
    } else {
        Scope scope = { .generics = &a->as.func_decl.generics };
        c.scope = &scope;
        describe_params(r, &c, a, a->as.func_decl.params, a->as.func_decl.param_count, s);
        if (d->kind == DECL_INIT) {
            self_result(r, d->nominal, &s->result);
            s->result.optionals = a->as.func_decl.failable.len ? 1 : 0;
        } else if (a->as.func_decl.ret_type) {
            describe(r, &c, a->as.func_decl.ret_type, 0, &s->result);
        } else {
            s->result.flags |= SDK_PARAM_TUPLE;         /* () */
        }
    }
    for (uint32_t i = 0; i < d->attribute_types.count && !s->result.builder; i++)
        if (is_builder(r, d->attribute_types.ids[i])) s->result.builder = d->attribute_types.ids[i];
    d->signature = s;
}

/* ---- Generics ---- */

/* Type of a header by its C name, in a tree that the stock compiler's names gave. A class and a
 * protocol can have the same one. */
static SdkDeclId foreign_type(Resolver *r, const AstType *t, bool protocol) {
    const AstType *b = t->kind == TYPE_NAMED ? t->as.named.base : NULL;
    uint32_t id = SDK_NONE;
    if (b && b->kind == TYPE_NAMED && !b->as.named.base && sv_starts_with_cstr(b->as.named.name.name, "__C"))
        if (!sdk_map_get(protocol ? &r->c_protocols : &r->c_names, t->as.named.name.name, &id))
            sdk_map_get(protocol ? &r->c_names : &r->c_protocols, t->as.named.name.name, &id);
    return id;
}

static void resolve_tree(Resolver *r, const Ctx *c, const AstType *t, SdkDeclId owner);

static void resolve_trees(Resolver *r, const Ctx *c, AstType *const *t, uint32_t n, SdkDeclId owner) {
    for (uint32_t i = 0; i < n; i++) resolve_tree(r, c, t[i], owner);
}

static void resolve_name(Resolver *r, const Ctx *c, const AstType *t, SdkDeclId owner) {
    SdkDeclId foreign = foreign_type(r, t, false);
    if (foreign) sdk_build_set_type(r->b, t, foreign);
    else {
        Ref ref = resolve_type(r, c, t, true);
        if (ref.kind == REF_ERROR) {
            r->unresolved++;
            sdk_build_report(r->b, c->module, "requirement", arena_copy_sv(&r->b->arena, t->as.named.name.name).ptr, ref.why);
        }
    }
    for (const AstType *b = t; b && b->kind == TYPE_NAMED; b = b->as.named.base)
        resolve_trees(r, c, b->as.named.generic_args, b->as.named.generic_arg_count, owner);
}

static void resolve_tree(Resolver *r, const Ctx *c, const AstType *t, SdkDeclId owner) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED: resolve_name(r, c, t, owner); break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: resolve_tree(r, c, t->as.unary.inner, owner); break;
        case TYPE_DICT: resolve_tree(r, c, t->as.dict.key, owner); resolve_tree(r, c, t->as.dict.value, owner); break;
        case TYPE_INLINE_ARRAY: resolve_tree(r, c, t->as.inline_array.elem_type, owner); break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) resolve_tree(r, c, t->as.tuple.elems[i].type, owner);
            break;
        case TYPE_FUNC:
            resolve_trees(r, c, t->as.func.params, t->as.func.param_count, owner);
            resolve_tree(r, c, t->as.func.throws_type, owner);
            resolve_tree(r, c, t->as.func.ret_type, owner);
            break;
        case TYPE_COMPOSITION: resolve_trees(r, c, t->as.comp.types, t->as.comp.type_count, owner); break;
        case TYPE_ATTRIBUTED: resolve_tree(r, c, t->as.attributed.inner, owner); break;
        case TYPE_METATYPE: resolve_tree(r, c, t->as.metatype.base, owner); break;
        case TYPE_SELF: case TYPE_ANY: break;
        case TYPE_ERROR: sdk_build_report(r->b, c->module, "requirement", r->b->decls[owner].full_name, "did not parse"); break;
    }
}

/* `T` of the requirements is a parameter wherever the declaration is. */
static void resolve_generics(Resolver *r, SdkDeclId id) {
    SdkBuildDecl *d = &r->b->decls[id];
    SdkBuildGenerics *g = d->generics;
    AstGenericClause names = { .params = ARENA_ALLOC_N(&r->b->arena, AstGenericParam, g->param_count + 1), .param_count = g->param_count };
    for (uint32_t i = 0; i < g->param_count; i++) names.params[i].name.name = sv_from_cstr(g->params[i].name);
    Scope s = { .generics = &names };
    Ctx c = { d->module, decl_is_nominal(d->kind) || d->kind == DECL_EXTENSION ? id : d->parent, &s };
    for (uint32_t i = 0; i < g->requirement_count; i++) {
        SdkRequirement *q = &g->requirements[i];
        resolve_tree(r, &c, q->subject, id);
        if (q->kind != SDK_REQ_CONFORMS) resolve_tree(r, &c, q->other, id);
        if (!q->decl && q->other && (q->kind == SDK_REQ_CONFORMS || q->kind == SDK_REQ_SUPERCLASS)) {
            q->decl = foreign_type(r, q->other, q->kind == SDK_REQ_CONFORMS);
            if (!q->decl) q->decl = ref_nominal(r, resolve_type(r, &c, q->other, false));
        }
        if (q->kind == SDK_REQ_CONFORMS && q->decl) q->other = NULL;
        if (q->kind <= SDK_REQ_SUPERCLASS && !q->decl)
            sdk_build_report(r->b, d->module, "requirement", d->full_name, "names no protocol or class");
    }
}

static bool own_generics(const SdkBuildDecl *d) {
    const AstDecl *a = d->ast;
    if (!a) return false;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_EXTENSION:
            return a->as.type_decl.generics.param_count || a->as.type_decl.where_clause.req_count;
        case DECL_PROTOCOL: return true;
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            if (a->as.func_decl.generics.param_count || a->as.func_decl.where_clause.req_count) return true;
            for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) {
                const AstType *t = a->as.func_decl.params[i].type;
                while (t && (t->kind == TYPE_ATTRIBUTED || t->kind == TYPE_OPTIONAL || t->kind == TYPE_ARRAY))
                    t = t->kind == TYPE_ATTRIBUTED ? t->as.attributed.inner : t->as.unary.inner;
                if (t && t->kind == TYPE_OPAQUE) return true;
            }
            return false;
        case DECL_TYPEALIAS: return a->as.alias_decl.generics.param_count || a->as.alias_decl.where_clause.req_count;
        default: return false;
    }
}

/* An extension that does not say `~Copyable` again demands it, so that requirement is gone. */
static SdkBuildGenerics *without_suppressed(Resolver *r, SdkBuildGenerics *g) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g->requirement_count; i++)
        n += g->requirements[i].kind != SDK_REQ_NOT_COPYABLE && g->requirements[i].kind != SDK_REQ_NOT_ESCAPABLE;
    if (n == g->requirement_count) return g;
    SdkBuildGenerics *o = ARENA_ALLOC(&r->b->arena, SdkBuildGenerics);
    *o = *g;
    o->requirements = ARENA_ALLOC_N(&r->b->arena, SdkRequirement, n + 1);
    o->requirement_count = 0;
    for (uint32_t i = 0; i < g->requirement_count; i++)
        if (g->requirements[i].kind != SDK_REQ_NOT_COPYABLE && g->requirements[i].kind != SDK_REQ_NOT_ESCAPABLE)
            o->requirements[o->requirement_count++] = g->requirements[i];
    return o;
}

/* 0 not looked at, 1 done. A context is always done before what it contains. */
static void set_generics(Resolver *r, SdkDeclId id, uint8_t *done) {
    if (done[id]) return;
    done[id] = 1;
    SdkBuildDecl *d = &r->b->decls[id];
    SdkDeclId from = d->kind == DECL_EXTENSION ? d->nominal : d->parent;
    if (from) set_generics(r, from, done);
    const SdkBuildDecl *f = from ? &r->b->decls[from] : NULL;
    if (d->generics) { resolve_generics(r, id); return; }
    bool own = own_generics(d);
    if (!own && f && f->generics) {
        bool drop = d->kind == DECL_EXTENSION && f->kind != DECL_PROTOCOL;
        d->generics = drop ? without_suppressed(r, f->generics) : f->generics;
        return;
    }
    if (!own && !(f && f->flags & SDK_DECL_GENERICS_UNKNOWN)) return;
    d->flags |= SDK_DECL_GENERICS_UNKNOWN;
    r->generics_unknown++;
    if (own) sdk_build_report(r->b, d->module, "generics", d->kind == DECL_EXTENSION && d->nominal ? r->b->decls[d->nominal].full_name : d->full_name, "the stock compiler's requirements are not known");
}

/* ---- All ---- */

void signatures_build(Resolver *r) {
    uint8_t *done = calloc(r->b->decl_count, 1);
    if (!done) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    for (uint32_t i = 1; i < r->b->decl_count; i++) {
        SdkBuildDecl *d = &r->b->decls[i];
        set_generics(r, i, done);
        if (d->kind == DECL_TYPEALIAS) d->alias_target = ref_nominal(r, alias_target(r, i));
        if (!d->ast) continue;
        set_attribute_types(r, i);
        if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT || d->kind == DECL_VAR ||
            d->kind == DECL_LET || d->kind == DECL_ENUM_CASE) set_signature(r, i);
    }
    free(done);
}
