/*
 * ds_facts.c: the facts that the passes over syntax trees ask for (DsFacts in desugar.h), answered by dcl.h.
 *
 * Declarations of the module itself are read from its trees by ds_facts_from_files, which sees them in the state that
 * the passes work on: members are entered in dcl.h only after expansion. What a name refers to is decided by dcl_attr
 * in any case; where the two disagree, the answer is "not known".
 */
#include "expand_internal.h"
#include "dcl_in.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---- Types as source ---- */

typedef struct Speller {
    OneCx *cx;
    DsCtx c;
    const Dcl *names;
    SrcLoc loc;
} Speller;

static AstType *spell(Speller *s, const Ty *t);

static AstType *spell_unary(Speller *s, AstTypeKind kind, const Ty *inner) {
    AstType *t = spell(s, inner);
    return t ? ds_unary_type(&s->c, kind, t, s->loc) : NULL;
}

/* The type or module that `d` stands in; for a member of an extension the type that is extended. */
static const Dcl *stands_in(OneCx *cx, const Dcl *d) {
    return d->parent && d->parent->kind == DCL_EXTENSION ? dcl_nominal(cx, d->parent) : d->parent;
}

/* `Module.Outer<A>.Name<B>`. `args` are those of all depths, outermost first, `count` of them for `d` and what is around. */
static AstType *spell_path(Speller *s, const Dcl *d, const Ty *const *args, uint32_t count) {
    if (d->name.len == 0) return NULL;
    AstType *base = NULL;
    uint32_t of_outer = 0;
    if (d->kind != DCL_MODULE) {
        const Dcl *around = stands_in(s->cx, d);
        if (!around || (around->kind != DCL_MODULE && !dcl_is_type(around) && around->kind != DCL_PROTOCOL)) return NULL;
        const GenSig *sig = NULL;
        if (count > 0 && dcl_is_type(around)) {
            if (!dcl_sig(s->cx, around, &sig)) return NULL;
            of_outer = sig ? sig->param_count : 0;
        }
        if (of_outer > count) return NULL;
        base = spell_path(s, around, args, of_outer);
        if (!base) return NULL;
    }
    const uint32_t own = count - of_outer;
    AstType **spelled = own ? ONE_NEW_N(s->cx->arena, AstType *, own) : NULL;
    for (uint32_t i = 0; i < own; i++) {
        spelled[i] = spell(s, args[of_outer + i]);
        if (!spelled[i]) return NULL;
    }
    AstType *t = ds_named_type(&s->c, d->name, spelled, own, s->loc);
    t->as.named.is_module = d->kind == DCL_MODULE;
    t->as.named.base = base;
    return t;
}

static AstType *spell_nominal(Speller *s, const Ty *t) {
    const uint32_t count = t->as.nominal.arg_count;
    if (count == 1 && dcl_is_known(s->cx, t->as.nominal.decl, DCL_K_OPTIONAL)) {
        return spell_unary(s, TYPE_OPTIONAL, t->as.nominal.args[0]);
    }
    return spell_path(s, t->as.nominal.decl, t->as.nominal.args, count);
}

static AstType *spell_tuple(Speller *s, const Ty *t) {
    AstType *out = ONE_NEW(s->cx->arena, AstType);
    out->kind = TYPE_TUPLE;
    out->loc = s->loc;
    uint32_t count = t->as.tuple.count;
    out->as.tuple.elems = ONE_NEW_N(s->cx->arena, AstTupleTypeElem, count ? count : 1);
    out->as.tuple.elem_count = count;
    for (uint32_t i = 0; i < count; i++) {
        out->as.tuple.elems[i].label = t->as.tuple.elems[i].label;
        out->as.tuple.elems[i].type = spell(s, t->as.tuple.elems[i].type);
        if (!out->as.tuple.elems[i].type) return NULL;
    }
    return out;
}

static AstType *spell_exist(Speller *s, const Ty *t) {
    uint32_t count = t->as.exist.proto_count;
    if (t->as.exist.req_count > 0 || t->as.exist.superclass || (t->as.exist.any_object && count == 0)) return NULL;
    if (count == 0) {
        AstType *any = ONE_NEW(s->cx->arena, AstType);
        any->kind = TYPE_ANY;
        any->loc = s->loc;
        return any;
    }
    AstType *inner = spell_path(s, t->as.exist.protos[0], NULL, 0);
    if (count > 1) {
        AstType *all = ONE_NEW(s->cx->arena, AstType);
        all->kind = TYPE_COMPOSITION;
        all->loc = s->loc;
        all->as.comp.types = ONE_NEW_N(s->cx->arena, AstType *, count);
        all->as.comp.type_count = count;
        for (uint32_t i = 0; i < count; i++) {
            all->as.comp.types[i] = spell_path(s, t->as.exist.protos[i], NULL, 0);
            if (!all->as.comp.types[i]) return NULL;
        }
        inner = all;
    }
    return inner ? ds_unary_type(&s->c, TYPE_EXISTENTIAL, inner, s->loc) : NULL;
}

/* A function type is not spelled: what its marks look like in a tree is for the checker to say. */
static AstType *spell(Speller *s, const Ty *t) {
    switch (t->kind) {
        case TY_NOMINAL: return spell_nominal(s, t);
        case TY_TUPLE: return spell_tuple(s, t);
        case TY_EXIST: return spell_exist(s, t);
        case TY_PARAM: {
            if (!s->names || t->as.param.is_pack) return NULL;
            StrView name = dcl_generic_name(s->cx, s->names, t->as.param.depth, t->as.param.index);
            return name.len > 0 ? ds_named_type(&s->c, name, NULL, 0, s->loc) : NULL;
        }
        case TY_ASSOC: {
            AstType *base = spell(s, t->as.assoc.base);
            if (!base) return NULL;
            AstType *member = ds_named_type(&s->c, t->as.assoc.assoc->name, NULL, 0, s->loc);
            member->as.named.base = base;
            return member;
        }
        default: return NULL;
    }
}

AstType *one_ast_type(OneCx *cx, const Ty *t, const Dcl *names, SrcLoc loc) {
    if (!t || t->kind == TY_UNKNOWN || (t->flags & TY_HAS_UNKNOWN)) return NULL;
    Speller s = {.cx = cx, .names = names, .loc = loc};
    ds_init(&s.c, cx->arena, NULL);
    return spell(&s, t);
}

/* ---- Members of a type ---- */

/* Is `member` there for every use of `type`, and not only under more conditions? */
static bool is_unconditional(OneCx *cx, const Dcl *type, const Dcl *member, bool *known) {
    const GenSig *of_type = NULL, *of_member = NULL;
    const Dcl *around = member->parent;
    if (!around || around->kind != DCL_EXTENSION) return true;
    if (!dcl_sig(cx, type, &of_type) || !dcl_sig(cx, around, &of_member)) return *known = false;
    return of_type == of_member;
}

static bool has_labels(const DclParam *params, uint32_t count, const char *a, const char *b) {
    return count >= (b ? 2u : 1u) && sv_eq_cstr(params[0].label, a) && (!b || sv_eq_cstr(params[1].label, b));
}

/* ---- Result builders ---- */

typedef struct BuilderReader {
    OneCx *cx;
    const Dcl *type;
    DsBuilder *b;
    const char *why;
} BuilderReader;

typedef struct BuilderFunc {
    const DclParam *params;
    uint32_t count;
} BuilderFunc;
typedef ONE_VEC(BuilderFunc) BuilderFuncs;

/* All static functions of this name. */
static BuilderFuncs builder_funcs(BuilderReader *r, const char *name) {
    BuilderFuncs out = {0};
    DclList found;
    if (!dcl_lookup(r->cx, r->type, sv_from_cstr(name), &found)) {
        r->why = "the members of the result builder are not known";
        return out;
    }
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        if (!(d->flags & DCL_F_STATIC) || (d->flags & DCL_F_UNAVAILABLE)) continue;
        BuilderFunc f;
        bool known = true;
        if (d->kind != DCL_FUNC || !is_unconditional(r->cx, r->type, d, &known) || !known ||
            !dcl_params(r->cx, d, &f.params, &f.count)) {
            r->why = "not all uses of the result builder have the same functions";
        } else if (dcl_introduced(r->cx, d) > r->cx->options->min_os) {
            r->why = "a function of the result builder is newer than the deployment target";
        } else {
            *ONE_PUSH(r->cx->arena, &out) = f;
        }
    }
    return out;
}

static void note_block_arity(DsBuilder *b, const BuilderFuncs *blocks) {
    if (blocks->count > 0) b->has |= DS_RB_BLOCK;
    for (uint32_t i = 0; i < blocks->count; i++) {
        const BuilderFunc *f = &blocks->items[i];
        bool all_optional = true;
        for (uint32_t k = 0; k < f->count; k++) {
            bool many = f->params[k].variadic || f->params[k].type->kind == TY_PACK_EXPANSION;
            if (many) b->block_arity_max = UINT32_MAX;
            all_optional &= many || f->params[k].def != DCL_DEF_NONE;
        }
        if (f->count > b->block_arity_max) b->block_arity_max = f->count;
        b->block_arity_zero |= all_optional;
    }
}

static bool any_labels(const BuilderFuncs *funcs, const char *a, const char *b) {
    for (uint32_t i = 0; i < funcs->count; i++) {
        if (has_labels(funcs->items[i].params, funcs->items[i].count, a, b)) return true;
    }
    return false;
}

const DsBuilder *one_builder_facts(OneCx *cx, const Dcl *builder, AstType *type, const char **why) {
    static const struct {
        const char *name;
        uint32_t bit;
    } k_single[] = {
        {"buildExpression", DS_RB_EXPRESSION}, {"buildArray", DS_RB_ARRAY}, {"buildFinalResult", DS_RB_FINAL},
        {"buildLimitedAvailability", DS_RB_LIMITED},
    };
    DsBuilder *b = ONE_NEW(cx->arena, DsBuilder);
    BuilderReader r = {.cx = cx, .type = builder, .b = b};
    b->type = type;
    b->decl = builder->ast;
    BuilderFuncs blocks = builder_funcs(&r, "buildBlock");
    note_block_arity(b, &blocks);
    for (size_t i = 0; i < sizeof(k_single) / sizeof(k_single[0]); i++) {
        if (builder_funcs(&r, k_single[i].name).count > 0) b->has |= k_single[i].bit;
    }
    BuilderFuncs partial = builder_funcs(&r, "buildPartialBlock"), either = builder_funcs(&r, "buildEither");
    if (any_labels(&partial, "first", NULL) && any_labels(&partial, "accumulated", "next")) b->has |= DS_RB_PARTIAL;
    if (any_labels(&either, "first", NULL) && any_labels(&either, "second", NULL)) b->has |= DS_RB_EITHER;
    bool optional = builder_funcs(&r, "buildOptional").count > 0, older = builder_funcs(&r, "buildIf").count > 0;
    if (optional || older) b->has |= DS_RB_OPTIONAL;
    b->optional_name = optional || !older ? "buildOptional" : "buildIf";
    /* What it inherits from a protocol is not among its members. */
    if (!r.why && !(b->has & (DS_RB_BLOCK | DS_RB_PARTIAL))) r.why = "the result builder has no buildBlock of its own";
    *why = r.why;
    return r.why ? NULL : b;
}

/* ---- Property wrappers of other modules ---- */

typedef struct WrapperReader {
    OneCx *cx;
    const Dcl *type;
    SrcLoc loc;
    bool known;
} WrapperReader;

