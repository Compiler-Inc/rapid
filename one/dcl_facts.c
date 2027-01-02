/* dcl_facts.c: generic signatures, what protocols demand, and the types of declarations. */
#include "dcl_in.h"
#include "dcl_lists.h"
#include "sdk_image.h"

#include "tq.h"

#include <string.h>

/* ---- What a declaration itself adds ---- */

bool dcl_own_generics(const Dcl *d, AstGenericClause *clause, AstWhereClause *where) {
    *clause = (AstGenericClause){0};
    *where = (AstWhereClause){0};
    const AstDecl *a = d->ast;
    if (!a) return false;
    switch (d->kind) {
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR:
            *clause = a->as.type_decl.generics;
            *where = a->as.type_decl.where_clause;
            break;
        case DCL_EXTENSION:
            *where = a->as.type_decl.where_clause;
            break;
        case DCL_TYPEALIAS:
            *clause = a->as.alias_decl.generics;
            *where = a->as.alias_decl.where_clause;
            break;
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT:
            *clause = a->as.func_decl.generics;
            *where = a->as.func_decl.where_clause;
            break;
        case DCL_MACRO:
            *clause = a->as.macro_decl.generics;
            *where = a->as.macro_decl.where_clause;
            break;
        default: return false;
    }
    return clause->param_count || where->req_count;
}

typedef ONE_VEC(const AstType *) AstTypeVec;

/* The `some` in a type, from left to right and from the outside in: the order in which they get their numbers. */
static void collect_some(Arena *arena, const AstType *x, AstTypeVec *out) {
    if (!x) return;
    switch (x->kind) {
        case TYPE_OPAQUE:
            *ONE_PUSH(arena, out) = x;
            collect_some(arena, x->as.unary.inner, out);
            break;
        case TYPE_NAMED:
            collect_some(arena, x->as.named.base, out);
            for (uint32_t i = 0; i < x->as.named.generic_arg_count; i++) collect_some(arena, x->as.named.generic_args[i], out);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            collect_some(arena, x->as.unary.inner, out);
            break;
        case TYPE_DICT:
            collect_some(arena, x->as.dict.key, out);
            collect_some(arena, x->as.dict.value, out);
            break;
        case TYPE_INLINE_ARRAY: collect_some(arena, x->as.inline_array.elem_type, out); break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < x->as.tuple.elem_count; i++) collect_some(arena, x->as.tuple.elems[i].type, out);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < x->as.func.param_count; i++) collect_some(arena, x->as.func.params[i], out);
            collect_some(arena, x->as.func.throws_type, out);
            collect_some(arena, x->as.func.ret_type, out);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < x->as.comp.type_count; i++) collect_some(arena, x->as.comp.types[i], out);
            break;
        case TYPE_ATTRIBUTED: collect_some(arena, x->as.attributed.inner, out); break;
        case TYPE_METATYPE: collect_some(arena, x->as.metatype.base, out); break;
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: break;
    }
}

uint32_t dcl_count_some(OneCx *cx, const AstType *x) {
    AstTypeVec found = {0};
    collect_some(cx->scratch, x, &found);
    return found.count;
}

/* `some P` in the parameters of a function or subscript: unnamed generic parameters behind the named ones. */
static void some_params(OneCx *cx, const Dcl *d, AstTypeVec *out) {
    const AstParam *params;
    uint32_t count;
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT) return;
    if (!dcl_param_list(d, &params, &count)) return;
    for (uint32_t i = 0; i < count; i++) collect_some(cx->scratch, params[i].type, out);
}

static bool has_own_depth(OneCx *cx, const Dcl *d) {
    AstGenericClause clause;
    AstWhereClause where;
    AstTypeVec some = {0};
    if (dcl_own_generics(d, &clause, &where) && clause.param_count) return true;
    some_params(cx, d, &some);
    return some.count > 0;
}

/* Whose parameters surround those of `d`. */
static const Dcl *outer_of(const Dcl *d) {
    if (d->kind == DCL_EXTENSION) return dcl_rec(d)->body ? dcl_rec(d)->body->nominal : NULL;
    return d->parent;
}

static uint32_t depth_before(OneCx *cx, const Dcl *d) {
    uint32_t depth = 0;
    for (const Dcl *p = outer_of(d); p; p = outer_of(p)) {
        if (p->kind == DCL_PROTOCOL) return depth + 1;
        if (dcl_from_image(p)) {
            const GenSig *sig;
            return depth + (dcl_sig(cx, p, &sig) && sig ? sig->depth_count : 0);
        }
        depth += has_own_depth(cx, p);
    }
    return depth;
}

/* A parameter of an image declaration, by the name that the image keeps. */
static bool image_generic(OneCx *cx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index, bool *is_pack) {
    const DclImageOps *ops = DCL_OPS(d);
    const GenSig *sig, *outer = NULL;
    if (ops->generic_index) return ops->generic_index(cx, DCL_OPS_CTX(d), d, name, depth, index, is_pack);
    if (d->kind == DCL_MODULE || !ops->generic_name || !dcl_sig(cx, d, &sig) || !sig) return false;
    if (d->parent && !dcl_sig(cx, d->parent, &outer)) return false;
    if (outer && outer->depth_count >= sig->depth_count) return false;
    uint32_t first = 0;
    *depth = sig->depth_count - 1;
    for (uint32_t i = 0; i < *depth; i++) first += sig->depth_counts[i];
    for (uint32_t i = first; i < sig->param_count; i++) {
        if (!sv_eq(ops->generic_name(cx, DCL_OPS_CTX(d), d, *depth, i - first), name)) continue;
        *index = i - first;
        *is_pack = sig->params[i].is_pack;
        return true;
    }
    return false;
}

bool dcl_generic_index(OneCx *cx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index, bool *is_pack) {
    if (dcl_from_image(d)) return image_generic(cx, d, name, depth, index, is_pack);
    AstGenericClause clause;
    AstWhereClause where;
    if (!dcl_own_generics(d, &clause, &where)) return false;
    for (uint32_t i = 0; i < clause.param_count; i++) {
        if (!sv_eq(clause.params[i].name.name, name)) continue;
        *depth = depth_before(cx, d);
        *index = i;
        *is_pack = clause.params[i].is_pack;
        return true;
    }
    return false;
}

StrView dcl_generic_name(OneCx *cx, const Dcl *d, uint32_t depth, uint32_t index) {
    dcl_settle(cx);
    for (; d; d = outer_of(d)) {
        if (dcl_from_image(d)) {
            const DclImageOps *ops = DCL_OPS(d);
            const StrView name = ops->generic_name ? ops->generic_name(cx, DCL_OPS_CTX(d), d, depth, index) : sv_empty();
            if (name.len) return name;
            continue;                                               /* it may belong to a type around this one */
        }
        if (d->kind == DCL_PROTOCOL) return depth == 0 && index == 0 ? sv_from_cstr("Self") : sv_empty();
        AstGenericClause clause;
        AstWhereClause where;
        if (!dcl_own_generics(d, &clause, &where) || depth_before(cx, d) != depth) continue;
        if (index < clause.param_count) return clause.params[index].name.name;
    }
    return sv_empty();
}

/* ---- Putting arguments in, without asking for conformances ---- */

uint32_t dcl_sig_param(const GenSig *sig, uint32_t depth, uint32_t index) {
    if (!sig || depth >= sig->depth_count || index >= sig->depth_counts[depth]) return UINT32_MAX;
    for (uint32_t i = 0; i < depth; i++) index += sig->depth_counts[i];
    return index;
}

/* `project`: `T.Element` with [X] for T becomes X, by the conformance that is stated, whatever that one asks for. */
typedef struct Put { OneCx *cx; const GenSig *sig; const Ty *const *args; bool project; } Put;

static const Ty *put(const Put *p, const Ty *t);
static const Ty *superclass_of(OneCx *cx, const Ty *type, bool *known);
static const Ty *stated_member(OneCx *cx, const Ty *type, const Dcl *assoc);

/* `type` or the superclass of it that states the conformance to `proto`; NULL: none is known. *known false: not to be told. */
static const Ty *stating(OneCx *cx, const Ty *type, const Dcl *proto, const DclConf **conf, bool *known) {
    *known = true;
    while (type) {
        if (type->kind == TY_SELF) type = type->as.inner;
        const Dcl *d = type->kind == TY_NOMINAL ? type->as.nominal.decl : NULL;
        if (!d) return NULL;
        if (!dcl_find_conformance(cx, d, proto, conf)) {
            *known = false;
            return NULL;
        }
        if (*conf) return type;
        if (d->kind != DCL_CLASS) return NULL;
        type = superclass_of(cx, type, known);
    }
    return NULL;
}

