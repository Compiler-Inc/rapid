/* dcl_params.c: parameters of functions, inits, subscripts, cases and accessors, and `self`. */
#include "dcl_in.h"
#include "dcl_lists.h"
#include "expand.h"

#include <string.h>

bool dcl_param_list(const Dcl *d, const AstParam **params, uint32_t *count) {
    *params = NULL;
    *count = 0;
    if (!d->ast) return false;
    switch (d->kind) {
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT:
            *params = d->ast->as.func_decl.params;
            *count = d->ast->as.func_decl.param_count;
            return true;
        case DCL_CASE:
            *params = d->ast->as.enum_case.elems[d->sub].assoc_params;
            *count = d->ast->as.enum_case.elems[d->sub].assoc_count;
            return true;
        case DCL_MACRO:
            *params = d->ast->as.macro_decl.params;
            *count = d->ast->as.macro_decl.param_count;
            return true;
        default: return false;
    }
}

const AstType *dcl_result_ast(const Dcl *d) {
    return d->ast && (d->kind == DCL_FUNC || d->kind == DCL_SUBSCRIPT) ? d->ast->as.func_decl.ret_type : NULL;
}

/* The parser gives a single name as label and name. In a subscript it is no label, and an operator has none at all. */
StrView dcl_label(const Dcl *d, const AstParam *p) {
    if (sv_eq_cstr(p->label, "_") || dl_is_operator(d)) return sv_empty();
    if (d->kind == DCL_SUBSCRIPT && p->label.ptr == p->name.name.ptr) return sv_empty();
    return p->label;
}

/* ---- Building ---- */

static DclRec *param_decl(OneCx *cx, const Dcl *func, StrView name, uint32_t number, const Ty *type, bool changeable) {
    DclRec *r = dcl_new(cx, DCL_PARAM, name, func);
    r->d.sub = number;
    r->d.loc = func->loc;
    r->d.access = r->formal = DCL_FILEPRIVATE;
    r->d.flags = changeable ? 0 : DCL_F_LET;
    r->settled = true;
    DclFacts *f = dcl_facts_of(cx, &r->d);
    f->type_answer = type;
    f->type.state = DCL_ASK_DONE;
    return r;
}

/* `__owned` gives the value away as `consuming` does, but the parameter stays a constant. */
static bool is_changeable(const AstType *written, TyOwn own) {
    if (own != TY_OWN_CONSUMING) return own == TY_OWN_INOUT;
    for (const AstType *t = written; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
        if (ast_has_specifier(t, "consuming")) return true;
    return false;
}

static DclDefault kind_of_default(const AstExpr *e) {
    static const char *const at_call[] = {"#file", "#fileID", "#filePath", "#line", "#column", "#function", "#dsohandle",
                                          "#isolation"};
    if (e->kind == EXPR_NIL) return DCL_DEF_CLIENT;
    if (e->kind != EXPR_POUND_EXPR) return DCL_DEF_GENERATOR;
    if (e->as.pound.is_default && ast_is_expanded(e)) return DCL_DEF_CALLER;
    for (size_t i = 0; i < sizeof at_call / sizeof at_call[0]; i++) {
        if (sv_eq_cstr(e->as.pound.name, at_call[i])) return DCL_DEF_CALLER;
    }
    return DCL_DEF_NONE;
}

static bool find_builder(OneCx *cx, const Dcl *d, AstAttrList attrs, const Dcl *scope, const Dcl **out) {
    *out = NULL;
    for (uint32_t i = 0; i < attrs.count; i++) {
        const Dcl *found;
        const DclAttr role = dcl_attr_at(cx, &attrs.items[i], scope, scope->file, true, &found);
        if (role == DCL_ATTR_UNKNOWN) return dcl_unknown(cx, d, "an attribute of a parameter is not known");
        if (role == DCL_ATTR_WRAPPER) return dcl_unknown(cx, d, "a parameter with a property wrapper");
        if (role == DCL_ATTR_BUILDER) *out = found;
    }
    return true;
}

static void actor_context(AstAttrList attrs, DclParam *p) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        p->implied_self |= sv_eq_cstr(attrs.items[i].name, "@_implicitSelfCapture");
        if (!sv_eq_cstr(attrs.items[i].name, "@_inheritActorContext")) continue;
        p->inherits_actor = true;
        p->keeps_actor = attrs.items[i].has_args;                            /* `always` is the only argument there is */
    }
}