/* `wrappedValue` or `projectedValue`. NULL if there is none: one in an extension is a property like any other. */
static const Dcl *wrapper_value(WrapperReader *r, const char *name, DclStorage *storage, AstType **type) {
    DclList found;
    const Dcl *value = NULL;
    if (!dcl_lookup(r->cx, r->type, sv_from_cstr(name), &found)) r->known = false;
    for (uint32_t i = 0; r->known && i < found.count; i++) {
        const Dcl *d = found.items[i];
        if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC)) continue;
        if (d->parent != r->type) continue;
        if (value) r->known = false;
        value = d;
    }
    if (!r->known || !value) return NULL;
    *type = one_ast_type(r->cx, dcl_type(r->cx, value), r->type, r->loc);
    r->known = *type && dcl_storage(r->cx, value, storage);
    return value;
}

typedef struct WrapperInits {
    bool wrapped, wrapped_only, takes_wrapped, autoclosure, escaping, plain, projected, some_projected, empty;
} WrapperInits;

static bool accepts_only_param(const DclParam *params, uint32_t count, const char *label) {
    bool found = false;
    for (uint32_t i = 0; i < count; i++) {
        if (!found && sv_eq_cstr(params[i].label, label)) found = true;
        else if (params[i].def == DCL_DEF_NONE) return false;
    }
    return found;
}

static const DclParam *labeled_param(const DclParam *params, uint32_t count, const char *label) {
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(params[i].label, label)) return &params[i];
        if (params[i].def == DCL_DEF_NONE) return NULL;
    }
    return NULL;
}

static bool all_have_defaults(const DclParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].def == DCL_DEF_NONE) return false;
    }
    return true;
}

/* Measured on the reference compiler: only an init that the type itself declares, without type parameters of its own,
 * decides how a property starts and what the memberwise init takes, whatever its `where` says, and also if it is marked as
 * unavailable: a library does that where only an extension has the one to call. Any other one can take a value that is
 * written down. */
static WrapperInits wrapper_inits(WrapperReader *r) {
    WrapperInits n = {0};
    DclList found;
    const GenSig *of_type = NULL;
    r->known = r->known && dcl_lookup(r->cx, r->type, sv_from_cstr("init"), &found) && dcl_sig(r->cx, r->type, &of_type);
    for (uint32_t i = 0; r->known && i < found.count; i++) {
        const Dcl *d = found.items[i];
        const GenSig *sig = NULL;
        const DclParam *params;
        uint32_t count;
        if (d->kind != DCL_INIT || (d->flags & DCL_F_FAILABLE)) continue;
        if (d->access < DCL_PUBLIC) continue;                      /* only the library itself can call it */
        r->known = dcl_sig(r->cx, d, &sig) && dcl_params(r->cx, d, &params, &count);
        if (!r->known) break;
        const DclParam *p = labeled_param(params, count, "wrappedValue");
        const uint32_t depths = sig ? sig->depth_count : 0, of_all = of_type ? of_type->depth_count : 0;
        const bool counts = d->parent == r->type && depths == of_all, projects = labeled_param(params, count, "projectedValue") != NULL;
        if (!(d->flags & DCL_F_UNAVAILABLE)) {
            n.takes_wrapped |= p != NULL;
            n.some_projected |= projects;
            n.projected |= projects && sig == of_type;
        }
        if (!counts) continue;
        n.wrapped |= p != NULL;
        n.wrapped_only |= p && accepts_only_param(params, count, "wrappedValue");
        if (p && p->autoclosure) {
            const bool escaping = ty_is(p->type, TY_FUNC) && p->type->as.func.escaping;
            n.plain |= n.autoclosure && escaping != n.escaping;
            n.autoclosure = true;
            n.escaping = escaping;
        }
        n.plain |= p && !p->autoclosure;
        n.empty |= all_have_defaults(params, count);
    }
    return n;
}

/* `static subscript(_enclosingInstance:wrapped:storage:)`, or with `projected`. */
static bool has_enclosing_subscript(WrapperReader *r, const char *second) {
    DclList found;
    bool has = false;
    if (!dcl_lookup(r->cx, r->type, sv_from_cstr("subscript"), &found)) r->known = false;
    for (uint32_t i = 0; r->known && i < found.count; i++) {
        const DclParam *params;
        uint32_t count;
        if (found.items[i]->kind != DCL_SUBSCRIPT || !(found.items[i]->flags & DCL_F_STATIC)) continue;
        r->known = dcl_params(r->cx, found.items[i], &params, &count);
        if (!r->known || count != 3 || !has_labels(params, count, "_enclosingInstance", second)) continue;
        has |= sv_eq_cstr(params[2].label, "storage");
    }
    return has;
}

static DsWrapperActor actor_of(WrapperReader *r, const Dcl *d) {
    if (!d) return (DsWrapperActor){0};
    DclIso iso = dcl_isolation(r->cx, d);
    if (iso.kind == DCL_ISO_UNKNOWN) r->known = false;
    if (iso.kind != DCL_ISO_GLOBAL_ACTOR) return (DsWrapperActor){0};
    if (iso.actor->kind != TY_NOMINAL || iso.actor->as.nominal.arg_count > 0) {
        r->known = false;
        return (DsWrapperActor){0};
    }
    AstAttr *a = ONE_NEW(r->cx->arena, AstAttr);
    a->name = sv_from_cstr(one_printf(r->cx->arena, "@%s", dcl_full_name(r->cx, iso.actor->as.nominal.decl)));
    a->loc = r->loc;
    return (DsWrapperActor){a, iso.older};
}

static bool read_params(WrapperReader *r, DsWrapper *w) {
    const GenSig *sig = NULL;
    if (!dcl_sig(r->cx, r->type, &sig)) return false;
    if (!sig) return true;
    if (sig->depth_count != 1) return false;
    StrView *names = ONE_NEW_N(r->cx->arena, StrView, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++) {
        names[i] = dcl_generic_name(r->cx, r->type, 0, i);
        if (sig->params[i].is_pack || sig->params[i].is_value || names[i].len == 0) return false;
    }
    w->param_names = names;
    w->generic_param_count = sig->param_count;
    return true;
}

static const DsWrapper *imported_wrapper(OneCx *cx, const AstAttr *attr, const Dcl *type) {
    WrapperReader r = {.cx = cx, .type = type, .loc = attr->loc, .known = true};
    DsWrapper *w = ONE_NEW(cx->arena, DsWrapper);
    DsCtx c;
    ds_init(&c, cx->arena, NULL);
    DclStorage wrapped = {0}, projected = {0};
    const Dcl *value = wrapper_value(&r, "wrappedValue", &wrapped, &w->wrapped_type);
    const Dcl *projection = wrapper_value(&r, "projectedValue", &projected, &w->projected_type);
    WrapperInits inits = wrapper_inits(&r);
    w->type = ds_attr_type(&c, attr);
    w->is_class = type->kind == DCL_CLASS || type->kind == DCL_ACTOR;
    w->has_setter = wrapped.settable;
    w->getter_mutating = wrapped.get_mutating && !w->is_class;
    w->setter_nonmutating = wrapped.settable && (wrapped.set_nonmutating || w->is_class);
    w->has_projected = projection != NULL;
    w->projected_has_setter = projected.settable;
    w->projected_getter_mutating = projected.get_mutating && !w->is_class;
    w->projected_setter_nonmutating = projected.settable && (projected.set_nonmutating || w->is_class);
    w->has_init_wrapped = inits.wrapped;
    w->has_init_wrapped_only = inits.wrapped_only;
    w->takes_wrapped = inits.takes_wrapped;
    w->init_wrapped_autoclosure = inits.autoclosure;
    w->init_wrapped_escapes = inits.escaping;
    w->init_wrapped_mixed = inits.autoclosure && inits.plain;
    w->has_init_empty = inits.empty;
    w->has_init_projected = inits.projected;
    w->init_projected_mixed = inits.some_projected && !inits.projected;
    w->has_enclosing_self = has_enclosing_subscript(&r, "wrapped");
    w->has_enclosing_self_projected = has_enclosing_subscript(&r, "projected");
    w->type_actor = actor_of(&r, type);
    if (!w->type_actor.attr) {
        w->wrapped_actor = actor_of(&r, value);
        w->projected_actor = actor_of(&r, projection);
    }
    return r.known && value && w->type && read_params(&r, w) ? w : NULL;
}

/* ---- Which declaration an attribute stands in ---- */

typedef struct AttrPlace {
    const char *key;               /* the text of its name in the source: copies of the attribute keep it */
    const Dcl *scope;              /* NULL: the module, or a function */
    const AstDecl *local_type;     /* local nominal types are entered only when checking their body */
    uint32_t file;
    bool in_body;                  /* see dcl_attr_at */
} AttrPlace;

typedef struct Binding {
    const AstExpr *closure;
    const AstPatternBinding *binding;
} Binding;

struct OneFacts {
    DsFacts answers;
    OneCx *cx;
    const DsFacts *files;          /* what the trees of the module say */
    AttrPlace *places;
    uint32_t place_count, place_cap;   /* a power of two */
    uint32_t file;                 /* being indexed */
    ONE_VEC(const AstExpr *) enclosing; /* calls with trailing closures, outermost first */
    ONE_VEC(Binding) locals;
    bool checked_plus, custom_plus;
    uint32_t next_binding;
};

static uint32_t place_slot(const OneFacts *f, const char *key) {
    uint32_t i = (uint32_t)(((uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15u) >> 32) & (f->place_cap - 1);
    while (f->places[i].key && f->places[i].key != key) i = (i + 1) & (f->place_cap - 1);
    return i;
}

static void add_place(OneFacts *f, AttrPlace p) {
    if ((f->place_count + 1) * 2 > f->place_cap) {
        AttrPlace *old = f->places;
        uint32_t old_cap = f->place_cap;
        f->place_cap = old_cap ? old_cap * 2 : 256;
        f->places = ONE_NEW_N(f->cx->arena, AttrPlace, f->place_cap);
        for (uint32_t i = 0; i < old_cap; i++) {
            if (old[i].key) f->places[place_slot(f, old[i].key)] = old[i];
        }
    }
    uint32_t i = place_slot(f, p.key);
    if (!f->places[i].key) f->place_count++;
    f->places[i] = p;
}

const Dcl *one_walk_scope(OneCx *cx, const DsScope *scope) {
    for (; scope; scope = scope->parent) {
        if (!scope->decl || scope->accessor || scope->closure) continue;
        switch (scope->decl->kind) {
            case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL:
            case DECL_EXTENSION: {
                const Dcl *d = dcl_of_ast(cx, scope->decl, 0);
                if (d) return d;
                break;
            }
            default: break;
        }
    }
    return NULL;
}

bool one_walk_in_body(const DsScope *scope) {
    for (; scope; scope = scope->parent) {
        if (scope->accessor || scope->closure) return true;
        const AstDeclKind k = scope->decl ? scope->decl->kind : DECL_ERROR;
        if (k == DECL_FUNC || k == DECL_INIT || k == DECL_DEINIT || k == DECL_SUBSCRIPT) return true;
    }
    return false;
}

static void index_attrs(OneFacts *f, const AstAttrList *attrs, const DsScope *scope, bool in_body) {
    if (attrs->count == 0) return;
    const Dcl *around = one_walk_scope(f->cx, scope);
    const AstDecl *local = in_body && scope ? scope->decl : NULL;
    if (local && ((local->kind != DECL_CLASS && local->kind != DECL_STRUCT && local->kind != DECL_ACTOR) ||
                  dcl_of_ast(f->cx, local, 0))) local = NULL;
    for (uint32_t i = 0; i < attrs->count; i++) {
        add_place(f, (AttrPlace){.key = attrs->items[i].name.ptr, .scope = around, .local_type = local,
                                 .file = f->file, .in_body = in_body});
    }
}

static AstExpr *as_type(OneCx *cx, AstExpr *e, AstType *type) {
    AstExpr *cast = ONE_NEW(cx->arena, AstExpr);
    cast->kind = EXPR_CAST;
    cast->loc = e->loc;
    cast->as.cast.op = sv_from_cstr("as");
    cast->as.cast.type = type;
    cast->as.cast.expr = e;
    return cast;
}

/* No captures, parameter or result annotations, or extra work. */
static bool identity_transform(const AstExpr *call) {
    const AstExpr *fn = NULL;
    if (!call->as.call.arg_count && call->as.call.trailer_count == 1)
        fn = call->as.call.trailers[0].closure;
    if (call->as.call.arg_count == 1 && !call->as.call.trailer_count && !call->as.call.args[0].label.len)
        fn = call->as.call.args[0].value;
    if (!fn || fn->kind != EXPR_CLOSURE || fn->as.closure.param_count > 1 || fn->as.closure.capture_count ||
        fn->as.closure.ret_type || fn->as.closure.is_throws || fn->as.closure.is_async || fn->as.closure.attrs.count ||
        fn->as.closure.body_count != 1) return false;
    const AstStmt *body = fn->as.closure.body[0];
    if (!body || (body->kind != STMT_EXPR && body->kind != STMT_RETURN)) return false;
    const AstExpr *e = body->as.expr;
    if (!e || e->kind != EXPR_IDENT || e->as.ident.module.len) return false;
    if (!fn->as.closure.param_count) return sv_eq_cstr(e->as.ident.name, "$0");
    const AstClosureParam *p = fn->as.closure.params;
    return !p->type && !p->attrs.count && !p->second_name.name.len && sv_eq(e->as.ident.name, p->first_name.name);
}

/* Imported members are in the table. In this module the extensions are known,
 * but the members they declare are still only in the syntax trees. */
static bool no_source_member(OneCx *cx, const Dcl *type, StrView name) {
    DclList exts;
    if (!dcl_extensions(cx, type, &exts)) return false;
    for (uint32_t i = 0; i < exts.count; i++) {
        const AstDecl *ext = exts.items[i]->ast;
        if (!ext || ext->kind != DECL_EXTENSION) return false;
        for (uint32_t j = 0; j < ext->as.type_decl.member_count; j++) {
            const AstDecl *d = ext->as.type_decl.members[j];
            if (d->kind == DECL_FUNC && sv_eq(d->as.func_decl.name.name, name)) return false;
            if (d->kind != DECL_LET && d->kind != DECL_VAR) continue;
            for (uint32_t k = 0; k < d->as.var_decl.binding_count; k++) {
                const AstPattern *p = d->as.var_decl.bindings[k].pattern;
                if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, name)) return false;
            }
        }
    }
    return true;
}