/* The associated type of a type whose arguments may depend on parameters: what the conformance says, not whether it holds. */
static const Ty *stated_member(OneCx *cx, const Ty *type, const Dcl *assoc) {
    const DclConf *conf = NULL;
    bool known;
    DclWitness w = {0};
    type = stating(cx, type, assoc->parent, &conf, &known);
    if (!type || !dcl_witness(cx, conf, assoc, &w) || !w.decl) return NULL;
    const Ty *member = dcl_type(cx, w.decl);
    if (!ty_known(member) || !conf->sig) return ty_known(member) ? member : NULL;
    member = ty_subst(cx, member, w.subs, conf->sig);
    return ty_known(member) ? put(&(Put){cx, conf->sig, type->as.nominal.args, true}, member) : NULL;
}

/* The superclass with the arguments of `type` in it; NULL: there is none, or *known is false. */
static const Ty *superclass_of(OneCx *cx, const Ty *type, bool *known) {
    const Ty *super;
    const GenSig *sig;
    *known = dcl_superclass(cx, type->as.nominal.decl, &super);
    if (!*known || !super || !ty_is_dependent(super)) return *known ? super : NULL;
    *known = dcl_sig(cx, type->as.nominal.decl, &sig) && (super = put(&(Put){cx, sig, type->as.nominal.args, true}, super));
    return *known ? super : NULL;
}

static const Ty **put_list(const Put *p, const Ty *const *list, uint32_t count) {
    const Ty **out = ONE_NEW_N(p->cx->scratch, const Ty *, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = put(p, list[i]);
        if (!out[i]) return NULL;
    }
    return out;
}

static const Ty *put_func(const Put *p, const TyFunc *old) {
    TyFunc f = *old;
    TyParam *params = ONE_NEW_N(p->cx->scratch, TyParam, f.param_count + 1);
    for (uint32_t i = 0; i < f.param_count; i++) {
        params[i] = old->params[i];
        params[i].type = put(p, params[i].type);
        if (!params[i].type) return NULL;
    }
    f.params = params;
    f.result = put(p, f.result);
    if (f.thrown) f.thrown = put(p, f.thrown);
    if (!f.result || (old->thrown && !f.thrown)) return NULL;
    return ty_func(p->cx, &f);
}

/* The parameter $0_0 on the left side of a requirement of an existential is the existential's own. */
static const Ty *put_exist(const Put *p, const Ty *t) {
    if (t->as.exist.inverses) return t;
    const Ty *superclass = t->as.exist.superclass ? put(p, t->as.exist.superclass) : NULL;
    if (t->as.exist.superclass && !superclass) return NULL;
    GenReq *reqs = ONE_NEW_N(p->cx->scratch, GenReq, t->as.exist.req_count + 1);
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        reqs[i] = t->as.exist.reqs[i];
        reqs[i].type = put(p, reqs[i].type);
        if (!reqs[i].type) return NULL;
    }
    return ty_exist(p->cx, t->as.exist.protos, t->as.exist.proto_count, superclass, t->as.exist.any_object, reqs,
                    t->as.exist.req_count);
}

static const Ty *put(const Put *p, const Ty *t) {
    if (!ty_is_dependent(t)) return t;
    OneCx *cx = p->cx;
    switch (t->kind) {
        case TY_PARAM: {
            const uint32_t n = dcl_sig_param(p->sig, t->as.param.depth, t->as.param.index);
            return n == UINT32_MAX || p->args[n]->kind == TY_PACK ? NULL : p->args[n];
        }
        case TY_ASSOC: {
            const Ty *base = put(p, t->as.assoc.base);
            if (!base) return NULL;
            if (base->kind == TY_PARAM || base->kind == TY_ASSOC) return ty_assoc(cx, base, t->as.assoc.assoc, NULL);
            return p->project ? stated_member(cx, base, t->as.assoc.assoc) : NULL;
        }
        case TY_NOMINAL: {
            const Ty **args = put_list(p, t->as.nominal.args, t->as.nominal.arg_count);
            return args ? ty_nominal(cx, t->as.nominal.decl, args, t->as.nominal.arg_count) : NULL;
        }
        case TY_TUPLE: {
            TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, t->as.tuple.count + 1);
            for (uint32_t i = 0; i < t->as.tuple.count; i++) {
                elems[i] = t->as.tuple.elems[i];
                elems[i].type = put(p, elems[i].type);
                if (!elems[i].type) return NULL;
            }
            return ty_tuple(cx, elems, t->as.tuple.count);
        }
        case TY_FUNC: return put_func(p, &t->as.func);
        case TY_EXIST: return put_exist(p, t);
        case TY_METATYPE: case TY_EXIST_META: {                  /* `T.Type` stays the type of T itself for T = any P */
            const Ty *inner = put(p, t->as.inner);
            return !inner ? NULL : t->kind == TY_METATYPE ? ty_metatype_exact(cx, inner) : ty_metatype(cx, inner);
        }
        case TY_SELF: {
            const Ty *inner = put(p, t->as.inner);
            return inner ? ty_dynamic_self(cx, inner) : NULL;
        }
        case TY_PACK_EXPANSION: {
            const Ty *inner = put(p, t->as.inner);
            return inner ? ty_pack_expansion(cx, inner) : NULL;
        }
        case TY_PACK: {
            const Ty **elems = put_list(p, t->as.pack.elems, t->as.pack.count);
            return elems ? ty_pack(cx, elems, t->as.pack.count) : NULL;
        }
        default: return NULL;
    }
}

const Ty *dcl_put_args(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *args) {
    return put(&(Put){cx, sig, args, false}, t);
}

const Ty *dcl_put_stated(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *args) {
    return put(&(Put){cx, sig, args, true}, t);
}

/* ---- Working out a signature ---- */

typedef struct Clause {                 /* one requirement as written; done when it is in the list */
    const Ty *subject;
    const AstGenericReq *req;
    const AstType *constraint;
    uint32_t opaque_next;
    bool done;
} Clause;
typedef ONE_VEC(Clause) ClauseVec;

static void add_req(OneCx *cx, DclSigBuild *b, GenReq q) {
    *ONE_PUSH(cx->scratch, &b->reqs) = q;
}

static bool is_dependent_subject(const Ty *t) {
    return t->kind == TY_PARAM || t->kind == TY_ASSOC;
}

static bool same_type(DclTypeCx *t, const Ty *a, const Ty *b) {
    if (a == b) return true;
    if (!is_dependent_subject(a)) {
        const Ty *swap = a;
        a = b;
        b = swap;
    }
    if (!is_dependent_subject(a)) return false;                  /* parts of concrete types: ty_sig would have to match */
    add_req(t->cx, t->build, (GenReq){.kind = GEN_SAME_TYPE, .subject = a, .type = b});
    return true;
}

/* `repeat each T: P` says of the parameter what `each T: P` does. */
static const AstType *of_each(const AstType *x) {
    return x && x->kind == TYPE_PACK_EXPANSION ? x->as.unary.inner : x;
}

/* One side of `T == U` or `n == 4`. */
static const Ty *resolve_side(DclTypeCx *t, const AstType *x) {
    bool known;
    const Ty *number = dcl_number_in(t, x, &known);
    return number || !known ? number : dcl_type_in(t, x);
}

/* A protocol says nothing that it did not write; everything else asks for what the types in its clauses need. */
static bool infers(const DclTypeCx *t) {
    return t->build && t->build->owner->kind != DCL_PROTOCOL;
}

static bool infer(DclTypeCx *t, const Ty *type);

/* What the types in the requirements from number `first` on need of the parameters in them. */
static bool infer_from_reqs(DclTypeCx *t, uint32_t first) {
    const uint32_t end = t->build->reqs.count;
    for (uint32_t i = first; i < end; i++) {
        const Ty *type = t->build->reqs.items[i].type;
        if (type && !infer(t, type)) return false;
    }
    return true;
}

static bool equate(DclTypeCx *t, const Ty *a, const Ty *b);
static bool infer_condition(DclTypeCx *t, const Ty *subject, const Dcl *proto);

/* `Items: Hashable`, where Items is another name for [T]: what makes [T] hashable is asked of T. */
static bool constrain_made(DclTypeCx *t, const Ty *subject, const AstType *constraint) {
    const Ty *type = ty_is_dependent(subject) && infers(t) ? dcl_type_in(t, constraint) : NULL;
    if (!ty_known(type) || type->kind != TY_EXIST || type->as.exist.req_count || type->as.exist.superclass || type->as.exist.any_object)
        return false;
    for (uint32_t i = 0; i < type->as.exist.proto_count; i++)
        if (!infer_condition(t, subject, type->as.exist.protos[i])) return false;
    return true;
}