static const Ty *value_type(OneCx *cx, const DclParam *p) {
    if (!p->variadic) return p->type;
    const Dcl *array = dcl_known(cx, DCL_K_ARRAY);
    return array ? ty_nominal(cx, array, &p->type, 1) : ty_unknown(cx);
}

typedef struct List { DclParam *items; uint32_t count; } List;

static bool written_params(OneCx *cx, const Dcl *d, const AstParam *params, uint32_t count, List *out) {
    const GenSig *sig;
    if (!dcl_sig(cx, d, &sig)) return false;
    DclTypeCx t = {.cx = cx, .scope = d, .asked = d, .in = sig, .opaque_params = true};
    AstGenericClause clause;
    AstWhereClause where;
    (void)dcl_own_generics(d, &clause, &where);
    t.opaque_next = clause.param_count;
    const bool by_image = dcl_from_image(d) && DCL_OPS(d)->params_done;
    for (uint32_t i = 0; i < count; i++) {
        const AstParam *a = &params[i];
        DclParam *p = &out->items[out->count++];
        TyParam type;
        const AstType *written = a->type;
        if (d->kind == DCL_CASE && a->attrs.count) {         /* these belong to the type: such a parameter has none */
            AstType *marked = ONE_NEW(cx->arena, AstType);
            *marked = (AstType){.kind = TYPE_ATTRIBUTED, .loc = a->type->loc};
            marked->as.attributed.attrs = a->attrs;
            marked->as.attributed.inner = a->type;
            written = marked;
        }
        if (!ty_known(dcl_param_type_in(&t, written, &type))) return false;
        if (a->is_variadic || d->kind == DCL_CASE) type.type = dcl_escaping(cx, type.type);
        *p = (DclParam){.label = dcl_label(d, a), .name = a->name.name.len ? a->name.name : a->label,
                        .type = ty_reduce(cx, type.type, sig), .own = type.own, .variadic = a->is_variadic,
                        .autoclosure = type.autoclosure, .isolated = type.isolated, .sending = type.sending,
                        .expr = a->default_val};
        actor_context(a->attrs, p);
        if (a->default_val && !by_image) {
            if (a->default_val->kind == EXPR_POUND_EXPR && a->default_val->as.pound.is_default &&
                !ast_is_expanded(a->default_val) && d->ast) {
                one_expand_defaults(cx, d, (AstDecl *)(uintptr_t)d->ast);
            }
            p->def = kind_of_default(a->default_val);
            /* The values that the import of a header makes up are written at the call. */
            if (p->def == DCL_DEF_GENERATOR && dcl_rec(d)->mod && dcl_rec(d)->mod->over) p->def = DCL_DEF_CLIENT;
            if (p->def == DCL_DEF_NONE) return dcl_unknown(cx, d, "a macro as default argument");
        }
        if (!by_image && !find_builder(cx, d, a->attrs, d, &p->builder)) return false;
        if (d->kind == DCL_CASE) {                       /* the enum keeps it, so a function escapes */
            if (ty_is(p->type, TY_FUNC) && !p->type->as.func.escaping) {
                TyFunc f = p->type->as.func;
                f.escaping = true;
                p->type = ty_func(cx, &f);
            }
            continue;
        }
        const Ty *value = value_type(cx, p);
        if (!ty_known(value)) return dcl_unknown(cx, d, "the array of a variadic parameter is not known");
        DclRec *r = param_decl(cx, d, p->name, i, value, is_changeable(a->type, type.own));
        const AstType *plain = dcl_plain_type(a->type);
        if (plain && plain->kind == TYPE_IUO) r->d.flags |= DCL_F_IUO;
        if (a->name.loc.line) r->d.loc = a->name.loc;
        p->decl = &r->d;
    }
    return !by_image || DCL_OPS(d)->params_done(cx, DCL_OPS_CTX(d), d, out->items, out->count);
}