static bool library_transform(OneCx *cx, DclKnown kind, StrView name) {
    const Dcl *type = dcl_known(cx, kind);
    DclList found;
    if (!type || !dcl_lookup(cx, type, name, &found)) return false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        if (dcl_module_of(d) != dcl_module_of(type) && (!d->image || dcl_built_here(d))) return false;
    }
    return no_source_member(cx, type, name);
}

/* When an identity transform filters a literal of distinct metatypes, checking
 * the literal in isolation loses the common protocol and its optional layer.
 * Make the receiver's context explicit before that join. Keep the call and
 * closure intact so checking still verifies each conversion and conformance. */
static void metatype_array_context(OneFacts *f, const AstPatternBinding *b) {
    AstExpr *call = b->init;
    if (!b->type || b->type->kind != TYPE_ARRAY || !call || call->kind != EXPR_CALL) return;
    const AstType *element = b->type->as.unary.inner;
    if (!element || element->kind != TYPE_METATYPE) return;
    AstExpr *member = call->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER || !sv_eq_cstr(member->as.member.member.name, "compactMap")) return;
    AstExpr *list = member->as.member.base;
    if (!list || list->kind != EXPR_ARRAY || list->as.array.elem_count < 2 || !identity_transform(call)) return;
    StrView first = {0};
    bool mixed = false;
    for (uint32_t i = 0; i < list->as.array.elem_count; i++) {
        const AstExpr *item = list->as.array.elems[i];
        if (!item) return;
        if (item->kind == EXPR_NIL || item->kind == EXPR_TERNARY ||
            (item->kind == EXPR_CALL && item->as.call.callee && item->as.call.callee->kind == EXPR_CLOSURE)) {
            mixed = true;
            continue;
        }
        if (item->kind != EXPR_MEMBER || !sv_eq_cstr(item->as.member.member.name, "self")) return;
        const AstExpr *base = item->as.member.base;
        if (!base || base->kind != EXPR_IDENT) return;
        if (!first.len) first = base->as.ident.name;
        else if (!sv_eq(first, base->as.ident.name)) mixed = true;
    }
    if (!first.len || !mixed) return;
    const StrView name = member->as.member.member.name;
    if (!library_transform(f->cx, DCL_K_ARRAY, name) || !library_transform(f->cx, DCL_K_SEQUENCE, name) ||
        !library_transform(f->cx, DCL_K_COLLECTION, name)) return;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    AstType *optional = ds_unary_type(&c, TYPE_OPTIONAL, ds_clone_type(&c, element), list->loc);
    member->as.member.base = as_type(f->cx, list, ds_unary_type(&c, TYPE_ARRAY, optional, list->loc));
}

/* A qualified name in an inheritance clause normally leads to one declaration.
 * A member alias of a composition denotes several. Spell its protocols in the
 * caller's scope, so unqualified names in the alias keep their original meaning. */
static void inheritance(OneCx *cx, const AstDecl *decl, AstType **slot) {
    AstType *name = *slot;
    if (!name || name->kind != TYPE_NAMED || name->as.named.generic_arg_count) return;
    if (!name->as.named.base) {
        /* The old class-only constraint is a keyword, not a type lookup. */
        AstIdent *id = &name->as.named.name;
        if (decl->kind == DECL_PROTOCOL && cx->options->language_mode < 6 &&
            !id->backticked && !id->module.len && sv_eq_cstr(id->name, "class"))
            id->name = sv_from_cstr("AnyObject");
        return;
    }
    const Dcl *scope = dcl_of_ast(cx, decl, 0);
    if (!scope) return;
    const Dcl *base = dcl_nominal_named(cx, name->as.named.base, scope, dcl_rec(scope)->in);
    DclList candidates;
    if (!base || !dcl_lookup(cx, base, name->as.named.name.name, &candidates) || candidates.count != 1) return;
    const Dcl *alias = candidates.items[0];
    if (!alias || alias->kind != DCL_TYPEALIAS || !alias->ast || alias->ast->kind != DECL_TYPEALIAS ||
        !alias->ast->as.alias_decl.aliased_type || alias->ast->as.alias_decl.aliased_type->kind != TYPE_COMPOSITION) return;
    const Ty *t = dcl_resolve_clause(cx, name, scope);
    if (!ty_known(t) || t->kind != TY_EXIST || t->as.exist.proto_count < 2 || t->as.exist.any_object) return;
    AstType *spelled = one_ast_type(cx, t, scope, name->loc);
    if (spelled && spelled->kind == TYPE_EXISTENTIAL) *slot = spelled->as.unary.inner;
}

/* Keep the lexical protocol when a generic signature is read outside the
 * enclosing type. This also covers the bound of an implicit 'some' parameter. */
static void bind_protocol(OneCx *cx, const DsScope *scope, AstType **slot) {
    AstType *name = *slot;
    if (!name || name->kind != TYPE_NAMED || name->as.named.base || name->as.named.generic_arg_count) return;
    const Dcl *owner = one_walk_scope(cx, scope);
    if (!owner || one_walk_in_body(scope)) return;
    const Dcl *d = dcl_nominal_named(cx, name, owner, dcl_rec(owner)->in);
    if (!d || d->kind != DCL_PROTOCOL || !d->parent || d->parent->kind == DCL_MODULE) return;
    Speller s = {.cx = cx, .names = owner, .loc = name->loc};
    ds_init(&s.c, cx->arena, NULL);
    AstType *type = spell_path(&s, d, NULL, 0);
    if (type) *slot = type;
}

static void global_constructor(OneFacts *f, AstPatternBinding *b);

static DsWalk index_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    OneFacts *f = ctx;
    const AstDecl *d = *slot;
    index_attrs(f, &d->attrs, scope, one_walk_in_body(scope));
    if (d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
        d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION)
        for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++)
            inheritance(f->cx, d, &d->as.type_decl.inherits[i]);
    if (d->kind == DECL_LET || d->kind == DECL_VAR) {
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            AstPatternBinding *b = &d->as.var_decl.bindings[i];
            if (!scope && d->kind == DECL_LET && !d->attrs.count && d->as.var_decl.binding_count == 1)
                global_constructor(f, b);
            metatype_array_context(f, b);
            if (scope && scope->closure && b->pattern && b->pattern->kind == PAT_IDENT)
                *ONE_PUSH(f->cx->arena, &f->locals) = (Binding){scope->closure, b};
        }
    }
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        for (uint32_t i = 0; i < d->as.func_decl.generics.param_count; i++)
            bind_protocol(f->cx, scope, &d->as.func_decl.generics.params[i].constraint);
        for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
            AstType *type = d->as.func_decl.params[i].type;
            if (type && type->kind == TYPE_OPAQUE) bind_protocol(f->cx, scope, &type->as.unary.inner);
            index_attrs(f, &d->as.func_decl.params[i].attrs, scope, true);
        }
    }
    return DS_GO;
}

/* try? normally flattens the optional from a conditional cast. When a chain
 * calls a method of Optional itself, the cast result is instead the payload
 * of the chain. Do not change a call on the payload or on a sequence. */
static void optional_receiver(OneFacts *f, const AstExpr *call, const DsScope *scope) {
    const AstExpr *member = call->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER) return;
    AstExpr *chain = member->as.member.base;
    if (!chain || chain->kind != EXPR_OPTIONAL_CHAIN) return;
    StrView name = member->as.member.member.name;
    if (!sv_eq_cstr(name, "map") && !sv_eq_cstr(name, "flatMap")) return;
    AstExpr *e = chain->as.unary.inner;
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len)
        e = e->as.tuple.elems[0].value;
    if (!e || e->kind != EXPR_TRY || !sv_eq_cstr(e->as.try_expr.qualifier, "?")) return;
    const AstExpr *cast = e->as.try_expr.expr;
    if (!cast || cast->kind != EXPR_CAST || !sv_eq_cstr(cast->as.cast.op, "as?") || !cast->as.cast.type) return;
    const Dcl *owner = one_walk_scope(f->cx, scope);
    const Ty *t = dcl_resolve(f->cx, cast->as.cast.type, owner ? owner : dcl_this_module(f->cx));
    const Dcl *type = ty_known(t) ? ty_decl(t) : NULL;
    const Dcl *opt = dcl_known(f->cx, DCL_K_OPTIONAL), *seq = dcl_known(f->cx, DCL_K_SEQUENCE);
    DclList found;
    const DclConf *conformance = NULL;
    if (!type || !opt || !seq || dcl_module_of(type) != dcl_module_of(opt) ||
        !dcl_lookup(f->cx, opt, name, &found) || !found.count ||
        !dcl_lookup(f->cx, type, name, &found) || found.count || !no_source_member(f->cx, type, name) ||
        !no_source_member(f->cx, opt, name) ||
        !dcl_find_conformance(f->cx, type, seq, &conformance) || conformance) return;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    AstType *payload = ds_unary_type(&c, TYPE_OPTIONAL, ds_clone_type(&c, cast->as.cast.type), e->loc);
    chain->as.unary.inner = as_type(f->cx, chain->as.unary.inner, ds_unary_type(&c, TYPE_OPTIONAL, payload, e->loc));
}

/* A method whose only type parameter occurs solely in its result cannot
 * infer that argument from the call. Check every source overload before
 * using a neighbouring constructor to supply the missing type. */