static bool resolve_clause(DclTypeCx *t, const Clause *c) {
    t->opaque_next = c->opaque_next;
    const uint32_t first = t->build->reqs.count;
    const Ty *subject = c->subject;
    const AstType *constraint = c->constraint;
    if (c->req) {
        subject = resolve_side(t, of_each(c->req->lhs));
        if (!ty_known(subject)) return false;
        if (ty_is(subject, TY_SELF)) subject = subject->as.inner;
        constraint = c->req->rhs;
        if (c->req->kind == REQ_SAME_TYPE) {
            const Ty *type = resolve_side(t, of_each(constraint));
            return ty_known(type) && equate(t, subject, type) && (!infers(t) || infer_from_reqs(t, first));
        }
    }
    if (!is_dependent_subject(subject)) return constrain_made(t, subject, constraint);
    return dcl_constrain(t, subject, constraint) && (!infers(t) || infer_from_reqs(t, first));
}

/* `T.Element: P` can stand before the clause that says what T is, so this goes on as long as it finds something. */
static bool resolve_clauses(DclTypeCx *t, ClauseVec *clauses) {
    uint32_t left = 0;
    for (uint32_t i = 0; i < clauses->count; i++) left += !clauses->items[i].done;
    for (bool found = true; found && left;) {
        found = false;
        for (uint32_t i = 0; i < clauses->count; i++) {
            Clause *c = &clauses->items[i];
            const uint32_t mark = t->build->reqs.count;
            if (c->done) continue;
            if (!resolve_clause(t, c)) {
                t->build->reqs.count = mark;
                continue;
            }
            c->done = found = true;
            left--;
        }
    }
    return left == 0;
}

/* ---- Requirements that follow from the types in the interface: `func f<K>(_: Set<K>)` makes K hashable ---- */

static bool infer_all(DclTypeCx *t, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!infer(t, types[i])) return false;
    }
    return true;
}

typedef ONE_VEC(const Ty *) TyVec;

static void packs_in(OneCx *cx, const Ty *t, TyVec *out) {
    if (!(t->flags & TY_HAS_PACK)) return;
    switch (t->kind) {
        case TY_PARAM: if (t->as.param.is_pack) *ONE_PUSH(cx->scratch, out) = t; break;
        case TY_ASSOC: packs_in(cx, t->as.assoc.base, out); break;
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) packs_in(cx, t->as.nominal.args[i], out);
            break;
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; i++) packs_in(cx, t->as.tuple.elems[i].type, out);
            break;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) packs_in(cx, t->as.func.params[i].type, out);
            packs_in(cx, t->as.func.result, out);
            break;
        case TY_METATYPE: case TY_EXIST_META: case TY_SELF: packs_in(cx, t->as.inner, out); break;
        default: break;                                          /* an expansion inside has a shape of its own */
    }
}

static void same_shapes(DclTypeCx *t, const TyVec *packs) {
    for (uint32_t i = 1; i < packs->count; i++) {
        if (packs->items[i] == packs->items[0]) continue;
        add_req(t->cx, t->build, (GenReq){.kind = GEN_SAME_SHAPE, .subject = packs->items[0], .type = packs->items[i]});
    }
}

static bool infer_expansion(DclTypeCx *t, const Ty *pattern) {
    TyVec packs = {0};
    packs_in(t->cx, pattern, &packs);
    same_shapes(t, &packs);
    return infer(t, pattern);
}

static bool take_over(DclTypeCx *t, const GenSig *sig, const Ty *const *args);

/* A concrete type that depends on parameters must conform: what its conformance asks for is asked of them. */
static bool infer_condition(DclTypeCx *t, const Ty *subject, const Dcl *proto) {
    if (!ty_is_dependent(subject)) return true;                  /* of a known type: the checker sees to it */
    if (subject->kind == TY_TUPLE && dcl_is_known(t->cx, proto, DCL_K_SENDABLE)) {
        for (uint32_t i = 0; i < subject->as.tuple.count; i++) {
            const Ty *el = subject->as.tuple.elems[i].type;
            if (is_dependent_subject(el)) add_req(t->cx, t->build, (GenReq){.kind = GEN_CONFORMS, .subject = el, .proto = proto});
            else if (!infer_condition(t, el, proto)) return false;
        }
        return true;
    }
    const DclConf *conf = NULL;
    bool known;
    const Ty *type = stating(t->cx, subject, proto, &conf, &known);
    if (!type) return false;
    return !conf->conditional || !conf->sig || take_over(t, conf->sig, type->as.nominal.args);
}

static bool equate_all(DclTypeCx *t, const Ty *const *a, const Ty *const *b, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!equate(t, a[i], b[i])) return false;
    }
    return true;
}

/* Two types that follow from what is written are equal, so their parts are. */
static bool equate(DclTypeCx *t, const Ty *a, const Ty *b) {
    if (a == b || is_dependent_subject(a) || is_dependent_subject(b)) return same_type(t, a, b);
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TY_NOMINAL:
            return a->as.nominal.decl == b->as.nominal.decl && a->as.nominal.arg_count == b->as.nominal.arg_count &&
                   equate_all(t, a->as.nominal.args, b->as.nominal.args, a->as.nominal.arg_count);
        case TY_TUPLE:
            if (a->as.tuple.count != b->as.tuple.count) return false;
            for (uint32_t i = 0; i < a->as.tuple.count; i++) {
                const TyElem *x = &a->as.tuple.elems[i], *y = &b->as.tuple.elems[i];
                if (!sv_eq(x->label, y->label) || !equate(t, x->type, y->type)) return false;
            }
            return true;
        case TY_METATYPE: return equate(t, a->as.inner, b->as.inner);
        default: return false;
    }
}

/* `q` of `sig` with `args` for its parameters. */
static bool take_req(DclTypeCx *t, const GenSig *sig, const Ty *const *args, const GenReq *q) {
    GenReq copy = *q;
    copy.subject = dcl_put_stated(t->cx, q->subject, sig, args);
    if (!copy.subject) return false;
    if (q->type) copy.type = dcl_put_stated(t->cx, q->type, sig, args);
    if (q->type && !copy.type) return false;
    if (is_dependent_subject(copy.subject)) {
        add_req(t->cx, t->build, copy);
        return true;
    }
    switch (q->kind) {
        case GEN_CONFORMS: return infer_condition(t, copy.subject, q->proto);
        case GEN_SAME_TYPE: return equate(t, copy.subject, copy.type);
        case GEN_SUPERCLASS: {
            const Ty *up = copy.subject;
            bool known = true;
            while (up && ty_decl(up) != ty_decl(copy.type)) {
                if (up->kind == TY_SELF) up = up->as.inner;
                up = up->kind == TY_NOMINAL && up->as.nominal.decl->kind == DCL_CLASS ? superclass_of(t->cx, up, &known) : NULL;
            }
            return up && equate(t, up, copy.type);
        }
        case GEN_ANY_OBJECT: case GEN_INVERSE: case GEN_SAME_SHAPE: break;
    }
    return true;
}

/* The number of the pack in `sig` that a requirement is about, UINT32_MAX for none. */
static uint32_t pack_of(const GenSig *sig, const Ty *subject) {
    while (subject->kind == TY_ASSOC) subject = subject->as.assoc.base;
    if (subject->kind != TY_PARAM || !subject->as.param.is_pack) return UINT32_MAX;
    return dcl_sig_param(sig, subject->as.param.depth, subject->as.param.index);
}

/* `each T: P` is asked of every type in the pack, and of the pattern behind a `repeat`. */
static bool take_of_pack(DclTypeCx *t, const GenSig *sig, const Ty *const *args, const GenReq *q, uint32_t number) {
    const Ty *pack = args[number];
    if (pack->kind != TY_PACK) return take_req(t, sig, args, q);
    const Ty **one = ONE_NEW_N(t->cx->scratch, const Ty *, sig->param_count);
    memcpy(one, args, sizeof *one * sig->param_count);
    for (uint32_t i = 0; i < pack->as.pack.count; i++) {
        const Ty *elem = pack->as.pack.elems[i];
        one[number] = elem->kind == TY_PACK_EXPANSION ? elem->as.inner : elem;
        if (!take_req(t, sig, one, q)) return false;
    }
    return true;
}