/* One parameter for each property. A generator without `expr` stands for the initial value of the property. With a result
 * builder it is a closure that makes the value, if the property is not a function itself. */
static bool memberwise_params(OneCx *cx, const Dcl *d, const DclVec *fields, List *out) {
    for (uint32_t i = 0; i < fields->count; i++) {
        const Dcl *field = fields->items[i];
        const Ty *type = dcl_type(cx, field);
        bool by_nil;
        const bool set = dcl_starts_out_set(field, &by_nil);
        if (!ty_known(type)) return dcl_unknown(cx, d, "the type of a property is not known: %s", dcl_why(cx, field));
        if (!dcl_storage_plain(cx, field)) return dcl_unknown(cx, d, "a property with a wrapper or macro");
        DclParam *p = &out->items[out->count++];
        const Dcl *builder;
        if (!find_builder(cx, d, dcl_attrs(field), field->parent, &builder)) return false;
        if (builder && !ty_is(type, TY_FUNC)) {
            const TyFunc makes = {.result = type};
            type = ty_func(cx, &makes);
        }
        const StrView name = dcl_member_label(field);
        *p = (DclParam){.label = name, .name = name, .type = type, .builder = builder,
                        .def = by_nil || dcl_is_lazy_storage(field) ? DCL_DEF_CLIENT : set ? DCL_DEF_GENERATOR : DCL_DEF_NONE,    /* `expr` stays NULL */
                        .decl = &param_decl(cx, d, name, i, type, false)->d};
        if (ty_is(type, TY_FUNC)) p->type = type;
    }
    return true;
}

/* Replace the superclass parameters with the arguments in the inheritance clause. Any
 * parameters introduced by the initializer follow the parameters of the subclass. */
bool dl_inherited_init(OneCx *cx, const Dcl *init, const Dcl *base, const GenSig **sig, const Substs **subs) {
    const GenSig *original, *owner;
    if (subs) *subs = NULL;
    if (!dcl_sig(cx, init->parent, sig) || !dcl_sig(cx, base, &original)) return false;
    if (!original) return true;
    const Ty *super;
    if (!dcl_superclass(cx, init->parent, &super) || !ty_is(super, TY_NOMINAL) ||
        dcl_nominal(cx, base) != ty_decl(super) || !dcl_sig(cx, ty_decl(super), &owner)) return false;
    const uint32_t count = super->as.nominal.arg_count;
    if (count != (owner ? owner->param_count : 0)) return false;
    const Ty *const *types = super->as.nominal.args;
    if (original != owner && !dl_extend_sig(cx, *sig, original, owner, types, count, sig, &types)) return false;
    if (subs) *subs = ty_substs(cx, original, types, *sig);
    return !subs || *subs;
}

static bool inherited_params(OneCx *cx, const Dcl *d, const Dcl *base, List *out) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, base, &params, &count)) return dcl_unknown(cx, d, "the inherited init is not known");
    const GenSig *sig = NULL;
    const Substs *subs = NULL;
    out->items = ONE_NEW_N(dcl_table(cx)->arena, DclParam, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        DclParam *p = &out->items[out->count++];
        *p = params[i];
        if (ty_is_dependent(p->type)) {
            if (!subs && (!dl_inherited_init(cx, d, base, &sig, &subs) || !subs))
                return dcl_unknown(cx, d, "an inherited init of a generic class");
            p->type = ty_subst(cx, p->type, subs, sig);
            if (!ty_known(p->type)) return dcl_unknown(cx, d, "an inherited init of a generic class");
        }
        if (dcl_init_traps(d)) p->def = DCL_DEF_NONE, p->expr = NULL;                              /* nobody can call it */
        p->decl = &param_decl(cx, d, p->name, i, value_type(cx, p), false)->d;
    }
    return true;
}