static bool result_signature(const AstDecl *d, StrView wrapper) {
    const AstType *r = d->as.func_decl.ret_type;
    if (d->as.func_decl.generics.param_count != 1 || !r || r->kind != TYPE_NAMED ||
        r->as.named.base || !sv_eq(r->as.named.name.name, wrapper) || r->as.named.generic_arg_count != 1) return false;
    const StrView param = d->as.func_decl.generics.params[0].name.name;
    const AstType *arg = r->as.named.generic_args[0];
    if (!arg || arg->kind != TYPE_NAMED || arg->as.named.base || !sv_eq(arg->as.named.name.name, param)) return false;
    for (uint32_t j = 0; j < d->as.func_decl.param_count; j++) {
        const AstType *t = d->as.func_decl.params[j].type;
        while (t && (t->kind == TYPE_ARRAY || t->kind == TYPE_OPTIONAL)) t = t->as.unary.inner;
        if (!t || t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count ||
            sv_eq(t->as.named.name.name, param)) return false;
    }
    return true;
}

/* Members declared here are still syntax. Include extensions, and decline
 * to rank an incomplete set when lookup also reaches imported overloads. */
typedef ONE_VEC(const AstDecl *) Methods;

static bool methods(OneCx *cx, const Dcl *owner, StrView name, Methods *out) {
    DclList visible, exts;
    if (!owner || !dcl_lookup(cx, owner, name, &visible) || visible.count || !dcl_extensions(cx, owner, &exts)) return false;
    const bool init = sv_eq_cstr(name, "init");
    for (uint32_t i = 0; i <= exts.count; i++) {
        if (!i && owner->file == UINT32_MAX) continue;
        const AstDecl *type = (i ? exts.items[i - 1] : owner)->ast;
        if (!type || (type->kind != DECL_STRUCT && type->kind != DECL_ENUM && type->kind != DECL_CLASS &&
                      type->kind != DECL_ACTOR && type->kind != DECL_EXTENSION)) return false;
        for (uint32_t j = 0; j < type->as.type_decl.member_count; j++) {
            const AstDecl *d = type->as.type_decl.members[j];
            if (init ? d->kind == DECL_INIT : d->kind == DECL_FUNC && sv_eq(d->as.func_decl.name.name, name))
                *ONE_PUSH(cx->arena, out) = d;
        }
    }
    return true;
}

static bool result_method(OneCx *cx, const DsScope *scope, const AstExpr *call, StrView wrapper) {
    if (!call || call->kind != EXPR_CALL || call->as.call.trailer_count) return false;
    const AstExpr *member = call->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER) return false;
    const AstExpr *base = member->as.member.base;
    const Dcl *type = one_walk_scope(cx, scope);
    if (type && type->kind == DCL_EXTENSION) type = dcl_nominal(cx, type);
    if (!type || !base) return false;
    if (base->kind == EXPR_MEMBER && sv_eq_cstr(base->as.member.member.name, "rawValue")) {
        const Ty *raw = NULL;
        if (type->kind != DCL_ENUM || !dcl_raw_type(cx, type, &raw) || !ty_known(raw)) return false;
        type = ty_decl(raw);
        base = base->as.member.base;
    }
    if (!type || !base || base->kind != EXPR_SELF) return false;
    Methods set = {0};
    if (!methods(cx, type, member->as.member.member.name, &set) || !set.count) return false;
    for (uint32_t i = 0; i < set.count; i++) if (!result_signature(set.items[i], wrapper)) return false;
    return true;
}

static void array_element_context(OneCx *cx, AstExpr *list, const DsScope *scope) {
    if (list->as.array.elem_count < 2) return;
    const AstExpr *anchor = NULL;
    for (uint32_t i = 0; i < list->as.array.elem_count; i++) {
        const AstExpr *call = list->as.array.elems[i];
        if (!call || call->kind != EXPR_CALL || !call->as.call.callee) return;
        const AstExpr *callee = call->as.call.callee;
        if (callee->kind != EXPR_SPECIALIZE) continue;
        if (anchor || callee->as.specialize.type_arg_count != 1 || !callee->as.specialize.type_args[0] ||
            !callee->as.specialize.base || callee->as.specialize.base->kind != EXPR_IDENT ||
            callee->as.specialize.base->as.ident.module.len) return;
        anchor = callee;
    }
    if (!anchor) return;
    const StrView name = anchor->as.specialize.base->as.ident.name;
    for (uint32_t i = 0; i < list->as.array.elem_count; i++) {
        const AstExpr *call = list->as.array.elems[i];
        if (call->as.call.callee != anchor && !result_method(cx, scope, call, name)) return;
    }
    DsCtx c;
    ds_init(&c, cx->arena, NULL);
    for (uint32_t i = 0; i < list->as.array.elem_count; i++) {
        AstExpr *call = list->as.array.elems[i];
        if (call->as.call.callee == anchor) continue;
        AstType **args = ONE_NEW(cx->arena, AstType *);
        args[0] = ds_clone_type(&c, anchor->as.specialize.type_args[0]);
        list->as.array.elems[i] = as_type(cx, call, ds_named_type(&c, name, args, 1, call->loc));
    }
}

static bool has_label(const AstParam *p, StrView label);

static const Dcl *constructor(OneFacts *f, const AstExpr *call, Methods *set) {
    const AstExpr *callee = call->as.call.callee;
    DclList found;
    if (!callee || callee->kind != EXPR_IDENT || callee->as.ident.module.len ||
        !dcl_top_named(f->cx, f->file, callee->as.ident.name, &found) || found.count != 1) return NULL;
    const Dcl *type = found.items[0];
    if ((type->kind != DCL_CLASS && type->kind != DCL_STRUCT) || !type->ast || type->file == UINT32_MAX ||
        type->ast->as.type_decl.generics.param_count || !methods(f->cx, type, sv_from_cstr("init"), set)) return NULL;
    return type;
}

/* Publish the type of a global initialized with S() before another file
 * checks a reference to it. A synthesized struct initializer is nonfailable.
 * Leave overload selection and the validity of the call to the checker. */
static void global_constructor(OneFacts *f, AstPatternBinding *b) {
    const AstExpr *call = b->init;
    if (b->type || !b->pattern || b->pattern->kind != PAT_IDENT || !call || call->kind != EXPR_CALL ||
        call->as.call.arg_count || call->as.call.trailer_count || b->has_accessor_block) return;
    Methods set = {0};
    const Dcl *type = constructor(f, call, &set);
    if (!type || type->kind != DCL_STRUCT) return;
    for (uint32_t i = 0; i < set.count; i++)
        if (set.items[i]->as.func_decl.failable.len) return;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    b->type = ds_named_type(&c, type->name, NULL, 0, call->loc);
}

/* A single, non-generic initializer fixes the type of the arguments in
 * trailing closures even before the body of any of them is checked. */
static const AstDecl *single_init(OneFacts *f, const AstExpr *call, const Dcl **type) {
    Methods set = {0};
    *type = constructor(f, call, &set);
    if (!*type || set.count != 1 || set.items[0]->as.func_decl.generics.param_count) return NULL;
    return set.items[0];
}

static const Dcl *method_owner(OneFacts *f, const DsScope *scope, const AstExpr *base) {
    if (!base || base->kind == EXPR_SELF) {
        const Dcl *owner = one_walk_scope(f->cx, scope);
        return owner && owner->kind == DCL_EXTENSION ? dcl_nominal(f->cx, owner) : owner;
    }
    if (base->kind != EXPR_IDENT || base->as.ident.module.len) return NULL;
    for (; scope; scope = scope->parent) {
        const AstExpr *fn = scope->closure;
        if (!fn || fn->as.closure.capture_count) return NULL;
        for (uint32_t j = 0; j < f->locals.count; j++) {
            Binding b = f->locals.items[j];
            if (b.closure == fn && sv_eq(b.binding->pattern->as.ident.name, base->as.ident.name)) return NULL;
        }
        bool bound = false;
        for (uint32_t j = 0; j < fn->as.closure.param_count; j++) {
            const AstClosureParam *p = fn->as.closure.params + j;
            bound |= sv_eq(p->second_name.name.len ? p->second_name.name : p->first_name.name, base->as.ident.name);
        }
        if (!bound) continue;
        if (fn->as.closure.param_count != 1 || fn->as.closure.params[0].type) return NULL;
        for (uint32_t i = f->enclosing.count; i-- > 0;) {
            const AstExpr *call = f->enclosing.items[i];
            if (call->as.call.trailers[0].closure != fn) continue;
            const Dcl *type;
            const AstDecl *d = single_init(f, call, &type);
            if (!d || d->as.func_decl.param_count < call->as.call.trailer_count) return NULL;
            const uint32_t pos = d->as.func_decl.param_count - call->as.call.trailer_count;
            const AstParam *p = d->as.func_decl.params + pos;
            for (uint32_t j = 1; j < call->as.call.trailer_count; j++)
                if (!has_label(&p[j], call->as.call.trailers[j].label)) return NULL;
            const AstType *t = p->type;
            while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
            if (!t || t->kind != TYPE_FUNC || t->as.func.param_count != 1) return NULL;
            return dcl_nominal_named(f->cx, t->as.func.params[0], type, dcl_rec(type)->in);
        }
        return NULL;
    }
    return NULL;
}

static bool implicit_member(const AstExpr *e) {
    if (e && e->kind == EXPR_CALL) e = e->as.call.callee;
    return e && e->kind == EXPR_IMPLICIT_MEMBER;
}

static bool implicit_elements(const AstExpr *list) {
    return list && list->kind == EXPR_ARRAY && list->as.array.elem_count && implicit_member(list->as.array.elems[0]);
}

static void give_element(OneFacts *f, const Dcl *owner, AstExpr **slot, const Ty *element) {
    if (!implicit_member(*slot)) return;
    AstType *type = one_ast_type(f->cx, element, owner, (*slot)->loc);
    if (type) *slot = as_type(f->cx, *slot, type);
}

static void give_elements(OneFacts *f, const Dcl *owner, AstExpr *list, const Ty *element) {
    if (!implicit_elements(list)) return;
    for (uint32_t i = 0; i < list->as.array.elem_count; i++)
        give_element(f, owner, &list->as.array.elems[i], element);
}

/* A user-defined + need not preserve the element type. Its implementation
 * may be a static member of the other operand, still absent from lookup. */
static bool declares_plus(const AstDecl *d) {
    if (d->kind == DECL_FUNC) return sv_eq_cstr(d->as.func_decl.name.name, "+");
    if (d->kind != DECL_CLASS && d->kind != DECL_STRUCT && d->kind != DECL_ENUM &&
        d->kind != DECL_ACTOR && d->kind != DECL_EXTENSION && d->kind != DECL_PROTOCOL) return false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++)
        if (declares_plus(d->as.type_decl.members[i])) return true;
    return false;
}

static bool library_plus(OneFacts *f) {
    if (!f->checked_plus) {
        const OneModule *m = f->cx->module;
        for (uint32_t i = 0; i < m->file_count && !f->custom_plus; i++) {
            const SourceFile *file = m->files[i].source;
            for (uint32_t j = 0; file && j < file->decl_count; j++)
                if (declares_plus(file->decls[j])) { f->custom_plus = true; break; }
        }
        f->checked_plus = true;
    }
    DclList found;
    if (f->custom_plus || !dcl_top_named(f->cx, f->file, sv_from_cstr("+"), &found)) return false;
    for (uint32_t i = 0; i < found.count; i++)
        if (dcl_built_here(found.items[i])) return false;
    return true;
}

/* With overloads on an array and a slice of the same element, neither the
 * result of concatenation nor a leading .case in a literal may have a type
 * yet. Give the case just their common element type, leaving the choice of
 * collection and the operator to the checker. */