/* Two packs of one shape: said again of the parameters if each is the expansion of one pattern. */
static bool take_shape(DclTypeCx *t, const GenSig *sig, const Ty *const *args, const GenReq *q) {
    const uint32_t a = pack_of(sig, q->subject), b = pack_of(sig, q->type);
    if (a == UINT32_MAX || b == UINT32_MAX) return false;
    const Ty *x = args[a], *y = args[b];
    if (!ty_is(x, TY_PACK) || !ty_is(y, TY_PACK)) return false;
    if (!(x->flags & TY_HAS_PACK) && !(y->flags & TY_HAS_PACK)) return true;
    if (x->as.pack.count != 1 || y->as.pack.count != 1) return false;
    if (!ty_is(x->as.pack.elems[0], TY_PACK_EXPANSION) || !ty_is(y->as.pack.elems[0], TY_PACK_EXPANSION)) return false;
    TyVec packs = {0};
    packs_in(t->cx, x->as.pack.elems[0]->as.inner, &packs);
    packs_in(t->cx, y->as.pack.elems[0]->as.inner, &packs);
    same_shapes(t, &packs);
    return true;
}

static bool take_over(DclTypeCx *t, const GenSig *sig, const Ty *const *args) {
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const GenReq *q = &sig->reqs[i];
        const uint32_t pack = pack_of(sig, q->subject);
        const bool taken = q->kind == GEN_SAME_SHAPE ? take_shape(t, sig, args, q)
                         : pack != UINT32_MAX        ? take_of_pack(t, sig, args, q, pack)
                                                     : take_req(t, sig, args, q);
        if (!taken) return false;
    }
    return true;
}

static bool infer_nominal(DclTypeCx *t, const Ty *type) {
    const GenSig *sig;
    if (!infer_all(t, type->as.nominal.args, type->as.nominal.arg_count)) return false;
    if (type->as.nominal.decl == t->build->owner) return true;
    return dcl_sig(t->cx, type->as.nominal.decl, &sig) && take_over(t, sig, type->as.nominal.args);
}

bool dcl_infer_alias(DclTypeCx *t, const GenSig *sig, const Ty *const *args, uint32_t count) {
    return !infers(t) || !sig || (infer_all(t, args, count) && take_over(t, sig, args));
}

static void infer_thrown_error(DclTypeCx *t, const Ty *thrown) {
    if (!thrown || !t->build->owner || t->build->owner->kind == DCL_TYPEALIAS) return;
    if (!is_dependent_subject(thrown)) return;
    const Dcl *error = dcl_known(t->cx, DCL_K_ERROR);
    if (!error) return;
    for (uint32_t i = 0; i < t->build->reqs.count; i++) {
        const GenReq *q = &t->build->reqs.items[i];
        if (q->kind == GEN_CONFORMS && q->subject == thrown && q->proto == error) return;
    }
    add_req(t->cx, t->build, (GenReq){.kind = GEN_CONFORMS, .subject = thrown, .proto = error});
}

static bool infer(DclTypeCx *t, const Ty *type) {
    if (!ty_known(type)) return false;
    if (!ty_is_dependent(type)) return true;
    switch (type->kind) {
        case TY_NOMINAL: return infer_nominal(t, type);
        case TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; i++) {
                if (!infer(t, type->as.tuple.elems[i].type)) return false;
            }
            return true;
        case TY_FUNC:
            for (uint32_t i = 0; i < type->as.func.param_count; i++) {
                if (!infer(t, type->as.func.params[i].type)) return false;
            }
            if (!infer(t, type->as.func.result)) return false;
            if (!type->as.func.thrown) return true;
            if (!infer(t, type->as.func.thrown)) return false;
            infer_thrown_error(t, type->as.func.thrown);
            return true;
        case TY_METATYPE: case TY_EXIST_META: case TY_SELF: return infer(t, type->as.inner);
        case TY_PACK_EXPANSION: return infer_expansion(t, type->as.inner);
        case TY_PACK: return infer_all(t, type->as.pack.elems, type->as.pack.count);
        case TY_EXIST:
            for (uint32_t i = 0; i < type->as.exist.req_count; i++) {
                if (!infer(t, type->as.exist.reqs[i].type)) return false;
            }
            return true;
        default: return true;
    }
}

/* Only functions and aliases take over what the types in their interface ask for. */
static bool infer_from_interface(DclTypeCx *t, const Dcl *d) {
    const AstParam *params;
    uint32_t count, named = 0;
    if (d->kind == DCL_TYPEALIAS) return infer(t, dcl_type_in(t, d->ast->as.alias_decl.aliased_type));
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_SUBSCRIPT) return true;
    if (!dcl_param_list(d, &params, &count)) return true;
    t->opaque_params = true;
    while (t->build->has_own && named < t->build->own.count && !t->build->own.items[named].opaque) named++;
    t->opaque_next = named;                                      /* those of `some` stand behind the named ones */
    for (uint32_t i = 0; i < count; i++) {
        TyParam p;
        if (!infer(t, dcl_param_type_in(t, params[i].type, &p))) return false;
    }
    t->opaque_params = false;
    const AstType *result = dcl_result_ast(d);
    const AstType *thrown = d->kind == DCL_SUBSCRIPT ? NULL : d->ast->as.func_decl.throws_type;
    if (thrown) {
        const Ty *tt = dcl_type_in(t, thrown);
        if (!infer(t, tt)) return false;
        infer_thrown_error(t, tt);
    }
    if (!result || dcl_count_some(t->cx, result)) return true;   /* what is behind `some` has a signature of its own */
    return infer(t, dcl_type_in(t, result));
}

/* ---- dcl_sig ---- */

static void start_from(OneCx *cx, DclSigBuild *b, const GenSig *outer, bool copyable_again) {
    if (!outer) return;
    for (uint32_t i = 0; i < outer->depth_count; i++) *ONE_PUSH(cx->scratch, &b->depths) = outer->depth_counts[i];
    for (uint32_t i = 0; i < outer->param_count; i++) {
        GenParam p = outer->params[i];
        if (copyable_again) p.not_copyable = p.not_escapable = false;
        *ONE_PUSH(cx->scratch, &b->params) = p;
    }
    for (uint32_t i = 0; i < outer->req_count; i++) {
        if (!copyable_again || outer->reqs[i].kind != GEN_INVERSE) add_req(cx, b, outer->reqs[i]);
    }
}

static void add_own_params(OneCx *cx, DclSigBuild *b, const Dcl *d, const AstGenericClause *clause, ClauseVec *out) {
    AstTypeVec some = {0};
    some_params(cx, d, &some);
    const uint32_t count = clause->param_count + some.count, depth = b->depths.count;
    b->own_first = b->params.count;
    if (!count) return;
    b->has_own = true;
    *ONE_PUSH(cx->scratch, &b->depths) = count;
    for (uint32_t i = 0; i < count; i++) {
        const bool named = i < clause->param_count;
        const AstGenericParam *g = named ? &clause->params[i] : NULL;
        const AstType *opaque = named ? NULL : some.items[i - clause->param_count];
        *ONE_PUSH(cx->scratch, &b->params) = (GenParam){.is_pack = g && g->is_pack, .is_value = g && g->is_value};
        *ONE_PUSH(cx->scratch, &b->own) = (DclGenericName){named ? g->name.name : sv_empty(), g, opaque};
        const AstType *constraint = named ? g->constraint : opaque->as.unary.inner;
        if (!constraint) continue;
        *ONE_PUSH(cx->scratch, out) = (Clause){.subject = ty_param(cx, depth, i, g && g->is_pack), .constraint = constraint,
                                               .opaque_next = i + 1};
    }
}

/* Whether `type` (or any qualifier/alias step leading to it) carries generic arguments or generic-alias requirements. */
static bool ext_has_args_at(OneCx *cx, const AstType *x, const Dcl *ext, uint32_t depth) {
    if (!x || depth >= 16) return false;
    if (dcl_has_args(cx, x, ext)) return true;
    const Dcl *scope = ext->parent;
    const DclFile *file = dcl_rec(ext)->in;
    for (uint32_t steps = 0; x && steps < 16; steps++) {
        x = dcl_plain_type(x);
        if (!x || x->kind != TYPE_NAMED) return false;
        const Dcl *w = dcl_type_written(cx, x, scope, file, false);
        if (w && w->kind == DCL_TYPEALIAS && w->ast) {
            if (w->ast->as.alias_decl.generics.param_count && !x->as.named.generic_arg_count) return true;
            if (!w->ast->as.alias_decl.generics.param_count) {
                const AstType *target = dcl_plain_type(w->ast->as.alias_decl.aliased_type);
                if (target && ext_has_args_at(cx, target, ext, depth + 1)) return true;
            }
        }
        x = x->as.named.base;
    }
    return false;
}