/* An init that a class takes over has no functions for its defaults: a call runs those of the init that was written. */
const Dcl *dcl_default_owner(OneCx *cx, const Dcl *func) {
    while (!func->ast && !dcl_from_image(func) && dcl_facts_of(cx, func)->base_init) func = dcl_facts_of(cx, func)->base_init;
    return func;
}

const Substs *dl_default_substs(OneCx *cx, const Dcl *init, const Dcl *owner, const Substs *use, const GenSig *in) {
    while (init != owner) {
        const Dcl *base = dcl_facts_of(cx, init)->base_init;
        const GenSig *sig;
        const Substs *step;
        if (!base || !dl_inherited_init(cx, init, base, &sig, &step)) return NULL;
        if (sig && (!use || use->sig != sig)) return NULL;
        if (step && !(step = ty_substs_compose(cx, step, use, in))) return NULL;
        use = step;
        init = base;
    }
    return use;
}

bool dcl_inherits_init(OneCx *cx, const Dcl *own, const Dcl *init) {
    for (const Dcl *d = own; d && d->kind == DCL_INIT && !d->ast && !dcl_from_image(d) && !dcl_foreign(cx, d);) {
        d = dcl_facts_of(cx, d)->base_init;
        if (d == init) return true;
    }
    return false;
}

/* The new or old value first, then the indexes of a subscript. */
static bool accessor_params(OneCx *cx, const Dcl *d, List *out) {
    const Dcl *storage = d->parent;
    const DclParam *indexes = NULL;
    uint32_t count = 0;
    const Ty *value = dcl_type(cx, storage);
    if (storage->kind == DCL_SUBSCRIPT) {
        if (!dcl_params(cx, storage, &indexes, &count) || !ty_is(value, TY_FUNC)) return dcl_unknown(cx, d, "%s", dcl_why(cx, storage));
        value = value->as.func.result;
    }
    out->items = ONE_NEW_N(dcl_table(cx)->arena, DclParam, count + 2);
    const char *usual = dcl_usual_value(d->acc);
    const StrView written = d->acc_ast ? d->acc_ast->param_name.name : sv_empty();
    const bool simple = d->acc == DCL_DID_SET && d->acc_ast && !written.len &&
                        !dcl_body_mentions(cx, d->acc_ast->body, d->acc_ast->body_count, usual);
    if (usual && !simple) {
        if (!ty_known(value)) return dcl_unknown(cx, d, "the type of the value is not known");
        const StrView name = written.len ? written : sv_from_cstr(usual);
        DclRec *r = param_decl(cx, d, name, 0, value, false);
        r->d.flags |= storage->flags & DCL_F_IUO;
        out->items[out->count++] = (DclParam){.name = name, .type = value, .decl = &r->d};
    }
    for (uint32_t i = 0; i < count; i++) {
        DclParam *p = &out->items[out->count];
        *p = indexes[i];
        p->decl = &param_decl(cx, d, p->name, out->count++, value_type(cx, p), false)->d;
    }
    return true;
}

static bool make_params(OneCx *cx, const Dcl *d, List *out) {
    const DclFacts *f = dcl_facts_of(cx, d);
    const AstParam *params;
    uint32_t count;
    if (d->kind == DCL_ACCESSOR) return accessor_params(cx, d, out);
    if (dcl_param_list(d, &params, &count)) {
        out->items = ONE_NEW_N(dcl_table(cx)->arena, DclParam, count + 1);
        return written_params(cx, d, params, count, out);
    }
    if (f->base_init) return inherited_params(cx, d, f->base_init, out);
    if (f->memberwise) {
        out->items = ONE_NEW_N(dcl_table(cx)->arena, DclParam, f->fields.count + 1);
        return memberwise_params(cx, d, &f->fields, out);
    }
    if (d->kind == DCL_INIT || d->kind == DCL_DEINIT) return true;
    return dcl_unknown(cx, d, "a declaration without parameters");
}

bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    *out = NULL;
    *count = 0;
    dcl_settle(cx);
    const bool has_tree = d->ast || (d->kind == DCL_ACCESSOR && d->parent->ast);
    if (dcl_from_image(d) && (DCL_OPS(d)->params || (!has_tree && !dcl_facts_of(cx, d)->given))) {
        const DclImageOps *ops = DCL_OPS(d);
        return ops->params && ops->params(cx, DCL_OPS_CTX(d), d, out, count);
    }
    DclFacts *f = dcl_facts_of(cx, d);
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->params);
    if (asked == DCL_ASK_BUSY) return dcl_unknown(cx, d, "parameters that depend on themselves");
    if (asked == DCL_ASK_NEW) {
        List list = {0};
        f->params_known = make_params(cx, d, &list);
        f->param_items = list.items;
        f->param_count = list.count;
        dcl_told(dcl_table(cx), &f->params, f->params_known);
    }
    if (!f->params_known) return false;
    *out = f->param_items;
    *count = f->param_count;
    return true;
}

/* ---- self ---- */

static bool mentions_self(const AstType *x) {
    x = dcl_plain_type(x);
    if (!x) return false;
    switch (x->kind) {
        case TYPE_SELF: return true;
        case TYPE_NAMED: return !x->as.named.base && sv_eq_cstr(x->as.named.name.name, "Self");
        case TYPE_OPTIONAL: case TYPE_IUO: return mentions_self(x->as.unary.inner);
        default: return false;
    }
}

/* In a class `self` has the dynamic type where the result does, and in a convenience init. */
static bool self_is_dynamic(OneCx *cx, const Dcl *func, const Dcl *cls) {
    if (cls->kind != DCL_CLASS) return false;
    if (func->kind == DCL_INIT) return (func->flags & DCL_F_CONVENIENCE) && !(cls->flags & DCL_F_FINAL);
    if (func->kind == DCL_ACCESSOR && func->parent->kind == DCL_VAR && func->parent->ast) {
        uint32_t binding = 0;
        (void)dcl_name_at(func->parent->ast, func->parent->sub, &binding, NULL);
        return mentions_self(func->parent->ast->as.var_decl.bindings[binding].type);
    }
    const Dcl *member = func->kind == DCL_ACCESSOR ? func->parent : func;
    uint32_t depth, index;
    bool is_pack;
    return mentions_self(dcl_result_ast(member)) &&
           !dcl_generic_index(cx, member, sv_from_cstr("Self"), &depth, &index, &is_pack);        /* a parameter of this name */
}

const Dcl *dcl_self_param(OneCx *cx, const Dcl *func) {
    if (func->kind != DCL_FUNC && func->kind != DCL_INIT && func->kind != DCL_DEINIT && func->kind != DCL_ACCESSOR) return NULL;
    const Dcl *type = dcl_nominal(cx, func), *member = func->kind == DCL_ACCESSOR ? func->parent : func;
    if (!type || !member->parent) return NULL;
    DclFacts *f = dcl_facts_of(cx, func);
    if (f->self_param) return f->self_param;
    const Ty *self = dcl_self_type(cx, member->parent);
    const GenSig *sig;
    if (!ty_known(self) || !dcl_sig(cx, func, &sig)) return NULL;
    self = ty_reduce(cx, self, sig);                       /* the member can say more: `init() where Value == Int` */
    const bool reference = dcl_is_reference(type), is_static = (member->flags & DCL_F_STATIC) != 0;
    if (self_is_dynamic(cx, func, type)) self = ty_dynamic_self(cx, self);
    if (is_static) self = ty_metatype(cx, self);
    const bool changeable = !is_static && !reference && (func->kind == DCL_INIT || (func->flags & (DCL_F_MUTATING | DCL_F_CONSUMING)));
    f->self_param = &param_decl(cx, func, sv_from_cstr("self"), UINT32_MAX, self, changeable)->d;
    return f->self_param;
}