static void joined_elements(OneFacts *f, const DsScope *scope, const AstExpr *call, uint32_t pos) {
    AstExpr *arg = call->as.call.args[pos].value;
    if (!arg || arg->kind != EXPR_BINARY || !sv_eq_cstr(arg->as.op_expr.op, "+") || call->as.call.trailer_count) return;
    const AstExpr *member = call->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER) return;
    AstExpr *left = arg->as.op_expr.lhs;
    while (left && left->kind == EXPR_BINARY && sv_eq_cstr(left->as.op_expr.op, "+")) left = left->as.op_expr.lhs;
    if (!implicit_elements(left) && !implicit_elements(arg->as.op_expr.rhs)) return;
    const Dcl *owner = method_owner(f, scope, member->as.member.base);
    Methods set = {0};
    const Dcl *array_type = dcl_known(f->cx, DCL_K_ARRAY);
    if (!owner || !array_type || !methods(f->cx, owner, member->as.member.member.name, &set)) return;
    const Ty *element = NULL;
    bool array = false, slice = false;
    for (uint32_t i = 0; i < set.count; i++) {
        const AstDecl *d = set.items[i];
        if (d->as.func_decl.param_count != call->as.call.arg_count) continue;
        const AstParam *params = d->as.func_decl.params;
        uint32_t j = 0;
        while (j < call->as.call.arg_count && has_label(&params[j], call->as.call.args[j].label)) j++;
        if (j != call->as.call.arg_count) continue;
        if (d->as.func_decl.generics.param_count) return;
        const Ty *t = dcl_resolve(f->cx, params[pos].type, owner);
        if (!ty_known(t) || t->kind != TY_NOMINAL) return;
        if (t->as.nominal.arg_count == 1) {
            const Dcl *type = ty_decl(t);
            if (dcl_is_known(f->cx, type, DCL_K_ARRAY)) array = true;
            else if (sv_eq_cstr(type->name, "ArraySlice") && dcl_module_of(type) == dcl_module_of(array_type))
                slice = true;
            else return;
            t = t->as.nominal.args[0];
        }
        if (!ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_ENUM || (element && t != element)) return;
        element = t;
    }
    if (!array || !slice || !element || !library_plus(f)) return;
    give_elements(f, owner, left, element);
    give_elements(f, owner, arg->as.op_expr.rhs, element);
}

/* A bound membership test on a slice takes the element of the original
 * array. Only follow a local initialized by slicing an annotated property. */
static const Ty *slice_element(OneFacts *f, const DsScope *scope, const AstExpr *base) {
    if (!scope || !scope->closure || !base || base->kind != EXPR_IDENT) return NULL;
    const AstPatternBinding *b = NULL;
    for (uint32_t i = 0; i < f->locals.count; i++) {
        Binding x = f->locals.items[i];
        if (x.closure != scope->closure || !sv_eq(x.binding->pattern->as.ident.name, base->as.ident.name)) continue;
        if (b) return NULL;
        b = x.binding;
    }
    const AstExpr *index = b && !b->type ? b->init : NULL;
    if (!index || index->kind != EXPR_SUBSCRIPT || index->as.call.arg_count != 1) return NULL;
    const AstExpr *range = index->as.call.args[0].value;
    if (!range || range->kind != EXPR_BINARY ||
        (!sv_eq_cstr(range->as.op_expr.op, "...") && !sv_eq_cstr(range->as.op_expr.op, "..<"))) return NULL;
    const AstExpr *member = index->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER) return NULL;
    const Dcl *owner = method_owner(f, scope, member->as.member.base);
    if (!owner || !owner->ast || (owner->kind != DCL_STRUCT && owner->kind != DCL_CLASS)) return NULL;
    for (uint32_t i = 0; i < owner->ast->as.type_decl.member_count; i++) {
        const AstDecl *d = owner->ast->as.type_decl.members[i];
        if (d->kind != DECL_VAR && d->kind != DECL_LET) continue;
        for (uint32_t j = 0; j < d->as.var_decl.binding_count; j++) {
            const AstPatternBinding *p = d->as.var_decl.bindings + j;
            if (!p->pattern || p->pattern->kind != PAT_IDENT || !sv_eq(p->pattern->as.ident.name, member->as.member.member.name)) continue;
            if (!p->type || p->type->kind != TYPE_ARRAY) return NULL;
            return dcl_resolve(f->cx, p->type->as.unary.inner, owner);
        }
    }
    return NULL;
}

/* The argument of contains supplies the element type of an array of cases.
 * A coalesced method call supplies it even if the default is also a case. */
static void contains_elements(OneFacts *f, const DsScope *scope, const AstExpr *call) {
    const AstExpr *member = call->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER || !implicit_elements(member->as.member.base) ||
        call->as.call.trailer_count || call->as.call.arg_count != 1) return;
    const StrView name = member->as.member.member.name;
    const AstExpr *arg = call->as.call.args[0].value;
    if (!sv_eq_cstr(name, "contains") || !arg || !library_transform(f->cx, DCL_K_ARRAY, name) ||
        !library_transform(f->cx, DCL_K_SEQUENCE, name) || !library_transform(f->cx, DCL_K_COLLECTION, name)) return;
    const StrView label = call->as.call.args[0].label;
    if (sv_eq_cstr(label, "where") && arg->kind == EXPR_MEMBER && sv_eq(arg->as.member.member.name, name)) {
        const Ty *t = slice_element(f, scope, arg->as.member.base);
        if (ty_is(t, TY_NOMINAL) && ty_decl(t)->kind == DCL_ENUM)
            give_elements(f, one_walk_scope(f->cx, scope), member->as.member.base, t);
        return;
    }
    if (label.len || arg->kind != EXPR_BINARY || !sv_eq_cstr(arg->as.op_expr.op, "??") ||
        !implicit_member(arg->as.op_expr.rhs)) return;
    const AstExpr *lhs = arg->as.op_expr.lhs;
    const AstExpr *fn = lhs && lhs->kind == EXPR_CALL ? lhs->as.call.callee : NULL;
    if (!fn || (fn->kind != EXPR_IDENT && fn->kind != EXPR_MEMBER)) return;
    const Dcl *owner = method_owner(f, scope, fn->kind == EXPR_MEMBER ? fn->as.member.base : NULL);
    Methods set = {0};
    StrView callee = fn->kind == EXPR_MEMBER ? fn->as.member.member.name : fn->as.ident.name;
    if (!methods(f->cx, owner, callee, &set) || !set.count) return;
    const Ty *element = NULL;
    for (uint32_t i = 0; i < set.count; i++) {
        const AstType *r = set.items[i]->as.func_decl.ret_type;
        if (!r || r->kind != TYPE_OPTIONAL || set.items[i]->as.func_decl.generics.param_count) return;
        const Ty *t = dcl_resolve(f->cx, r->as.unary.inner, owner);
        if (!ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_ENUM || (element && t != element)) return;
        element = t;
    }
    give_elements(f, owner, member->as.member.base, element);
}

/* Filtering optional values leaves dictionary keys unchanged. */
static void dictionary_keys(OneFacts *f, const AstExpr *call, uint32_t pos) {
    const AstExpr *filter = call->as.call.args[pos].value;
    if (!filter || filter->kind != EXPR_CALL) return;
    const AstExpr *member = filter->as.call.callee;
    if (!member || member->kind != EXPR_MEMBER || !sv_eq_cstr(member->as.member.member.name, "compactMapValues")) return;
    AstExpr *list = member->as.member.base;
    if (!list || list->kind != EXPR_DICT || !list->as.dict.elem_count || !implicit_member(list->as.dict.elems[0].key) ||
        !identity_transform(filter) || !library_transform(f->cx, DCL_K_DICTIONARY, member->as.member.member.name)) return;
    const Dcl *owner;
    const AstDecl *d = single_init(f, call, &owner);
    if (!d || call->as.call.arg_count != d->as.func_decl.param_count || call->as.call.trailer_count) return;
    const AstParam *param = &d->as.func_decl.params[pos];
    if (!has_label(param, call->as.call.args[pos].label) || !param->type || param->type->kind != TYPE_DICT) return;
    const Ty *key = dcl_resolve(f->cx, param->type->as.dict.key, owner);
    if (!ty_is(key, TY_NOMINAL) || ty_decl(key)->kind != DCL_ENUM) return;
    for (uint32_t i = 0; i < list->as.dict.elem_count; i++) give_element(f, owner, &list->as.dict.elems[i].key, key);
}

/* In a constrained protocol extension a leading dot in a return of Self?
 * may refer to a static member supplied by a constraint. Keep optional
 * members on Optional, and let ordinary qualified lookup check the rest. */
static void self_result(OneFacts *f, const DsScope *scope, AstExpr **slot) {
    const AstDecl *fn = scope ? scope->decl : NULL;
    if (!fn || fn->kind != DECL_FUNC || !(fn->mods & MOD_STATIC) || !scope->parent) return;
    const AstDecl *ext = scope->parent->decl;
    const AstType *r = fn->as.func_decl.ret_type;
    if (!ext || ext->kind != DECL_EXTENSION || !ext->as.type_decl.where_clause.req_count ||
        !r || r->kind != TYPE_OPTIONAL) return;
    r = r->as.unary.inner;
    if (!r || r->kind != TYPE_SELF) return;
    if (*slot && (*slot)->kind == EXPR_PREFIX && sv_eq_cstr((*slot)->as.op_expr.op, "-"))
        slot = &(*slot)->as.op_expr.rhs;
    if (*slot && (*slot)->kind == EXPR_CALL) slot = &(*slot)->as.call.callee;
    AstExpr *e = *slot;
    if (!e || e->kind != EXPR_IMPLICIT_MEMBER) return;
    const Dcl *type = dcl_of_ast(f->cx, ext, 0);
    const Dcl *proto = type ? dcl_nominal(f->cx, type) : NULL;
    const Dcl *opt = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList found;
    StrView name = e->as.ident.name;
    if (!proto || proto->kind != DCL_PROTOCOL || !opt || sv_eq_cstr(name, "init") ||
        sv_eq_cstr(name, "some") || sv_eq_cstr(name, "none") || !dcl_lookup(f->cx, opt, name, &found) ||
        found.count || !no_source_member(f->cx, opt, name)) return;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    *slot = ds_member_sv(&c, ds_ident(&c, sv_from_cstr("Self"), e->loc), name, e->loc);
}

/* Passing a method that produces a tuple to Optional.flatMap may require
 * injecting the result into Optional. Put that conversion at the return of
 * the transform, not on the function value. Only expand a reference to an
 * instance method of self: evaluating a different base later is observable. */
static void tuple_transform(OneFacts *f, const DsScope *scope, AstExpr *call) {
    if (!call || call->kind != EXPR_CALL || call->as.call.arg_count != 1 || call->as.call.trailer_count) return;
    const AstExpr *member = call->as.call.callee;
    AstCallArg *arg = call->as.call.args;
    AstExpr *fn = arg->value;
    if (!member || member->kind != EXPR_MEMBER || !sv_eq_cstr(member->as.member.member.name, "flatMap") ||
        arg->label.len || !fn || fn->kind != EXPR_IDENT || fn->as.ident.module.len) return;
    const AstDecl *d = scope ? scope->decl : NULL;
    if (!d || d->kind != DECL_FUNC || d->as.func_decl.body_count != 1 ||
        !d->as.func_decl.ret_type || d->as.func_decl.ret_type->kind != TYPE_OPTIONAL ||
        d->mods & (MOD_STATIC | MOD_CLASS | MOD_MUTATING)) return;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++)
        if (sv_eq(d->as.func_decl.params[i].name.name, fn->as.ident.name)) return;
    const Dcl *owner = method_owner(f, scope, NULL);
    Methods set = {0};
    if (!methods(f->cx, owner, fn->as.ident.name, &set) || !set.count ||
        !library_transform(f->cx, DCL_K_OPTIONAL, member->as.member.member.name)) return;
    const Ty *tuple = dcl_resolve(f->cx, d->as.func_decl.ret_type->as.unary.inner, owner);
    if (!ty_is(tuple, TY_TUPLE) || !tuple->as.tuple.count) return;
    StrView label = {0};
    bool lift = false;
    for (uint32_t i = 0; i < set.count; i++) {
        const AstDecl *m = set.items[i];
        if (m->mods & (MOD_STATIC | MOD_CLASS | MOD_MUTATING | MOD_ASYNC | MOD_THROWS | MOD_RETHROWS) ||
            m->as.func_decl.generics.param_count || m->as.func_decl.param_count != 1 || !m->as.func_decl.ret_type)
            return;
        const AstParam *p = m->as.func_decl.params;
        StrView l = sv_eq_cstr(p->label, "_") ? (StrView){0} : p->label;
        if (p->is_variadic || (i && !sv_eq(label, l))) return;
        label = l;
        const Ty *r = dcl_resolve(f->cx, m->as.func_decl.ret_type, owner);
        if (r == tuple) lift = true;
        else if (!ty_known(r) || ty_wrapped(f->cx, r) != tuple) return;
    }
    if (!lift) return;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    AstExpr *apply = ds_call1(&c, fn, NULL, ds_ident(&c, sv_from_cstr("$0"), fn->loc), fn->loc);
    apply->as.call.args[0].label = label;
    AstStmt **body = ONE_NEW(c.arena, AstStmt *);
    *body = ds_expr_stmt(&c, apply);
    arg->value = ds_closure(&c, body, 1, fn->loc);
}