static bool ext_has_args(OneCx *cx, const AstType *x, const Dcl *ext) {
    return ext_has_args_at(cx, x, ext, 0);
}

/* `typealias QB<T: Q> = Box<T>; extension QB`: copy the alias's generic requirements when its arguments map directly onto
 * the extended nominal's parameters in order. */
static bool add_alias_reqs(DclTypeCx *t, const Dcl *ext, const Dcl *alias) {
    const GenSig *alias_sig = NULL;
    if (!dcl_sig(t->cx, alias, &alias_sig)) return false;
    if (!alias_sig) return true;
    const Ty *aliased = dcl_type(t->cx, alias);
    const Dcl *target = outer_of(ext);
    if (!ty_is(aliased, TY_NOMINAL) || aliased->as.nominal.decl != target) return true;
    const uint32_t n = t->build->params.count;
    if (aliased->as.nominal.arg_count != alias_sig->param_count || alias_sig->param_count != n) return true;
    const Ty **mapped = ONE_NEW_N(t->cx->scratch, const Ty *, n + 1);
    uint32_t depth = 0, index = 0;
    for (uint32_t i = 0; i < n; i++, index++) {
        while (index >= t->build->depths.items[depth]) {
            index = 0;
            depth++;
        }
        if (aliased->as.nominal.args[i] != dcl_own_argument(t->cx, alias_sig, i)) return true;
        const Ty *param = ty_param(t->cx, depth, index, t->build->params.items[i].is_pack);
        if (t->build->params.items[i].is_pack) {
            const Ty *exp = ty_pack_expansion(t->cx, param);
            mapped[i] = ty_pack(t->cx, &exp, 1);
        } else {
            mapped[i] = param;
        }
    }
    return take_over(t, alias_sig, mapped);
}

static bool equate_nominal_args(DclTypeCx *t, const Ty *type) {
    if (!ty_is(type, TY_NOMINAL) || !ty_known(type)) return false;
    uint32_t depth = 0, index = 0;
    for (uint32_t i = 0; i < type->as.nominal.arg_count; i++, index++) {
        while (depth < t->build->depths.count && index >= t->build->depths.items[depth]) {
            index = 0;
            depth++;
        }
        if (depth >= t->build->depths.count || i >= t->build->params.count) return false;
        const Ty *param = ty_param(t->cx, depth, index, t->build->params.items[i].is_pack);
        if (!same_type(t, param, type->as.nominal.args[i])) return false;
    }
    return true;
}

/* `extension Box<Int>`, `extension [Int]`, `extension IntOuter.Inner`, `extension QB`: the arguments are equalities or
 * generic requirements carried from the alias. So are those of `extension P<Int>`, for the associated types that P lists
 * after its name. */
static bool add_extended_args(DclTypeCx *t, const Dcl *ext) {
    const AstType *x = dcl_plain_type(ext->ast->as.type_decl.ext_type);
    if (!ext_has_args(t->cx, x, ext)) return true;
    const Dcl *written = x->kind == TYPE_NAMED && !x->as.named.generic_arg_count
                             ? dcl_type_written(t->cx, x, ext->parent, dcl_rec(ext)->in, false)
                             : NULL;
    if (written && written->kind == DCL_TYPEALIAS && written->ast && written->ast->as.alias_decl.generics.param_count) {
        return add_alias_reqs(t, ext, written);
    }
    DclTypeCx outside = {.cx = t->cx, .scope = ext->parent, .asked = ext};
    const Ty *type = dcl_type_in(&outside, x);
    if (ty_is(type, TY_EXIST) && type->as.exist.proto_count == 1) {
        for (uint32_t i = 0; i < type->as.exist.req_count; i++) {             /* the Self of the existential is that of P */
            const GenReq *r = &type->as.exist.reqs[i];
            if (r->kind != GEN_SAME_TYPE || !same_type(t, r->subject, r->type)) return false;
        }
        return true;
    }
    if (ty_is(type, TY_NOMINAL) && ty_known(type)) return equate_nominal_args(t, type);
    /* `extension IntOuter.Inner` where `Inner` itself is generic: specialize the outer prefix and leave `Inner`'s params open. */
    const AstType *prefix = x->kind == TYPE_NAMED && !x->as.named.generic_arg_count ? dcl_plain_type(x->as.named.base) : NULL;
    while (prefix) {
        const Ty *base_ty = dcl_type_in(&outside, prefix);
        if (ty_is(base_ty, TY_NOMINAL) && ty_known(base_ty)) return equate_nominal_args(t, base_ty);
        prefix = prefix->kind == TYPE_NAMED && !prefix->as.named.generic_arg_count ? dcl_plain_type(prefix->as.named.base) : NULL;
    }
    return false;
}

static bool build_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    AstGenericClause clause;
    AstWhereClause where;
    const Dcl *outer_dcl = outer_of(d);
    const GenSig *outer = NULL;
    if (d->kind == DCL_EXTENSION && !outer_dcl) return dcl_unknown(cx, d, "the extended type is not found");
    if (outer_dcl && !dcl_sig(cx, outer_dcl, &outer)) return dcl_unknown(cx, d, "%s", dcl_why(cx, outer_dcl));
    const bool own = dcl_own_generics(d, &clause, &where);
    const bool ext_args = d->kind == DCL_EXTENSION && ext_has_args(cx, dcl_plain_type(d->ast->as.type_decl.ext_type), d);
    bool copyable_again = false;
    for (uint32_t i = 0; d->kind == DCL_EXTENSION && outer && i < outer->param_count; i++) {
        copyable_again |= outer->params[i].not_copyable || outer->params[i].not_escapable;
    }
    if (!own && !ext_args && !copyable_again && !has_own_depth(cx, d)) {
        if (d->kind == DCL_INIT && !d->ast && !dcl_from_image(d) && dcl_rec(d)->facts && dcl_rec(d)->facts->base_init) {
            const Dcl *base = dcl_rec(d)->facts->base_init;
            return dl_inherited_init(cx, d, base, out, NULL) ||
                   dcl_unknown(cx, d, "the generic signature of an inherited init is not known");
        }
        *out = outer;
        return true;
    }
    DclSigBuild b = {.owner = d};
    ClauseVec clauses = {0};
    DclTypeCx t = {.cx = cx, .scope = d, .asked = d, .in = outer, .build = &b, .opaque_params = true, .heritage = dcl_is_type(d)};
    start_from(cx, &b, outer, copyable_again);
    add_own_params(cx, &b, d, &clause, &clauses);
    for (uint32_t i = 0; i < where.req_count; i++) {
        *ONE_PUSH(cx->scratch, &clauses) = (Clause){.req = &where.reqs[i]};
    }
    if (ext_args && !add_extended_args(&t, d)) return dcl_unknown(cx, d, "the arguments of the extended type are not known");
    if (!resolve_clauses(&t, &clauses)) {                        /* `func f<C>(_: Box<C>) where C.Element: P`: Box says what C is */
        (void)infer_from_interface(&t, d);
        t.opaque_params = true;
        if (!resolve_clauses(&t, &clauses)) return dcl_unknown(cx, d, "a generic requirement is not understood");
    }
    t.opaque_params = false;
    t.in = ty_sig(cx, b.depths.items, b.depths.count, b.params.items, b.reqs.items, b.reqs.count);
    if (!infer_from_interface(&t, d)) return dcl_unknown(cx, d, "the requirements of a type in the interface are not known");
    *out = ty_sig(cx, b.depths.items, b.depths.count, b.params.items, b.reqs.items, b.reqs.count);
    return *out ? true : dcl_unknown(cx, d, "the generic requirements contradict each other or are not understood");
}

/* While a macro may still add to a protocol, what depends on it is not known yet; that is no answer to keep. */
static void told(OneCx *cx, const Dcl *d, DclAsk *asked, bool known) {
    const DclFile *file = dcl_rec(d)->in;
    dcl_told(dcl_table(cx), asked, known);
    if (!known && file && !file->members_in) asked->state = DCL_ASK_NEW;
}

static bool protocol_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    const uint32_t depth = 1;
    const DclVec *protocols;
    const Ty *superclass;
    (void)dcl_heritage(cx, d, &protocols, &superclass);
    const DclBody *body = dcl_body_of(cx, d);
    const GenParam self = {.not_copyable = body->not_copyable, .not_escapable = body->not_escapable};
    const GenReq req = {.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, 0, false), .proto = d};
    *out = ty_sig(cx, &depth, 1, &self, &req, 1);
    return *out ? true : dcl_unknown(cx, d, "what the protocol demands is not known");
}

static bool has_sig_of_its_own(const Dcl *d) {
    switch (d->kind) {
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_EXTENSION: case DCL_TYPEALIAS:
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT: case DCL_MACRO: return true;
        default: return false;
    }
}

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    dcl_settle(cx);
    *out = NULL;
    while (d && !dcl_from_image(d) && d->kind != DCL_PROTOCOL && !has_sig_of_its_own(d) &&
           !(dcl_rec(d)->facts && dcl_rec(d)->facts->given)) d = d->parent;
    if (!d || d->kind == DCL_MODULE) return true;
    if (dcl_from_image(d)) {
        const DclImageOps *ops = DCL_OPS(d);
        return ops->sig ? ops->sig(cx, DCL_OPS_CTX(d), d, out) : dcl_unknown(cx, d, "the image does not tell signatures");
    }
    DclFacts *f = dcl_facts_of(cx, d);
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->sig);
    if (asked == DCL_ASK_BUSY) return dcl_unknown(cx, d, "a generic signature that depends on itself");
    if (asked == DCL_ASK_NEW) {
        f->sig_answer = NULL;
        f->sig_known = d->kind == DCL_PROTOCOL ? protocol_sig(cx, d, &f->sig_answer) : build_sig(cx, d, &f->sig_answer);
        told(cx, d, &f->sig, f->sig_known);
    }
    *out = f->sig_answer;
    return f->sig_known;
}

/* ---- Protocols and classes ---- */

/* `typealias A = T` in a protocol that inherits an associated type A says that the two are equal. */
static bool alias_as_requirement(DclTypeCx *t, const Dcl *proto, const Dcl *alias) {
    bool known;
    if (!alias->ast || !alias->ast->as.alias_decl.aliased_type || alias->ast->as.alias_decl.generics.param_count) return true;
    const Dcl *assoc = dcl_assoc_named(t->cx, proto, alias->name, &known);
    if (!known) return false;
    if (!assoc) return true;
    const Ty *type = dcl_type_in(t, alias->ast->as.alias_decl.aliased_type);
    return ty_known(type) && same_type(t, ty_assoc(t->cx, ty_param(t->cx, 0, 0, false), assoc, NULL), type);
}

static bool build_proto_reqs(OneCx *cx, const Dcl *proto, DclSigBuild *b) {
    const DclVec *protocols;
    const Ty *superclass, *self = ty_param(cx, 0, 0, false);
    if (!dcl_heritage(cx, proto, &protocols, &superclass)) return dcl_unknown(cx, proto, "an inherited protocol is not found");
    const DclBody *body = dcl_rec(proto)->body;
    *ONE_PUSH(cx->scratch, &b->depths) = 1;
    *ONE_PUSH(cx->scratch, &b->params) = (GenParam){0};
    add_req(cx, b, (GenReq){.kind = GEN_CONFORMS, .subject = self, .proto = proto});         /* first: taken off again */
    for (uint32_t i = 0; i < protocols->count; i++) {
        add_req(cx, b, (GenReq){.kind = GEN_CONFORMS, .subject = self, .proto = protocols->items[i]});
    }
    if (superclass) add_req(cx, b, (GenReq){.kind = GEN_SUPERCLASS, .subject = self, .type = superclass});
    if (body->any_object) add_req(cx, b, (GenReq){.kind = GEN_ANY_OBJECT, .subject = self});
    ClauseVec clauses = {0};
    DclTypeCx t = {.cx = cx, .scope = proto, .asked = proto, .build = b};
    const AstWhereClause *where = &proto->ast->as.type_decl.where_clause;
    for (uint32_t i = 0; i < where->req_count; i++) *ONE_PUSH(cx->scratch, &clauses) = (Clause){.req = &where->reqs[i]};
    for (uint32_t i = 0; i < proto->ast->as.type_decl.inherit_count; i++) {
        const AstType *x = dcl_plain_type(proto->ast->as.type_decl.inherits[i]);         /* `protocol P: Q<Int>` */
        if ((x->kind != TYPE_NAMED && x->kind != TYPE_COMPOSITION) || !dcl_has_args(cx, x, proto)) continue;
        const Dcl *named = superclass ? dcl_nominal_named(cx, x, proto->parent, dcl_rec(proto)->in) : NULL;
        if (named && named->kind == DCL_CLASS) continue;
        *ONE_PUSH(cx->scratch, &clauses) = (Clause){.subject = self, .constraint = x};
    }
    for (uint32_t i = 0; i < body->members.count; i++) {
        const Dcl *m = body->members.items[i];
        if (m->kind == DCL_TYPEALIAS && !alias_as_requirement(&t, proto, m)) return false;
        if (m->kind != DCL_ASSOC || !m->ast) continue;
        bool known;
        const Dcl *anchor = dcl_assoc_named(cx, proto, m->name, &known);
        if (!known || !anchor) return dcl_unknown(cx, proto, "an associated type is not known");
        const Ty *subject = ty_assoc(cx, self, anchor, NULL);
        for (uint32_t k = 0; k < m->ast->as.alias_decl.inherit_count; k++) {
            *ONE_PUSH(cx->scratch, &clauses) = (Clause){.subject = subject, .constraint = m->ast->as.alias_decl.inherits[k]};
        }
        const AstWhereClause *w = &m->ast->as.alias_decl.where_clause;
        for (uint32_t k = 0; k < w->req_count; k++) *ONE_PUSH(cx->scratch, &clauses) = (Clause){.req = &w->reqs[k]};
    }
    if (!resolve_clauses(&t, &clauses)) return dcl_unknown(cx, proto, "a requirement of the protocol is not understood");
    const struct { bool on; DclKnown proto; } inverses[] = {
        {body->not_copyable || b->params.items[0].not_copyable, DCL_K_COPYABLE},
        {body->not_escapable || b->params.items[0].not_escapable, DCL_K_ESCAPABLE},
    };
    for (size_t i = 0; i < 2; i++) {
        if (!inverses[i].on) continue;
        const Dcl *p = dcl_known(cx, inverses[i].proto);
        if (!p) return dcl_unknown(cx, proto, "a protocol of the standard library is not available");
        add_req(cx, b, (GenReq){.kind = GEN_INVERSE, .subject = self, .proto = p});
    }
    return true;
}

bool dcl_proto_reqs(OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count) {
    *out = NULL;
    *count = 0;
    dcl_settle(cx);
    if (proto->kind != DCL_PROTOCOL) return false;
    if (dcl_from_image(proto)) {
        const DclImageOps *ops = DCL_OPS(proto);
        return ops->proto_reqs && ops->proto_reqs(cx, DCL_OPS_CTX(proto), proto, out, count);
    }
    DclFacts *f = dcl_facts_of(cx, proto);
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->demands);
    if (asked == DCL_ASK_BUSY) return false;
    if (asked == DCL_ASK_NEW) {
        DclSigBuild b = {.owner = proto};
        DclList own;
        f->demands_known = dcl_assocs(cx, proto, &own) && build_proto_reqs(cx, proto, &b);
        f->demand_count = b.reqs.count ? b.reqs.count - 1 : 0;
        GenReq *kept = ONE_NEW_N(dcl_table(cx)->arena, GenReq, f->demand_count + 1);
        if (f->demand_count) memcpy(kept, b.reqs.items + 1, sizeof *kept * f->demand_count);
        f->demand_items = kept;
        told(cx, proto, &f->demands, f->demands_known);
    }
    if (!f->demands_known) return false;
    *out = f->demand_items;
    *count = f->demand_count;
    return true;
}

bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out) {
    const DclVec *protocols;
    const GenSig *sig;
    *out = NULL;
    if (!dcl_heritage(cx, cls, &protocols, out)) return false;
    if (!*out || !ty_is_dependent(*out)) return true;
    if (!dcl_sig(cx, cls, &sig)) return false;
    *out = ty_reduce(cx, *out, sig);
    return ty_known(*out);
}

/* ---- Types ---- */

static const Ty *not_known(OneCx *cx, const Dcl *d, const char *why) {
    dcl_unknown(cx, d, "%s", why);
    return ty_unknown(cx);
}