/* Bind a generic result before taking it apart. This retains the tuple
 * labels in the call's type argument while the pattern binds by position.
 * The second condition is irrefutable and never runs on the nil path. */
static bool tuple_binding(const AstCondition *cond) {
    if (cond->kind != COND_BINDING || cond->type || cond->is_var || !cond->expr || cond->expr->kind != EXPR_CALL ||
        !cond->pattern || cond->pattern->kind != PAT_TUPLE || cond->pattern->as.tuple.elem_count < 2) return false;
    const AstExpr *fn = cond->expr->as.call.callee;
    if (!fn || fn->kind != EXPR_MEMBER || !sv_eq_cstr(fn->as.member.member.name, "flatMap")) return false;
    for (uint32_t i = 0; i < cond->pattern->as.tuple.elem_count; i++) {
        const AstTuplePatElem *p = cond->pattern->as.tuple.elems + i;
        if (p->label.len || !p->pat || (p->pat->kind != PAT_IDENT && p->pat->kind != PAT_WILDCARD)) return false;
    }
    return true;
}

static DsWalk index_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    OneFacts *f = ctx;
    AstStmt *s = *slot;
    if (s->kind == STMT_RETURN) {
        self_result(f, scope, &s->as.expr);
        tuple_transform(f, scope, s->as.expr);
    }
    if (s->kind != STMT_IF && s->kind != STMT_GUARD) return DS_GO;
    uint32_t n = s->as.if_stmt.cond_count, count = n;
    AstCondition *old = s->as.if_stmt.conds;
    for (uint32_t i = 0; i < n; i++) count += tuple_binding(&old[i]);
    if (count == n) return DS_GO;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    c.next_id = f->next_binding;
    AstCondition *conds = ONE_NEW_N(c.arena, AstCondition, count);
    for (uint32_t i = 0, j = 0; i < n; i++) {
        conds[j++] = old[i];
        if (!tuple_binding(&old[i])) continue;
        SrcLoc loc = old[i].loc;
        StrView name = ds_fresh(&c, "tuple");
        conds[j - 1].pattern = ds_name_pattern(&c, name, loc);
        AstPattern *p = ONE_NEW(c.arena, AstPattern);
        p->kind = PAT_VALUE_BINDING;
        p->loc = loc;
        p->as.binding.inner = old[i].pattern;
        conds[j++] = (AstCondition){.kind = COND_CASE, .pattern = p, .expr = ds_ident(&c, name, loc), .loc = loc};
    }
    f->next_binding = c.next_id;
    s->as.if_stmt.conds = conds;
    s->as.if_stmt.cond_count = count;
    return DS_GO;
}

/* A compound operator in argument position can have a non-void result. Resolve
 * its overload with that context before deciding if its left side is inout. */
static void operator_value(AstExpr *e) {
    if (e && e->kind == EXPR_ASSIGN && !sv_eq_cstr(e->as.op_expr.op, "=")) e->kind = EXPR_BINARY;
}

static DsWalk index_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    OneFacts *f = ctx;
    AstExpr *e = *slot;
    if (e->kind == EXPR_CLOSURE) index_attrs(ctx, &e->as.closure.attrs, scope, true);
    if (e->kind == EXPR_CALL) {
        optional_receiver(ctx, e, scope);
        contains_elements(f, scope, e);
        if (e->as.call.trailer_count) *ONE_PUSH(f->cx->arena, &f->enclosing) = e;
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
            operator_value(e->as.call.args[i].value);
            joined_elements(f, scope, e, i);
            dictionary_keys(f, e, i);
        }
    }
    if (e->kind == EXPR_ARRAY) array_element_context(((OneFacts *)ctx)->cx, e, scope);
    /* A call result cannot be passed inout. */
    if (e->kind == EXPR_ASSIGN && e->as.op_expr.lhs && e->as.op_expr.lhs->kind == EXPR_CALL) operator_value(e);
    return DS_GO;
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    OneFacts *f = ctx;
    if ((*slot)->kind == EXPR_CALL && (*slot)->as.call.trailer_count) f->enclosing.count--;
    if ((*slot)->kind == EXPR_CLOSURE)
        while (f->locals.count && f->locals.items[f->locals.count - 1].closure == *slot) f->locals.count--;
}

static AttrPlace attribute_place(OneFacts *f, const AstAttr *attr) {
    AttrPlace place = {.file = f->cx->file};
    if (f->place_cap > 0) {
        const AttrPlace *found = &f->places[place_slot(f, attr->name.ptr)];
        if (found->key) place = *found;
    }
    return place;
}

DclAttr one_facts_attr(OneFacts *f, const AstAttr *attr, const Dcl **out) {
    const AttrPlace place = attribute_place(f, attr);
    return dcl_attr_at(f->cx, attr, place.scope, place.file, place.in_body, out);
}

/* ---- The callbacks ---- */

/* Local types are known to the trees only: dcl.h enters them when their function is checked. */
static bool agrees(OneFacts *f, const AstAttr *attr, const AstDecl *decl, DclAttr role) {
    const Dcl *d = NULL;
    DclAttr found = one_facts_attr(f, attr, &d);
    if (found == role) return d && d->ast == decl;
    return found == DCL_ATTR_UNKNOWN && !dcl_of_ast(f->cx, decl, 0);
}

/* A type of the module is described by its trees or not at all. */
static bool is_own(const OneFacts *f, const Dcl *d) { return d->file < f->cx->module->file_count; }

static AstType *subst_wrapper_type(DsCtx *c, const AstType *t, const StrView *from_names, uint32_t from_count,
                                     const AstType *to_named, const AstType *self_type) {
    if (!t || !from_names || !to_named || to_named->kind != TYPE_NAMED ||
        to_named->as.named.generic_arg_count != from_count)
        return (AstType *)(uintptr_t)t;
    if (t->kind == TYPE_SELF && self_type) return ds_clone_type(c, self_type);
    if (t->kind == TYPE_NAMED && !t->as.named.base && !t->as.named.generic_arg_count) {
        for (uint32_t i = 0; i < from_count; i++) {
            if (sv_eq(t->as.named.name.name, from_names[i])) {
                const AstType *arg = to_named->as.named.generic_args[i];
                return ds_clone_type(c, arg->kind == TYPE_SELF && self_type ? self_type : arg);
            }
        }
        return ds_clone_type(c, t);
    }
    AstType *copy = ds_clone_type(c, t);
    if (copy->kind == TYPE_NAMED) {
        if (copy->as.named.base) copy->as.named.base = subst_wrapper_type(c, copy->as.named.base, from_names, from_count, to_named, self_type);
        for (uint32_t i = 0; i < copy->as.named.generic_arg_count; i++)
            copy->as.named.generic_args[i] = subst_wrapper_type(c, copy->as.named.generic_args[i], from_names, from_count, to_named, self_type);
    } else if (copy->kind == TYPE_OPTIONAL || copy->kind == TYPE_IUO || copy->kind == TYPE_ARRAY) {
        copy->as.unary.inner = subst_wrapper_type(c, copy->as.unary.inner, from_names, from_count, to_named, self_type);
    }
    return copy;
}

/* A local type has no member table yet. Look for the alias through its written
 * bases, but keep the local type as Self when spelling the projection. */
static bool wrapper_decls(OneFacts *f, const AstAttr *attr, AttrPlace *place, const Dcl **type, const Dcl **alias) {
    const DclFile *file = dcl_file_of(f->cx, place->file);
    const AstDecl *local = place->local_type;
    const Dcl *scope = NULL;
    *alias = NULL;
    for (uint32_t i = 0; local && i < local->as.type_decl.inherit_count; i++) {
        const Dcl *base = dcl_nominal_named(f->cx, local->as.type_decl.inherits[i], place->scope, file);
        if (!base) continue;
        const Dcl *candidate = dcl_attr_alias(f->cx, attr, base, place->file, NULL);
        if (!candidate || candidate->parent->kind == DCL_MODULE) continue;
        if (*alias && candidate != *alias) return false;
        *alias = candidate;
        scope = base;
    }
    if (scope) return dcl_attr_at(f->cx, attr, scope, place->file, true, type) == DCL_ATTR_WRAPPER && *type;
    place->local_type = NULL;
    if (dcl_attr_at(f->cx, attr, place->scope, place->file, place->in_body, type) != DCL_ATTR_WRAPPER || !*type) return false;
    const Dcl *owner = NULL;
    *alias = dcl_attr_alias(f->cx, attr, place->scope, place->file, &owner);
    /* An enclosing type may supply the conformance that introduced the alias. */
    if (*alias && owner) place->scope = owner;
    return true;
}

static const DsWrapper *fact_wrapper(void *ctx, const AstAttr *attr) {
    OneFacts *f = ctx;
    const DsWrapper *w = f->files->wrapper(f->files->ctx, attr);
    if (w) return agrees(f, attr, w->decl, DCL_ATTR_WRAPPER) ? w : NULL;
    AttrPlace place = attribute_place(f, attr);
    const Dcl *d, *alias_d;
    if (!wrapper_decls(f, attr, &place, &d, &alias_d)) return NULL;
    const AstDecl *local = place.local_type;
    if (!alias_d || !alias_d->ast) return is_own(f, d) ? NULL : imported_wrapper(f->cx, attr, d);
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    AstAttr target = *attr;
    target.name = sv_from_cstr(one_printf(f->cx->arena, "@%.*s", (int)d->name.len, d->name.ptr));
    target.has_args = false;
    target.raw_args = sv_empty();
    const DsWrapper *base = is_own(f, d) ? f->files->wrapper(f->files->ctx, &target)
                                         : imported_wrapper(f->cx, &target, d);
    if (!base) return NULL;
    DsWrapper *out = ONE_NEW(f->cx->arena, DsWrapper);
    *out = *base;
    out->type = ds_attr_type(&c, attr);
    if (!out->type) return NULL;
    const AstGenericClause *ag = &alias_d->ast->as.alias_decl.generics;
    const AstType *aliased_to = alias_d->ast->as.alias_decl.aliased_type;
    if (ag->param_count > 0) {
        StrView *names = ONE_NEW_N(f->cx->arena, StrView, ag->param_count);
        for (uint32_t i = 0; i < ag->param_count; i++) {
            if (ag->params[i].is_pack || ag->params[i].is_value) return NULL;
            names[i] = ag->params[i].name.name;
        }
        out->decl = NULL;
        out->generic_param_count = ag->param_count;
        out->param_names = names;
    }
    if (aliased_to && (ag->param_count > 0 || !is_own(f, d))) {
        const StrView *from_names = base->param_names;
        uint32_t from_count = base->generic_param_count;
        if (base->decl) {
            const AstGenericClause *bg = &base->decl->as.type_decl.generics;
            from_count = bg->param_count;
            StrView *bnames = ONE_NEW_N(f->cx->arena, StrView, from_count);
            for (uint32_t i = 0; i < from_count; i++) bnames[i] = bg->params[i].name.name;
            from_names = bnames;
        }
        const Dcl *encl = place.scope && dcl_is_type(place.scope) ? place.scope
                        : place.scope && place.scope->kind == DCL_EXTENSION ? dcl_nominal(f->cx, place.scope)
                        : NULL;
        /* A synthesized reference to a local type belongs to the lexical block
         * of the attribute. The alias can even be in a different file. */
        const StrView self_name = local ? local->as.type_decl.name.name : encl ? encl->name : sv_empty();
        const AstType *self_type = self_name.len ? ds_named_type(&c, self_name, NULL, 0, attr->loc) : NULL;
        if (from_names && out->wrapped_type)
            out->wrapped_type = subst_wrapper_type(&c, out->wrapped_type, from_names, from_count, aliased_to, self_type);
        if (from_names && out->projected_type)
            out->projected_type = subst_wrapper_type(&c, out->projected_type, from_names, from_count, aliased_to, self_type);
    }
    return out;
}