const Ty *dcl_self_type(OneCx *cx, const Dcl *type_or_ext) {
    dcl_settle(cx);
    const Dcl *type = type_or_ext;
    if (type->kind == DCL_EXTENSION) {
        type = dcl_from_image(type) ? dcl_nominal(cx, type) : dcl_rec(type)->body->nominal;
        if (!type) return not_known(cx, type_or_ext, "the extended type is not found");
    }
    const GenSig *sig, *inside;
    if (type->kind == DCL_PROTOCOL) {
        const Ty *self = ty_param(cx, 0, 0, false);
        if (type == type_or_ext) return self;
        /* extension P where Self == S */
        return dcl_sig(cx, type_or_ext, &inside) ? ty_reduce(cx, self, inside) : ty_unknown(cx);
    }
    if (!dcl_is_type(type)) return not_known(cx, type_or_ext, "no type");
    if (!dcl_sig(cx, type, &sig) || !dcl_sig(cx, type_or_ext, &inside)) return ty_unknown(cx);
    if (!sig) return ty_nominal(cx, type, NULL, 0);
    const Ty **args = ONE_NEW_N(cx->scratch, const Ty *, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++) args[i] = dcl_own_argument(cx, sig, i);
    const Ty *self = ty_nominal(cx, type, args, sig->param_count);
    return inside == sig ? self : ty_reduce(cx, self, inside);
}

/* What `throws` stands for, or the type written behind it. */
static const Ty *thrown_type(DclTypeCx *t, bool throws, const AstType *written) {
    if (!throws) return NULL;
    if (written) return dcl_type_in(t, written);
    const Dcl *error = dcl_known(t->cx, DCL_K_ERROR);
    return error ? ty_exist(t->cx, &error, 1, NULL, false, NULL, 0) : ty_unknown(t->cx);
}

static const Ty *func_of(OneCx *cx, const Dcl *d, const Ty *result, const Ty *thrown, bool async) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) return ty_unknown(cx);
    if (!ty_known(result) || (thrown && !ty_known(thrown))) return not_known(cx, d, "its result or error type is not known");
    TyParam *list = ONE_NEW_N(cx->scratch, TyParam, count + 1);
    bool isolated = false;
    for (uint32_t i = 0; i < count; i++) {
        list[i] = (TyParam){.type = params[i].type, .own = params[i].own, .variadic = params[i].variadic,
                            .autoclosure = params[i].autoclosure, .isolated = params[i].isolated, .sending = params[i].sending};
        isolated |= params[i].isolated;
    }
    const AstType *written = dcl_result_ast(d);
    TyFunc f = {.params = list, .param_count = count, .result = result, .thrown = thrown, .async = async, .escaping = true,
                .iso = isolated ? TY_ISO_PARAM : TY_ISO_NONE};
    f.sendable = dcl_has_attr(dcl_attrs(d), "@Sendable");
    f.sending_result = written && ast_has_specifier(written, "sending");
    return ty_func(cx, &f);
}

static const Ty *init_type(OneCx *cx, const Dcl *d, DclTypeCx *t) {
    const Ty *self = dcl_self_type(cx, d->parent);
    if (!ty_known(self)) return not_known(cx, d, dcl_why(cx, d->parent));
    if (d->flags & DCL_F_FAILABLE) self = ty_optional(cx, self);
    const Dcl *base = dcl_rec(d)->facts ? dcl_rec(d)->facts->base_init : NULL;
    const Ty *thrown;
    if (base) {
        const Ty *type = dcl_type(cx, base);
        if (!ty_is(type, TY_FUNC)) return not_known(cx, d, "the inherited init is not known");
        thrown = type->as.func.thrown;
        if (thrown && ty_is_dependent(thrown)) {
            const GenSig *sig;
            const Substs *subs;
            if (!dl_inherited_init(cx, d, base, &sig, &subs) || !subs)
                return not_known(cx, d, "the inherited error type is not known");
            thrown = ty_subst(cx, thrown, subs, sig);
            if (!ty_known(thrown)) return not_known(cx, d, "the inherited error type is not known");
        }
    } else {
        thrown = thrown_type(t, (d->flags & DCL_F_THROWS) != 0, d->ast ? d->ast->as.func_decl.throws_type : NULL);
    }
    return func_of(cx, d, self, thrown, (d->flags & DCL_F_ASYNC) != 0);
}

/* The part of a type that belongs to one name of `let (a, (b, c)): T`. */
static const Ty *part_for(OneCx *cx, const AstPattern *p, const AstPattern *name, const Ty *type) {
    if (p == name) return type;
    if (p->kind == PAT_VALUE_BINDING) return part_for(cx, p->as.binding.inner, name, type);
    if (p->kind != PAT_TUPLE || !ty_is(type, TY_TUPLE) || type->as.tuple.count != p->as.tuple.elem_count) return NULL;
    for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
        const Ty *found = part_for(cx, p->as.tuple.elems[i].pat, name, type->as.tuple.elems[i].type);
        if (found) return found;
    }
    return NULL;
}

/* A wrapper or an unknown attribute may give the property another type than its initial value has. */
static bool only_plain_attrs(OneCx *cx, const Dcl *d) {
    const AstAttrList attrs = dcl_attrs(d);
    for (uint32_t i = 0; i < attrs.count; i++) {
        const Dcl *found;
        const DclAttr role = dcl_attr(cx, &attrs.items[i], dcl_from_image(d) ? d : d->parent, d->file, &found);
        if (role != DCL_ATTR_BUILT_IN && role != DCL_ATTR_GLOBAL_ACTOR) return false;
    }
    return true;
}

/* A function with a context somewhere in the type, which C does not have. */
static bool has_thick(const Ty *t) {
    if (t->kind == TY_FUNC) {
        const TyFunc *f = &t->as.func;
        if (f->rep == TY_REP_THICK) return true;
        for (uint32_t i = 0; i < f->param_count; i++)
            if (has_thick(f->params[i].type)) return true;
        return has_thick(f->result);
    }
    for (uint32_t i = 0; t->kind == TY_NOMINAL && i < t->as.nominal.arg_count; i++)
        if (has_thick(t->as.nominal.args[i])) return true;
    for (uint32_t i = 0; t->kind == TY_TUPLE && i < t->as.tuple.count; i++)
        if (has_thick(t->as.tuple.elems[i].type)) return true;
    return false;
}

/* The text of some headers has no convention at the function pointers. The encoding of a field says it for the field, but
 * nothing says it for a function among the parameters. */
static const Ty *field_type(OneCx *cx, const Dcl *d, const Ty *type) {
    const SdkForeign *f = ty_known(type) && dcl_from_image(d) ? dcl_foreign(cx, d) : NULL;
    if (!f || f->kind != SDK_FOREIGN_FIELD || !has_thick(type)) return type;
    const char *code = f->encoding ? f->encoding : "";
    while (*code && strchr("rnNoORVA", *code)) code++;
    const bool optional = ty_decl(type) && ty_decl(type) == dcl_known(cx, DCL_K_OPTIONAL);
    const Ty *func = optional ? type->as.nominal.args[0] : type;
    if (func->kind == TY_FUNC && (!strncmp(code, "^?", 2) || !strncmp(code, "@?", 2))) {
        TyFunc as_in_c = func->as.func;
        as_in_c.rep = *code == '^' ? TY_REP_C : TY_REP_BLOCK;
        func = ty_func(cx, &as_in_c);
        type = optional ? ty_optional(cx, func) : func;
    }
    return has_thick(type) ? not_known(cx, d, "a function pointer without its convention") : type;
}

static const Ty *var_type(OneCx *cx, const Dcl *d, DclTypeCx *t) {
    uint32_t binding = 0;
    const AstPattern *name;
    if (!d->ast || !dcl_name_at(d->ast, d->sub, &binding, &name)) return not_known(cx, d, "it has no source");
    const AstPatternBinding *b = &d->ast->as.var_decl.bindings[binding];
    for (uint32_t i = binding; !b->type && !b->init && ++i < d->ast->as.var_decl.binding_count;) {
        b = &d->ast->as.var_decl.bindings[i];                    /* `var a, b: Int` */
        name = b->pattern;
    }
    if (b->type) {
        bool left_out = false;                                               /* `Set`, `W<_>!`: the value says the rest */
        t->opaque_owner = d;
        t->left_out = b->init && !d->image ? &left_out : NULL;
        const Ty *type = part_for(cx, b->pattern, name, dcl_type_in(t, b->type));
        t->left_out = NULL;
        if (!left_out) return type ? field_type(cx, d, type) : not_known(cx, d, "a pattern that does not fit its type");
    }
    if (dcl_rec(d)->local) return not_known(cx, d, "the checker of the body knows the type of this variable");
    if (b->storage_of) {
        const Dcl *lazy = dcl_of_ast(cx, b->storage_of, 0);
        const Ty *type = lazy ? dcl_type(cx, lazy) : NULL;
        return ty_known(type) ? ty_optional(cx, type) : not_known(cx, d, "the type of a lazy property is not known");
    }
    const bool computed = !b->init && b->accessor_count;                     /* made by expansion: the type of its getter's result */
    if ((!b->init && !computed) || d->image) return not_known(cx, d, "neither a type nor an initial value");
    if (!only_plain_attrs(cx, d)) return not_known(cx, d, "an attribute decides about its type");
    cx->infer_why = NULL;
    const uint32_t saved_file = cx->file;
    if (!d->image && d->file != UINT32_MAX) cx->file = d->file;
    const Ty *type = tq_infer_binding(cx, d->ast, d->sub, d->parent);
    cx->file = saved_file;
    if (ty_known(type)) return type;
    const char *why = cx->infer_why;
    return not_known(cx, d, one_printf(cx->scratch, "the type of the initial value is not known%s%s", why ? ": " : "", why ? why : ""));
}