static const DsBuilder *fact_builder(void *ctx, const AstAttr *attr) {
    OneFacts *f = ctx;
    const DsBuilder *b = f->files->builder(f->files->ctx, attr);
    if (b) return agrees(f, attr, b->decl, DCL_ATTR_BUILDER) ? b : NULL;
    const Dcl *d = NULL;
    if (one_facts_attr(f, attr, &d) != DCL_ATTR_BUILDER || !d || is_own(f, d)) return NULL;
    DsCtx c;
    ds_init(&c, f->cx->arena, NULL);
    const char *why;
    return one_builder_facts(f->cx, d, ds_attr_type(&c, attr), &why);
}

static bool matches_wrapped_labels(const DclParam *params, uint32_t count, const AstCallArg *args, uint32_t arg_count) {
    if (!count || !sv_eq_cstr(params[0].label, "wrappedValue")) return false;
    uint32_t pi = 1;
    for (uint32_t ai = 0; ai < arg_count; ai++) {
        while (pi < count && !sv_eq(params[pi].label, args[ai].label)) {
            if (params[pi].def == DCL_DEF_NONE) return false;
            pi++;
        }
        if (pi >= count) return false;
        pi++;
    }
    while (pi < count) {
        if (params[pi].def == DCL_DEF_NONE) return false;
        pi++;
    }
    return true;
}

static bool is_swift_nil_cmp_type(const Ty *t) {
    if (!ty_is(t, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(t);
    return d && sv_eq_cstr(d->name, "_OptionalNilComparisonType") && sv_eq_cstr(dcl_module_of(d)->name, "Swift");
}

static bool matches_ast_wrapped_labels(const AstParam *params, uint32_t count, const AstCallArg *args, uint32_t arg_count) {
    if (!count || !sv_eq_cstr(params[0].label, "wrappedValue")) return false;
    uint32_t pi = 1;
    for (uint32_t ai = 0; ai < arg_count; ai++) {
        while (pi < count) {
            StrView label = sv_eq_cstr(params[pi].label, "_") ? sv_empty() : params[pi].label;
            if (sv_eq(label, args[ai].label)) break;
            if (!params[pi].default_val && !params[pi].is_variadic) return false;
            pi++;
        }
        if (pi >= count) return false;
        pi++;
    }
    while (pi < count) {
        if (!params[pi].default_val && !params[pi].is_variadic) return false;
        pi++;
    }
    return true;
}

static void scan_ast_nil_cmp_inits(OneFacts *f, const Dcl *scope, const AstCallArg *args, uint32_t arg_count,
                                   bool *saw_nil_cmp, bool *saw_other) {
    const DclBody *body = dcl_rec(scope)->body;
    if (scope->image || !scope->ast || (body && body->members_in)) return;
    if (scope->ast->kind != DECL_STRUCT && scope->ast->kind != DECL_CLASS && scope->ast->kind != DECL_ACTOR &&
        scope->ast->kind != DECL_ENUM && scope->ast->kind != DECL_EXTENSION) return;
    AvailTarget target = {.platform = f->cx->options->platform, .min_os = f->cx->options->min_os,
                          .language_mode = f->cx->options->language_mode};
    const uint32_t saved_file = f->cx->file;
    f->cx->file = scope->file;
    for (uint32_t i = 0; i < scope->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = scope->ast->as.type_decl.members[i];
        Avail av = {0};
        if (!m || m->kind != DECL_INIT || m->as.func_decl.failable.len != 0) continue;
        if (avail_of_attributes(&m->attrs, &target, &av) && avail_is_gone(&av, &target)) continue;
        if (!matches_ast_wrapped_labels(m->as.func_decl.params, m->as.func_decl.param_count, args, arg_count)) continue;
        const Ty *p0 = dcl_resolve(f->cx, m->as.func_decl.params[0].type, scope);
        if (!p0 || !ty_known(p0)) continue;
        if (is_swift_nil_cmp_type(p0)) *saw_nil_cmp = true;
        else if (ty_wrapped(f->cx, p0) || ty_is(p0, TY_PARAM)) *saw_other = true;
    }
    f->cx->file = saved_file;
}

static bool fact_nil_cmp_wrapped(void *ctx, const AstAttr *attr, const AstCallArg *args, uint32_t arg_count) {
    OneFacts *f = ctx;
    const Dcl *type = NULL;
    if (one_facts_attr(f, attr, &type) != DCL_ATTR_WRAPPER || !type) return false;
    DclList found;
    if (!dcl_lookup(f->cx, type, sv_from_cstr("init"), &found)) return false;
    bool saw_nil_cmp = false, saw_other = false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        if (d->kind != DCL_INIT || (d->flags & (DCL_F_FAILABLE | DCL_F_UNAVAILABLE))) continue;
        if (!is_own(f, d) && d->access < DCL_PUBLIC) continue;
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(f->cx, d, &params, &count)) return false;
        if (!matches_wrapped_labels(params, count, args, arg_count)) continue;
        if (is_swift_nil_cmp_type(params[0].type)) saw_nil_cmp = true;
        else if (ty_wrapped(f->cx, params[0].type) || ty_is(params[0].type, TY_PARAM)) saw_other = true;
    }
    if (!type->image) {
        scan_ast_nil_cmp_inits(f, type, args, arg_count, &saw_nil_cmp, &saw_other);
        const DclBody *body = dcl_rec(type)->body;
        for (uint32_t i = 0; body && i < body->extensions.count; i++) {
            scan_ast_nil_cmp_inits(f, body->extensions.items[i], args, arg_count, &saw_nil_cmp, &saw_other);
        }
    }
    return saw_nil_cmp && !saw_other;
}

static bool fact_is_builder(void *ctx, const AstAttr *attr) {
    OneFacts *f = ctx;
    const Dcl *d = NULL;
    return one_facts_attr(f, attr, &d) == DCL_ATTR_BUILDER && d;
}

static bool fact_plain_attr(void *ctx, const AstAttr *attr) {
    OneFacts *f = ctx;
    const Dcl *d = NULL;
    DclAttr role = one_facts_attr(f, attr, &d);
    if (role == DCL_ATTR_BUILT_IN || role == DCL_ATTR_GLOBAL_ACTOR) return true;
    return role == DCL_ATTR_UNKNOWN && f->files->plain_attr(f->files->ctx, attr) && !d;
}

static bool fact_global_actor(void *ctx, const AstAttr *attr) {
    const Dcl *d = NULL;
    return one_facts_attr(ctx, attr, &d) == DCL_ATTR_GLOBAL_ACTOR;
}

static AstType *fact_expr_type(void *ctx, const AstExpr *e) {
    const OneFacts *f = ctx;
    return f->files->expr_type(f->files->ctx, e);
}

static const DsBuilder *fact_member_builder(void *ctx, const AstDecl *type_or_ext, const AstDecl *member, bool *known) {
    const OneFacts *f = ctx;
    return f->files->member_builder(f->files->ctx, type_or_ext, member, known);
}

static AstDeclKind fact_type_kind(void *ctx, const AstDecl *type, const AstType *t) {
    OneFacts *f = ctx;
    AstDeclKind kind = f->files->type_kind(f->files->ctx, type, t);
    const Dcl *scope = kind == DECL_ERROR ? dcl_of_ast(f->cx, type, 0) : NULL;
    if (!scope) return kind;
    const Ty *ty = dcl_resolve(f->cx, t, scope);
    if (ty && ty->kind == TY_NOMINAL && ty->as.nominal.decl->kind == DCL_CLASS) return DECL_CLASS;
    if (ty && ty->kind == TY_EXIST && !ty->as.exist.superclass) return DECL_PROTOCOL;
    return DECL_ERROR;
}

static bool fact_leaves_out(void *ctx, const AstDecl *owner, const AstPatternBinding *b) {
    OneFacts *f = ctx;
    const Dcl *scope = owner ? dcl_of_ast(f->cx, owner, 0) : dcl_this_module(f->cx);
    bool left_out = false;
    if (scope && b->type && b->init) (void)dcl_resolve_open(f->cx, b->type, scope, &left_out);
    return left_out;
}

static void fact_type_into_value(void *ctx, const AstDecl *owner, AstPatternBinding *b) {
    OneFacts *f = ctx;
    if (!b->type || b->type->kind == TYPE_IUO || !fact_leaves_out(ctx, owner, b)) return;    /* `as Set!` is no type of a value */
    b->init = as_type(f->cx, b->init, b->type);
    b->type = NULL;
}

/* A type in a body has no Dcl yet, and no extensions. So what its clause names decides, if all of that is from outside. */
static bool local_is_not_codable(OneFacts *f, const AstDecl *type) {
    const Dcl *encodable = dcl_known(f->cx, DCL_K_ENCODABLE), *decodable = dcl_known(f->cx, DCL_K_DECODABLE);
    if (type->kind == DECL_EXTENSION || !encodable || !decodable) return false;
    for (uint32_t i = 0; i < type->as.type_decl.inherit_count; i++) {
        const AstType *t = type->as.type_decl.inherits[i];
        while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (t->kind == TYPE_SUPPRESSED) continue;
        if (!f->files->names_outside(f->files->ctx, type, t)) return false;
        const Ty *ty = dcl_resolve(f->cx, t, dcl_this_module(f->cx));
        if (!ty || ty->kind != TY_EXIST || ty->as.exist.superclass) return false;
        for (uint32_t k = 0; k < ty->as.exist.proto_count; k++) {
            const Dcl *p = ty->as.exist.protos[k];
            bool a = true, b = true;
            if (dcl_refines(f->cx, p, encodable, &a) || dcl_refines(f->cx, p, decodable, &b) || !a || !b) return false;
        }
    }
    return true;
}

static bool fact_is_codable(void *ctx, const AstDecl *type, bool *known) {
    OneFacts *f = ctx;
    if (f->files->is_codable(f->files->ctx, type, known)) return true;
    const Dcl *d = *known ? NULL : dcl_of_ast(f->cx, type, 0);
    if (!*known && !d) *known = local_is_not_codable(f, type);
    const Ty *self = d ? dcl_self_type(f->cx, d) : NULL;
    const GenSig *sig = NULL;
    if (!self || self->kind == TY_UNKNOWN || !dcl_sig(f->cx, d, &sig)) return false;
    static const DclKnown k_coding[] = {DCL_K_ENCODABLE, DCL_K_DECODABLE};
    *known = true;
    for (size_t i = 0; i < 2; i++) {
        const Dcl *proto = dcl_known(f->cx, k_coding[i]);
        const Conf *conf = NULL;
        TyAnswer a = proto ? ty_conforms(f->cx, self, proto, sig, &conf) : TY_CANNOT_TELL;
        if (a == TY_YES) return *known = true;
        if (a == TY_CANNOT_TELL) *known = false;
    }
    return false;
}

/* ---- Macros ---- */

static bool has_label(const AstParam *p, StrView label) {
    return sv_eq_cstr(p->label, "_") ? label.len == 0 : sv_eq(p->label, label);
}

bool one_macro_takes(const AstDecl *macro, const AstExpr *use) {
    const AstParam *params = macro->as.macro_decl.params;
    const uint32_t count = macro->as.macro_decl.param_count, trailers = use->as.pound.trailer_count;
    uint32_t next = 0;
    for (uint32_t i = 0; i < use->as.pound.arg_count; i++) {
        const StrView label = use->as.pound.args[i].label;
        if (label.len == 0 && next > 0 && params[next - 1].is_variadic) continue;
        for (; next < count && !has_label(&params[next], label); next++) {
            if (!params[next].default_val && !params[next].is_variadic) return false;
        }
        if (next++ == count) return false;
    }
    uint32_t given = 0, missing = 0;   /* closures that found the parameter with their label, parameters without a value */
    for (uint32_t k = next; k < count; k++) {
        bool has_value = params[k].default_val || params[k].is_variadic;
        for (uint32_t i = 0; i < trailers; i++) {
            const StrView label = use->as.pound.trailers[i].label;
            if (label.len == 0 || !has_label(&params[k], label)) continue;
            has_value = true;
            given++;
        }
        missing += !has_value;
    }
    uint32_t loose = 0;                /* closures without a label: they fit any parameter */
    for (uint32_t i = 0; i < trailers; i++) loose += use->as.pound.trailers[i].label.len == 0;
    return given + loose == trailers && missing <= loose && count - next >= trailers;
}

bool one_attached_macros(OneCx *cx, const AstAttr *attr, DclList *out) {
    DsCtx c;
    ds_init(&c, cx->arena, NULL);
    AstExpr use = {.kind = EXPR_POUND_EXPR, .loc = attr->loc};
    const AstType *t = ds_attr_type(&c, attr), *base = t ? t->as.named.base : NULL;
    if (!t || (base && (base->kind != TYPE_NAMED || base->as.named.base)) ||
        !ds_parse_attr_args(&c, attr, &use.as.pound.args, &use.as.pound.arg_count)) return false;
    const StrView module = base ? base->as.named.name.name : t->as.named.name.module;
    DclList all;
    if (!dcl_macros(cx, cx->file, module, t->as.named.name.name, false, &all) || !all.count) return false;
    const Dcl **items = ONE_NEW_N(cx->arena, const Dcl *, all.count);
    uint32_t count = 0;
    for (uint32_t i = 0; i < all.count; i++) {
        const Dcl *macro = all.items[i];
        if (!macro->ast) return false;
        if (one_macro_takes(macro->ast, &use)) items[count++] = macro;
    }
    *out = (DclList){items, count};
    return true;
}

/* `macro` is declared `@attached(role, ...)`: may something with that role stand on `on`, a parameter if that is NULL? */
static bool fits_place(StrView role, const AstDecl *on) {
    if (!on) return false;
    const AstDeclKind k = on->kind;
    const bool type = k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL;
    if (sv_eq_cstr(role, "accessor")) return k == DECL_VAR || k == DECL_LET || k == DECL_SUBSCRIPT;
    if (sv_eq_cstr(role, "member") || sv_eq_cstr(role, "memberAttribute")) return type || k == DECL_EXTENSION;
    if (sv_eq_cstr(role, "extension")) return type;
    if (sv_eq_cstr(role, "body") || sv_eq_cstr(role, "preamble")) return k == DECL_FUNC || k == DECL_INIT || k == DECL_DEINIT;
    return true;                        /* `peer` stands on everything but parameters */
}

/* The word behind `@attached(`. */
static StrView attached_role(const AstAttr *a) {
    StrView s = a->raw_args;
    uint32_t from = 0, to;
    while (from < s.len && !isalpha((unsigned char)s.ptr[from])) from++;
    for (to = from; to < s.len && isalpha((unsigned char)s.ptr[to]); to++) {}
    return sv_make(s.ptr + from, to - from);
}

static const char *wrong_place(const Dcl *macro, const AstDecl *on) {
    const AstAttrList roles = macro->ast ? macro->ast->attrs : (AstAttrList){0};
    for (uint32_t i = 0; i < roles.count; i++) {
        if (sv_eq_cstr(roles.items[i].name, "@attached") && !fits_place(attached_role(&roles.items[i]), on))
            return "a macro cannot be attached to this kind of declaration";
    }
    for (uint32_t i = 0; on && i < roles.count && (on->kind == DECL_VAR || on->kind == DECL_LET); i++) {
        if (sv_eq_cstr(roles.items[i].name, "@attached") && sv_eq_cstr(attached_role(&roles.items[i]), "accessor") &&
            on->as.var_decl.binding_count > 1) return "a macro that adds accessors can only be attached to a single variable";
    }
    return NULL;
}

/* Stock asks both before it looks for the plug-in, so also for a macro that expands to nothing. */
const char *one_facts_misused(OneFacts *f, const AstAttr *attr, const Dcl *macro, const AstDecl *on) {
    DclList matches;
    if (!one_attached_macros(f->cx, attr, &matches)) return wrong_place(macro, on);
    const char *why = "no macro of that name takes these arguments";
    for (uint32_t i = 0; i < matches.count; i++) {
        why = wrong_place(matches.items[i], on);
        if (!why) return NULL;
    }
    return why;
}

static void add_impl(OneFacts *f, DsMacroImpls *out, const char *type) {
    for (uint32_t i = 0; i < out->count; i++) {
        if (strcmp(out->types[i], type) == 0) return;
    }
    const char **types = ONE_NEW_N(f->cx->arena, const char *, out->count + 1);
    if (out->count) memcpy(types, out->types, out->count * sizeof(*types));
    types[out->count++] = type;
    out->types = types;
}

/* A condition macro may split a call into the callee and its arguments to report
 * their values. Keep a closure with the call that gives it its effects: forwarding
 * it through a new parameter of a rethrowing function loses that information.
 * Carry the formal Bool context on the whole condition, as for a trailing closure. */
static void condition_context(OneCx *cx, const Dcl *macro, const AstExpr *use) {
    if (!use->as.pound.arg_count || !macro->ast || !macro->ast->as.macro_decl.param_count) return;
    AstCallArg *arg = use->as.pound.args;
    const AstParam *param = macro->ast->as.macro_decl.params;
    AstExpr *call = arg->value;
    if (arg->label.len || !has_label(param, arg->label) || !call || call->kind != EXPR_CALL ||
        call->as.call.trailer_count) return;
    for (uint32_t i = 0; i < call->as.call.arg_count; i++) {
        if (!call->as.call.args[i].value || call->as.call.args[i].value->kind != EXPR_CLOSURE) continue;
        const Ty *t = dcl_resolve(cx, param->type, macro->parent);
        if (t && t->kind == TY_NOMINAL && dcl_is_known(cx, t->as.nominal.decl, DCL_K_BOOL)) {
            AstType *type = one_ast_type(cx, t, macro->parent, call->loc);
            if (type) arg->value = as_type(cx, call, type);
        }
        break;
    }
}

static DsMacroAnswer fact_macro_impl(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    OneFacts *f = ctx;
    DclList found;
    const Dcl *d = NULL;
    *out = (DsMacroImpls){0};
    /* Where a type of the same name is nearer, or there are both, dcl_attr decides. */
    if (use->attr && one_facts_attr(f, use->attr, &d) != DCL_ATTR_MACRO) return DS_MACRO_NONE;
    const bool known = use->attr ? one_attached_macros(f->cx, use->attr, &found)
                                 : dcl_macros(f->cx, f->cx->file, use->module, use->name, true, &found);
    if (!known) {
        out->why = "a macro of that name cannot be read, so which one is meant is not known";
        return DS_MACRO_UNKNOWN;
    }
    if (!use->attr && found.count == 0) return DS_MACRO_NONE;
    const Dcl *single = NULL;
    uint32_t matches = 0;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *macro = found.items[i];
        if (use->pound && macro->ast && !one_macro_takes(macro->ast, use->pound)) continue;
        const char *type = dcl_macro_impl(f->cx, macro);
        if (!type) {
            out->why = "a macro whose implementation is not known: it is defined by something else than '#externalMacro'";
            return DS_MACRO_UNKNOWN;
        }
        add_impl(f, out, type);
        single = macro;
        matches++;
    }
    if (use->pound && matches == 1 && ds_expands_itself(out->types[0])) condition_context(f->cx, single, use->pound);
    if (out->count > 0) return DS_MACRO_KNOWN;
    out->why = "no macro that is known under this name takes these arguments";
    return DS_MACRO_UNKNOWN;
}

const DsFacts *one_facts(const OneFacts *f) { return &f->answers; }

OneFacts *one_facts_new(OneCx *cx) {
    OneFacts *f = ONE_NEW(cx->arena, OneFacts);
    const OneModule *m = cx->module;
    f->cx = cx;
    /* Not here: `storage_type`, which nothing can answer before the members are entered. `closure_builder` and `effects`
     * are for passes that are not used. */
    f->answers = (DsFacts){
        .ctx = f, .builder = fact_builder, .is_builder = fact_is_builder, .wrapper = fact_wrapper,
        .plain_attr = fact_plain_attr, .global_actor = fact_global_actor,
        .member_builder = fact_member_builder, .expr_type = fact_expr_type, .type_kind = fact_type_kind,
        .is_codable = fact_is_codable, .macro_impl = fact_macro_impl, .nil_cmp_wrapped = fact_nil_cmp_wrapped,
        .infers_types = true, .type_into_value = fact_type_into_value, .leaves_out = fact_leaves_out,
    };
    SourceFile **files = ONE_NEW_N(cx->arena, SourceFile *, m->file_count ? m->file_count : 1);
    for (uint32_t i = 0; i < m->file_count; i++) {
        files[i] = m->files[i].source;
        f->file = i;
        f->locals.count = 0;
        ds_walk_file(&(DsVisitor){.ctx = f, .decl = index_decl, .stmt = index_stmt,
                                  .expr = index_expr, .leave_expr = leave_expr}, files[i]);
    }
    f->files = ds_facts_from_files(cx->arena, files, m->file_count);
    return f;
}

/* ---- Refusals ---- */

/* The end of a name from the program that starts at `at`: something in quotes, or an attribute. NULL: none does. */
static const char *name_end(const char *why, const char *at) {
    static const char k_after[] = " ,.;:)";
    bool starts = at == why || at[-1] == ' ' || at[-1] == '(';   /* an apostrophe inside a word is no quote */
    if (starts && *at == '@' && at[1]) return at + strcspn(at, k_after) - 1;
    if (*at != '`' && !(starts && *at == '\'')) return NULL;
    const char *end = strchr(at + 1, *at);
    while (end && end[1] && !strchr(k_after, end[1]) && strchr(end + 1, *at)) end = strchr(end + 1, *at);
    return end;
}

/* Reports carry no names from the program. */
static const char *without_names(Arena *arena, const char *why) {
    char *out = ONE_NEW_N(arena, char, strlen(why) + 1);
    size_t n = 0;
    for (const char *at = why; *at; at++) {
        const char *end = name_end(why, at);
        out[n++] = end ? '_' : *at;
        if (end) at = end;
    }
    return out;
}

bool one_take_refusals(OneCx *cx, const DsCtx *c, OneCap cap) {
    for (uint32_t i = 0; i < c->refusal_count; i++) {
        const DsRefusal *r = &c->refusals[i];
        bool unknown = strstr(r->why, "known") || strstr(r->why, "cannot tell");
        one_refuse(cx, ONE_DESUGAR, unknown ? ONE_WHY_UNKNOWN : ONE_WHY_UNSUPPORTED, cap, r->loc, "%s",
                   without_names(cx->arena, r->why));
    }
    return c->refusal_count == 0;
}