static const Ty *address_type(OneCx *cx, const Dcl *d, const Ty *value) {
    const Dcl *pointer = dcl_known(cx, d->acc == DCL_ADDRESS ? DCL_K_UNSAFE_POINTER : DCL_K_UNSAFE_MUTABLE_POINTER);
    if (!pointer) return not_known(cx, d, "a type of the standard library is missing");
    return ty_known(value) ? func_of(cx, d, ty_nominal(cx, pointer, &value, 1), NULL, false) : ty_unknown(cx);
}

static const Ty *accessor_type(OneCx *cx, const Dcl *d, DclTypeCx *t) {
    const Ty *value = dcl_type(cx, d->parent);
    if (d->parent->kind == DCL_SUBSCRIPT) value = ty_is(value, TY_FUNC) ? value->as.func.result : ty_unknown(cx);
    if (d->acc == DCL_ADDRESS || d->acc == DCL_MUT_ADDRESS) return address_type(cx, d, value);
    const bool reads = d->acc == DCL_GET || d->acc == DCL_BORROW || d->acc == DCL_MUTATE;
    const bool lends = d->acc == DCL_MODIFY || d->acc == DCL_READ;   /* a body with yield returns nothing */
    const Ty *thrown = thrown_type(t, (d->flags & DCL_F_THROWS) != 0, d->acc_ast ? d->acc_ast->throws_type : NULL);
    if (!reads && !lends && d->acc != DCL_SET && d->acc != DCL_WILL_SET && d->acc != DCL_DID_SET && d->acc != DCL_INIT_ACC) {
        return not_known(cx, d, "it has no type as a function");
    }
    return func_of(cx, d, reads ? value : ty_void(cx), thrown, (d->flags & DCL_F_ASYNC) != 0);
}

static const Ty *type_of(OneCx *cx, const Dcl *d) {
    const GenSig *sig;
    if (d->kind == DCL_MODULE || d->kind == DCL_OPERATOR || d->kind == DCL_PRECEDENCE || d->kind == DCL_MACRO) {
        return not_known(cx, d, "a declaration without a type");
    }
    if (!dcl_sig(cx, d, &sig)) return ty_unknown(cx);
    DclTypeCx t = {.cx = cx, .scope = d, .asked = d, .in = sig};
    const Ty *type;
    switch (d->kind) {
        case DCL_STRUCT: case DCL_ENUM: case DCL_CLASS: case DCL_ACTOR: case DCL_EXTENSION:
            return dcl_self_type(cx, d);
        case DCL_PROTOCOL: return ty_exist(cx, &d, 1, NULL, (d->flags & DCL_F_CLASS_BOUND) != 0, NULL, 0);
        case DCL_ASSOC: {
            bool known;
            const Dcl *anchor = dcl_assoc_named(cx, d->parent, d->name, &known);
            if (!known || !anchor) return not_known(cx, d, "an inherited protocol is not known");
            type = ty_assoc(cx, ty_param(cx, 0, 0, false), anchor, sig);
            break;
        }
        case DCL_TYPEALIAS:
            if (!d->ast || !d->ast->as.alias_decl.aliased_type) return not_known(cx, d, "an alias without a type");
            type = dcl_type_in(&t, d->ast->as.alias_decl.aliased_type);
            break;
        case DCL_INIT: type = init_type(cx, d, &t); break;
        case DCL_DEINIT: return func_of(cx, d, ty_void(cx), NULL, false);
        case DCL_FUNC: case DCL_SUBSCRIPT: {
            t.opaque_owner = d;
            const Ty *result = dcl_type_in(&t, dcl_result_ast(d));
            const bool is_func = d->kind == DCL_FUNC;
            const Ty *thrown = thrown_type(&t, is_func && (d->flags & DCL_F_THROWS), d->ast->as.func_decl.throws_type);
            type = func_of(cx, d, result, thrown, is_func && (d->flags & DCL_F_ASYNC));
            break;
        }
        case DCL_CASE: type = func_of(cx, d, dcl_self_type(cx, d->parent), NULL, false); break;
        case DCL_VAR: type = var_type(cx, d, &t); break;
        case DCL_ACCESSOR: type = accessor_type(cx, d, &t); break;
        default: return not_known(cx, d, "a parameter that nobody has asked for");
    }
    return ty_known(type) ? ty_reduce(cx, type, sig) : type;
}

TyAnswer dcl_as_written(OneCx *cx, const Dcl *d) {
    const GenSig *sig;
    TyAnswer all = TY_YES;
    if (!dcl_sig(cx, d, &sig)) return TY_CANNOT_TELL;
    if (!sig) return TY_YES;
    if (!d->ast) {                                                           /* from an image, which has the reduced type */
        for (uint32_t i = 0; i < sig->req_count; i++) all = sig->reqs[i].kind == GEN_SAME_TYPE ? TY_CANNOT_TELL : all;
        return all;
    }
    DclTypeCx t = {.cx = cx, .scope = d, .in = sig, .opaque_owner = d, .as_written = &all};
    AstGenericClause clause;
    AstWhereClause where;
    const Ty *type;
    uint32_t binding;
    const AstPattern *name;
    switch (d->kind) {
        case DCL_FUNC: case DCL_INIT: case DCL_SUBSCRIPT:
            t.opaque_params = true;
            (void)dcl_own_generics(d, &clause, &where);
            t.opaque_next = clause.param_count;
            for (uint32_t i = 0; i < d->ast->as.func_decl.param_count; i++) {
                TyParam p = {0};
                type = dcl_param_type_in(&t, d->ast->as.func_decl.params[i].type, &p);
                if (!ty_known(type)) return TY_CANNOT_TELL;
                if (type != ty_reduce(cx, type, sig)) all = TY_NO;
            }
            if (d->kind == DCL_INIT) return all;
            t.opaque_params = false;
            t.opaque_next = 0;
            type = dcl_type_in(&t, dcl_result_ast(d));
            break;
        case DCL_TYPEALIAS:
            type = d->ast->as.alias_decl.aliased_type ? dcl_type_in(&t, d->ast->as.alias_decl.aliased_type) : NULL;
            break;
        case DCL_VAR:
            if (!dcl_name_at(d->ast, d->sub, &binding, &name)) return TY_CANNOT_TELL;
            while (binding < d->ast->as.var_decl.binding_count && !d->ast->as.var_decl.bindings[binding].type &&
                   !d->ast->as.var_decl.bindings[binding].init) binding++;
            if (binding == d->ast->as.var_decl.binding_count || !d->ast->as.var_decl.bindings[binding].type) return TY_YES;
            type = dcl_type_in(&t, d->ast->as.var_decl.bindings[binding].type);
            break;
        default: return TY_CANNOT_TELL;
    }
    if (!type || !ty_known(type)) return TY_CANNOT_TELL;
    return type == ty_reduce(cx, type, sig) ? all : TY_NO;
}

const Ty *dcl_type(OneCx *cx, const Dcl *d) {
    dcl_settle(cx);
    DclFacts *f = dcl_facts_of(cx, d);
    const bool has_tree = d->ast || (d->kind == DCL_ACCESSOR && d->parent->ast);
    if (dcl_from_image(d) && f->type.state != DCL_ASK_DONE && (DCL_OPS(d)->type || !has_tree)) {
        const DclImageOps *ops = DCL_OPS(d);
        const Ty *type = ops->type ? ops->type(cx, DCL_OPS_CTX(d), d) : NULL;
        return type ? type : ty_unknown(cx);
    }
    const DclAsked asked = dcl_ask(dcl_table(cx), &f->type);
    if (asked == DCL_ASK_BUSY) return not_known(cx, d, "a type that depends on itself");
    if (asked == DCL_ASK_NEW) {
        f->type_answer = type_of(cx, d);
        const bool known = ty_known(f->type_answer);
        dcl_told(dcl_table(cx), &f->type, known);
        if (!known && d->kind == DCL_VAR && tq_in_progress(cx)) f->type.state = DCL_ASK_NEW;
    }
    return f->type_answer ? f->type_answer : ty_unknown(cx);
}
