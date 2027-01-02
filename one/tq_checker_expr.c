/*
 * tq_checker_expr.c: types, references, calls, literals and wanted types of expressions.
 *
 * The declaration comes from the checker, the type from the declaration. Every answer is worked out once per node; a
 * question that comes back to a node still being worked on gets "not known".
 */
#include "tq_checker.h"
#include "dcl_image.h"
#include "dcl_lists.h"
#include "lexer.h"
#include "text_literal.h"

TqNode *tq_node(const TqFile *f, const AstExpr *e) { return tq_map_get(&f->by_expr, e); }

bool tq_is_wrong(TqFile *f, const TqPlace *place) {
    const TqPlace *p = place->body;
    while (!p->rec && p->outer) p = p->outer->body;
    if (!p->rec || !p->rec->wrong) return false;
    f->why = p->rec->wrong;
    return true;
}

bool tq_can_answer(TqFile *f, const TqPlace *place) {
    if (!f->mod->ok) return TQ_NO(f, f->mod->why);
    return !tq_is_wrong(f, place);
}

const char *tq_open_question(TqFile *f) {
    const char *before = f->why;
    f->why = NULL;
    return before;
}

void tq_close_question(TqFile *f, const char *before, bool known) {
    if (known) f->why = before;
    else if (!f->why) f->why = "a question without an answer or a reason";
}

bool tq_is_labelled_name(const AstExpr *e) {
    return e->kind == EXPR_CALL && e->as.call.arg_count && !e->as.call.args[0].value;
}

const AstExpr *tq_strip(const AstExpr *e) {
    for (;;) {
        if (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len &&
            e->as.tuple.elems[0].value->kind != EXPR_REPEAT) e = e->as.tuple.elems[0].value;
        else if (e && tq_is_labelled_name(e)) e = e->as.call.callee;
        else return e;
    }
}

TqNode *tq_around_parens(TqNode *n) {
    TqNode *at = n->stands_for ? n->stands_for : n;
    while (at->role == TQ_ROLE_TUPLE && at->parent && tq_strip(at->parent->expr) == tq_strip(n->expr)) at = at->parent;
    return at;
}

/* The default of a parameter; the text that a macro or a string becomes may declare variables of its own in it. */
static bool is_whole_default(const TqNode *n) { return n->place->body->is_default && !n->binding_decl; }

/* `let x = e`, `_ = e`, or a part of something that asks for no type. */
/* The `nil` that the storage of a lazy variable starts with. Its type is known, though nobody has written it. */
static bool is_lazy_storage(const TqNode *n) {
    return n->binding_decl && n->binding_decl->as.var_decl.bindings[0].storage_of;
}

bool tq_wants_nothing(TqNode *n) {
    const TqNode *at = tq_around_parens(n);
    if (is_lazy_storage(at)) return false;
    if (at->role == TQ_ROLE_PLAIN || (at->role == TQ_ROLE_BINDING && !at->annotation && !is_whole_default(at)))
        return true;
    if (at->role == TQ_ROLE_TUPLE && at->parent) return tq_wants_nothing(at->parent);
    return at->role == TQ_ROLE_ASSIGNED && tq_strip(at->parent->expr->as.op_expr.lhs)->kind == EXPR_WILDCARD;
}

static const Ty *type_of(TqFile *f, const AstExpr *e) {
    TqNode *n = tq_node(f, e);
    return n ? tq_expr_type(f, n) : TQ_UNKNOWN(f, "an expression outside of every body");
}

static const Ty *checked_type(TqFile *f, const TqNode *n) {
    const Ty *t = tq_type_of(f, tc_expr_type(f->mod->tc, n->expr), n->place);
    const Dcl *cls = t && t->kind == TY_METATYPE ? ty_decl(t->as.inner) : NULL;
    bool self = n->expr->kind == EXPR_IDENT && sv_eq_cstr(n->expr->as.ident.name, "Self");
    if (!self || !cls || cls->kind != DCL_CLASS || t->as.inner->kind == TY_SELF) return t;
    return ty_metatype(f->cx, ty_dynamic_self(f->cx, t->as.inner));
}

/* `each x`: one element of what x is declared as, or of a tuple that holds nothing but an expansion. */
static const Ty *each_type(TqFile *f, const TqNode *n) {
    const Ty *all = type_of(f, n->expr->as.unary.inner);
    if (all && all->kind == TY_TUPLE && all->as.tuple.count == 1) all = all->as.tuple.elems[0].type;
    return all && all->kind == TY_PACK_EXPANSION ? tq_of_element(f, all->as.inner, n->place) : checked_type(f, n);
}

static const Ty *instance_of(const Ty *t) {
    return t && (t->kind == TY_METATYPE || t->kind == TY_EXIST_META) ? t->as.inner : t;
}

/* ---- Results that mention Self or an opened base ---- */

static bool mentions_param(const Ty *t, const Ty *param);

static bool is_implicit_proto(OneCx *cx, const Dcl *p) {
    return dcl_is_known(cx, p, DCL_K_COPYABLE) || dcl_is_known(cx, p, DCL_K_ESCAPABLE);
}

static bool has_opened_or_self(const Ty *t) {
    return t && (t->flags & (TY_HAS_SELF | TY_HAS_OPENED)) != 0;
}

static void collect_conforms_from_sig(OneCx *cx, const GenSig *sig, const Ty *t, const GenSig *in,
                                      const Dcl **protos, uint32_t *count, uint32_t cap) {
    if (!sig) return;
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS || !r->proto || is_implicit_proto(cx, r->proto)) continue;
        bool seen = false;
        for (uint32_t j = 0; j < *count && !seen; ++j) seen = protos[j] == r->proto;
        if (seen || *count >= cap) continue;
        if (ty_conforms(cx, t, r->proto, in, NULL) == TY_YES) protos[(*count)++] = r->proto;
    }
}

/* Erases an opened associated type or opaque type to its existential upper bound (Swift's getExistentialType). */
static const Ty *erase_upper_bound(TqFile *f, const Ty *t, const GenSig *in) {
    OneCx *cx = f->cx;
    const Ty *head = t;
    while (head->kind == TY_ASSOC) head = head->as.assoc.base;
    if (head->kind != TY_OPENED && head->kind != TY_OPAQUE) return NULL;
    if (t->kind == TY_OPAQUE) {
        const GenSig *sig = dcl_opaque_sig(cx, t->as.opaque.owner);
        if (!sig || !sig->depth_count) return NULL;
        const Ty *param = ty_param(cx, sig->depth_count - 1u, t->as.opaque.index, false);
        /* An opaque result type with a same-type or superclass constraint mentioning Self/opened is invariant. */
        for (uint32_t i = 0; i < sig->req_count; ++i) {
            const GenReq *r = &sig->reqs[i];
            if (r->kind != GEN_SAME_TYPE && r->kind != GEN_SUPERCLASS) continue;
            if (!mentions_param(r->subject, param) && !mentions_param(r->type, param)) continue;
            const Ty *lhs = t->as.opaque.subs ? ty_subst(cx, r->subject, t->as.opaque.subs, in) : r->subject;
            const Ty *rhs = t->as.opaque.subs ? ty_subst(cx, r->type, t->as.opaque.subs, in) : r->type;
            if (!ty_known(lhs) || !ty_known(rhs) || has_opened_or_self(lhs) || has_opened_or_self(rhs)) return NULL;
        }
    }
    const Ty *super = ty_superclass(cx, t, in);
    while (super && ty_known(super) && (super->flags & (TY_HAS_OPENED | TY_HAS_SELF | TY_HAS_OPAQUE)))
        super = ty_superclass(cx, super, in);
    if (super && !ty_known(super)) return NULL;
    const bool any_object = !super && ty_is_class(cx, t, in);
    const Dcl *protos[64];
    uint32_t proto_count = 0;
    for (const Ty *a = t; a->kind == TY_ASSOC; a = a->as.assoc.base)
        if (a->as.assoc.assoc && a->as.assoc.assoc->parent)
            collect_conforms_from_sig(cx, ty_req_sig(cx, a->as.assoc.assoc->parent), t, in, protos, &proto_count, 64u);
    if (head->kind == TY_OPENED) {
        const Ty *ex = head->as.opened.exist;
        for (uint32_t i = 0; i < ex->as.exist.proto_count; ++i)
            collect_conforms_from_sig(cx, ty_req_sig(cx, ex->as.exist.protos[i]), t, in, protos, &proto_count, 64u);
    } else if (head->kind == TY_OPAQUE) {
        collect_conforms_from_sig(cx, dcl_opaque_sig(cx, head->as.opaque.owner), t, in, protos, &proto_count, 64u);
    }
    GenReq reqs[64];
    uint32_t req_count = 0;
    for (uint32_t i = 0; i < proto_count; ++i) {
        DclList primaries = {0};
        if (!dcl_primary(cx, protos[i], &primaries) || !primaries.count) continue;
        GenReq one[16];
        bool all_ok = primaries.count <= 16u;
        for (uint32_t j = 0; all_ok && j < primaries.count; ++j) {
            const Ty *member = ty_assoc(cx, t, primaries.items[j], in);
            if (!ty_known(member) || (member->flags & (TY_HAS_OPENED | TY_HAS_SELF | TY_HAS_OPAQUE)) ||
                !dcl_primary_req(cx, protos[i], j, member, &one[j]))
                all_ok = false;
        }
        if (all_ok && req_count + primaries.count <= 64u) {
            for (uint32_t j = 0; j < primaries.count; ++j) reqs[req_count++] = one[j];
        }
    }
    if (!super && !any_object && !proto_count) {
        const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE), *escapable = dcl_known(cx, DCL_K_ESCAPABLE);
        uint32_t inv = 0;
        if (copyable && ty_conforms(cx, t, copyable, in, NULL) == TY_NO) inv |= TY_NOT_COPYABLE;
        if (escapable && ty_conforms(cx, t, escapable, in, NULL) == TY_NO) inv |= TY_NOT_ESCAPABLE;
        if (inv) return ty_exist_inverse(cx, inv);
    }
    const Ty *res = ty_exist(cx, protos, proto_count, super, any_object, reqs, req_count);
    return ty_known(res) ? res : NULL;
}

/* Closes covariant occurrences of Self and opened existentials inside a member/call result type.
 * `side` is 1 where the result gives a value, -1 where it takes one, and 0 where the type must be exact. */
static const Ty *close_result(TqFile *f, const Ty *t, const Ty *base, const GenSig *in, int side, unsigned depth) {
    if (!t || !has_opened_or_self(t)) return t;
    if (depth > 24u) return NULL;
    if (t->kind == TY_SELF) {
        if (side <= 0) return NULL;
        return base ? instance_of(base) : t->as.inner;
    }
    if (t->kind == TY_OPENED) {
        if (side <= 0) return NULL;
        return t->as.opened.exist;
    }
    if (t->kind == TY_ASSOC) {
        const Ty *red = ty_reduce(f->cx, t, in);
        if (red != t && ty_known(red)) return close_result(f, red, base, in, side, depth + 1u);
        if (side <= 0) return NULL;
        return erase_upper_bound(f, t, in);
    }
    if (t->kind == TY_OPAQUE) {
        if (side <= 0) return NULL;
        return erase_upper_bound(f, t, in);
    }
    if (t->kind == TY_EXIST) {
        if (side <= 0 || has_opened_or_self(t->as.exist.superclass)) return NULL;
        /* Parameterized protocols whose arguments involve an opened type erase to their base protocol. */
        const Dcl *drop_protos[64];
        uint32_t drop_count = 0;
        for (uint32_t i = 0; i < t->as.exist.req_count; ++i) {
            const GenReq *r = &t->as.exist.reqs[i];
            if (!has_opened_or_self(r->type)) continue;
            for (uint32_t p = 0; p < t->as.exist.proto_count && drop_count < 64u; ++p) {
                DclList primaries = {0};
                if (!dcl_primary(f->cx, t->as.exist.protos[p], &primaries)) continue;
                for (uint32_t j = 0; j < primaries.count; ++j) {
                    if (ty_is(r->subject, TY_ASSOC) && r->subject->as.assoc.assoc == primaries.items[j]) {
                        drop_protos[drop_count++] = t->as.exist.protos[p];
                        break;
                    }
                }
            }
        }
        GenReq *kept = ONE_NEW_N(f->cx->scratch, GenReq, t->as.exist.req_count + 1u);
        uint32_t kept_count = 0;
        for (uint32_t i = 0; i < t->as.exist.req_count; ++i) {
            const GenReq *r = &t->as.exist.reqs[i];
            if (has_opened_or_self(r->type)) continue;
            bool drop = false;
            for (uint32_t d = 0; d < drop_count && !drop; ++d) {
                DclList primaries = {0};
                if (!dcl_primary(f->cx, drop_protos[d], &primaries)) continue;
                for (uint32_t j = 0; j < primaries.count && !drop; ++j)
                    drop = ty_is(r->subject, TY_ASSOC) && r->subject->as.assoc.assoc == primaries.items[j];
            }
            if (!drop) kept[kept_count++] = *r;
        }
        const Ty *res = ty_exist(f->cx, t->as.exist.protos, t->as.exist.proto_count, t->as.exist.superclass,
                                 t->as.exist.any_object, kept, kept_count);
        return ty_known(res) ? res : NULL;
    }
    if (t->kind == TY_EXIST_META) {
        const Ty *inner = close_result(f, t->as.inner, base, in, side, depth + 1u);
        return inner ? ty_metatype(f->cx, inner) : NULL;
    }
    if (t->kind == TY_METATYPE) {
        const Ty *inner = close_result(f, t->as.inner, base, in, side, depth + 1u);
        if (!inner) return NULL;
        const bool was_exist = t->as.inner->kind == TY_EXIST || t->as.inner->kind == TY_EXIST_META;
        return was_exist ? ty_metatype_exact(f->cx, inner) : ty_metatype(f->cx, inner);
    }
    if (t->kind == TY_REF) {
        const Ty *inner = close_result(f, t->as.ref.type, base, in, side, depth + 1u);
        return inner ? ty_ref(f->cx, t->as.ref.kind, inner) : NULL;
    }
    if (t->kind == TY_TUPLE) {
        TyElem *elems = ONE_NEW_N(f->cx->scratch, TyElem, t->as.tuple.count + 1u);
        for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
            elems[i] = t->as.tuple.elems[i];
            if (!(elems[i].type = close_result(f, elems[i].type, base, in, side, depth + 1u))) return NULL;
        }
        return ty_tuple(f->cx, elems, t->as.tuple.count);
    }
    if (t->kind == TY_FUNC) {
        TyFunc fn = t->as.func;
        if (has_opened_or_self(fn.global_actor)) return NULL;
        TyParam *params = ONE_NEW_N(f->cx->scratch, TyParam, fn.param_count + 1u);
        for (uint32_t i = 0; i < fn.param_count; ++i) {
            params[i] = fn.params[i];
            const int pside = params[i].own == TY_OWN_INOUT ? 0 : -side;
            if (!(params[i].type = close_result(f, params[i].type, base, in, pside, depth + 1u))) return NULL;
        }
        fn.params = params;
        if (!(fn.result = close_result(f, fn.result, base, in, side, depth + 1u))) return NULL;
        if (fn.thrown && !(fn.thrown = close_result(f, fn.thrown, base, in, side, depth + 1u))) return NULL;
        return ty_func(f->cx, &fn);
    }
    if (t->kind == TY_NOMINAL) {
        const Ty *wrapped = ty_wrapped(f->cx, t);
        if (wrapped) {
            const Ty *inner = close_result(f, wrapped, base, in, side, depth + 1u);
            return inner ? ty_optional(f->cx, inner) : NULL;
        }
        const Dcl *decl = ty_decl(t);
        const bool is_array = decl == dcl_known(f->cx, DCL_K_ARRAY);
        const bool is_dict = decl == dcl_known(f->cx, DCL_K_DICTIONARY);
        const Ty **args = ONE_NEW_N(f->cx->scratch, const Ty *, t->as.nominal.arg_count + 1u);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i) {
            int arg_side = is_array || (is_dict && i == 1u) ? side : 0;
            if (!(args[i] = close_result(f, t->as.nominal.args[i], base, in, arg_side, depth + 1u))) return NULL;
        }
        return ty_nominal(f->cx, decl, args, t->as.nominal.arg_count);
    }
    return NULL;
}

static const Ty *tq_result_of_in(TqFile *f, const Ty *t, const Ty *base, const GenSig *in) {
    if (!t || !has_opened_or_self(t)) return t;
    const Ty *closed = close_result(f, t, base, in, 1, 0);
    return closed ? closed : TQ_UNKNOWN(f, "Self or an opened type inside another type");
}

/* A Self that stands in a type argument is that of the code here, and stays. */
static const Ty *result_through(TqFile *f, const Dcl *d, const Ty *t, const Ty *base, const GenSig *in) {
    const Ty *declared = d ? dcl_type(f->cx, d) : NULL;
    const bool of_place = t && !(t->flags & TY_HAS_OPENED) && ty_known(declared) && !(declared->flags & TY_HAS_SELF);
    return of_place ? t : tq_result_of_in(f, t, base, in);
}

const Ty *tq_result_of(TqFile *f, const Ty *t, const Ty *base) {
    return tq_result_of_in(f, t, base, NULL);
}

/* ---- Optional chains ---- */

static const AstExpr *chain_base(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_MEMBER: return e->as.member.base;
        case EXPR_CALL: case EXPR_SUBSCRIPT: return e->as.call.callee;
        case EXPR_FORCE_UNWRAP: return e->as.unary.inner;
        case EXPR_SPECIALIZE: return e->as.specialize.base;
        case EXPR_ASSIGN: return e->as.op_expr.lhs;
        default: return NULL;
    }
}

static bool has_chain(TqFile *f, TqNode *n) {
    if (!n->chain) {
        const AstExpr *base = chain_base(n->expr);
        TqNode *b = base ? tq_node(f, base) : NULL;
        const bool here = n->expr->kind == EXPR_OPTIONAL_CHAIN && !tq_is_written_type(f, n);
        n->chain = here || (b && has_chain(f, b)) ? 2 : 1;
    }
    return n->chain == 2;
}

/* The chain goes on in the parent, so that the Optional is added there. */
static bool chain_goes_on(const TqNode *n) {
    if (n->stands_for) n = n->stands_for;
    return n->parent && (chain_base(n->parent->expr) == n->expr || n->parent->expr->kind == EXPR_OPTIONAL_CHAIN);
}

static const Ty *lift(TqFile *f, TqNode *n, const Ty *t) {
    if (!t || !has_chain(f, n) || chain_goes_on(n) || ty_wrapped(f->cx, t)) return t;
    return ty_optional(f->cx, t);
}

/* ---- Members ---- */

/* The checker may name the requirement where the type has its own member, or the default where there is a
 * requirement. */
static const Dcl *requirement_like(TqFile *f, const Dcl *d) {
    DclList all = {0};
    const Dcl *proto = dcl_nominal(f->cx, d);
    if (!dcl_lookup(f->cx, proto, d->name, &all)) return NULL;
    const Ty *type = dcl_type(f->cx, d);
    const DclParam *mine = NULL, *theirs = NULL;
    uint32_t count = 0, other = 0;
    bool has_params = d->kind != DCL_VAR && dcl_params(f->cx, d, &mine, &count);
    for (uint32_t i = 0; i < all.count; ++i) {
        const Dcl *r = all.items[i];
        if (!r->parent || r->parent->kind != DCL_PROTOCOL || r->kind != d->kind) continue;
        if (((r->flags ^ d->flags) & DCL_F_STATIC) || ast_fixity(r->ast) != ast_fixity(d->ast)) continue;
        if (!ty_known(type) || dcl_type(f->cx, r) != type) continue;
        bool same = !has_params || (dcl_params(f->cx, r, &theirs, &other) && other == count);
        for (uint32_t k = 0; same && has_params && k < count; ++k) same = sv_eq(mine[k].label, theirs[k].label);
        if (same) return r;
    }
    return NULL;
}

/* Measured: an operator that a protocol requires is called through the conformance, unless the type or a superclass
 * has one of its own for as many operands. A named member is not: there the default is called itself. */
static bool calls_requirement(TqFile *f, const Dcl *d, const Ty *inst, const GenSig *in, bool *known) {
    TqDcls own = {0};
    const DclParam *params;
    uint32_t wanted = 0, count = 0;
    if (!dl_is_operator(d)) return false;
    *known = tq_reachable(f, inst, in, d->name, false, &own) && dcl_params(f->cx, d, &params, &wanted);
    for (uint32_t i = 0; *known && i < own.count; ++i) {
        *known = dcl_params(f->cx, own.items[i], &params, &count);
        if (count == wanted && ast_fixity(own.items[i]->ast) == ast_fixity(d->ast)) return false;
    }
    return *known;
}

static const TqNode *callee_of(const TqNode *n);

static bool omits_param(TqFile *f, const TqNode *n, const Dcl *d) {
    const TqNode *call = n->expr && n->expr->kind == EXPR_CALL ? n : callee_of(n);
    if (!call || !call->expr || call->expr->kind != EXPR_CALL) return false;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, d, &params, &count)) return false;
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, call->expr);
    if (r && r->parameter_count == count) {
        bool *seen = ONE_NEW_N(f->cx->scratch, bool, count + 1u);
        for (uint32_t i = 0; i < r->argument_count; ++i)
            if (r->argument_to_parameter[i] < count) seen[r->argument_to_parameter[i]] = true;
        for (uint32_t i = 0; i < count; ++i)
            if (!seen[i] && params[i].def != DCL_DEF_NONE) return true;
        return false;
    }
    const uint32_t written = call->expr->as.call.arg_count + call->expr->as.call.trailer_count;
    if (written >= count) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (params[i].def != DCL_DEF_NONE) return true;
    return false;
}

static const Dcl *member_for_base(TqFile *f, const TqNode *n, const Dcl *d, const Ty *inst, const GenSig *in, bool *direct) {
    const Dcl *nominal = dcl_nominal(f->cx, d);
    *direct = false;
    if (!nominal || nominal->kind != DCL_PROTOCOL || !inst) return d;
    bool requirement = d->parent && d->parent->kind == DCL_PROTOCOL;
    if (!ty_decl(inst) || inst->kind == TY_EXIST) {
        const Dcl *r = requirement ? d : omits_param(f, n, d) ? NULL : requirement_like(f, d);
        *direct = !r;
        return r ? r : d;
    }
    if (!requirement) {
        *direct = true;
        return d;
    }
    const Conf *conf = NULL;
    if (ty_conforms(f->cx, inst, nominal, in, &conf) != TY_YES) return TQ_UNKNOWN(f, "a conformance is not known");
    bool known = true;
    if (calls_requirement(f, d, inst, in, &known)) return d;
    if (!known) return TQ_UNKNOWN(f, "the operators of a type are not known");
    while (conf && conf->kind == CONF_INHERITED) conf = conf->base;
    if (!conf || conf->kind != CONF_CONCRETE) return TQ_UNKNOWN(f, "a conformance without a place");
    if (dcl_foreign(f->cx, nominal) && dcl_foreign(f->cx, conf->stated->type)) return d;   /* the same message */
    DclWitness w = {0};
    if (!dcl_witness(f->cx, conf->stated, d, &w) || !w.decl)
        return tq_unknown_dcl(f, d, "the member behind a requirement is not known");
    const Dcl *owner = dcl_nominal(f->cx, w.decl);
    *direct = owner && owner->kind == DCL_PROTOCOL;
    return w.decl;
}

static bool is_static_member(const Dcl *d) {
    return (d->flags & DCL_F_STATIC) || d->kind == DCL_INIT || d->kind == DCL_CASE || dcl_is_type(d) ||
           d->kind == DCL_TYPEALIAS || d->kind == DCL_PROTOCOL;
}

static const TqNode *callee_of(const TqNode *n);

/* Distinguish `Root.perform(sel)` / `(Selector?) -> ... = Root.perform` (class-object method) from
 * `Root.perform(obj)` / `(Root) -> (Selector?) -> ... = Root.perform` (curried unbound instance method). */
static bool wants_unbound_root_method(TqFile *f, const TqNode *n, const Dcl *d) {
    const Ty *decl_ty = dcl_type(f->cx, d);
    if (!ty_known(decl_ty) || decl_ty->kind != TY_FUNC) return false;
    const TqNode *call = callee_of(n);
    const TcType *tc = tc_expr_type(f->mod->tc, call ? call->expr : n->expr);
    if (!tc) return false;
    tc = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
    if (call) return tc->kind == TC_TY_FUNC && tq_agrees(f, decl_ty, tc);
    return tc->kind == TC_TY_FUNC && tc->as.func.param_count == 1u && tq_agrees(f, decl_ty, tc->as.func.ret);
}

/* What the reference is looked up in. `value`: the type of the base as an expression. */
bool tq_set_base(TqFile *f, const TqNode *n, TqRef *r, TqBase base, const Ty *value) {
    r->base = base;
    r->base_type = value;
    if (base == TQ_BASE_NONE || base == TQ_BASE_MODULE) return true;
    if (!value) return false;
    const Dcl *nominal = dcl_nominal(f->cx, r->decl);
    const Ty *wrapped = ty_wrapped(f->cx, value);
    /* A T! is forced for the members that Optional lacks; a T? has only those of Optional. */
    if (wrapped && ty_decl(value) != nominal) {
        const Conf *conf = NULL;
        TyAnswer has = nominal && nominal->kind == DCL_PROTOCOL
            ? ty_conforms(f->cx, value, nominal, tq_place_sig(f, n->place), &conf) : TY_NO;
        if (has == TY_CANNOT_TELL) return TQ_NO(f, "whether an Optional has a member of a protocol is not known");
        if (has == TY_NO) r->base_type = value = wrapped;
    }
    bool meta = value->kind == TY_METATYPE || value->kind == TY_EXIST_META;
    const Ty *inst = instance_of(value);
    r->decl = member_for_base(f, n, r->decl, inst, tq_place_sig(f, n->place), &r->direct);
    if (!r->decl) return false;
    if (meta && base != TQ_BASE_SUPER) {
        if (is_static_member(r->decl)) r->base = TQ_BASE_TYPE;
        else if (dl_is_root_class_object_method(f->cx, inst, r->decl) &&
                 !wants_unbound_root_method(f, n, r->decl)) r->base = TQ_BASE_TYPE;
        else r->unbound_method = true;
    }
    nominal = dcl_nominal(f->cx, r->decl);
    /* `==` between two of `any C & P` that C or a class above has: it is asked of that class. */
    const Ty *cls = base == TQ_BASE_TYPE && ty_is(inst, TY_EXIST) && nominal && nominal->kind == DCL_CLASS ? inst->as.exist.superclass : NULL;
    if (cls) r->base_type = ty_metatype(f->cx, cls);
    r->opens_base = inst->kind == TY_EXIST && nominal && nominal->kind == DCL_PROTOCOL;
    return true;
}

/* In a static member of a class `make()` is asked of `self`, which a subclass may be. */
static bool through_self(TqFile *f, const TqNode *n, const TqRef *r) {
    const Ty *self = n->self_var ? tq_var_type(f, n->self_var) : tq_place_self(f, n->place);
    const Dcl *cls = self && self->kind == TY_METATYPE ? ty_decl(self->as.inner) : NULL;
    return cls && cls->kind == DCL_CLASS && !r->unbound_method && (r->decl->flags & DCL_F_STATIC);
}

static bool has_code(const Dcl *d) {
    return d && (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_DEINIT || d->kind == DCL_ACCESSOR);
}

/* Whose `self` it is: closures and functions in a body use that of the member around them. */
static const Dcl *owner_of_self(TqFile *f, const TqPlace *place) {
    for (; place; place = place->outer) {
        const Dcl *owner = tq_place_owner(f, place);
        if (!owner || !dcl_is_local(owner) || dcl_nominal(f->cx, owner)) return owner;
    }
    return NULL;
}

/* Whether values of `t` have the members of `home` as their own. */
static bool has_members_of(TqFile *f, const Ty *t, const Dcl *home, const GenSig *in) {
    const Conf *conf = NULL;
    if (home->kind == DCL_PROTOCOL) return ty_conforms(f->cx, t, home, in, &conf) == TY_YES;
    while (ty_known(t) && ty_decl(t) != home) t = ty_superclass(f->cx, t, in);
    return ty_known(t);
}

/* The type around `t` that has the members of `home`; the arguments of a nested type start with those of the types around
 * it. NULL: it is `t` itself, or none has them. */
static const Ty *type_around(TqFile *f, const Ty *t, const Dcl *home, const GenSig *in) {
    if (!home || !ty_known(t) || has_members_of(f, t, home, in)) return NULL;
    while (t->kind == TY_SELF) t = t->as.inner;
    while (t->kind == TY_NOMINAL) {
        const Dcl *outer = dcl_nominal(f->cx, t->as.nominal.decl);
        const Ty *own = outer ? dcl_self_type(f->cx, outer) : NULL;
        if (!ty_is(own, TY_NOMINAL) || own->as.nominal.arg_count > t->as.nominal.arg_count) return NULL;
        t = ty_nominal(f->cx, outer, t->as.nominal.args, own->as.nominal.arg_count);
        if (has_members_of(f, t, home, in)) return t;
    }
    return NULL;
}

/* Measured: in a member of a class that returns Self, `self` has the type Self too, and in every convenience init of a
 * class that is not final. */
static const Ty *dynamic_self_of(TqFile *f, const TqNode *n, const Ty *self) {
    const Ty *inst = instance_of(self);
    const Dcl *owner = self ? tq_place_owner(f, n->place) : NULL;
    if (owner && owner->kind == DCL_ACCESSOR) owner = owner->parent;
    const Ty *t = owner ? dcl_type(f->cx, owner) : NULL;
    const Dcl *cls = inst ? ty_decl(inst) : NULL;
    if (!cls || cls->kind != DCL_CLASS || !ty_known(t)) return self;
    bool lends = owner->kind == DCL_INIT && (owner->flags & DCL_F_CONVENIENCE) && !(cls->flags & DCL_F_FINAL);
    if (!lends && !(t->flags & TY_HAS_SELF)) return self;
    const Ty *dynamic = ty_dynamic_self(f->cx, inst);
    return self->kind == TY_METATYPE ? ty_metatype(f->cx, dynamic) : dynamic;
}

/* `self` that nobody wrote. */
static bool implicit_self(TqFile *f, const TqNode *n, TqRef *r) {
    if (n->other_self) return TQ_NO(f, "a member needs a written 'self' in this closure, where a local has that name");
    const Ty *self = n->self_var ? tq_var_type(f, n->self_var) : dynamic_self_of(f, n, tq_place_self(f, n->place));
    if (!self) {
        /* An initial value may use static members of its type without having a self. So may a function inside of it. */
        const Dcl *owner = owner_of_self(f, n->place);
        const Dcl *context = owner ? owner->parent : NULL;
        const bool takes_self = r->decl->kind == DCL_FUNC && !is_static_member(r->decl);
        if (!context || (!is_static_member(r->decl) && !takes_self) || !dcl_nominal(f->cx, owner)) return false;
        self = dcl_self_type(f->cx, context);
        if (!ty_known(self)) return TQ_NO(f, "self has no known type here");
        self = ty_metatype(f->cx, self);
    }
    if (is_static_member(r->decl) && self->kind != TY_METATYPE && self->kind != TY_EXIST_META)
        self = ty_metatype(f->cx, self);
    if (is_static_member(r->decl) && self->kind == TY_METATYPE) {
        const Ty *outer = type_around(f, self->as.inner, dcl_nominal(f->cx, r->decl), tq_place_sig(f, n->place));
        if (outer) return tq_set_base(f, n, r, TQ_BASE_TYPE, ty_metatype(f->cx, outer));
    }
    if (!tq_set_base(f, n, r, TQ_BASE_SELF, self)) return false;
    if (r->unbound_method) return r->base = TQ_BASE_TYPE, true;      /* `method` in a static context takes the instance */
    if (n->self_var) r->self = tq_var_dcl(f, n->self_var);
    if (r->base != TQ_BASE_SELF && !through_self(f, n, r)) return true;
    r->base = TQ_BASE_SELF;
    const Dcl *owner = n->self_var ? NULL : owner_of_self(f, n->place);
    if (owner) r->self = dcl_self_param(f->cx, owner);
    return r->self || TQ_NO(f, "the declaration of self is not known");
}

static bool written_base(TqFile *f, const TqNode *n, TqRef *r, const AstExpr *base) {
    const AstExpr *b = tq_strip(base);
    if (b->kind == EXPR_SUPER) {
        if (tq_node(f, b)->self_var) return TQ_NO(f, "stock does not support 'super' where a local has the name 'self'");
        const Ty *self = tq_place_self(f, n->place);
        bool meta = self && self->kind == TY_METATYPE;
        const Ty *super = self ? ty_superclass(f->cx, instance_of(self), tq_place_sig(f, n->place)) : NULL;
        if (!ty_known(super)) return TQ_NO(f, "the superclass is not known");
        return tq_set_base(f, n, r, TQ_BASE_SUPER, meta ? ty_metatype(f->cx, super) : super);
    }
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, b);
    if (d && d->kind == TC_REF_MODULE) return tq_set_base(f, n, r, TQ_BASE_MODULE, NULL);
    return tq_set_base(f, n, r, TQ_BASE_EXPR, type_of(f, base));
}

/* ---- References ---- */

static const TqRef *keep_ref(TqFile *f, const TqRef *r) {
    TqRef *kept = ONE_NEW(f->cx->arena, TqRef);
    *kept = *r;
    return kept;
}

static bool local_ref(TqFile *f, const TqNode *n, const TcDeclRef *d, TqRef *r) {
    TqVar *v = n->var;
    if (!v) {
        const TqGlobal *global = tq_name_get(&f->mod->globals, d->name);
        if (!global || global->count != 1) return TQ_NO(f, "a variable that was not found");
        r->decl = tq_source_decl(f, global->decl, d->name);
        return r->decl != NULL;
    }
    /* Both have to mean the same variable at every use of it. */
    if (!v->symbol) v->symbol = d->binding;
    if (v->symbol != d->binding || (d->declaration && v->kind == TQ_VAR_BINDING && v->decl != d->declaration))
        return TQ_NO(f, "the checker means another variable of that name");
    r->decl = tq_var_dcl(f, v);
    return r->decl != NULL;
}

static bool type_ref(TqFile *f, const TqNode *n, const TcDeclRef *d, TqRef *r) {
    if (d->declaration) {
        r->decl = tq_source_decl(f, d->declaration, d->name);
        return r->decl != NULL;
    }
    const Ty *t = instance_of(type_of(f, n->expr));
    r->decl = t ? ty_decl(t) : NULL;
    return r->decl || TQ_NO(f, "the declaration of a type is not known");
}

static bool find_decl(TqFile *f, const TcDeclRef *d, TqUse *use, TqRef *r) {
    r->decl = d->declaration ? tq_source_decl(f, d->declaration, d->name) : tq_library_decl(f, d, use);
    return r->decl != NULL;
}

static bool is_member_kind(TcDeclRefKind k) {
    return k == TC_REF_PROPERTY || k == TC_REF_METHOD || k == TC_REF_INIT || k == TC_REF_CASE || k == TC_REF_SUBSCRIPT;
}

static const TqNode *callee_of(const TqNode *n) {
    const TqNode *p = n->parent;
    while (p && (p->expr->kind == EXPR_SPECIALIZE || tq_is_labelled_name(p->expr) ||
                 (p->expr->kind == EXPR_TUPLE && tq_strip(p->expr) == tq_strip(n->expr))))
        p = p->parent;
    return p && p->expr->kind == EXPR_CALL && tq_strip(p->expr->as.call.callee) == tq_strip(n->expr) ? p : NULL;
}

/* Measured: in a method of a class that returns Self, the place of a returned value wants Self. `.init()` there is
 * `Self.init()`, and `a ? .init() : b` is a Self. The checker writes the class for both. */
static const Ty *returned_self(TqFile *f, const TqNode *n, const Ty *t) {
    if (!t || !n->place || n->place->closure) return t;
    while (n->parent && ((n->role == TQ_ROLE_BRANCH && n->parent->expr->kind == EXPR_TERNARY) ||
                         (n->parent->expr->kind == EXPR_TRY && !sv_eq_cstr(n->parent->expr->as.try_expr.qualifier, "?"))))
        n = n->parent;
    if (n->role != TQ_ROLE_RESULT) return t;
    const Dcl *cls = ty_decl(ty_wrapped(f->cx, t) ? ty_wrapped(f->cx, t) : t);
    const Ty *want = cls && cls->kind == DCL_CLASS ? tq_place_result(f, n->place) : NULL;
    if (!want || !(want->flags & TY_HAS_SELF)) return t;
    const Ty *wrapped = ty_wrapped(f->cx, want), *have = ty_wrapped(f->cx, t);
    const Ty *self = wrapped ? wrapped : want;
    if (self->kind != TY_SELF || self->as.inner != (have ? have : t)) return t;
    return have ? ty_optional(f->cx, self) : self;
}

static bool own_init(TqFile *f, const Ty *made, TqRef *r);
static const Ty *makes(TqFile *f, const Dcl *d, const Ty *init, const Ty *made);
static bool is_ambiguous_self(const char *why);

/* The base that `n` is written with. NULL: implicit self or none. */
static const AstExpr *written_base_of(const AstExpr *e) { return e->kind == EXPR_MEMBER ? e->as.member.base : NULL; }

static const Ty *specialized(TqFile *f, const TqNode *n);

/* Recover the expected type for an argument of a specialized type initializer while that call is still being resolved. */
static const Ty *arg_want_from_specialized_call(TqFile *f, const TqNode *site) {
    const TqNode *p = site->parent;
    if (site->role != TQ_ROLE_ARG || !p || p->expr->kind != EXPR_CALL || p->call) return NULL;
    const AstExpr *pe = p->expr;
    const AstExpr *callee_e = tq_strip(pe->as.call.callee);
    if (!callee_e || callee_e->kind != EXPR_SPECIALIZE) return NULL;
    const TqNode *cn = tq_node(f, callee_e);
    const Ty *made_owner = cn ? specialized(f, cn) : NULL;
    const Dcl *decl = made_owner ? ty_decl(made_owner) : NULL;
    if (!decl) return NULL;
    const Substs *subs = ty_nominal_substs(f->cx, made_owner, tq_place_sig(f, p->place));
    if (!subs) return NULL;
    DclList inits = {0};
    if (!dcl_lookup(f->cx, decl, sv_from_cstr("init"), &inits)) return NULL;
    const DclParam *hit_params = NULL;
    uint32_t hit_count = 0;
    uint32_t matches = 0;
    for (uint32_t i = 0; i < inits.count; ++i) {
        const Dcl *d = inits.items[i];
        const DclParam *params = NULL;
        uint32_t count = 0;
        if (d->kind != DCL_INIT || !dcl_params(f->cx, d, &params, &count)) continue;
        if (pe->as.call.arg_count != count || site->index >= count) continue;
        bool labels_ok = true;
        for (uint32_t k = 0; k < count; ++k) {
            StrView al = pe->as.call.args[k].label;
            StrView pl = params[k].label;
            if (!sv_eq(al.len ? al : sv_from_cstr("_"), pl.len ? pl : sv_from_cstr("_"))) {
                labels_ok = false;
                break;
            }
        }
        if (!labels_ok) continue;
        hit_params = params;
        hit_count = count;
        matches++;
    }
    if (matches != 1 || site->index >= hit_count) return NULL;
    const Ty *pty = hit_params[site->index].type;
    return pty ? ty_subst(f->cx, pty, subs, tq_place_sig(f, p->place)) : NULL;
}

/* `n`: the name, member or `.member`. `d`: what the checker found for it. */
static bool resolve_ref(TqFile *f, const TqNode *n, const TcDeclRef *d, const TcCallResolution *call,
                        const AstExpr *whole, TqRef *r) {
    const AstExpr *e = n->expr;
    const AstExpr *base = written_base_of(e);
    if (d->kind == TC_REF_VAR && d->origin == TC_ORIGIN_SOURCE && (n->var || !d->declaration))
        return local_ref(f, n, d, r);
    if (d->kind == TC_REF_TYPE) {
        if (!type_ref(f, n, d, r)) return false;
        if (base) r->base = TQ_BASE_TYPE;
        return true;
    }
    const Ty *value = NULL;
    if (e->kind == EXPR_IMPLICIT_MEMBER) {
        const TqNode *used = callee_of(n);
        const TqNode *site = used ? used : n;
        const TcType *base_tc = tc_implicit_member_base(f->mod->tc, e);
        value = returned_self(f, site, tq_type_of(f, base_tc, n->place));
        if (!value && is_ambiguous_self(f->why)) {
            const char *why = f->why;
            const Ty *want = arg_want_from_specialized_call(f, site);
            if (!want) want = tq_expr_want(f, (TqNode *)(uintptr_t)site);
            while (want && ty_wrapped(f->cx, want) && (!base_tc || base_tc->kind != TC_TY_OPTIONAL))
                want = ty_wrapped(f->cx, want);
            if (want && base_tc && tq_agrees(f, want, base_tc)) value = want;
            else f->why = why;
        }
        if (!value) return false;
    } else if (base && tq_strip(base)->kind != EXPR_SUPER) {
        const TcDeclRef *b = tc_expr_decl(f->mod->tc, tq_strip(base));
        value = b && b->kind == TC_REF_MODULE ? NULL : instance_of(type_of(f, base));
        if (!value && !(b && b->kind == TC_REF_MODULE)) return false;
    }
    const AstExpr *labelled = !whole && n->parent && tq_is_labelled_name(n->parent->expr) ? n->parent->expr : NULL;
    TqUse use = {.name = d->name, .kind = d->kind, .is_static = d->is_static, .base = value, .call = call,
                 .args = whole ? whole->as.call.args : labelled ? labelled->as.call.args : NULL,
                 .arg_count = whole ? whole->as.call.arg_count : labelled ? labelled->as.call.arg_count : 0,
                 .whole = whole ? whole : e, .place = n->place};
    if (d->origin == TC_ORIGIN_BUILTIN) use.is_static = -1;
    if (!find_decl(f, d, &use, r)) return false;
    /* Members of a type in a body do not see the variables around it, whatever the checker says. */
    if (d->kind == TC_REF_VAR && d->declaration && !n->var && has_code(r->decl->parent))
        return TQ_NO(f, "the checker means a variable of another body");
    bool ok = e->kind == EXPR_IMPLICIT_MEMBER ? tq_set_base(f, n, r, TQ_BASE_TYPE, ty_metatype(f->cx, value))
              : base                          ? written_base(f, n, r, base)
              : is_member_kind(d->kind)       ? implicit_self(f, n, r)
                                              : true;
    if (!ok) return false;
    return tq_substs(f, r->decl, instance_of(r->base_type), call, call ? whole : e, n->place, &r->subs);
}

static bool is_operator_name(const AstExpr *e) {
    return e->kind == EXPR_IDENT && lexer_is_operator_name(e->as.ident.name);
}

static bool operator_value_found(TqFile *f, const TqNode *n, const Dcl *found, const Ty *want, TqRef *out) {
    OneCx *cx = f->cx;
    const GenSig *sig = NULL, *in = tq_place_sig(f, n->place);
    if (!dcl_sig(cx, found, &sig)) return false;
    const Ty *declared = dcl_type(cx, found);
    if (!ty_known(declared) || declared->kind != TY_FUNC || declared->as.func.param_count != want->as.func.param_count)
        return false;
    const uint32_t params = sig ? sig->param_count : 0;
    const Ty **types = ONE_NEW_N(cx->scratch, const Ty *, params + 1u);
    for (uint32_t i = 0; i < want->as.func.param_count; ++i) {
        const TyParam *p = &declared->as.func.params[i];
        const Ty *pt = p->autoclosure && p->type->kind == TY_FUNC ? p->type->as.func.result : p->type;
        (void)tq_match(pt, want->as.func.params[i].type, sig, types);
    }
    (void)tq_match(declared->as.func.result, want->as.func.result, sig, types);
    for (uint32_t i = 0; i < params; ++i)
        if (!types[i]) return false;
    const Substs *subs = sig ? ty_substs(cx, sig, types, in) : NULL;
    if (sig && (!subs || !tq_holds(cx, sig, subs, in, true))) return false;
    out->decl = found;
    out->subs = subs;
    const Dcl *owner = found->parent && found->parent->kind != DCL_MODULE ? found->parent : NULL;
    if (!owner) return true;
    const Ty *self = dcl_self_type(cx, owner);
    self = ty_known(self) ? ty_subst(cx, self, subs, in) : NULL;
    if (!ty_known(self)) return false;
    out->base = TQ_BASE_TYPE;
    out->base_type = ty_metatype(cx, self);
    return true;
}

/* `+` as a value: the operator for the parameters of the function type that the place wants. Where the checker names no
 * declaration, the one for exactly these types is meant: any other needs a conversion. Only a superclass costs nothing. */
static const TqRef *operator_value(TqFile *f, TqNode *n) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    const Dcl *found = d && d->declaration ? tq_source_decl(f, d->declaration, d->name) : NULL;
    TqNode *place = tq_around_parens(n);
    /* Joining function-valued branches asks each operator for its type.
     * Read their common context without querying the join in progress. */
    while (place->role == TQ_ROLE_BRANCH && place->parent && place->parent->expr->kind == EXPR_TERNARY)
        place = tq_around_parens(place->parent);
    const Ty *want = tq_expr_want(f, place);
    if (!want) return NULL;
    while (ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    if (want->kind != TY_FUNC || !want->as.func.param_count || want->as.func.param_count > 2)
        return TQ_UNKNOWN(f, "an operator where no function is wanted");
    TqRef r = {0};
    if (found && operator_value_found(f, n, found, want, &r)) return keep_ref(f, &r);
    const Ty *unpacked = NULL;
    if (want->as.func.param_count == 1 && want->as.func.params[0].own != TY_OWN_INOUT &&
        !want->as.func.params[0].variadic && !want->as.func.params[0].isolated) {
        const Ty *pt = want->as.func.params[0].type;
        if (pt && pt->kind == TY_TUPLE && pt->as.tuple.count == 2) {
            TyFunc two = want->as.func;
            TyParam ps[2] = {{.type = pt->as.tuple.elems[0].type}, {.type = pt->as.tuple.elems[1].type}};
            two.params = ps;
            two.param_count = 2;
            unpacked = ty_func(f->cx, &two);
            if (found && operator_value_found(f, n, found, unpacked, &r)) return keep_ref(f, &r);
        }
    }
    const Ty *operands[2] = {NULL, NULL};
    for (uint32_t i = 0; i < want->as.func.param_count; ++i) {
        operands[i] = want->as.func.params[i].type;
        if (!found && ty_is_class(f->cx, operands[i], tq_place_sig(f, n->place)) &&
            tq_name_get(&f->mod->operators, n->expr->as.ident.name))
            return TQ_UNKNOWN(f, "an operator that the module declares as well");
    }
    const char *saved_why = f->why;
    if (!tq_find_operator(f, n, operands, want->as.func.param_count, true, &r)) {
        if (!unpacked) return NULL;
        f->why = saved_why;
        const Ty *pair[2] = {unpacked->as.func.params[0].type, unpacked->as.func.params[1].type};
        for (uint32_t i = 0; i < 2; ++i)
            if (!found && ty_is_class(f->cx, pair[i], tq_place_sig(f, n->place)) &&
                tq_name_get(&f->mod->operators, n->expr->as.ident.name))
                return TQ_UNKNOWN(f, "an operator that the module declares as well");
        if (!tq_find_operator(f, n, pair, 2, true, &r)) return NULL;
    }
    if (found && found != r.decl) return TQ_UNKNOWN(f, "the checker means another operator");
    return keep_ref(f, &r);
}

bool tq_is_selector(const AstExpr *e) {
    return e->kind == EXPR_POUND_EXPR && sv_eq_cstr(e->as.pound.name, "#selector") && e->as.pound.arg_count == 1;
}

/* A bare selector may name a method that has Swift-only overloads. A selector needs the
 * declaration alone. Do not infer a method value or apply default arguments here. */
static const Dcl *bare_selector_method(TqFile *f, const TqNode *n) {
    const AstExpr *e = n->expr;
    if ((e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER) || n->var || n->other_self) return NULL;
    const TcDeclRef *ref = tc_expr_decl(f->mod->tc, e);
    if (ref && ref->kind != TC_REF_NONE) return NULL;
    const Dcl *scope = tq_place_owner(f, n->place);
    if (!scope) return NULL;
    const AstExpr *base = written_base_of(e);
    if (e->kind == EXPR_MEMBER && !base) return NULL;
    const Ty *self = base ? type_of(f, base) : tq_place_self(f, n->place);
    const Ty *inst = instance_of(self);
    if (ty_is(inst, TY_SELF)) inst = inst->as.inner;
    if (!ty_is(inst, TY_NOMINAL) || ty_decl(inst)->kind != DCL_CLASS || ty_decl(inst)->image) return NULL;
    const StrView name = base ? e->as.member.member.name : e->as.ident.name;
    DclList members = {0};
    if (!dcl_lookup(f->cx, ty_decl(inst), name, &members)) return NULL;
    const Dcl *found = NULL;
    for (uint32_t i = 0; i < members.count; ++i) {
        const Dcl *d = members.items[i];
        if (d->kind != DCL_FUNC || !dcl_sees(d, scope)) continue;
        const DclParam *params = NULL;
        uint32_t count = 0;
        if (!dcl_params(f->cx, d, &params, &count)) return NULL;
        if (count && !(d->flags & DCL_F_OBJC)) continue;
        if (found || count || !(d->flags & DCL_F_OBJC) || (d->flags & (DCL_F_STATIC | DCL_F_UNAVAILABLE))) return NULL;
        found = d;
    }
    return found;
}

/* `#selector(x.name)`: the method, also behind `as`, or with `getter:` and `setter:` the accessor of the property. */
static const TqRef *selector_ref(TqFile *f, const AstExpr *e) {
    const AstCallArg *arg = &e->as.pound.args[0];
    const AstExpr *named = tq_strip(arg->value);
    while (named->kind == EXPR_CAST && sv_eq_cstr(named->as.cast.op, "as")) named = tq_strip(named->as.cast.expr);
    TqNode *n = tq_node(f, named);
    if (n && !arg->label.len && named == tq_strip(arg->value)) {
        const Dcl *method = bare_selector_method(f, n);
        if (method) return keep_ref(f, &(TqRef){.decl = method});
    }
    const TqRef *r = n ? tq_expr_ref(f, n) : TQ_UNKNOWN(f, "an expression outside of every body");
    if (!r) return NULL;
    const Dcl *d = r->decl;
    if (!arg->label.len)
        return d->kind == DCL_FUNC || d->kind == DCL_INIT ? r : TQ_UNKNOWN(f, "the selector of something that is no method");
    if (d->kind != DCL_VAR) return TQ_UNKNOWN(f, "the accessor of something that is no property");
    TqRef own = *r;
    own.decl = dcl_accessor(f->cx, d, sv_eq_cstr(arg->label, "getter") ? DCL_GET : DCL_SET);
    return own.decl ? keep_ref(f, &own) : TQ_UNKNOWN(f, "a property lacks the accessor that a selector names");
}

/* `x.name` found by a subscript(dynamicMember:): that subscript, as it was checked. */
static const TqCall *dynamic_use(TqFile *f, const AstExpr *e, const AstExpr **made) {
    *made = tc_replaced(f->mod->tc, e, NULL);
    TqNode *n = *made ? tq_node(f, *made) : NULL;
    return n ? tq_expr_call(f, n) : *made ? TQ_UNKNOWN(f, "an expression outside of every body") : NULL;
}

static const TqRef *dynamic_ref(TqFile *f, const TqCall *c, const AstExpr *made) {
    if (!c) return NULL;
    TqRef r = c->callee;
    r.dynamic = made;
    return keep_ref(f, &r);
}

static bool is_bare_any_object(const Ty *t) {
    if (ty_is(t, TY_OPENED)) t = t->as.opened.exist;
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

/* With no static declaration for an AnyClass method the checker may leave its result unknown.
 * Only continue a chain of member calls we recovered from that dynamic lookup. */
static bool from_dynamic_class(TqFile *f, const AstExpr *base) {
    for (const AstExpr *e = tq_strip(base); e && e->kind == EXPR_CALL; ) {
        const AstExpr *member = tq_strip(e->as.call.callee);
        if (!member || member->kind != EXPR_MEMBER) return false;
        const TcDeclRef *checked = tc_expr_decl(f->mod->tc, e);
        if (checked && checked->kind != TC_REF_NONE) return false;
        TqNode *at = tq_node(f, e);
        const TqCall *call = at ? tq_expr_call(f, at) : NULL;
        if (!call || call->kind != TQ_CALL_FUNC) return false;
        const Ty *receiver = call->callee.base_type;
        if (ty_is(receiver, TY_EXIST_META) && is_bare_any_object(receiver->as.inner)) return true;
        e = tq_strip(member->as.member.base);
    }
    return false;
}

/* Dynamic @objc member lookup on bare `AnyObject` / `AnyClass` when the checker has no declaration. */
static bool find_any_object_member(TqFile *f, TqNode *n, const TqNode *call, TqRef *out) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_MEMBER) return false;
    const AstExpr *base = e->as.member.base;
    if (!base || tq_strip(base)->kind == EXPR_SUPER) return false;
    SdkImage *img = dcl_sdk_image(f->cx);
    if (!img) return false;
    const Ty *base_ty = type_of(f, base);
    if (!base_ty) return false;
    if (!is_bare_any_object(instance_of(base_ty)))
        return call && ty_is(base_ty, TY_NOMINAL) && from_dynamic_class(f, base) &&
               tq_method_on_result(f, n, call->expr, base_ty, out);
    const bool want_static = base_ty->kind == TY_METATYPE || base_ty->kind == TY_EXIST_META;
    const SdkIds ids = sdk_members_anywhere(img, e->as.member.member.name);
    if (!ids.count) return false;
    const uint32_t arg_count = call ? call->expr->as.call.arg_count + call->expr->as.call.trailer_count : 0;
    const Dcl *best = NULL;
    bool best_is_class = false;
    for (uint32_t i = 0; i < ids.count; ++i) {
        const Dcl *d = dcl_image_decl(f->cx, ids.ids[i]);
        if (!d || (d->flags & DCL_F_UNAVAILABLE)) continue;
        if (d->kind != DCL_FUNC && d->kind != DCL_VAR) continue;
        if (((d->flags & DCL_F_STATIC) != 0) != want_static) continue;
        const Dcl *owner = d->parent;
        if (!owner || (owner->kind != DCL_CLASS && owner->kind != DCL_PROTOCOL)) continue;
        if (!((d->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) || dcl_foreign(f->cx, d))) continue;
        if (!dcl_imports_home_of(f->cx, f->cx->file, d)) continue;
        const Ty *dty = dcl_type(f->cx, d);
        if (!ty_known(dty)) continue;
        if (call) {
            if (d->kind != DCL_FUNC || !ty_is(dty, TY_FUNC)) continue;
            if (dty->as.func.param_count != arg_count || !tq_labels_fit(f, d, call->expr)) continue;
        }
        const bool is_class = owner->kind == DCL_CLASS;
        if (!best || (is_class && !best_is_class)) {
            best = d;
            best_is_class = is_class;
        }
    }
    if (!best) return false;
    *out = (TqRef){.decl = best, .base = TQ_BASE_EXPR, .base_type = base_ty};
    return true;
}

/* The checker records the same function on the name and on the
 * compatibility wrapper. Only the call supplies its substitutions. */
static bool recovered_function_name(const TqFile *f, const TqNode *n) {
    if (!n || n->expr->kind != EXPR_SPECIALIZE || f->cx->options->language_mode != 5) return false;
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    const AstExpr *name = n->expr->as.specialize.base;
    return d && (d->kind == TC_REF_FUNC || d->kind == TC_REF_METHOD ||
                 (d->kind == TC_REF_INIT && name->kind == EXPR_MEMBER && sv_eq_cstr(name->as.member.member.name, "init")));
}

static const TqRef *find_ref(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (tq_is_selector(e)) return selector_ref(f, e);
    if (e->kind == EXPR_SPECIALIZE) {
        TqNode *base = tq_node(f, tq_strip(e->as.specialize.base));
        return base ? tq_expr_ref(f, base) : NULL;
    }
    if (e->kind == EXPR_UNSAFE) {
        TqNode *inner = tq_node(f, tq_strip(e->as.unary.inner));
        return inner ? tq_expr_ref(f, inner) : NULL;
    }
    if (e->kind == EXPR_SELF) {
        const TcDeclRef *sd = tc_expr_decl(f->mod->tc, e);
        if (!sd || sd->kind != TC_REF_METHOD) {
            /* A local default may be used where another binding shadows the self at its declaration. */
            const TqPlace *p = n->place;
            while (p && p->closure) p = p->outer;
            const Dcl *owner = !n->var && p && p->is_default && p->outer ? owner_of_self(f, p) : NULL;
            TqRef r = {.decl = n->var ? tq_var_dcl(f, n->var) : has_code(owner) ? dcl_self_param(f->cx, owner) : NULL};
            if (r.decl) return keep_ref(f, &r);
        }
    }
    if (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER && e->kind != EXPR_IMPLICIT_MEMBER && e->kind != EXPR_SELF)
        return TQ_UNKNOWN(f, "not a name");
    if (is_operator_name(e)) return operator_value(f, n);
    const AstExpr *made = NULL;
    const TqCall *dynamic = e->kind == EXPR_MEMBER ? dynamic_use(f, e, &made) : NULL;
    if (made) return dynamic_ref(f, dynamic, made);
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    if (!d || d->kind == TC_REF_NONE) {
        TqRef found = {0};
        if (find_any_object_member(f, n, callee_of(n), &found)) return keep_ref(f, &found);
        const StrView name = e->kind == EXPR_IDENT ? e->as.ident.name : e->kind == EXPR_MEMBER ? e->as.member.member.name : sv_from_cstr("behind a dot");
        return TQ_UNKNOWN(f, one_printf(f->cx->arena, "the checker does not say what the name %.*s refers to", (int)name.len, name.ptr));
    }
    if (d->kind == TC_REF_TUPLE_ELEMENT || d->kind == TC_REF_SELF) return TQ_UNKNOWN(f, "a use without a declaration");
    if (d->kind == TC_REF_MODULE) {
        TqRef r = {.decl = dcl_module(f->cx, d->name)};
        return r.decl ? keep_ref(f, &r) : TQ_UNKNOWN(f, "a module is not known");
    }
    const TqNode *use = recovered_function_name(f, n->parent) ? n->parent : n;
    TqNode *call = (TqNode *)(uintptr_t)callee_of(use);
    if (call && d->kind != TC_REF_TYPE && d->kind != TC_REF_VAR && d->kind != TC_REF_PROPERTY) {
        const TqCall *c = tq_expr_call(f, call);
        return c && c->kind == TQ_CALL_FUNC ? &c->callee : NULL;
    }
    TqRef r = {0};
    if (!resolve_ref(f, n, d, NULL, NULL, &r)) return NULL;
    if (r.decl->kind == DCL_INIT) {
        const Dcl *found = r.decl;
        const Ty *own = instance_of(r.base_type);
        if (own && own->kind == TY_SELF) own = own->as.inner;
        if (own && (!own_init(f, own, &r) ||
                    (r.decl != found && !tq_substs(f, r.decl, own, NULL, e, n->place, &r.subs))))
            return NULL;
    }
    return keep_ref(f, &r);
}

/* The checker looks for members in what any file of the module imports. With the feature MemberImportVisibility only the
 * imports of this file count. If they have what it found, then nothing else that they have is better. */
static bool may_be_seen(TqFile *f, const Dcl *d) {
    if (f->mod != tq_module(f->cx)) return true;     /* a body of another module: the options of this one say nothing about it */
    return !d || !one_feature(f->cx->options, "MemberImportVisibility") || dcl_imports_home_of(f->cx, f->cx->file, d) ||
           TQ_NO(f, "a member of a module that this file does not import");
}

const TqRef *tq_expr_ref(TqFile *f, TqNode *n) {
    if (n->ref_state == TQ_BUSY) return TQ_UNKNOWN(f, "a use that depends on itself");
    if (n->ref_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        n->ref_state = TQ_BUSY;
        n->ref = tq_can_answer(f, n->place) ? find_ref(f, n) : NULL;
        if (n->ref && !may_be_seen(f, n->ref->decl)) n->ref = NULL;
        n->ref_state = TQ_DONE;
        tq_close_question(f, before, n->ref != NULL);
    }
    tq_remember(f, n, TQ_ASK_REF, n->ref != NULL);
    return n->ref;
}

/* A function that is used as a value captures its base and nothing else. With the feature InferSendableFromCaptures it is
 * @Sendable if that is. One that is declared in another function captures what its body does, and stays as it is. */
static const Ty *by_captures(TqFile *f, const TqNode *n, const TqRef *r, const Ty *t) {
    const Dcl *d = r->decl;
    if (!t || t->kind != TY_FUNC || t->as.func.sendable || (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_CASE) ||
        (dcl_is_local(d) && !dcl_nominal(f->cx, d)) || (callee_of(n) && !r->unbound_method) || !one_has_6(f->cx->options, "InferSendableFromCaptures")) return t;
    TyFunc func = t->as.func;
    const bool on_instance = d->kind == DCL_FUNC && r->base != TQ_BASE_NONE && r->base != TQ_BASE_MODULE &&
                             !(d->flags & DCL_F_STATIC);
    if (on_instance) {
        const TyAnswer answer = !r->base_type ? TY_CANNOT_TELL : tq_shares(f, instance_of(r->base_type), tq_place_sig(f, n->place));
        if (answer == TY_CANNOT_TELL) return TQ_UNKNOWN(f, "whether a method that is used as a value is @Sendable");
        if (answer == TY_NO) return t;
    }
    func.sendable = true;
    return ty_func(f->cx, &func);
}

static bool is_called(const TqNode *n) {
    const TqNode *call = n->parent;
    while (call && (tq_is_labelled_name(call->expr) ||
                    (call->expr->kind == EXPR_TUPLE && tq_strip(call->expr) == tq_strip(n->expr))))
        call = call->parent;
    return call && call->expr->kind == EXPR_CALL && tq_strip(call->expr->as.call.callee) == tq_strip(n->expr);
}

/* The type of a function that is no call says where it runs, which that of its declaration does not. */
static const Ty *with_isolation(TqFile *f, bool called, const Dcl *d, const Ty *t) {
    if ((d->kind != DCL_FUNC && d->kind != DCL_INIT) || !ty_is(t, TY_FUNC) || t->as.func.iso != TY_ISO_NONE || called) return t;
    const DclIso iso = dcl_isolation(f->cx, d);
    if (iso.kind == DCL_ISO_UNKNOWN || iso.maybe) return tq_unknown_dcl(f, d, "the isolation of a function that is a value is not known");
    TyFunc func = t->as.func;
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) {
        func.iso = TY_ISO_GLOBAL_ACTOR;
        func.global_actor = iso.actor;
    } else if (iso.kind == DCL_ISO_CALLER && func.async) {
        func.iso = TY_ISO_CALLER;
    } else {
        return t;
    }
    dcl_func_defaults(f->mod->options, &func);
    return ty_func(f->cx, &func);
}

/* The type of a declaration as it is seen through a reference. */
static const Ty *type_through(TqFile *f, const TqNode *n, const TqRef *r) {
    const GenSig *in = tq_place_sig(f, n->place);
    const Dcl *d = r->decl;
    if (n->var && r->decl == n->var->dcl) return with_isolation(f, is_called(n), d, tq_var_type(f, n->var));
    if (dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS) return checked_type(f, n);
    const Ty *t = dcl_type(f->cx, d);
    if (!ty_known(t)) return tq_unknown_dcl(f, d, "the type of a declaration is not known");
    const bool says_self = (t->flags & TY_HAS_SELF) != 0;    /* otherwise a Self is that of the code here */
    t = tq_close_boxes(f, ty_subst(f->cx, t, r->subs, in), r->subs);
    if (d->kind == DCL_CASE && t->kind == TY_FUNC && !t->as.func.param_count) t = t->as.func.result;
    /* An initializer captured as a callback constructs the same dynamic type as a direct call on its metatype. */
    if (d->kind == DCL_INIT && ty_is(t, TY_FUNC) && ty_is(r->base_type, TY_METATYPE) &&
        !(t = makes(f, d, t, r->base_type->as.inner))) return NULL;
    if (t->kind == TY_FUNC && d->kind != DCL_VAR && (says_self || t->flags & TY_HAS_OPENED)) {
        /* A bound method can close a Self result over its receiver. An opened box still needs the call here. */
        bool bound = d->kind == DCL_FUNC && says_self && r->base_type && !(t->flags & TY_HAS_OPENED);
        if (r->unbound_method || (!callee_of(n) && d->kind != DCL_INIT && !bound))
            return TQ_UNKNOWN(f, "a method with Self used as a value");
        TyFunc called = t->as.func;
        TyParam *params = called.param_count ? ONE_NEW_N(f->cx->scratch, TyParam, called.param_count) : NULL;
        for (uint32_t i = 0; i < called.param_count; ++i) {
            params[i] = called.params[i];
            if (has_opened_or_self(params[i].type)) {
                const Ty *closed = r->opens_base && callee_of(n) && params[i].own != TY_OWN_INOUT
                                       ? close_result(f, params[i].type, r->base_type, in, -1, 0)
                                       : NULL;
                if (!closed) return TQ_UNKNOWN(f, "a method that takes Self");
                params[i].type = closed;
            }
        }
        called.params = params;
        if (has_opened_or_self(called.global_actor)) return TQ_UNKNOWN(f, "a method that takes Self");
        if (called.thrown && has_opened_or_self(called.thrown) &&
            !(called.thrown = tq_result_of_in(f, called.thrown, r->base_type, in)))
            return NULL;
        called.result = tq_result_of_in(f, called.result, r->base_type, in);
        t = called.result ? ty_func(f->cx, &called) : NULL;
        if (!t || callee_of(n)) return t;
        t = with_isolation(f, false, d, t);
        if (t && dcl_may_lack(f->cx, d, r->base_type, in)) t = ty_optional(f->cx, t);
        return by_captures(f, n, r, t);
    }
    const Ty *place_self = tq_place_self(f, n->place);
    const Ty *self_base = r->base == TQ_BASE_SUPER && d->kind != DCL_INIT && place_self
                        ? ty_dynamic_self(f->cx, instance_of(place_self)) : r->base_type;
    t = with_isolation(f, is_called(n) && !r->unbound_method, d, result_through(f, d, t, self_base, in));
    if (t && dcl_may_lack(f->cx, d, r->base_type, in)) t = ty_optional(f->cx, t);
    t = by_captures(f, n, r, t);
    if (!t || !r->unbound_method) return t;
    TyParam self = {.type = instance_of(r->base_type)};
    if (d->flags & DCL_F_MUTATING) return TQ_UNKNOWN(f, "a mutating method without its base");
    TyFunc outer = {.params = &self, .param_count = 1, .result = t, .escaping = true,
                    .sendable = one_has_6(f->cx->options, "InferSendableFromCaptures")};
    return ty_func(f->cx, &outer);
}

/* ---- Literals ---- */

/* What a literal is made of: a signed number is a number, `#line` a number and `#fileID` a string. */
static AstExprKind literal_kind(const AstExpr *e) {
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-")) {
        const AstExpr *number = e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs;
        if (number && (number->kind == EXPR_INT || number->kind == EXPR_FLOAT)) return number->kind;
    }
    if (e->kind != EXPR_POUND_EXPR) return e->kind;
    static const char *const strings[] = {"#file", "#fileID", "#filePath", "#function", "#keyPath"};
    for (size_t i = 0; i < sizeof strings / sizeof *strings; ++i)
        if (sv_eq_cstr(e->as.pound.name, strings[i])) return EXPR_STRING;
    return sv_eq_cstr(e->as.pound.name, "#line") || sv_eq_cstr(e->as.pound.name, "#column") ? EXPR_INT : e->kind;
}

bool tq_is_literal(const AstExpr *e) {
    switch (literal_kind(e)) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_ARRAY: case EXPR_DICT: return true;
        default: return false;
    }
}

static uint32_t literal_protocols(const TqFile *f, const AstExpr *e, DclKnown out[3]) {
    switch (literal_kind(e)) {
        case EXPR_INT: out[0] = DCL_K_BY_INTEGER; return 1;
        case EXPR_FLOAT: out[0] = DCL_K_BY_FLOAT; return 1;
        case EXPR_BOOL: out[0] = DCL_K_BY_BOOL; return 1;
        case EXPR_NIL: out[0] = DCL_K_BY_NIL; return 1;
        case EXPR_ARRAY: out[0] = DCL_K_BY_ARRAY; return 1;
        case EXPR_DICT: out[0] = DCL_K_BY_DICTIONARY; return 1;
        case EXPR_STRING_INTERP: out[0] = DCL_K_BY_INTERPOLATION; return 1;
        case EXPR_STRING: {
            bool scalar = false, character = false;
            if (e->kind == EXPR_STRING) text_measure(f->cx->arena, e->as.lit, &scalar, &character);
            out[0] = DCL_K_BY_STRING;
            out[1] = DCL_K_BY_CLUSTER;
            out[2] = DCL_K_BY_SCALAR;
            return scalar ? 3 : character ? 2 : 1;
        }
        default: return 0;
    }
}

/* The conformance that lets `t` be written as this literal. */
static bool literal_conf(TqFile *f, const AstExpr *e, const Ty *t, const GenSig *in, const Conf **out,
                         const Dcl **proto) {
    DclKnown protos[3];
    uint32_t count = literal_protocols(f, e, protos);
    for (uint32_t i = 0; i < count; ++i) {
        *proto = dcl_known(f->cx, protos[i]);
        if (!*proto) return TQ_NO(f, "a literal protocol is missing");
        TyAnswer a = ty_conforms(f->cx, t, *proto, in, out);
        if (a == TY_YES) return true;
        if (a == TY_CANNOT_TELL) break;
    }
    return TQ_NO(f, "the type of a literal has no known literal conformance");
}

/* The name by which a module can choose the type of such literals; NULL: it cannot. */
static const char *own_default(const AstExpr *e) {
    switch (literal_kind(e)) {
        case EXPR_INT: return "IntegerLiteralType";
        case EXPR_FLOAT: return "FloatLiteralType";
        case EXPR_BOOL: return "BooleanLiteralType";
        case EXPR_STRING: case EXPR_STRING_INTERP: return "StringLiteralType";
        default: return NULL;
    }
}

/* The class whose dynamic Self a place can speak of. NULL: there is none. */
static const Ty *self_class(TqFile *f, const TqNode *n) {
    const Ty *self = instance_of(tq_place_self(f, n->place));
    const Dcl *d = self ? ty_decl(self) : NULL;
    if (!d || d->kind != DCL_CLASS) return NULL;
    return self->kind == TY_SELF ? self->as.inner : self;
}

static bool holds_class(const Ty *t, const Ty *cls) {
    if (t == cls) return true;
    if (t->kind == TY_METATYPE) return holds_class(t->as.inner, cls);
    if (t->kind == TY_FUNC) return holds_class(t->as.func.result, cls);
    for (uint32_t i = 0; t->kind == TY_NOMINAL && i < t->as.nominal.arg_count; ++i)
        if (holds_class(t->as.nominal.args[i], cls)) return true;
    for (uint32_t i = 0; t->kind == TY_TUPLE && i < t->as.tuple.count; ++i)
        if (holds_class(t->as.tuple.elems[i].type, cls)) return true;
    return false;
}

static const Ty *without_self(TqFile *f, const Ty *t, const Ty *cls, const GenSig *in) {
    return t->flags & TY_HAS_SELF ? ty_replace_self(f->cx, t, cls, in) : t;
}

/* `found` is what the checker says, which knows no dynamic Self. `one` and `two` are what it is made of (NULL: a nil): if
 * both are of the same type with a Self in it, that is meant. */
static const Ty *with_self(TqFile *f, const TqNode *n, const Ty *found, const Ty *one, const Ty *two) {
    const Ty *t = one ? one : two, *cls = t && t->flags & TY_HAS_SELF && (!one || !two || one == two) ? self_class(f, n) : NULL;
    if (!cls) return found;
    if (ty_wrapped(f->cx, found) && !ty_wrapped(f->cx, t)) t = ty_optional(f->cx, t);
    return without_self(f, t, cls, tq_place_sig(f, n->place)) == found ? t : found;
}

static bool inside_busy_literal(const TqNode *n) {
    for (const TqNode *at = n; at->parent && (at->role == TQ_ROLE_ELEMENT || at->role == TQ_ROLE_KEY || at->role == TQ_ROLE_VALUE); at = at->parent)
        if (at->parent->lit_state == TQ_BUSY || at->parent->type_state == TQ_BUSY) return true;
    return false;
}

/* `[Self.self]` where nothing says what the elements are. */
static const Ty *of_self(TqFile *f, TqNode *n, const Ty *found) {
    const AstExpr *e = n->expr;
    const Dcl *d = ty_decl(found);
    const Ty *cls = self_class(f, n);
    if (!cls || !holds_class(found, cls) || (e->kind != EXPR_ARRAY && e->kind != EXPR_DICT) || !d || d->kind != DCL_STRUCT) return found;
    const uint32_t count = e->kind == EXPR_ARRAY ? e->as.array.elem_count : e->as.dict.elem_count, parts = found->as.nominal.arg_count;
    if (!count || parts != (e->kind == EXPR_ARRAY ? 1u : 2u) ||
        (!tq_wants_nothing(n) && !inside_busy_literal(n) && !ty_is(tq_expr_want(f, n), TY_EXIST))) return found;
    const Ty *args[2] = {0};
    for (uint32_t i = 0; i < parts; ++i) {
        for (uint32_t k = 0; k < count; ++k) {
            const Ty *t = type_of(f, e->kind == EXPR_ARRAY ? e->as.array.elems[k] : i ? e->as.dict.elems[k].value : e->as.dict.elems[k].key);
            if (!t || (args[i] && args[i] != t)) return found;
            args[i] = t;
        }
        args[i] = with_self(f, n, found->as.nominal.args[i], args[i], NULL);
    }
    return ty_nominal(f->cx, d, args, parts);
}

/* The type a literal has where nothing asks for one, `Any` for example. */
static const Ty *default_literal(TqFile *f, const AstExpr *e) {
    DclKnown which = DCL_K_STRING;
    switch (literal_kind(e)) {
        case EXPR_INT: which = DCL_K_INT; break;
        case EXPR_FLOAT: which = DCL_K_DOUBLE; break;
        case EXPR_BOOL: which = DCL_K_BOOL; break;
        case EXPR_STRING: case EXPR_STRING_INTERP: break;
        case EXPR_ARRAY: {
            if (e->as.array.elem_count) return TQ_UNKNOWN(f, "a literal whose place names no type");
            const Dcl *array = dcl_known(f->cx, DCL_K_ARRAY);
            const Ty *any = ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0);
            return array ? ty_nominal(f->cx, array, &any, 1) : TQ_UNKNOWN(f, "a type of the library is not there");
        }
        case EXPR_DICT: {
            if (e->as.dict.elem_count) return TQ_UNKNOWN(f, "a literal whose place names no type");
            const Dcl *dict = dcl_known(f->cx, DCL_K_DICTIONARY);
            const Dcl *any_hashable = dcl_known(f->cx, DCL_K_ANY_HASHABLE);
            const Ty *args[2] = {any_hashable ? ty_nominal(f->cx, any_hashable, NULL, 0) : NULL,
                                 ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0)};
            return dict && args[0] ? ty_nominal(f->cx, dict, args, 2)
                                   : TQ_UNKNOWN(f, "a type of the library is not there");
        }
        default: return TQ_UNKNOWN(f, "a literal whose place names no type");
    }
    const Dcl *type = dcl_known(f->cx, which);
    return type ? ty_nominal(f->cx, type, NULL, 0) : TQ_UNKNOWN(f, "a type of the library is not there");
}

static bool is_ambiguous_self(const char *why) {
    return why && !strcmp(why, "the checker does not tell Self from the existential here");
}

static bool is_unwritten_func(const char *why) {
    return why && !strcmp(why, "a function type that the checker put together: its isolation and @Sendable are not said");
}

/* The plain existential `any P` of the protocol enclosing `place`, when `t` is either its `Self` or `any P`. */
static const Dcl *enclosing_protocol(TqFile *f, const TqPlace *place) {
    const Dcl *owner = tq_place_owner(f, place);
    const Dcl *around = owner ? dcl_nominal(f->cx, owner) : NULL;
    if (around && around->kind == DCL_PROTOCOL) return around;
    for (const Dcl *d = owner; !around && d; d = d->parent)
        if (d->kind == DCL_PROTOCOL) return d;
    return NULL;
}

static bool is_plain_exist_of(const Ty *t, const Dcl *proto) {
    return t && t->kind == TY_EXIST && t->as.exist.proto_count == 1 && !t->as.exist.superclass &&
           !t->as.exist.any_object && !t->as.exist.req_count && !t->as.exist.inverses && t->as.exist.protos[0] == proto;
}

static bool is_proto_self(const Ty *t) {
    return t && (t->kind == TY_SELF || (t->kind == TY_PARAM && !t->as.param.depth && !t->as.param.index));
}

/* Joins two element/branch types inside a protocol or protocol extension when one is `Self` and the other is `any P`. */
static const Ty *join_self_and_exist(TqFile *f, const TqPlace *place, const Ty *a, const Ty *b) {
    if (!a) return b;
    if (!b || a == b) return a;
    const Dcl *proto = enclosing_protocol(f, place);
    if (!proto) return NULL;
    const Ty *wa = ty_wrapped(f->cx, a), *wb = ty_wrapped(f->cx, b);
    if (wa || wb) {
        const Ty *inner = join_self_and_exist(f, place, wa ? wa : a, wb ? wb : b);
        return inner ? ty_optional(f->cx, inner) : NULL;
    }
    if ((is_proto_self(a) && is_plain_exist_of(b, proto)) || (is_proto_self(b) && is_plain_exist_of(a, proto)))
        return ty_exist(f->cx, &proto, 1, NULL, false, NULL, 0);
    return NULL;
}

static const Ty *join_list_exprs(TqFile *f, TqNode *n, AstExpr *const *exprs, uint32_t count) {
    const Ty *joined = NULL;
    bool saw_nil = false;
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *el = tq_strip(exprs[i]);
        if (el->kind == EXPR_NIL) {
            saw_nil = true;
            continue;
        }
        const Ty *et = type_of(f, el);
        if (!et) return NULL;
        joined = join_self_and_exist(f, n->place, joined, et);
        if (!joined) return NULL;
    }
    if (!joined) return NULL;
    return saw_nil && !ty_wrapped(f->cx, joined) ? ty_optional(f->cx, joined) : joined;
}

static const Ty *existential_list_type(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_ARRAY && e->kind != EXPR_DICT) return NULL;
    const TcType *tc = tc_expr_type(f->mod->tc, e);
    if (!tc) return NULL;
    const Dcl *expected = dcl_known(f->cx, e->kind == EXPR_ARRAY ? DCL_K_ARRAY : DCL_K_DICTIONARY);
    if (!expected) return NULL;
    const bool ask_want = n->role != TQ_ROLE_PLAIN && !tq_wants_nothing(n) &&
                          (!n->parent || n->parent->call_state != TQ_BUSY);
    if (ask_want) {
        const Ty *want = tq_expr_want(f, n);
        while (want && ty_wrapped(f->cx, want) && !(ty_is(want, TY_NOMINAL) && ty_decl(want) == expected))
            want = ty_wrapped(f->cx, want);
        if (want && ty_is(want, TY_NOMINAL) && ty_decl(want) == expected && tq_agrees(f, want, tc)) return want;
    }
    const Ty *args[2] = {NULL, NULL};
    if (e->kind == EXPR_ARRAY) {
        if (!e->as.array.elem_count) return NULL;
        args[0] = join_list_exprs(f, n, e->as.array.elems, e->as.array.elem_count);
        if (!args[0]) return NULL;
    } else {
        if (!e->as.dict.elem_count) return NULL;
        bool saw_nil_k = false, saw_nil_v = false;
        for (uint32_t i = 0; i < e->as.dict.elem_count; ++i) {
            const AstExpr *ek = tq_strip(e->as.dict.elems[i].key);
            const AstExpr *ev = tq_strip(e->as.dict.elems[i].value);
            if (ek->kind == EXPR_NIL) saw_nil_k = true;
            else {
                const Ty *kt = type_of(f, ek);
                if (!kt || !(args[0] = join_self_and_exist(f, n->place, args[0], kt))) return NULL;
            }
            if (ev->kind == EXPR_NIL) saw_nil_v = true;
            else {
                const Ty *vt = type_of(f, ev);
                if (!vt || !(args[1] = join_self_and_exist(f, n->place, args[1], vt))) return NULL;
            }
        }
        if (!args[0] || !args[1]) return NULL;
        if (saw_nil_k && !ty_wrapped(f->cx, args[0])) args[0] = ty_optional(f->cx, args[0]);
        if (saw_nil_v && !ty_wrapped(f->cx, args[1])) args[1] = ty_optional(f->cx, args[1]);
    }
    const Ty *made = ty_nominal(f->cx, expected, args, e->kind == EXPR_ARRAY ? 1u : 2u);
    return tq_agrees(f, made, tc) ? made : NULL;
}

/* The checker notes what the place wants; an Optional or existential there is made from the literal by conversion. */
static const Ty *literal_type(TqFile *f, TqNode *n) {
    if (n->expr->kind == EXPR_NIL && n->parent && n->parent->expr->kind == EXPR_BINARY) return tq_expr_want(f, n);
    const Ty *t = checked_type(f, n);
    const Ty *back = n->expr->kind == EXPR_NIL && n->role != TQ_ROLE_PLAIN ? returned_self(f, n, t) : t;
    if (back != t) return back;
    const Ty *cls = t && n->expr->kind == EXPR_NIL && n->role == TQ_ROLE_BRANCH ? self_class(f, n) : NULL;
    if (cls && holds_class(t, cls)) return tq_expr_want(f, n);          /* `b ? Self() : nil` */
    if (n->expr->kind == EXPR_NIL) return t || n->role == TQ_ROLE_PLAIN ? t : tq_expr_want(f, n);
    if (!t) {
        const char *why = f->why;
        if (is_ambiguous_self(why)) {
            const Ty *resolved = existential_list_type(f, n);
            if (resolved) return resolved;
            f->why = why;
        }
        return tq_list_type(f, n);
    }
    while (ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    return t->kind == TY_EXIST ? default_literal(f, n->expr) : of_self(f, n, t);
}

/* No protocol stands behind a regex literal. The language calls Regex.init(_regexString:version:), whatever is in it. */
static const TqLiteral *regex_literal(TqFile *f, TqNode *n) {
    static const char *const labels[] = {"_regexString", "version"};
    TqLiteral *lit = ONE_NEW(f->cx->arena, TqLiteral);
    lit->type = tq_expr_type(f, n);
    if (!lit->type) return NULL;
    const Dcl *regex = dcl_known(f->cx, DCL_K_REGEX);
    DclList inits = {0};
    if (!regex || ty_decl(lit->type) != regex || !dcl_lookup(f->cx, regex, sv_from_cstr("init"), &inits))
        return TQ_UNKNOWN(f, "the type of a regex literal is not known");
    for (uint32_t i = 0; i < inits.count && !lit->init; ++i) {
        const DclParam *params = NULL;
        uint32_t count = 0;
        if (inits.items[i]->kind != DCL_INIT || !dcl_params(f->cx, inits.items[i], &params, &count) || count != 2) continue;
        if (sv_eq_cstr(params[0].label, labels[0]) && sv_eq_cstr(params[1].label, labels[1])) lit->init = inits.items[i];
    }
    return lit->init ? lit : TQ_UNKNOWN(f, "the init that takes a regex literal is not known");
}

static const TqLiteral *find_literal(TqFile *f, TqNode *n) {
    if (n->expr->kind == EXPR_REGEX) return regex_literal(f, n);
    if (!tq_is_literal(n->expr)) return TQ_UNKNOWN(f, "not a literal");
    /* The checker still takes Int, Double and String where nothing says a type. */
    const char *own = own_default(n->expr);
    if (own && dcl_find_type(f->cx, f->mod->name, own))
        return TQ_UNKNOWN(f, "the module chooses its own type for literals");
    const GenSig *in = tq_place_sig(f, n->place);
    TqLiteral lit = {.type = tq_final_type(f, n)};
    const Dcl *proto = NULL;
    if (!lit.type || !literal_conf(f, n->expr, lit.type, in, &lit.conf, &proto)) return NULL;
    DclList inits = {0};
    if (!dcl_lookup(f->cx, proto, sv_from_cstr("init"), &inits))
        return TQ_UNKNOWN(f, "a literal protocol without init");
    const Dcl *req = NULL;
    for (uint32_t i = 0; i < inits.count && !req; ++i)
        if (inits.items[i]->kind == DCL_INIT && inits.items[i]->parent == proto) req = inits.items[i];
    const DclParam *params = NULL;
    uint32_t count = 0;
    const GenSig *sig = NULL;
    if (!req || !dcl_params(f->cx, req, &params, &count) || !dcl_sig(f->cx, req, &sig) || !sig)
        return TQ_UNKNOWN(f, "a literal protocol without init");
    const Substs *subs = ty_substs(f->cx, sig, &lit.type, in);
    if (!subs) return TQ_UNKNOWN(f, "a conformance is not known");
    if (count && n->expr->kind != EXPR_NIL) {
        lit.raw = ty_subst(f->cx, params[0].type, subs, in);
        if (!ty_known(lit.raw)) return TQ_UNKNOWN(f, "the type behind a literal is not known");
    }
    const Conf *stated = lit.conf;
    while (stated->kind == CONF_INHERITED) stated = stated->base;
    lit.init = req;
    if (stated->kind == CONF_CONCRETE) {
        DclWitness w = {0};
        /* A default that the module of the type chose, or a witness that the image does not name: the witness table has it. */
        if (dcl_witness(f->cx, stated->stated, req, &w) && w.decl && !w.is_default) lit.init = w.decl;
    }
    TqLiteral *kept = ONE_NEW(f->cx->arena, TqLiteral);
    *kept = lit;
    return kept;
}

const TqLiteral *tq_expr_literal(TqFile *f, TqNode *n) {
    if (n->lit_state == TQ_BUSY) return TQ_UNKNOWN(f, "a literal that depends on itself");
    if (n->lit_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        n->lit_state = TQ_BUSY;
        n->literal = find_literal(f, n);
        n->lit_state = TQ_DONE;
        tq_close_question(f, before, n->literal != NULL);
    }
    tq_remember(f, n, TQ_ASK_LITERAL, n->literal != NULL);
    return n->literal;
}

/* ---- Calls ---- */

typedef struct Written {            /* the arguments of a use, trailing closures last */
    const AstExpr *const *exprs;
    uint32_t count;
} Written;

static const Ty *param_value(const TyParam *p) {
    return p->autoclosure && p->type->kind == TY_FUNC ? p->type->as.func.result : p->type;
}

static Written written_args(TqFile *f, const AstExpr *e) {
    Written w = {0};
    if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) {
        w.count = e->as.call.arg_count + e->as.call.trailer_count;
        const AstExpr **all = ONE_NEW_N(f->cx->arena, const AstExpr *, w.count + 1);
        for (uint32_t i = 0; i < e->as.call.arg_count; ++i) all[i] = e->as.call.args[i].value;
        for (uint32_t i = 0; i < e->as.call.trailer_count; ++i)
            all[e->as.call.arg_count + i] = e->as.call.trailers[i].closure;
        w.exprs = all;
        return w;
    }
    const AstExpr **all = ONE_NEW_N(f->cx->arena, const AstExpr *, 2);
    if (e->as.op_expr.lhs) all[w.count++] = e->as.op_expr.lhs;
    if (e->as.op_expr.rhs) all[w.count++] = e->as.op_expr.rhs;
    w.exprs = all;
    return w;
}

static bool is_pack_param(const DclParam *p) { return p->type && p->type->kind == TY_PACK_EXPANSION; }

/* The first parameter in the type of the call for each declared one: a pack fills one per argument. */
static uint32_t *first_of(TqFile *f, const TcCallResolution *r, const DclParam *params, uint32_t count, uint32_t *all) {
    uint32_t *first = ONE_NEW_N(f->cx->scratch, uint32_t, count + 1), at = 0;
    for (uint32_t p = 0; p < count; ++p) {
        first[p] = at;
        uint32_t takes = params && is_pack_param(&params[p]) ? 0 : 1;
        for (uint32_t i = 0; r && !takes && i < r->argument_count; ++i) at += r->argument_to_parameter[i] == p;
        at += takes;
    }
    *all = at;
    return first;
}

/* Puts the arguments in the order of the parameters. `r` NULL: they are in it. */
static bool place_args(TqFile *f, TqNode *n, TqCall *call, Written w, const TcCallResolution *r, const DclParam *params,
                       uint32_t count) {
    const TyFunc *func = &call->func_type->as.func;
    const uint32_t *map = r ? r->argument_to_parameter : NULL;
    uint32_t all = 0, *first = first_of(f, r, params, count, &all);
    if (all != func->param_count) return TQ_NO(f, "a call has another number of parameters than its type");
    Arena *arena = f->cx->arena;
    uint32_t *to = ONE_NEW_N(arena, uint32_t, w.count + 1);
    uint32_t *order = ONE_NEW_N(arena, uint32_t, count + 1);
    uint32_t *fill = ONE_NEW_N(f->cx->scratch, uint32_t, count + 1);
    TqArg *args = ONE_NEW_N(arena, TqArg, count + 1);
    for (uint32_t i = 0; i < w.count; ++i) {
        to[i] = map ? map[i] : i;
        /* A function value has no declaration to supply a map for its trailing variadic. */
        if (!map && call->kind == TQ_CALL_VALUE && count && i >= count && func->params[count - 1u].variadic)
            to[i] = count - 1u;
        if (to[i] >= count) return TQ_NO(f, "an argument without a parameter");
        if (!args[to[i]].count++) order[call->order_count++] = to[i];
    }
    for (uint32_t p = 0; p < count; ++p) {
        const bool expansion = first[p] < all && func->params[first[p]].type->kind == TY_PACK_EXPANSION;
        const bool pack = (params && is_pack_param(&params[p])) || expansion;
        if (expansion && args[p].count > 1 && !(params && is_pack_param(&params[p])))
            return TQ_NO(f, "which arguments a parameter pack takes");
        args[p].kind = pack ? TQ_ARG_PACK : func->params[first[p]].variadic ? TQ_ARG_VARIADIC
                     : args[p].count ? TQ_ARG_VALUE : TQ_ARG_DEFAULT;
        if (args[p].kind == TQ_ARG_VALUE && args[p].count > 1) return TQ_NO(f, "two arguments for one parameter");
        if (r && args[p].kind == TQ_ARG_VALUE && ty_is(func->params[first[p]].type, TY_FUNC) &&
            func->params[first[p]].type->as.func.iso == TY_ISO_NONE) {
            const TcType *target = tc_resolve(f->mod->tc, r->parameter_types[p]);
            if (target->kind == TC_TY_FUNC && (target->as.func.is_main_actor || target->as.func.global_actor)) {
                const Ty *context = tq_type_of(f, target, n->place);
                if (ty_is(context, TY_FUNC)) args[p].context_actor = context->as.func.global_actor;
            }
        }
        /* What a call of a Builtin function leaves out is nil. */
        const bool nil = call->kind == TQ_CALL_BUILTIN && ty_wrapped(f->cx, func->params[first[p]].type);
        if (args[p].kind == TQ_ARG_DEFAULT && !nil && (!params || params[p].def == DCL_DEF_NONE))
            return TQ_NO(f, "an argument is missing");
        args[p].exprs = ONE_NEW_N(arena, const AstExpr *, args[p].count + 1);
    }
    for (uint32_t i = 0; i < w.count; ++i) {
        const uint32_t p = to[i], at = fill[p]++;
        ((const AstExpr **)(uintptr_t)args[p].exprs)[at] = w.exprs[i];
        to[i] = first[p] + (args[p].kind == TQ_ARG_PACK ? at : 0);
    }
    const Substs *subs = call->callee.subs;
    for (uint32_t i = 0; subs && i < subs->sig->param_count; ++i) {
        const Ty *opened = tq_opened_core(subs->types[i]);
        if (opened && UINT32_MAX - opened->as.opened.id >= count) return TQ_NO(f, "which argument opens its box");
        if (opened) args[UINT32_MAX - opened->as.opened.id].opened = opened;
    }
    call->args = args;
    call->arg_count = count;
    call->order = order;
    n->to_param = to;
    n->to_param_count = w.count;
    return true;
}

/* withoutActuallyEscaping(f, do: body): the declaration gives `body` the type of f, but what it gets may escape. */
static const Ty *with_escaping_copy(TqFile *f, const Dcl *d, const Ty *t) {
    const TyFunc *func = &t->as.func;
    const Ty *body = func->param_count == 2 ? func->params[1].type : NULL;
    const Ty *copy = ty_is(body, TY_FUNC) && body->as.func.param_count == 1 ? body->as.func.params[0].type : NULL;
    const StrView *texts = NULL;
    uint32_t count = 0;
    bool found = false;
    if (d->file != UINT32_MAX || !ty_is(copy, TY_FUNC) || copy->as.func.escaping) return t;
    if (!dcl_semantics(f->cx, d, &texts, &count)) return TQ_UNKNOWN(f, "whether a library function has a meaning of its own");
    for (uint32_t i = 0; i < count; ++i) found |= sv_eq_cstr(texts[i], "typechecker.withoutActuallyEscaping(_:do:)");
    if (!found) return t;
    TyFunc escaping = copy->as.func, takes = body->as.func, whole = *func;
    TyParam given = body->as.func.params[0], params[2] = {func->params[0], func->params[1]};
    escaping.escaping = true;
    given.type = ty_func(f->cx, &escaping);
    takes.params = &given;
    params[1].type = ty_func(f->cx, &takes);
    whole.params = params;
    return ty_func(f->cx, &whole);
}

static bool is_some_class(const Ty *t) {
    if (t->kind == TY_PARAM || t->kind == TY_ASSOC || t->kind == TY_OPAQUE || t->kind == TY_SELF) return true;
    return ty_decl(t) && ty_decl(t)->kind == DCL_CLASS;
}

/* The type of an init that a subclass inherits: called on the subclass, it makes one of those. The same for a type
 * parameter with that superclass, and for Self. */
static const Ty *makes(TqFile *f, const Dcl *d, const Ty *init, const Ty *made) {
    const Ty *wrapped = ty_wrapped(f->cx, init->as.func.result), *by_decl = wrapped ? wrapped : init->as.func.result;
    if (!made || made == by_decl || !ty_decl(by_decl) || ty_decl(by_decl)->kind != DCL_CLASS || !is_some_class(made)) return init;
    /* A subclass need not inherit a non-required initializer. */
    if (d->file != UINT32_MAX && !d->image && !(d->flags & DCL_F_REQUIRED) &&
        (made->kind == TY_SELF || made->kind == TY_PARAM) && d->parent->kind != DCL_PROTOCOL && !(ty_decl(by_decl)->flags & DCL_F_FINAL))
        return TQ_UNKNOWN(f, "an init of Self or of a type parameter that is not required");
    TyFunc own = init->as.func;
    own.result = wrapped ? ty_optional(f->cx, made) : made;
    return ty_func(f->cx, &own);
}

static bool set_func_type(TqFile *f, const TqNode *n, TqCall *call) {
    const Dcl *d = call->callee.decl;
    const Ty *t = dcl_type(f->cx, d);
    if (!ty_known(t)) return tq_unknown_dcl(f, d, "the type of a declaration is not known") != NULL;
    t = ty_subst(f->cx, t, call->callee.subs, tq_place_sig(f, n->place));
    t = tq_close_boxes(f, t, call->callee.subs);
    if (call->callee.opens_base && ty_is(t, TY_FUNC) && (t->flags & TY_HAS_OPENED)) {
        TyFunc closed = t->as.func;
        TyParam *params = ONE_NEW_N(f->cx->scratch, TyParam, closed.param_count + 1u);
        bool changed = false;
        for (uint32_t i = 0; i < closed.param_count; ++i) {
            params[i] = closed.params[i];
            if (params[i].own != TY_OWN_INOUT && has_opened_or_self(params[i].type)) {
                const Ty *cp = close_result(f, params[i].type, call->callee.base_type, tq_place_sig(f, n->place), -1, 0);
                if (cp) { params[i].type = cp; changed = true; }
            }
        }
        if (changed) { closed.params = params; t = ty_func(f->cx, &closed); }
    }
    if (!ty_known(t) || t->kind != TY_FUNC) return TQ_NO(f, "the type of a call could not be made");
    const Ty *made = instance_of(call->callee.base_type);
    if (made == call->callee.base_type && ty_is(made, TY_SELF)) made = made->as.inner;       /* `self.init(...)` fills self */
    if (d->kind == DCL_INIT && call->callee.base != TQ_BASE_SUPER && !(t = makes(f, d, t, made))) return false;
    return (call->func_type = with_escaping_copy(f, d, t)) != NULL;
}

static bool is_pointer(TqFile *f, const Dcl *d) {
    static const DclKnown all[] = {DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER, DCL_K_UNSAFE_RAW_POINTER,
                                   DCL_K_UNSAFE_MUTABLE_RAW_POINTER, DCL_K_AUTORELEASING_POINTER, DCL_K_OPAQUE_POINTER};
    for (size_t i = 0; i < sizeof(all) / sizeof(*all); ++i)
        if (dcl_known(f->cx, all[i]) == d) return true;
    return false;
}

/* CGFloat and Double, which are converted into each other wherever a value has its place. */
static bool is_float_pair(TqFile *f, const Dcl *a, const Dcl *b) {
    const Dcl *cg = dcl_known(f->cx, DCL_K_CGFLOAT), *d = dcl_known(f->cx, DCL_K_DOUBLE);
    return cg && d && ((a == cg && b == d) || (a == d && b == cg));
}

/* False where two structs or enums differ, which nothing converts but CGFloat and Double into each other, and all into
 * AnyHashable. Whether a collection of one element type is one of another is not asked here. */
static bool may_take(TqFile *f, const Ty *want, const Ty *have) {
    for (const Ty *w = ty_wrapped(f->cx, want); w; w = ty_wrapped(f->cx, want)) {
        const Ty *h = ty_wrapped(f->cx, have);
        want = w;
        if (h) have = h;
    }
    const Dcl *w = ty_is(want, TY_NOMINAL) ? ty_decl(want) : NULL, *h = ty_is(have, TY_NOMINAL) ? ty_decl(have) : NULL;
    if (!w || !h || w == h || w->kind == DCL_CLASS || h->kind == DCL_CLASS) return true;
    return is_float_pair(f, w, h) || is_pointer(f, w) || w == dcl_known(f->cx, DCL_K_ANY_HASHABLE);
}

/* A value declared as T! whose place takes no Optional. */
static bool is_unwrapped_for(TqFile *f, TqNode *n, const Ty *place) {
    bool known = false;
    return ty_is(place, TY_NOMINAL) && !ty_wrapped(f->cx, place) && dcl_known(f->cx, DCL_K_ANY_HASHABLE) != ty_decl(place) &&
           n && tq_may_force(f, n, &known) && known;
}

/* An expression whose type never follows from its place. */
static bool settles_itself(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_IDENT: return !is_operator_name(e);
        case EXPR_MEMBER: case EXPR_SUBSCRIPT: case EXPR_SELF: case EXPR_CALL: case EXPR_CAST: return true;
        case EXPR_KEYPATH: return true;
        case EXPR_BINARY:
            return !tq_is_literal(tq_strip(e->as.op_expr.lhs)) && !tq_is_literal(tq_strip(e->as.op_expr.rhs));
        case EXPR_PREFIX: case EXPR_POSTFIX: {
            if (tq_is_literal(e)) return false;
            const AstExpr *inner = e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs;
            return inner && settles_itself(tq_strip(inner));
        }
        case EXPR_TRY: return settles_itself(tq_strip(e->as.try_expr.expr));
        case EXPR_AWAIT: case EXPR_FORCE_UNWRAP: case EXPR_INOUT:
        case EXPR_COPY: case EXPR_CONSUME: case EXPR_UNSAFE: case EXPR_OPTIONAL_CHAIN:
            return settles_itself(tq_strip(e->as.unary.inner));
        default: return false;
    }
}

static const Ty *common_class(TqFile *f, const TqNode *n, const Ty *a, const Ty *b);

/* Also settles compound expressions (ternary, binary with a settled operand, prefix/postfix, array, dict, tuple)
 * when every part settles to the recorded type.
 * Uses checked_type on the compound itself so asking during find_call never cycles back into the enclosing call. */
static bool expr_settles_itself(TqFile *f, const TqNode *n, const AstExpr *e);

static bool dict_side_settled(TqFile *f, const TqNode *n, const AstExpr *e, bool keys, const Ty *side_ty) {
    if (!e || e->kind != EXPR_DICT || !e->as.dict.elem_count || !side_ty) return false;
    const Ty *joined = NULL;
    bool exact = false;
    for (uint32_t i = 0; i < e->as.dict.elem_count; ++i) {
        const AstExpr *el = tq_strip(keys ? e->as.dict.elems[i].key : e->as.dict.elems[i].value);
        if (!expr_settles_itself(f, n, el)) return false;
        const Ty *et = settles_itself(el) ? type_of(f, el) : checked_type(f, tq_node(f, el));
        if (!et) return false;
        exact |= et == side_ty;
        if (side_ty->kind != TY_EXIST) {
            joined = joined ? common_class(f, n, joined, et) : et;
            if (!joined) return false;
        }
    }
    return side_ty->kind == TY_EXIST ? exact : joined == side_ty;
}

typedef enum There { THERE_NOT, THERE, THERE_UNKNOWN } There;
static There is_there_before(TqFile *f, const AstExpr *e);

static bool expr_settles_itself(TqFile *f, const TqNode *n, const AstExpr *e) {
    e = tq_strip(e);
    if (settles_itself(e)) return true;
    TqNode *en = tq_node(f, e);
    if (!en) return false;
    if (e->kind == EXPR_TRY) return expr_settles_itself(f, n, e->as.try_expr.expr);
    if (e->kind == EXPR_AWAIT || e->kind == EXPR_FORCE_UNWRAP || e->kind == EXPR_INOUT ||
        e->kind == EXPR_COPY || e->kind == EXPR_CONSUME || e->kind == EXPR_UNSAFE || e->kind == EXPR_OPTIONAL_CHAIN)
        return expr_settles_itself(f, n, e->as.unary.inner);
    if ((e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX) && !tq_is_literal(e)) {
        const AstExpr *inner = e->as.op_expr.lhs ? e->as.op_expr.lhs : e->as.op_expr.rhs;
        return inner && expr_settles_itself(f, n, inner);
    }
    if (e->kind == EXPR_BINARY && !sv_eq_cstr(e->as.op_expr.op, "??")) {
        const AstExpr *a = tq_strip(e->as.op_expr.lhs), *b = tq_strip(e->as.op_expr.rhs);
        if (expr_settles_itself(f, n, a) || expr_settles_itself(f, n, b)) {
            const Ty *te = checked_type(f, en);
            const Dcl *d = ty_is(te, TY_NOMINAL) && !ty_wrapped(f->cx, te) ? ty_decl(te) : NULL;
            return d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM);
        }
    }
    if (e->kind == EXPR_BINARY && sv_eq_cstr(e->as.op_expr.op, "??")) {
        const AstExpr *a = tq_strip(e->as.op_expr.lhs), *b = tq_strip(e->as.op_expr.rhs);
        TqNode *an = a ? tq_node(f, a) : NULL;
        if (an && tq_is_literal(b) && b->kind != EXPR_NIL && expr_settles_itself(f, n, a)) {
            const Ty *te = checked_type(f, en);
            const Ty *la = checked_type(f, an);
            const Ty *unwrapped = la ? ty_wrapped(f->cx, la) : NULL;
            if (te && unwrapped == te && is_there_before(f, a) == THERE) return true;
        }
    }
    if (e->kind == EXPR_TERNARY) {
        const AstExpr *a = tq_strip(e->as.ternary.then_expr), *b = tq_strip(e->as.ternary.else_expr);
        if (!expr_settles_itself(f, n, a) || !expr_settles_itself(f, n, b)) return false;
        const Ty *ta = settles_itself(a) ? type_of(f, a) : checked_type(f, tq_node(f, a));
        const Ty *tb = settles_itself(b) ? type_of(f, b) : checked_type(f, tq_node(f, b));
        const Ty *te = checked_type(f, en);
        return ta && tb && te && (ta == tb || common_class(f, n, ta, tb) == te || (te->kind == TY_EXIST && (ta == te || tb == te)));
    }
    if (e->kind == EXPR_ARRAY && e->as.array.elem_count > 0) {
        const Ty *te = checked_type(f, en);
        if (!ty_is(te, TY_NOMINAL) || ty_decl(te) != dcl_known(f->cx, DCL_K_ARRAY) || !te->as.nominal.arg_count) return false;
        const Ty *elem = te->as.nominal.args[0], *joined = NULL;
        bool has_exact = false;
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i) {
            const AstExpr *el = tq_strip(e->as.array.elems[i]);
            if (!expr_settles_itself(f, n, el)) return false;
            const Ty *et = settles_itself(el) ? type_of(f, el) : checked_type(f, tq_node(f, el));
            if (!et) return false;
            has_exact |= et == elem;
            if (et != elem && elem->kind != TY_EXIST) {
                joined = joined ? common_class(f, n, joined, et) : et;
                if (!joined) return false;
            } else if (elem->kind != TY_EXIST) {
                joined = joined ? common_class(f, n, joined, et) : et;
            }
        }
        return elem->kind == TY_EXIST ? has_exact : joined == elem;
    }
    if (e->kind == EXPR_DICT && e->as.dict.elem_count > 0) {
        const Ty *te = checked_type(f, en);
        if (!ty_is(te, TY_NOMINAL) || ty_decl(te) != dcl_known(f->cx, DCL_K_DICTIONARY) || te->as.nominal.arg_count != 2u) return false;
        return dict_side_settled(f, n, e, true, te->as.nominal.args[0]) &&
               dict_side_settled(f, n, e, false, te->as.nominal.args[1]);
    }
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count > 1) {
        const Ty *te = checked_type(f, en);
        if (!ty_is(te, TY_TUPLE) || te->as.tuple.count != e->as.tuple.elem_count) return false;
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) {
            const AstExpr *el = tq_strip(e->as.tuple.elems[i].value);
            if (!expr_settles_itself(f, n, el)) return false;
            const Ty *et = settles_itself(el) ? type_of(f, el) : checked_type(f, tq_node(f, el));
            if (et != te->as.tuple.elems[i].type) return false;
        }
        return true;
    }
    return false;
}

/* Whether `t` mentions the type parameter `param` anywhere inside it. */
static bool mentions_param(const Ty *t, const Ty *param) {
    if (!t || !param || !ty_is_dependent(t)) return false;
    if (t == param) return true;
    switch (t->kind) {
        case TY_ASSOC: return mentions_param(t->as.assoc.base, param);
        case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: return mentions_param(t->as.inner, param);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (mentions_param(t->as.tuple.elems[i].type, param)) return true;
            return false;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (mentions_param(t->as.func.params[i].type, param)) return true;
            return mentions_param(t->as.func.result, param) || mentions_param(t->as.func.thrown, param);
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                if (mentions_param(t->as.nominal.args[i], param)) return true;
            return false;
        default: return false;
    }
}

/* tq_call_is_settled looks at it when the type that the place wants is known. */
static bool literal_decides(TqFile *f, const TqNode *n, const TqCall *call);
static bool closures_wait(const TqCall *call, const Ty *declared, const Ty *param);
static TqNode *whole_value(TqNode *n);
static const AstExpr *only_value(const AstExpr *closure);

/* The nearest class that both are of. NULL: there is none. */
static const Ty *common_class(TqFile *f, const TqNode *n, const Ty *a, const Ty *b) {
    const GenSig *sig = tq_place_sig(f, n->place);
    if (a == b) return a;
    if (a->kind == TY_SELF) a = a->as.inner;
    if (b->kind == TY_SELF) b = b->as.inner;
    if (a == b) return a;
    if (!ty_is(a, TY_NOMINAL) || !ty_is(b, TY_NOMINAL) || !ty_is_class(f->cx, a, sig) || !ty_is_class(f->cx, b, sig)) return NULL;
    for (; a; a = ty_superclass(f->cx, a, sig))
        for (const Ty *up = b; up; up = ty_superclass(f->cx, up, sig))
            if (up == a) return a;
    return NULL;
}

/* What all arguments for the parameters `T` and `T?` give together, where T is the result. */
typedef struct Together {
    const Ty *type;                         /* NULL: nothing yet */
    bool open;                              /* an argument may take its type from the others, or from the place */
} Together;

static void join(TqFile *f, const TqNode *n, Together *all, const Ty *type) {
    all->type = !type ? NULL : all->type ? common_class(f, n, all->type, type) : type;
    all->open |= !all->type;
}

/* In `let b: Base = same(derived)` with func same<T>(_ t: T) -> T the T is Derived, and the result is converted. The T of
 * `a ?? b` is the nearest class that both sides are of, whatever the place wants (measured with 17 forms). */
static bool takes_superclass(TqFile *f, const TqNode *n, const TqCall *call, const Ty *given, Together all) {
    const AstExpr *callee = n->expr->kind == EXPR_CALL ? tq_strip(n->expr->as.call.callee) : NULL;
    const Ty *made = call->func_type->as.func.result;
    if (!all.open && all.type == made) return false;
    return given && given != made && (!callee || callee->kind != EXPR_SPECIALIZE) &&
           ty_is(made, TY_NOMINAL) && ty_decl(made)->kind == DCL_CLASS && ty_is_class(f->cx, given, tq_place_sig(f, n->place));
}

/* `throws(E)`: what a function throws that is an argument is E, whatever the place wants. */
static bool throws_shown(TqFile *f, const TqNode *n, const Ty *param, const AstExpr *arg, const Substs *subs, bool *shown) {
    const Ty *wrapped = param ? ty_wrapped(f->cx, param) : NULL;
    if (wrapped && wrapped->kind == TY_FUNC) param = wrapped;
    const Ty *thrown = param && param->kind == TY_FUNC ? param->as.func.thrown : NULL;
    if (!subs || !thrown || thrown->kind != TY_PARAM) return true;
    const Ty *recorded = ty_subst(f->cx, thrown, subs, tq_place_sig(f, n->place));
    if (recorded->kind != TY_EXIST) return true;
    const Ty *t = tq_error_argument(f, arg), **types = ONE_NEW_N(f->cx->scratch, const Ty *, subs->sig->param_count + 1);
    if (!t) return false;
    (void)tq_match(thrown, t, subs->sig, types);
    for (uint32_t k = 0; t == recorded && k < subs->sig->param_count; ++k) shown[k] |= types[k] != NULL;
    return true;
}

/* No type but an existential takes values of both. */
static bool stand_apart(TqFile *f, const Ty *a, const Ty *b) {
    if (!ty_is(a, TY_NOMINAL) || !ty_is(b, TY_NOMINAL) || ty_wrapped(f->cx, a) || ty_wrapped(f->cx, b)) return false;
    const Dcl *one = ty_decl(a), *two = ty_decl(b);
    return one != two && (one->kind != DCL_CLASS || two->kind != DCL_CLASS) && !is_float_pair(f, one, two);
}

static const Ty *param_at(TqFile *f, const GenSig *sig, uint32_t number) {
    uint32_t depth = 0, index = number;
    while (index >= sig->depth_counts[depth]) index -= sig->depth_counts[depth++];
    return ty_param(f->cx, depth, index, sig->params[number].is_pack);
}

/* What the arguments of a call say about dynamic Self, which the checker takes for the class itself: a T that is given a
 * Self is Self, one that is given a value of the class as well is the class (measured). */
typedef struct SelfArgs {
    const Ty *cls;                          /* that Self is one of. NULL: there is no dynamic Self here */
    const GenSig *in;
    const Ty **types;                       /* by number of the type argument: what has Self in it, or NULL */
    bool *plain;                            /* an argument gives what the checker recorded */
} SelfArgs;

static SelfArgs self_args(TqFile *f, const TqNode *n, uint32_t count) {
    SelfArgs all = {.cls = self_class(f, n), .in = tq_place_sig(f, n->place)};
    if (!all.cls) return all;
    all.types = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
    all.plain = ONE_NEW_N(f->cx->scratch, bool, count + 1);
    return all;
}

/* `want` is the parameter as it is declared, `have` the type of its argument. */
static void see_self(TqFile *f, SelfArgs *all, const Substs *subs, const Ty *want, const Ty *have) {
    if (!all->cls || !subs) return;
    const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, subs->sig->param_count + 1);
    const Ty *inside = ty_wrapped(f->cx, want);
    (void)tq_match(inside && !ty_wrapped(f->cx, have) ? inside : want, have, subs->sig, types);
    for (uint32_t k = 0; k < subs->sig->param_count; ++k) {
        if (!types[k]) continue;
        if (types[k]->flags & TY_HAS_SELF && without_self(f, types[k], all->cls, all->in) == subs->types[k]) all->types[k] = types[k];
        else all->plain[k] = true;
    }
}

/* Whether a closure or a literal gives a Self for a T. Its own type was made without Self, so that T cannot be told. */
static bool gives_self(TqFile *f, const TqNode *arg) {
    /* An explicitly typed result converts the returned Self inside the
     * closure. The enclosing call sees the declared class. */
    if (arg->expr->kind == EXPR_CLOSURE && arg->expr->as.closure.ret_type) {
        bool open = false;
        const Ty *type = tq_resolve_open(f, arg->expr->as.closure.ret_type, arg->place, &open);
        if (type && !open && !(type->flags & TY_HAS_SELF)) return false;
    }
    for (uint32_t i = arg->number + 1u; i < arg->end; ++i) {
        TqNode *n = f->nodes.items[i];
        if (n->role != TQ_ROLE_RESULT && n->role != TQ_ROLE_ELEMENT && n->role != TQ_ROLE_KEY &&
            n->role != TQ_ROLE_VALUE && n->role != TQ_ROLE_TUPLE) continue;
        const Ty *t = tq_expr_type(f, n);
        if (t && t->flags & TY_HAS_SELF) return true;
    }
    return false;
}

/* type<T, Metatype>(of: T) -> Metatype, whose declaration does not say what the two have to do with each other. */
static bool gives_type_of(TqFile *f, const Dcl *d) {
    const StrView *texts = NULL;
    uint32_t count = 0;
    bool is = false;
    if (d->kind != DCL_FUNC || d->file != UINT32_MAX || !dcl_semantics(f->cx, d, &texts, &count)) return false;
    for (uint32_t i = 0; i < count; ++i) is |= sv_eq_cstr(texts[i], "typechecker.type(of:)");
    return is;
}

/* Puts the Self in that the arguments show. */
static bool take_self(TqFile *f, const TqNode *n, TqCall *call, const SelfArgs *all, uint32_t from) {
    const Substs *subs = call->callee.subs;
    const bool made = call->callee.decl->kind == DCL_INIT && call->callee.base == TQ_BASE_TYPE && n->expr->kind == EXPR_CALL &&
                      tq_strip(n->expr->as.call.callee)->kind != EXPR_SPECIALIZE;
    const Ty **types = NULL;
    for (uint32_t k = made ? 0 : from; all->cls && subs && k < subs->sig->param_count; ++k) {
        if (!all->types[k] || all->plain[k]) continue;
        if (k < from) return TQ_NO(f, "a generic type that is made of Self");
        if (!types) {
            types = ONE_NEW_N(f->cx->scratch, const Ty *, subs->sig->param_count);
            memcpy(types, subs->types, subs->sig->param_count * sizeof(*types));
        }
        types[k] = all->types[k];
    }
    if (!types) return true;
    if (gives_type_of(f, call->callee.decl) && subs->types[1] == ty_metatype(f->cx, subs->types[0])) types[1] = ty_metatype(f->cx, types[0]);
    subs = ty_substs(f->cx, subs->sig, types, tq_place_sig(f, n->place));
    if (!subs) return TQ_UNKNOWN(f, "a conformance is not known");
    call->callee.subs = subs;
    return tq_holds(f->cx, subs->sig, subs, tq_place_sig(f, n->place), false) ? set_func_type(f, n, call)
                                                                         : TQ_NO(f, "a type argument does not meet a requirement");
}

static bool is_covariant_container(OneCx *cx, const Dcl *d);

static bool is_compatible_arg_type(TqFile *f, const Ty *recorded, const Ty *have, const GenSig *in) {
    if (!recorded || !have || recorded == have) return true;
    const Ty *wr = ty_wrapped(f->cx, recorded);
    if (wr) return true;
    if (recorded->kind == TY_EXIST) return true;
    if (recorded->kind == TY_TUPLE && have->kind == TY_TUPLE &&
        recorded->as.tuple.count == have->as.tuple.count) {
        for (uint32_t i = 0; i < recorded->as.tuple.count; ++i) {
            const TyElem *er = &recorded->as.tuple.elems[i], *eh = &have->as.tuple.elems[i];
            if (er->label.len && eh->label.len && !sv_eq(er->label, eh->label)) return false;
            if (!is_compatible_arg_type(f, er->type, eh->type, in)) return false;
        }
        return true;
    }
    if (recorded->kind != TY_NOMINAL || have->kind != TY_NOMINAL) return false;
    const Dcl *dr = ty_decl(recorded), *dh = ty_decl(have);
    if (!dr || dr->kind == DCL_CLASS || is_float_pair(f, dr, dh) || is_pointer(f, dr) ||
        dr == dcl_known(f->cx, DCL_K_ANY_HASHABLE))
        return true;
    if (dr == dh && is_covariant_container(f->cx, dr) &&
        recorded->as.nominal.arg_count == have->as.nominal.arg_count) {
        for (uint32_t i = 0; i < recorded->as.nominal.arg_count; ++i)
            if (!is_compatible_arg_type(f, recorded->as.nominal.args[i], have->as.nominal.args[i], in)) return false;
        return true;
    }
    (void)in;
    return false;
}

static bool all_params_shown(const GenSig *sig, const Ty *t, uint32_t from, const bool *shown) {
    if (!t || !ty_is_dependent(t)) return true;
    switch (t->kind) {
        case TY_PARAM: {
            if (!sig) return false;
            uint32_t at = t->as.param.index;
            for (uint32_t d = 0; d < t->as.param.depth && d < sig->depth_count; ++d)
                at += sig->depth_counts[d];
            return at < from || (at < sig->param_count && shown[at]);
        }
        case TY_ASSOC: return all_params_shown(sig, t->as.assoc.base, from, shown);
        case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION:
            return all_params_shown(sig, t->as.inner, from, shown);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (!all_params_shown(sig, t->as.tuple.elems[i].type, from, shown)) return false;
            return true;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (!all_params_shown(sig, t->as.func.params[i].type, from, shown)) return false;
            return all_params_shown(sig, t->as.func.result, from, shown) &&
                   (!t->as.func.thrown || all_params_shown(sig, t->as.func.thrown, from, shown));
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                if (!all_params_shown(sig, t->as.nominal.args[i], from, shown)) return false;
            return true;
        default: return false;
    }
}

/* An associated value can carry additional marker constraints from its
 * receiver. Dropping just those markers leaves the witnesses unchanged. */
static bool drops_only_markers(const Ty *from, const Ty *to) {
    if (!ty_is(from, TY_EXIST) || !ty_is(to, TY_EXIST) || from->as.exist.proto_count <= to->as.exist.proto_count ||
        from->as.exist.superclass != to->as.exist.superclass || from->as.exist.any_object != to->as.exist.any_object ||
        from->as.exist.inverses != to->as.exist.inverses || from->as.exist.req_count || to->as.exist.req_count) return false;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < from->as.exist.proto_count; i++) {
        const Dcl *p = from->as.exist.protos[i];
        if (kept < to->as.exist.proto_count && p == to->as.exist.protos[kept]) ++kept;
        else if (!(p->flags & DCL_F_MARKER)) return false;
    }
    return kept == to->as.exist.proto_count;
}

/* The checker may take a type argument from the place around the call. An existential is one only if an argument
 * already has that type, or if the place shows it, which tq_call_is_settled asks later; and a parameter `T` has the type
 * of its argument if nothing can be converted. */
static bool arguments_back(TqFile *f, TqNode *n, TqCall *call, Written w, const uint32_t *to, const uint32_t *placed,
                           const DclParam *dparams, uint32_t dparam_count, const TcCallResolution *r) {
    const Substs *subs = call->callee.subs;
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    if (!ty_is(declared, TY_FUNC)) return true;
    const Dcl *nominal = dcl_nominal(f->cx, call->callee.decl);
    const GenSig *outer = NULL;
    if (nominal && !dcl_sig(f->cx, nominal, &outer)) return TQ_NO(f, "the signature of a type is not known");
    uint32_t from = outer ? outer->param_count : 0, count = subs ? subs->sig->param_count : 0;
    bool *shown = ONE_NEW_N(f->cx->scratch, bool, count + 1), *apart = ONE_NEW_N(f->cx->scratch, bool, count + 1);
    const Ty **value_of = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);      /* of a parameter T or T? */
    const Ty *given = NULL;                 /* what an argument gives for the parameter that is the result */
    Together all = {0};
    SelfArgs self = self_args(f, n, count);
    for (uint32_t i = 0; i < w.count; ++i) {
        const AstExpr *arg = tq_strip(w.exprs[i]);
        if (to[i] >= declared->as.func.param_count) continue;
        if (!declared->as.func.params[to[i]].autoclosure &&
            !throws_shown(f, n, declared->as.func.params[to[i]].type, arg, subs, shown))
            return false;
        const Ty *want = param_value(&declared->as.func.params[to[i]]);
        const Ty *plain = ty_wrapped(f->cx, want) ? ty_wrapped(f->cx, want) : want;
        const bool base_settled = settles_itself(arg);
        const bool settled = base_settled || expr_settles_itself(f, n, arg);
        const bool for_result = plain == declared->as.func.result;
        const bool touches_result = declared->as.func.result->kind == TY_PARAM
                                  ? mentions_param(want, declared->as.func.result) : ty_is_dependent(want);
        all.open |= touches_result && (!settled || !for_result);
        for (uint32_t k = 0; !settled && self.cls && ty_is_dependent(want) && k < count; ++k)
            n->may_hide_self |= holds_class(subs->types[k], self.cls);
        if (!settled) {
            /* Even if one side of a dictionary or tuple is an unsettled literal, settled sides still fix their own params. */
            if (subs && ty_is_dependent(plain)) {
                const Ty *have = checked_type(f, tq_node(f, arg));
                if (arg->kind == EXPR_DICT && ty_is(plain, TY_NOMINAL) &&
                    ty_decl(plain) == dcl_known(f->cx, DCL_K_DICTIONARY) && plain->as.nominal.arg_count == 2u &&
                    ty_is(have, TY_NOMINAL) && ty_decl(have) == dcl_known(f->cx, DCL_K_DICTIONARY) &&
                    have->as.nominal.arg_count == 2u) {
                    for (uint32_t side = 0; side < 2u; ++side) {
                        if (!dict_side_settled(f, n, arg, side == 0, have->as.nominal.args[side])) continue;
                        const Ty **pt = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
                        (void)tq_match(plain->as.nominal.args[side], have->as.nominal.args[side], subs->sig, pt);
                        for (uint32_t k = from; k < count; ++k) shown[k] |= pt[k] == subs->types[k];
                    }
                } else if (arg->kind == EXPR_TUPLE && ty_is(plain, TY_TUPLE) &&
                           plain->as.tuple.count == arg->as.tuple.elem_count &&
                           ty_is(have, TY_TUPLE) && have->as.tuple.count == arg->as.tuple.elem_count) {
                    for (uint32_t j = 0; j < arg->as.tuple.elem_count; ++j) {
                        const AstExpr *el = tq_strip(arg->as.tuple.elems[j].value);
                        if (!expr_settles_itself(f, n, el)) continue;
                        const Ty *et = settles_itself(el) ? type_of(f, el) : checked_type(f, tq_node(f, el));
                        if (!et) continue;
                        const Ty **pt = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
                        (void)tq_match(plain->as.tuple.elems[j].type, et, subs->sig, pt);
                        for (uint32_t k = from; k < count; ++k) shown[k] |= pt[k] == subs->types[k];
                    }
                } else if (arg->kind == EXPR_ARRAY && ty_is(plain, TY_NOMINAL) &&
                           ty_decl(plain) == dcl_known(f->cx, DCL_K_ARRAY) && plain->as.nominal.arg_count == 1u &&
                           ty_is(have, TY_NOMINAL) && ty_decl(have) == dcl_known(f->cx, DCL_K_ARRAY) &&
                           have->as.nominal.arg_count == 1u) {
                    const Ty *pe = plain->as.nominal.args[0];
                    const Ty *he = have->as.nominal.args[0];
                    const Ty *pw = ty_wrapped(f->cx, pe);
                    const Ty *hw = ty_wrapped(f->cx, he);
                    if (pw && hw) { pe = pw; he = hw; }
                    if (he->kind == TY_EXIST) {
                        for (uint32_t j = 0; j < arg->as.array.elem_count; ++j) {
                            const AstExpr *el = tq_strip(arg->as.array.elems[j]);
                            if (!expr_settles_itself(f, n, el)) continue;
                            const Ty *et = settles_itself(el) ? type_of(f, el) : checked_type(f, tq_node(f, el));
                            if (et && pw && hw && ty_wrapped(f->cx, et)) et = ty_wrapped(f->cx, et);
                            if (et != he) continue;
                            const Ty **pt = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
                            (void)tq_match(pe, et, subs->sig, pt);
                            for (uint32_t k = from; k < count; ++k) shown[k] |= pt[k] == subs->types[k];
                        }
                    }
                } else if (arg->kind == EXPR_TERNARY) {
                    const Ty *pe = plain, *he = have;
                    const Ty *pw = ty_wrapped(f->cx, pe), *hw = ty_wrapped(f->cx, he);
                    if (pw && hw) { pe = pw; he = hw; }
                    else if (!pw && hw) { he = hw; }
                    if (he && he->kind == TY_EXIST) {
                        const AstExpr *sides[2] = {tq_strip(arg->as.ternary.then_expr), tq_strip(arg->as.ternary.else_expr)};
                        for (uint32_t s = 0; s < 2u; ++s) {
                            if (!expr_settles_itself(f, n, sides[s])) continue;
                            const Ty *et = settles_itself(sides[s]) ? type_of(f, sides[s]) : checked_type(f, tq_node(f, sides[s]));
                            if (et && hw && ty_wrapped(f->cx, et)) et = ty_wrapped(f->cx, et);
                            if (et != he) continue;
                            const Ty **pt = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
                            (void)tq_match(pe, et, subs->sig, pt);
                            for (uint32_t k = from; k < count; ++k) shown[k] |= pt[k] == subs->types[k];
                        }
                    }
                }
            }
            continue;
        }
        const Ty *place = param_value(&call->func_type->as.func.params[placed[i]]);
        /* Supply the resolved parameter now. Asking the enclosing call for it here would recurse. */
        if (arg->kind == EXPR_KEYPATH && ty_is(place, TY_FUNC) && place->as.func.param_count == 1 &&
            ty_is(place->as.func.params[0].type, TY_EXIST)) {
            TqNode *kp = tq_node(f, arg);
            if (!kp || !tq_key_path_for(f, kp, place->as.func.params[0].type)) return false;
        } else if (arg->kind == EXPR_KEYPATH && !arg->as.keypath.root_type && ty_is(place, TY_NOMINAL) &&
                   place->as.nominal.arg_count == 2 && ty_is(place->as.nominal.args[0], TY_TUPLE)) {
            TqNode *kp = tq_node(f, arg);
            if (!kp || !tq_key_path_for(f, kp, place->as.nominal.args[0])) return false;
        }
        const Ty *have = base_settled ? type_of(f, arg) : checked_type(f, tq_node(f, arg));
        if (!have) return false;
        if (ty_wrapped(f->cx, have) && is_unwrapped_for(f, tq_node(f, arg), place)) have = ty_wrapped(f->cx, have);
        if (!may_take(f, place, have))
            return TQ_NO(f, "an argument has another type than its parameter");
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
        const Ty **promoted = NULL;
        if (!subs || !ty_is_dependent(want) || !have || want->kind == TY_PACK_EXPANSION) continue;
        see_self(f, &self, subs, want, have);
        /* A subclass can fix a generic parameter to an existential in its
         * superclass clause. Match that specialization against the formal. */
        if (ty_is(plain, TY_NOMINAL) && plain->as.nominal.decl->kind == DCL_CLASS && ty_is(have, TY_NOMINAL) &&
            have->as.nominal.decl->kind == DCL_CLASS && have->as.nominal.decl != plain->as.nominal.decl) {
            const GenSig *in = tq_place_sig(f, n->place);
            for (const Ty *s = ty_superclass(f->cx, have, in); ty_is(s, TY_NOMINAL); s = ty_superclass(f->cx, s, in)) {
                if (s->as.nominal.decl == plain->as.nominal.decl) {
                    have = s;
                    break;
                }
            }
        }
        (void)tq_match(want, have, subs->sig, types);
        const Ty *inside = ty_wrapped(f->cx, want);
        if (inside && !ty_wrapped(f->cx, have)) {
            promoted = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
            (void)tq_match(inside, have, subs->sig, promoted);
        }
        const Ty *for_it = NULL;
        if (declared->as.func.result->kind == TY_PARAM) {
            for (uint32_t k = 0; k < count && !for_it; ++k) {
                if (param_at(f, subs->sig, k) != declared->as.func.result) continue;
                for_it = types[k] ? types[k] : promoted ? promoted[k] : NULL;
            }
        }
        if (!for_it)
            for (uint32_t k = 0; k < count && !for_it; ++k) for_it = types[k] ? types[k] : promoted ? promoted[k] : NULL;
        if (for_result && !all.open) join(f, n, &all, for_it);
        for (uint32_t k = from; k < count; ++k) {
            const Ty *matched = types[k] ? types[k] : promoted ? promoted[k] : NULL;
            shown[k] |= matched == subs->types[k] || drops_only_markers(matched, subs->types[k]);
            if (matched && (inside ? inside : want)->kind == TY_PARAM) {
                apart[k] |= value_of[k] && stand_apart(f, value_of[k], matched);
                value_of[k] = matched;
            }
            if (types[k] && want->kind == TY_PARAM && want == declared->as.func.result &&
                (!given || types[k] == subs->types[k])) given = types[k];
            bool value = types[k] && (types[k]->kind == TY_NOMINAL || types[k]->kind == TY_TUPLE);
            if (!value || types[k] == subs->types[k] || want->kind != TY_PARAM || (self.cls && self.types[k] == types[k])) continue;
            const Dcl *d = ty_decl(subs->types[k]);
            if (d && !is_compatible_arg_type(f, subs->types[k], types[k], tq_place_sig(f, n->place)))
                return TQ_NO(f, "the checker recorded another type argument than the argument has");
        }
    }
    /* Same-type requirements propagate settled generic arguments (e.g. S.Element == Result<Element, F>). */
    for (bool changed = subs && subs->sig && subs->sig->req_count; changed; ) {
        changed = false;
        const GenSig *sig = subs->sig;
        const GenSig *in = tq_place_sig(f, n->place);
        for (uint32_t i = 0; i < sig->req_count; ++i) {
            const GenReq *req = &sig->reqs[i];
            if (req->kind != GEN_SAME_TYPE || !req->subject || !req->type) continue;
            const bool lhs_ok = all_params_shown(sig, req->subject, from, shown);
            const bool rhs_ok = all_params_shown(sig, req->type, from, shown);
            if (lhs_ok == rhs_ok) continue;
            const Ty *known = ty_subst(f->cx, lhs_ok ? req->subject : req->type, subs, in);
            const Ty *pattern = lhs_ok ? req->type : req->subject;
            if (!known || !ty_known(known) || known->kind == TY_ASSOC) continue;
            const Ty **pt = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
            if (!tq_match(pattern, known, sig, pt)) continue;
            for (uint32_t k = from; k < count; ++k) {
                if (!shown[k] && pt[k] == subs->types[k]) {
                    shown[k] = true;
                    changed = true;
                }
            }
        }
    }
    /* A non-nil, non-literal default argument or untyped throwing context can supply an existential type argument. */
    for (uint32_t k = from; subs && k < count; ++k) {
        if (shown[k] || subs->types[k]->kind != TY_EXIST) continue;
        const Ty *param = param_at(f, subs->sig, k);
        if (declared->as.func.thrown == param && n->tried) {
            shown[k] = true;
            continue;
        }
        for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count && p < dparam_count; ++p) {
            if (call->args[p].kind != TQ_ARG_DEFAULT || dparams[p].def == DCL_DEF_NONE) continue;
            if (!mentions_param(param_value(&declared->as.func.params[p]), param)) continue;
            const AstExpr *def = dparams[p].expr ? tq_strip(dparams[p].expr) : NULL;
            if (def && (def->kind == EXPR_NIL || tq_is_literal(def))) continue;
            if (!mentions_param(declared->as.func.result, param) || (def && def->kind == EXPR_CAST)) {
                shown[k] = true;
                break;
            }
        }
    }
    for (uint32_t k = from; k < count; ++k) {
        if (subs->types[k]->kind != TY_EXIST || shown[k] || literal_decides(f, n, call)) continue;
        TqOpenArg *open = ONE_NEW(f->cx->arena, TqOpenArg);
        *open = (TqOpenArg){.param = param_at(f, subs->sig, k), .apart = apart[k] || r->by_place, .next = n->open_args};
        n->open_args = open;
    }
    /* Restore dynamic Self in the result from a written annotation or
     * member return type, including an optional introduced by try?. */
    if (self.cls && subs && n->place && ty_is_dependent(declared->as.func.result)) {
        TqNode *whole = whole_value(n);
        const Ty *res = NULL;
        if (!n->place->closure && n->role == TQ_ROLE_RESULT) res = tq_place_result(f, n->place);
        else if (whole->role == TQ_ROLE_BINDING && whole->annotation && !tq_type_has_some(whole->annotation)) {
            bool open = false;
            res = tq_resolve_open(f, whole->annotation, whole->place, &open);
            if (open) res = NULL;
        }
        if (res && (res->flags & TY_HAS_SELF)) {
            const Ty *made = call->func_type->as.func.result;
            while (ty_wrapped(f->cx, res) && !ty_wrapped(f->cx, made)) res = ty_wrapped(f->cx, res);
            see_self(f, &self, subs, declared->as.func.result, res);
        }
    }
    if (!take_self(f, n, call, &self, from)) return false;
    if (n->may_hide_self && self.cls && call->callee.subs != subs) {
        bool hides = false;
        for (uint32_t k = 0; k < call->callee.subs->sig->param_count; ++k)
            hides |= holds_class(call->callee.subs->types[k], self.cls);
        n->may_hide_self = hides;
    }
    /* A tuple result converts by its parts, so a single-expression or explicitly typed closure does not widen T to a superclass. */
    if (declared->as.func.result->kind == TY_TUPLE && !r->joined) {
        for (uint32_t k = from; k < count; ++k) {
            const Ty *param = param_at(f, subs->sig, k);
            if (shown[k] || !mentions_param(declared->as.func.result, param) || !ty_is(subs->types[k], TY_NOMINAL) ||
                ty_decl(subs->types[k])->kind != DCL_CLASS || closures_wait(call, declared, param)) continue;
            for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count; ++p) {
                const Ty *place = param_value(&declared->as.func.params[p]);
                const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
                if (!arg || arg->kind != EXPR_CLOSURE || place->kind != TY_FUNC || place->as.func.result != param) continue;
                const AstExpr *val = only_value(arg);
                bool left_out = false;
                const Ty *gives = arg->as.closure.ret_type ? tq_resolve_open(f, arg->as.closure.ret_type, n->place, &left_out)
                                : val && expr_settles_itself(f, n, val) ? type_of(f, tq_strip(val)) : NULL;
                if (gives && gives != subs->types[k] && ty_is_class(f->cx, gives, tq_place_sig(f, n->place)))
                    return TQ_NO(f, "a type argument may come from the place around the call");
            }
        }
    }
    bool result_shown = false;
    if (subs && declared->as.func.result->kind == TY_PARAM) {
        for (uint32_t k = from; k < count; ++k) {
            if (param_at(f, subs->sig, k) != declared->as.func.result) continue;
            result_shown = shown[k];
            if (!result_shown && given && given != subs->types[k]) {
                for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count && !result_shown; ++p) {
                    const Ty *place = param_value(&declared->as.func.params[p]);
                    const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
                    if (!arg || arg->kind != EXPR_CLOSURE || place->kind != TY_FUNC) continue;
                    const Ty *cr = place->as.func.result, *cw = ty_wrapped(f->cx, cr);
                    if (cr != declared->as.func.result && cw != declared->as.func.result) continue;
                    const AstExpr *val = only_value(arg);
                    bool left_out = false;
                    const Ty *gives = arg->as.closure.ret_type
                                    ? tq_resolve_open(f, arg->as.closure.ret_type, n->place, &left_out)
                                    : val && expr_settles_itself(f, n, val) ? type_of(f, tq_strip(val)) : NULL;
                    if (gives && cw && ty_wrapped(f->cx, gives)) gives = ty_wrapped(f->cx, gives);
                    if (gives && (gives == subs->types[k] || common_class(f, n, given, gives) == subs->types[k]))
                        result_shown = true;
                }
            }
            break;
        }
    }
    return r->joined || result_shown || !takes_superclass(f, n, call, given, all) ||
           TQ_NO(f, "a type argument may come from the place around the call");
}

/* When a protocol requirement such as Equatable.== is resolved to an inherited superclass witness (e.g. Base.==),
 * the checker records the requirement's parameter type (the subclass) while the witness expects the superclass. */
static bool witness_param_agrees(TqFile *f, const TqNode *n, const TqCall *call, const Dcl *orig, uint32_t p,
                                 const Ty *param_type, const TcType *found) {
    if (!orig || orig == call->callee.decl || !orig->parent || orig->parent->kind != DCL_PROTOCOL) return false;
    const Ty *owner = instance_of(call->callee.base_type);
    const Dcl *cls = owner ? ty_decl(owner) : NULL;
    if (!cls || cls->kind != DCL_CLASS || !tq_agrees(f, owner, found)) return false;
    const DclParam *orig_params = NULL;
    uint32_t orig_count = 0;
    if (!dcl_params(f->cx, orig, &orig_params, &orig_count) || p >= orig_count) return false;
    const Ty *op = orig_params[p].type;
    if (!op || op->kind != TY_PARAM || op->as.param.depth || op->as.param.index) return false;
    const GenSig *in = tq_place_sig(f, n->place);
    for (const Ty *cur = ty_superclass(f->cx, owner, in); ty_known(cur); cur = ty_superclass(f->cx, cur, in))
        if (cur == param_type) return true;
    return false;
}

static const TqCall *finish_call_from(TqFile *f, TqNode *n, TqCall *call, const TcCallResolution *r, const Dcl *orig) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!set_func_type(f, n, call)) return NULL;
    if (!dcl_params(f->cx, call->callee.decl, &params, &count))
        return TQ_UNKNOWN(f, "the parameters of a declaration are not known");
    Written w = written_args(f, n->expr);
    if (r && (r->argument_count != w.count || r->parameter_count != count))
        return TQ_UNKNOWN(f, "the checker counted the arguments differently");
    if (!place_args(f, n, call, w, r, params, count)) return NULL;
    uint32_t all = 0;
    const uint32_t *first = first_of(f, r, params, count, &all);
    for (uint32_t p = 0; r && p < count; ++p) {
        if (params[p].variadic) continue;
        const TcType *found = r->parameter_types[p];
        const bool pack = is_pack_param(&params[p]);
        if (pack && (found->exist != TC_PACK_VALUE || found->as.tuple.count != call->args[p].count))
            return TQ_UNKNOWN(f, "the checker counted a parameter pack differently");
        for (uint32_t i = 0; i < (pack ? call->args[p].count : 1); ++i) {
            const Ty *param_type = call->func_type->as.func.params[first[p] + i].type;
            const TcType *tc_param = pack ? found->as.tuple.elems[i].type : found;
            if (!tq_agrees(f, param_type, tc_param) &&
                (pack || !witness_param_agrees(f, n, call, orig, p, param_type, tc_param)))
                return TQ_UNKNOWN(f, "the checker found another type for a parameter");
        }
    }
    if (r && !arguments_back(f, n, call, w, r->argument_to_parameter, n->to_param, params, count, r)) return NULL;
    TqCall *kept = ONE_NEW(f->cx->arena, TqCall);
    *kept = *call;
    return kept;
}

static const TqCall *finish_call(TqFile *f, TqNode *n, TqCall *call, const TcCallResolution *r) {
    return finish_call_from(f, n, call, r, NULL);
}

/* The declaration behind a name, member, call or subscript. *known false: not found out. */
static const Dcl *used_decl(TqFile *f, TqNode *n, bool *known) {
    const AstExpr *e = n->expr;
    *known = true;
    if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) {
        const TqCall *c = tq_expr_call(f, n);
        return c && c->kind == TQ_CALL_FUNC ? c->callee.decl : NULL;
    }
    if (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER && e->kind != EXPR_IMPLICIT_MEMBER) return NULL;
    if (tq_asks_isolation(f, e)) return NULL;
    if (e->kind == EXPR_MEMBER && ty_is(type_of(f, e->as.member.base), TY_TUPLE)) return NULL;      /* an element */
    const TqRef *r = tq_expr_ref(f, n);
    *known = r != NULL;
    return r ? r->decl : NULL;
}

/* A call of a value: closures, variables of function type, results of calls. One of type T! is forced. */
static const TqCall *value_call(TqFile *f, TqNode *n) {
    const Ty *t = type_of(f, n->expr->as.call.callee);
    if (t && ty_wrapped(f->cx, t)) {
        bool known = false;
        const Dcl *d = used_decl(f, tq_node(f, tq_strip(n->expr->as.call.callee)), &known);
        if (!d || !(d->flags & DCL_F_IUO)) return TQ_UNKNOWN(f, "a call of an optional function");
        t = ty_wrapped(f->cx, t);
    }
    if (!t || t->kind != TY_FUNC) return t ? TQ_UNKNOWN(f, "a call of something that is no function") : NULL;
    TqCall call = {.kind = TQ_CALL_VALUE, .func_type = t, .can_throw = t->as.func.thrown != NULL};
    if (!place_args(f, n, &call, written_args(f, n->expr), NULL, NULL, t->as.func.param_count)) return NULL;
    TqCall *kept = ONE_NEW(f->cx->arena, TqCall);
    *kept = call;
    return kept;
}

/* `Int8(5)`: the literal has that type at once, no init is called. */
static bool is_literal_cast(TqFile *f, const TqNode *n, const Ty *made) {
    const AstExpr *e = n->expr;
    if (e->as.call.arg_count != 1 || e->as.call.trailer_count || e->as.call.args[0].label.len) return false;
    const AstExpr *arg = tq_strip(e->as.call.args[0].value);
    if (!tq_is_literal(arg) || arg->kind == EXPR_ARRAY || arg->kind == EXPR_DICT) return false;
    const Conf *conf = NULL;
    const Dcl *proto = NULL;
    return literal_conf(f, arg, made, tq_place_sig(f, n->place), &conf, &proto);
}

static const TqCall *tuple_cast(TqFile *f, TqNode *n, const Ty *made) {
    const AstExpr *e = n->expr;
    const uint32_t count = e->as.call.arg_count;
    if (count != made->as.tuple.count && count != 1)
        return TQ_UNKNOWN(f, "the arguments of a tuple conversion do not match");
    TqCall *call = ONE_NEW(f->cx->arena, TqCall);
    call->kind = TQ_CALL_CAST;
    TqArg *args = ONE_NEW_N(f->cx->arena, TqArg, count ? count : 1u);
    uint32_t *order = ONE_NEW_N(f->cx->arena, uint32_t, count ? count : 1u);
    call->arg_count = count;
    call->order_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr **slot = ONE_NEW(f->cx->arena, const AstExpr *);
        *slot = e->as.call.args[i].value;
        args[i].exprs = slot;
        args[i].count = 1;
        order[i] = i;
    }
    call->args = args;
    call->order = order;
    n->cast_to = made;
    return call;
}

static const TqCall *literal_cast(TqFile *f, TqNode *n, const Ty *made) {
    TqCall *call = ONE_NEW(f->cx->arena, TqCall);
    call->kind = TQ_CALL_CAST;
    TqArg *arg = ONE_NEW(f->cx->arena, TqArg);
    arg->exprs = written_args(f, n->expr).exprs;
    arg->count = 1;
    call->args = arg;
    call->arg_count = 1;
    call->order = ONE_NEW(f->cx->arena, uint32_t);
    call->order_count = 1;
    n->cast_to = made;
    return call;
}

/* A function that throws, also inside of Optionals and tuples. */
static bool is_throwing(TqFile *f, const Ty *t) {
    while (ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    if (t->kind == TY_FUNC) return t->as.func.thrown != NULL;
    for (uint32_t i = 0; t->kind == TY_TUPLE && i < t->as.tuple.count; ++i)
        if (is_throwing(f, t->as.tuple.elems[i].type)) return true;
    return false;
}

/* Whether a function marked `rethrows` throws because of the argument for `p`, as stock has it: a `nil` throws nothing,
 * and a default value does if its type does. */
static bool argument_throws(TqFile *f, const DclParam *p, const TyParam *type, const TqArg *arg, bool *out) {
    *out = false;
    if (!is_throwing(f, type->type)) return true;
    if (arg->kind == TQ_ARG_DEFAULT) return *out = !p->expr || tq_strip(p->expr)->kind != EXPR_NIL, true;
    for (uint32_t i = 0; i < arg->count && !*out; ++i) {
        const AstExpr *e = tq_strip(arg->exprs[i]);
        if (e->kind == EXPR_NIL || e->kind == EXPR_KEYPATH) continue;
        if (type->autoclosure) {
            if (!tq_throws_inside(f, e, out)) return false;
            continue;
        }
        if (e->kind == EXPR_CLOSURE) {              /* its whole type can depend on this call */
            bool known = false;
            *out = tq_thrown_by_closure(f, tq_node(f, e), &known) != NULL;
            if (!known) return false;
            continue;
        }
        const Ty *t = type_of(f, e);
        if (!t) return false;
        *out = is_throwing(f, t);
    }
    return true;
}

static bool has_rethrows_attr(const Dcl *proto) {
    if (!proto || !proto->ast) return false;
    for (uint32_t i = 0; i < proto->ast->attrs.count; ++i)
        if (sv_eq_cstr(proto->ast->attrs.items[i].name, "@rethrows")) return true;
    return false;
}

static bool witness_throws(TqFile *f, const Dcl *proto, const Ty *t, const Conf *conf, const GenSig *in, bool *out) {
    while (conf && conf->kind == CONF_INHERITED) conf = conf->base;
    if (conf && conf->type) t = conf->type;
    const Dcl *never = dcl_known(f->cx, DCL_K_NEVER);
    DclList members = {0};
    if (!dcl_members(f->cx, proto, &members)) return TQ_NO(f, "the requirements of a @rethrows protocol are not known");
    for (uint32_t m = 0; m < members.count && !*out; ++m) {
        const Dcl *req = members.items[m];
        if (req->kind != DCL_FUNC && req->kind != DCL_INIT && req->kind != DCL_SUBSCRIPT && req->kind != DCL_VAR) continue;
        if (!(req->flags & DCL_F_THROWS)) continue;
        if (!conf || conf->kind != CONF_CONCRETE || !conf->stated) {
            *out = true;
            return true;
        }
        DclWitness w = {0};
        if (!dcl_witness(f->cx, conf->stated, req, &w))
            return TQ_NO(f, "whether a conformance to a @rethrows protocol throws is not known");
        if (!w.decl || !(w.decl->flags & DCL_F_THROWS)) continue;
        const Ty *wt = dcl_type(f->cx, w.decl);
        if (!ty_known(wt)) return TQ_NO(f, "whether a conformance to a @rethrows protocol throws is not known");
        if (w.subs) {
            const Ty *sub = ty_subst(f->cx, wt, w.subs, w.sig);
            if (!ty_known(sub)) return TQ_NO(f, "whether a conformance to a @rethrows protocol throws is not known");
            wt = sub;
        }
        if (t->kind == TY_NOMINAL && w.sig && t->as.nominal.arg_count <= w.sig->param_count) {
            const uint32_t n = w.sig->param_count;
            const Ty **args = ONE_NEW_N(f->cx->scratch, const Ty *, n);
            uint32_t depth = 0, idx = 0;
            for (uint32_t k = 0; k < n; ++k, ++idx) {
                while (depth < w.sig->depth_count && idx >= w.sig->depth_counts[depth]) {
                    idx = 0;
                    ++depth;
                }
                args[k] = k < t->as.nominal.arg_count ? t->as.nominal.args[k]
                                                      : ty_param(f->cx, depth, idx, w.sig->params[k].is_pack);
            }
            const Substs *cs = ty_substs(f->cx, w.sig, args, in);
            if (cs) wt = ty_subst(f->cx, wt, cs, in);
        }
        const Ty *thrown = NULL;
        if (wt->kind == TY_FUNC) {
            thrown = wt->as.func.thrown;
            if (!thrown && wt->as.func.result && wt->as.func.result->kind == TY_FUNC)
                thrown = wt->as.func.result->as.func.thrown;
        }
        if (!thrown) continue;
        if (!never || ty_is_dependent(thrown) || ty_decl(thrown) != never) *out = true;
    }
    return true;
}

/* A function marked `rethrows` also throws because of a type that its signature wants to be an AsyncSequence, an
 * iterator of one (if the Failure of that type is not Never), or a @rethrows protocol with a throwing witness.
 * Measured: these protocols alone, none that inherits them. */
static bool sequence_throws(TqFile *f, const TqNode *n, const Substs *subs, bool *out) {
    const Dcl *sequence = dcl_known(f->cx, DCL_K_ASYNC_SEQUENCE), *iterator = dcl_known(f->cx, DCL_K_ASYNC_ITERATOR);
    const Dcl *never = dcl_known(f->cx, DCL_K_NEVER);
    const GenSig *in = tq_place_sig(f, n->place);
    for (uint32_t i = 0; subs && i < subs->sig->req_count && !*out; ++i) {
        const GenReq *r = &subs->sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        if (r->proto == sequence || r->proto == iterator) {
            DclList named = {0};
            const Dcl *failure = NULL;
            if (!dcl_lookup(f->cx, r->proto, sv_from_cstr("Failure"), &named)) return TQ_NO(f, "a protocol is not known");
            for (uint32_t k = 0; k < named.count; ++k)
                if (named.items[k]->kind == DCL_ASSOC) failure = named.items[k];
            const Ty *t = ty_subst(f->cx, r->subject, subs, in);
            const Conf *conf = NULL;
            if (!failure || !never || !ty_known(t) || ty_conforms(f->cx, t, r->proto, in, &conf) != TY_YES)
                return TQ_NO(f, "what an asynchronous sequence throws is not known");
            const Ty *error = ty_witness_type(f->cx, conf, failure, in);
            if (!ty_known(error)) return TQ_NO(f, "what an asynchronous sequence throws is not known");
            *out = ty_decl(error) != never;
        } else if (has_rethrows_attr(r->proto)) {
            const Ty *t = ty_subst(f->cx, r->subject, subs, in);
            const Conf *conf = NULL;
            if (!ty_known(t) || ty_conforms(f->cx, t, r->proto, in, &conf) != TY_YES)
                return TQ_NO(f, "whether a conformance to a @rethrows protocol throws is not known");
            if (!witness_throws(f, r->proto, t, conf, in, out)) return false;
        }
    }
    return true;
}

static bool rethrows_conformance_throws(TqFile *f, const TqNode *n, const Substs *subs, bool *out) {
    const GenSig *in = tq_place_sig(f, n->place);
    for (uint32_t i = 0; subs && i < subs->sig->req_count && !*out; ++i) {
        const GenReq *r = &subs->sig->reqs[i];
        if (r->kind != GEN_CONFORMS || !has_rethrows_attr(r->proto)) continue;
        const Ty *t = ty_subst(f->cx, r->subject, subs, in);
        const Conf *conf = NULL;
        if (!ty_known(t) || ty_conforms(f->cx, t, r->proto, in, &conf) != TY_YES)
            return TQ_NO(f, "whether a conformance to a @rethrows protocol throws is not known");
        if (!witness_throws(f, r->proto, t, conf, in, out)) return false;
    }
    return true;
}

/* Whether a function marked `rethrows` throws here depends on its arguments. `try` around it does not tell. */
static bool set_can_throw(TqFile *f, const TqNode *n, TqCall *call) {
    if (!call->func_type->as.func.thrown) return true;
    const AstDecl *ast = call->callee.decl->ast;
    if (!n->tried && !n->guarded_try) {
        /* A call to a @rethrows-bounded rethrows function without try throws if a conformance witness throws. */
        if (ast && (ast->mods & MOD_RETHROWS) && call->callee.subs) {
            bool throws_by_conf = false;
            if (!rethrows_conformance_throws(f, n, call->callee.subs, &throws_by_conf)) return false;
            if (throws_by_conf) {
                (void)one_refuse(f->cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_BASE, n->expr->loc,
                                 "call can throw, but it is not marked with 'try' and the error is not handled");
                return TQ_NO(f, "call can throw, but it is not marked with 'try' and the error is not handled");
            }
        }
        return true;       /* the source is right, so nothing throws */
    }
    call->can_throw = true;
    if (!ast || !(ast->mods & MOD_RETHROWS)) return true;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, call->callee.decl, &params, &count) || count != call->arg_count)
        return TQ_NO(f, "the parameters of a declaration are not known");
    call->can_throw = false;
    if (!sequence_throws(f, n, call->callee.subs, &call->can_throw)) return false;
    const TyParam *types = call->func_type->as.func.params;
    for (uint32_t p = 0; p < count && !call->can_throw; ++p) {
        if (!argument_throws(f, &params[p], types, &call->args[p], &call->can_throw)) return false;
        types += call->args[p].kind == TQ_ARG_PACK ? call->args[p].count : 1;
    }
    return true;
}

static const Ty *written_open(TqFile *f, const TqNode *n, bool *left_out) {
    const AstType *t = tq_written_type(f, n->expr);
    return t ? tq_resolve_open(f, t, n->place, left_out) : NULL;
}

/* The type that `n` names in the source. NULL: it names none, or arguments are left out. */
static const Ty *written(TqFile *f, const TqNode *n) {
    bool left_out = false;
    return written_open(f, n, &left_out);
}

/* The type that the name `n` stands for, without its arguments. */
static const Dcl *named_type(TqFile *f, const TqNode *n, const TcDeclRef *d) {
    if (!d->declaration) return tq_named_type(f, tc_expr_type(f->mod->tc, n->expr), d->name);
    const Dcl *decl = tq_source_decl(f, d->declaration, d->name);
    return !decl || dcl_is_type(decl) ? decl : TQ_UNKNOWN(f, "type arguments for an alias");
}

/* `Array<_>(…)`: the call decides, as if nothing were written. */
static bool leaves_args_out(TqFile *f, const TqNode *n) {
    bool left_out = false;
    for (uint32_t i = 0; i < n->expr->as.specialize.type_arg_count && !left_out; ++i)
        (void)tq_resolve_open(f, n->expr->as.specialize.type_args[i], n->place, &left_out);
    return left_out;
}

/* The type `Pair<Int, String>`, which the checker leaves to the call around it. */
static const Ty *specialized(TqFile *f, const TqNode *n) {
    if (leaves_args_out(f, n)) return instance_of(checked_type(f, n));
    const AstExpr *e = n->expr;
    bool left_out = false;
    const Ty *whole = written_open(f, n, &left_out);
    if (left_out) return instance_of(checked_type(f, n));
    if (whole) return whole;
    TqNode *base = tq_node(f, tq_strip(e->as.specialize.base));
    const TcDeclRef *d = base ? tc_expr_decl(f->mod->tc, base->expr) : NULL;
    if (!d || d->kind != TC_REF_TYPE) return TQ_UNKNOWN(f, "type arguments for something that is no type");
    const Dcl *decl = named_type(f, base, d);
    const GenSig *sig = NULL;
    uint32_t count = e->as.specialize.type_arg_count;
    if (!decl) return NULL;
    if (!dcl_sig(f->cx, decl, &sig)) return tq_unknown_dcl(f, decl, "the signature of a type is not known");
    if (!sig || sig->param_count != count) return TQ_UNKNOWN(f, "type arguments for a type around");
    const Ty **args = ONE_NEW_N(f->cx->scratch, const Ty *, count + 1);
    for (uint32_t i = 0; i < count; ++i)
        if (!(args[i] = tq_resolve(f, e->as.specialize.type_args[i], n->place))) return NULL;
    return ty_nominal(f->cx, decl, args, count);
}

/* A class that inherits an init has one of its own, which makes an instance of that class. Not so a convenience init:
 * it is called on the metatype of the subclass and gives one of those, though its signature names its own class. */
static bool own_init(TqFile *f, const Ty *made, TqRef *r) {
    const Dcl *cls = ty_decl(made);
    const DclParam *theirs = NULL, *mine = NULL;
    uint32_t count = 0, other = 0;
    const Dcl *of = dcl_nominal(f->cx, r->decl);
    if (!cls || cls->kind != DCL_CLASS || of == cls) return true;
    if (of && of->kind == DCL_PROTOCOL) return true;          /* that of an extension: all who conform use the same one */
    DclList all = {0};
    const Dcl *found = NULL;
    if (!dcl_params(f->cx, r->decl, &theirs, &count) || !dcl_lookup(f->cx, cls, sv_from_cstr("init"), &all))
        return TQ_NO(f, "the inits of a class are not known");
    for (uint32_t i = 0; i < all.count; ++i) {
        const Dcl *d = all.items[i];
        if (d->kind != DCL_INIT || !(d->flags & DCL_F_IMPLICIT)) continue;
        if (dcl_inherits_init(f->cx, d, r->decl)) {           /* above a generic class the types of its parameters differ */
            found = d;
            break;
        }
        if (!dcl_params(f->cx, d, &mine, &other)) return tq_unknown_dcl(f, d, "an inherited init is not known") != NULL;
        bool same = other == count;
        for (uint32_t k = 0; same && k < count; ++k)
            same = sv_eq(mine[k].label, theirs[k].label) && mine[k].type == theirs[k].type;
        if (same && found) return TQ_NO(f, "two inherited inits look the same");
        if (same) found = d;
    }
    if (!found && (r->decl->flags & DCL_F_CONVENIENCE)) return true;
    r->decl = found;
    return found || TQ_NO(f, "the init that a class inherits is not known");
}

bool tq_asks_isolation(TqFile *f, const AstExpr *e) {
    const TcDeclRef *d = e->kind == EXPR_MEMBER ? tc_expr_decl(f->mod->tc, e) : NULL;
    if (!d || d->kind != TC_REF_PROPERTY || d->declaration || !sv_eq_cstr(e->as.member.member.name, "isolation")) return false;
    const Ty *base = e->as.member.base ? type_of(f, e->as.member.base) : NULL;
    return ty_is(base, TY_FUNC) && base->as.func.iso == TY_ISO_ERASED;
}

static const Ty *any_actor(TqFile *f) {
    const Dcl *actor = dcl_known(f->cx, DCL_K_ACTOR);
    return actor ? ty_exist(f->cx, &actor, 1, NULL, true, NULL, 0) : TQ_UNKNOWN(f, "the protocol of actors is not known");
}

/* `Builtin.name(...)` in the body of a library function. No declaration has these functions: the checker made the
 * signature, and what the call does is known by its name only. */
bool tq_names_builtin(TqFile *f, const AstExpr *callee) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, callee);
    if (!d || d->origin != TC_ORIGIN_BUILTIN || d->kind != TC_REF_FUNC || callee->kind != EXPR_MEMBER) return false;
    const AstExpr *base = callee->as.member.base;
    const TcDeclRef *module = base && base->kind == EXPR_IDENT ? tc_expr_decl(f->mod->tc, base) : NULL;
    return module && module->kind == TC_REF_MODULE && sv_eq_cstr(module->name, "Builtin");
}

static const TqCall *builtin_call(TqFile *f, TqNode *n, const TcDeclRef *d) {
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, n->expr);
    Written w = written_args(f, n->expr);
    if (!r || r->argument_count != w.count || r->parameter_count < w.count)
        return TQ_UNKNOWN(f, "the checker did not record a call of a Builtin function");
    const uint32_t count = r->parameter_count;
    TyParam *params = ONE_NEW_N(f->cx->scratch, TyParam, count + 1);
    for (uint32_t i = 0; i < count; ++i) {
        params[i].type = tq_type_of(f, r->parameter_types[i], n->place);
        if (!params[i].type) return NULL;
        const TcType *written = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)r->parameter_types[i]);
        if (written->kind == TC_TY_FUNC && ty_is(params[i].type, TY_FUNC)) {
            TyFunc stays = params[i].type->as.func;
            if (!written->as.func.is_escaping) stays.escaping = false;
            if (!written->as.func.is_caller_isolated && stays.iso == TY_ISO_CALLER) stays.iso = TY_ISO_NONE;
            if (stays.escaping != params[i].type->as.func.escaping || stays.iso != params[i].type->as.func.iso)
                params[i].type = ty_func(f->cx, &stays);
        }
    }
    for (uint32_t i = 0; i < w.count; ++i) {
        const uint32_t p = r->argument_to_parameter ? r->argument_to_parameter[i] : i;
        if (p >= count) return TQ_NO(f, "an argument without a parameter"), NULL;
        if (w.exprs[i]->kind == EXPR_INOUT) params[p].own = TY_OWN_INOUT;
    }
    const Ty *result = tq_type_of(f, r->result_type, n->place);
    if (!result) return NULL;
    TyFunc type = {.params = params, .param_count = count, .result = result};
    TqCall call = {.kind = TQ_CALL_BUILTIN, .func_type = ty_func(f->cx, &type), .builtin = d->name};
    if (r->substitution_count) {
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, r->substitution_count);
        for (uint32_t i = 0; i < r->substitution_count; ++i)
            if (!(types[i] = tq_type_of(f, r->substitutions[i].type, n->place))) return NULL;
        call.builtin_subs = ty_substs_plain(f->cx, types, r->substitution_count);
    }
    if (!place_args(f, n, &call, w, r, NULL, call.func_type->as.func.param_count)) return NULL;
    call.order = NULL;
    call.order_count = 0;
    TqCall *kept = ONE_NEW(f->cx->arena, TqCall);
    *kept = call;
    return n->call = kept;
}

/* `[Int](...)` and `Int?(...)`: the callee is written like a value, but names a type whose init is called. */
static bool is_type_in_brackets(const AstExpr *callee, const TcDeclRef *d) {
    bool like_value = callee->kind == EXPR_ARRAY || callee->kind == EXPR_DICT || callee->kind == EXPR_OPTIONAL_CHAIN;
    return like_value && d && d->kind == TC_REF_INIT;
}

bool tq_is_called_type(const TqFile *f, const TqNode *n) {
    const TqNode *call = callee_of(n);
    return call && tq_strip(n->expr) == n->expr && is_type_in_brackets(n->expr, tc_expr_decl(f->mod->tc, call->expr));
}

static const Ty *type_in_brackets(TqFile *f, const TqNode *callee) {
    const Ty *t = checked_type(f, callee), *said = t && self_class(f, callee) ? written(f, callee) : NULL;
    if (said && said->flags & TY_HAS_SELF) return said;
    return !t || t->kind == TY_METATYPE ? instance_of(t) : TQ_UNKNOWN(f, "a call of something that is no type");
}

/* The callee does not name the function that the checker found: it is a value, called by itself or by its method. */
static bool calls_value(const AstExpr *callee, const TcDeclRef *d) {
    if (callee->kind == EXPR_MEMBER) return !sv_eq(callee->as.member.member.name, d->name);
    return (callee->kind != EXPR_IDENT && callee->kind != EXPR_IMPLICIT_MEMBER) || !sv_eq(callee->as.ident.name, d->name);
}

static const TqCall *call_of_value(TqFile *f, TqNode *n, const AstExpr *callee, const TcDeclRef *d,
                                   const TcCallResolution *r) {
    const AstExpr *e = n->expr;
    const Ty *value = type_of(f, callee);
    if (!value) return NULL;
    if (value->kind == TY_FUNC) return value_call(f, n);
    if (d->kind != TC_REF_METHOD) return TQ_UNKNOWN(f, "a call of a value that is no function and has no method for it");
    TqCall call = {.kind = TQ_CALL_FUNC};
    TqUse use = {.name = d->name, .kind = d->kind, .is_static = d->is_static, .base = value, .call = r,
                 .args = e->as.call.args, .arg_count = e->as.call.arg_count, .whole = e, .place = n->place};
    if (!find_decl(f, d, &use, &call.callee) || !tq_set_base(f, n, &call.callee, TQ_BASE_EXPR, value) ||
        !tq_substs(f, call.callee.decl, instance_of(call.callee.base_type), r, e, n->place, &call.callee.subs))
        return NULL;
    const TqCall *kept = finish_call(f, n, &call, r);
    n->call = kept;
    return kept && set_can_throw(f, n, (TqCall *)(uintptr_t)kept) ? kept : NULL;
}

static bool names_value(TcDeclRefKind k) {
    return k == TC_REF_NONE || k == TC_REF_VAR || k == TC_REF_PROPERTY || k == TC_REF_TUPLE_ELEMENT;
}

/* When an unbound generic constructor or enum-case call like `Optional(o)` / `Optional.some(o)` inside `extension P`
 * fails `checked_type` because the checker does not tell `Self` from `any P`, recover the constructed type from context
 * or arguments. */
static const Ty *recover_type_from_call(TqFile *f, TqNode *n, TqNode *c, const TcDeclRef *named,
                                        StrView member_name, const TcDeclRef *d) {
    const Dcl *td = named_type(f, c, named);
    const GenSig *sig = NULL;
    if (!td || !dcl_sig(f->cx, td, &sig) || !sig || !sig->param_count) return NULL;
    const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
    if (n->role == TQ_ROLE_RESULT || n->role == TQ_ROLE_CAST || (n->role == TQ_ROLE_BINDING && n->annotation)) {
        const Ty *want = tq_expr_want(f, n);
        if (want && ty_is(want, TY_NOMINAL) && ty_decl(want) == td && tq_agrees(f, want, tc)) return want;
    }
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, n->expr);
    DclList members = {0};
    const bool want_init = sv_eq_cstr(member_name, "init");
    if (!r || !d || (want_init ? d->kind != TC_REF_INIT : d->kind != TC_REF_CASE) ||
        !dcl_lookup(f->cx, td, member_name, &members)) return NULL;
    const AstExpr *e = n->expr;
    const Written w = written_args(f, e);
    if (r->argument_count != w.count) return NULL;
    for (uint32_t m = 0; m < members.count; ++m) {
        const Dcl *mem = members.items[m];
        const DclParam *params = NULL;
        uint32_t pcount = 0;
        if ((want_init ? mem->kind != DCL_INIT : mem->kind != DCL_CASE) ||
            !dcl_params(f->cx, mem, &params, &pcount) || pcount != r->parameter_count)
            continue;
        const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
        for (uint32_t i = 0; i < w.count; ++i) {
            uint32_t p = r->argument_to_parameter[i];
            const AstExpr *arg = tq_strip(w.exprs[i]);
            if (p >= pcount || arg->kind == EXPR_NIL || arg->kind == EXPR_CLOSURE ||
                (tq_is_literal(arg) && arg->kind != EXPR_ARRAY && arg->kind != EXPR_DICT)) continue;
            const Ty *have = type_of(f, arg);
            if (have) (void)tq_match(params[p].type, have, sig, types);
        }
        bool complete = true;
        for (uint32_t k = 0; k < sig->param_count; ++k) complete &= types[k] != NULL;
        if (!complete) continue;
        const Ty *made = ty_nominal(f->cx, td, types, sig->param_count);
        if (tq_agrees(f, made, tc)) return made;
    }
    return NULL;
}

static bool apply_result_context(TqFile *f, TqNode *n, TqCall *call);

static const TqCall *plain_call(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    const AstExpr *callee = tq_strip(e->as.call.callee);
    TqNode *with_args = callee->kind == EXPR_SPECIALIZE ? tq_node(f, callee) : NULL;
    if (with_args) callee = tq_strip(callee->as.specialize.base);
    TqNode *c = tq_node(f, callee);
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    const TcDeclRef *named = tc_expr_decl(f->mod->tc, callee);
    if (!c) return TQ_UNKNOWN(f, "an expression outside of every body");
    if (tq_names_builtin(f, callee)) return builtin_call(f, n, d);
    bool names_type = callee->kind == EXPR_TYPE || (named && named->kind == TC_REF_TYPE);
    const Ty *made = !names_type ? NULL : with_args ? specialized(f, with_args) : instance_of(checked_type(f, c));
    if (names_type && !with_args && !made && is_ambiguous_self(f->why) && named && named->kind == TC_REF_TYPE) {
        const char *why = f->why;
        made = recover_type_from_call(f, n, c, named, sv_from_cstr("init"), d);
        if (!made) f->why = why;
    }
    if (!names_type && is_type_in_brackets(callee, d)) {
        names_type = true;
        made = type_in_brackets(f, c);
    }
    if (names_type && !made) return NULL;
    if (made && is_literal_cast(f, n, made)) return literal_cast(f, n, made);
    if (made && made->kind == TY_TUPLE && !e->as.call.trailer_count) return tuple_cast(f, n, made);
    if ((!d || d->kind == TC_REF_NONE) && named && !names_value(named->kind) && !names_type)
        return TQ_UNKNOWN(f, "the checker did not record a call");
    if ((!d || d->kind == TC_REF_NONE) && callee->kind == EXPR_MEMBER) {
        TqCall any_call = {.kind = TQ_CALL_FUNC};
        if (find_any_object_member(f, c, n, &any_call.callee)) {
            const TqCall *kept = finish_call(f, n, &any_call, NULL);
            if (!kept) return NULL;
            TqCall *mine = (TqCall *)(uintptr_t)kept;
            n->call = kept;
            return set_can_throw(f, n, mine) ? kept : NULL;
        }
    }
    const bool calls_dynamic = callee->kind == EXPR_MEMBER && tc_replaced(f->mod->tc, callee, NULL) && ty_is(type_of(f, callee), TY_FUNC);
    if (!d || names_value(d->kind) || calls_dynamic) return value_call(f, n);
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, e);
    if (!r) return TQ_UNKNOWN(f, "the checker did not record a call");
    TqCall call = {.kind = TQ_CALL_FUNC};
    bool ok;
    if (names_type) {
        if (!made || d->kind != TC_REF_INIT) return TQ_UNKNOWN(f, "the type of a constructor call");
        TqUse use = {.name = sv_from_cstr("init"), .kind = TC_REF_INIT, .is_static = -1, .base = made, .call = r,
                     .args = e->as.call.args, .arg_count = e->as.call.arg_count, .whole = e, .place = n->place};
        ok = find_decl(f, d, &use, &call.callee) && own_init(f, made, &call.callee) &&
             tq_set_base(f, n, &call.callee, TQ_BASE_TYPE, ty_metatype(f->cx, made)) &&
             tq_substs(f, call.callee.decl, made, r, e, n->place, &call.callee.subs);
    } else {
        if (calls_value(callee, d)) return call_of_value(f, n, callee, d, r);
        ok = resolve_ref(f, c, d, r, e, &call.callee);
        const Dcl *found = call.callee.decl;
        const Ty *own = ok && found->kind == DCL_INIT ? instance_of(call.callee.base_type) : NULL;
        if (own && own->kind == TY_SELF) own = own->as.inner;
        if (own) {                                           /* `self.init(…)`, `.init(…)`, `super.init(…)` */
            ok = own_init(f, own, &call.callee) &&
                 (call.callee.decl == found || tq_substs(f, call.callee.decl, own, r, e, n->place, &call.callee.subs));
        }
    }
    if (!ok) return NULL;
    if (call.callee.unbound_method) {                            /* `Type.method(x)`: the arguments are those of a value */
        const Ty *t = type_through(f, c, &call.callee);
        if (!t) return NULL;
        call.func_type = t;
        if (!place_args(f, n, &call, written_args(f, e), NULL, NULL, t->as.func.param_count)) return NULL;
        TqCall *of_value = ONE_NEW(f->cx->arena, TqCall);
        *of_value = call;
        return n->call = of_value;
    }
    const TqCall *kept = finish_call(f, n, &call, r);
    if (!kept) return NULL;
    TqCall *mine = (TqCall *)(uintptr_t)kept;
    n->call = kept;
    return set_can_throw(f, n, mine) && apply_result_context(f, n, mine) ? kept : NULL;
}

/* `[i]` in a key path. */
static const TqCall *part_call(TqFile *f, TqNode *n) {
    const TcKeyPathComponent *c = tc_keypath_component_decl(f->mod->tc, n->parent->expr, n->index);
    if (!c) return TQ_UNKNOWN(f, "the checker did not understand a key path");
    if (!c->decl.declaration) return tq_index_call(f, n, n->part_base);
    TqCall call = {.kind = TQ_CALL_FUNC};
    call.callee.decl = tq_source_decl(f, c->decl.declaration, c->decl.name);
    if (!call.callee.decl || !tq_set_base(f, n, &call.callee, TQ_BASE_EXPR, n->part_base) ||
        !tq_substs(f, call.callee.decl, instance_of(call.callee.base_type), NULL, n->expr, n->place, &call.callee.subs))
        return NULL;
    return finish_call(f, n, &call, NULL);
}

/* `any KeyPath<S, Int> & Sendable` and a K: KeyPath<S, Int> are used as the class. */
static const Ty *applied_path(TqFile *f, const AstExpr *use) {
    const Ty *t = type_of(f, use->as.call.args[0].value);
    const bool holds_class = t && t->kind != TY_NOMINAL;
    const Ty *cls = !holds_class ? NULL : ty_is(t, TY_EXIST) ? t->as.exist.superclass
                                        : ty_superclass(f->cx, t, tq_place_sig(f, tq_node(f, use)->place));
    return cls ? cls : t;
}

static const Ty *applied_type(TqFile *f, const AstExpr *e) {
    const Ty *base = type_of(f, e->as.call.callee), *path = base ? applied_path(f, e) : NULL;
    const Dcl *d = path ? ty_decl(path) : NULL;
    if (!path) return NULL;
    if (d && d == dcl_known(f->cx, DCL_K_ANY_KEY_PATH)) return ty_optional(f->cx, ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0));
    if (d && d == dcl_known(f->cx, DCL_K_PARTIAL_KEY_PATH)) return ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0);
    if (!d || path->kind != TY_NOMINAL || path->as.nominal.arg_count != 2) return TQ_UNKNOWN(f, "a key path of an unusual type is used");
    return path->as.nominal.args[1];
}

static const TqCall *subscript_call(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr, *made = NULL;
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, e);
    const bool is_part = !e->as.call.callee;
    if (is_part && !n->part_base) return TQ_UNKNOWN(f, f->why ? f->why : "the checker did not understand a key path");
    if (is_part && !r) return part_call(f, n);
    if (!is_part && tq_applies_key_path(f, n)) return TQ_UNKNOWN(f, "x[keyPath: p] calls no declaration");
    const TqCall *dynamic = dynamic_use(f, e, &made);
    if (made && !dynamic) return NULL;
    if (made) {
        TqCall *same = ONE_NEW(f->cx->arena, TqCall);
        *same = *dynamic;
        same->callee.dynamic = made;
        return same;
    }
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    const Ty *base = is_part ? n->part_base : type_of(f, e->as.call.callee);
    if (!base) return NULL;
    if (!d || d->kind != TC_REF_SUBSCRIPT) return TQ_UNKNOWN(f, "the checker does not say which subscript is used");
    TqCall call = {.kind = TQ_CALL_FUNC};
    if (d->declaration) {
        call.callee.decl = tq_source_decl(f, d->declaration, d->name);
    } else {
        /* The record of a built-in subscript has no parameters; the index types choose. */
        const Dcl *nominal = ty_decl(instance_of(base));
        DclList all = {0};
        if (!r) return tq_index_call(f, n, base);
        if (!nominal || !dcl_lookup(f->cx, nominal, sv_from_cstr("subscript"), &all))
            return TQ_UNKNOWN(f, "the subscripts of a type are not known");
        TqUse use = {.name = sv_from_cstr("subscript"), .kind = TC_REF_SUBSCRIPT, .is_static = -1, .base = base,
                     .call = r, .args = e->as.call.args, .arg_count = e->as.call.arg_count, .whole = e,
                     .place = n->place};
        call.callee.decl = d->owner_name.len ? tq_library_decl(f, d, &use) : tq_choose(f, &all, &use);
    }
    const bool is_super = !is_part && tq_strip(e->as.call.callee)->kind == EXPR_SUPER;
    if (!call.callee.decl || !tq_set_base(f, n, &call.callee, is_super ? TQ_BASE_SUPER : TQ_BASE_EXPR, base) ||
        !tq_substs(f, call.callee.decl, instance_of(call.callee.base_type), r, e, n->place,
                   &call.callee.subs))
        return NULL;
    call.can_throw = (call.callee.decl->flags & DCL_F_THROWS) != 0;
    return finish_call(f, n, &call, r);
}

/* ---- Operators and subscripts that the checker knows by name only ----
 * The type of an operand declares the operator itself, and its parameters are exactly the operands. A declaration of
 * the module's own could win over it, so with one of that name there is no answer. */

/* `nil_is`: the type of a `nil`, if that is settled. 2: exactly; 1: a value for an Optional parameter;
 * 0: no; -1: a literal that could have the type of the parameter. */
static int takes(TqFile *f, const TyParam *p, const AstExpr *arg, const Ty *nil_is) {
    const Ty *want = param_value(p);
    arg = tq_strip(arg);
    if (arg->kind == EXPR_NIL) {
        const Dcl *by_nil = dcl_known(f->cx, DCL_K_BY_NIL);
        const Conf *conf = NULL;
        if (nil_is) return want == nil_is ? 2 : 0;
        return !ty_wrapped(f->cx, want) && by_nil && ty_conforms(f->cx, want, by_nil, NULL, &conf) == TY_YES ? 2 : 0;
    }
    if (is_operator_name(arg)) return 0;    /* `a[...]`: what it is follows from the subscript, so it does not choose one */
    const Ty *t = type_of(f, arg);
    if (!t) return 0;
    if (t == want) return 2;
    if (ty_wrapped(f->cx, want) == t) return 1;
    const Dcl *proto = NULL;
    const Conf *conf = NULL;
    return tq_is_literal(arg) && want->kind == TY_NOMINAL && literal_conf(f, arg, want, NULL, &conf, &proto) ? -1 : 0;
}

static bool fits_exactly(TqFile *f, const Dcl *d, const Ty *owner, Written w, const GenSig *in, const Ty *nil_is,
                         int *score) {
    const GenSig *sig = NULL;
    if (!dcl_sig(f->cx, d, &sig) || (sig ? sig->param_count : 0) != owner->as.nominal.arg_count) return false;
    const Substs *subs = sig ? ty_substs(f->cx, sig, owner->as.nominal.args, in) : NULL;
    if (sig && !subs) return false;
    const Ty *t = dcl_type(f->cx, d);
    if (!ty_known(t) || t->kind != TY_FUNC || t->as.func.param_count != w.count) return false;
    t = ty_subst(f->cx, t, subs, in);
    if (!ty_known(t)) return false;
    *score = 0;
    for (uint32_t i = 0; i < w.count; ++i) {
        int s = takes(f, &t->as.func.params[i], w.exprs[i], nil_is);
        if (!s) return false;
        *score = s < 0 || *score < 0 ? -1 : *score + s;
    }
    return true;
}

/* `settled`: no other operator can be meant, also where the answer is not known. */
static const TqCall *exact_call(TqFile *f, TqNode *n, StrView name, DclKind kind, const Ty *const *owners,
                                uint32_t owner_count, const Ty *base, bool *settled) {
    const GenSig *in = tq_place_sig(f, n->place);
    Written w = written_args(f, n->expr);
    TqCall call = {.kind = TQ_CALL_FUNC};
    const Ty *owner = NULL, *nil_is = owner_count == 2 && owners[1] == owners[0] ? owners[0] : NULL;
    int best = -1;
    bool twice = false, other_literal = false;
    for (uint32_t i = 0; i < owner_count; ++i) {
        const Ty *t = owners[i];
        DclList all = {0};
        if (!t || t->kind != TY_NOMINAL || (i && ty_decl(t) == ty_decl(owners[0]))) continue;
        if (!dcl_lookup(f->cx, t->as.nominal.decl, name, &all))
            return TQ_UNKNOWN(f, "the members of a type are not known");
        for (uint32_t k = 0; k < all.count; ++k) {
            const Dcl *d = all.items[k];
            int score = 0;
            if (d->kind != kind || (d->flags & DCL_F_UNAVAILABLE)) continue;
            if (kind == DCL_SUBSCRIPT && !tq_labels_fit(f, d, n->expr)) continue;
            if (!fits_exactly(f, d, t, w, in, nil_is, &score)) continue;
            if (score < 0) {
                other_literal = true;
                continue;
            }
            if (score == best) twice = true;
            if (score <= best) continue;
            best = score;
            twice = false;
            owner = t;
            call.callee.decl = d;
        }
    }
    if (settled) *settled = call.callee.decl || other_literal;
    if (!call.callee.decl || twice)
        return TQ_UNKNOWN(f, "an operator or subscript that the checker knows by name only");
    call.callee.base = base ? TQ_BASE_EXPR : TQ_BASE_TYPE;
    call.callee.base_type = base ? base : ty_metatype(f->cx, owner);
    if (!tq_substs(f, call.callee.decl, owner, NULL, NULL, n->place, &call.callee.subs)) return NULL;
    const TqCall *kept = finish_call(f, n, &call, NULL);
    if (kept) ((TqCall *)(uintptr_t)kept)->can_throw = kept->func_type->as.func.thrown && (n->tried || n->guarded_try);
    return kept;
}

/* One that the type does not declare itself for these arguments: that of a protocol, or a generic one. */
static const TqCall *found_subscript(TqFile *f, TqNode *n, const Ty *base) {
    Written w = written_args(f, n->expr);
    const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, w.count + 1);
    TqCall call = {.kind = TQ_CALL_FUNC};
    for (uint32_t i = 0; i < w.count; ++i) {
        const AstExpr *arg = tq_strip(w.exprs[i]);
        if (is_operator_name(arg)) continue;
        if (!(types[i] = type_of(f, w.exprs[i]))) return NULL;
    }
    if (!tq_find_subscript(f, n, instance_of(base), types, w.count, &call.callee) ||
        !tq_set_base(f, n, &call.callee, TQ_BASE_EXPR, base)) return NULL;
    const TqCall *kept = finish_call(f, n, &call, NULL);
    const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
    if (tc && kept && !ty_wrapped(f->cx, kept->func_type->as.func.result) &&
        has_chain(f, n) && !chain_goes_on(n)) {
        const TcType *resolved = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
        if (resolved->kind == TC_TY_OPTIONAL) tc = resolved->as.inner;
    }
    if (!kept || !tq_agrees(f, kept->func_type->as.func.result, tc))
        return kept ? TQ_UNKNOWN(f, "the checker found another result for a subscript") : NULL;
    ((TqCall *)(uintptr_t)kept)->can_throw = kept->func_type->as.func.thrown && (n->tried || n->guarded_try);
    return kept;
}

const TqCall *tq_index_call(TqFile *f, TqNode *n, const Ty *base) {
    bool settled = false;
    const TqCall *own = exact_call(f, n, sv_from_cstr("subscript"), DCL_SUBSCRIPT, &base, 1, base, &settled);
    return own || settled ? own : found_subscript(f, n, base);
}

/* The operand whose type the operator is declared in, or that stands for Self. */
static const Ty *operator_owner(TqFile *f, const Dcl *d, Written w) {
    const Dcl *nominal = dcl_nominal(f->cx, d);
    const Ty *declared = dcl_type(f->cx, d);
    if (!nominal || !ty_known(declared) || declared->kind != TY_FUNC) return NULL;
    for (uint32_t i = 0; i < w.count && i < declared->as.func.param_count; ++i) {
        const Ty *p = declared->as.func.params[i].type;
        bool here = nominal->kind == DCL_PROTOCOL ? p->kind == TY_PARAM && !p->as.param.depth && !p->as.param.index
                                                  : ty_decl(p) == nominal;
        if (!here || tq_strip(w.exprs[i])->kind == EXPR_NIL) continue;
        const Ty *t = type_of(f, w.exprs[i]);
        if (t && nominal == dcl_known(f->cx, DCL_K_OPTIONAL) && !ty_wrapped(f->cx, t)) t = ty_optional(f->cx, t);
        if (t) return t;
    }
    return NULL;
}

/* Measured for `==` and `!=`: next to an Optional of something Equatable a `nil` is an Optional too, and a plain value
 * is made one; then the operator of the protocol is taken, not that of Optional. */
static bool settle_optionals(TqFile *f, Written w, const Ty **types, const GenSig *in, bool *own) {
    const Dcl *equatable = dcl_known(f->cx, DCL_K_EQUATABLE);
    for (uint32_t i = 0; w.count == 2 && i < 2; ++i) {
        const Ty *whole = types[i], *other = types[1 - i], *wrapped = whole ? ty_wrapped(f->cx, whole) : NULL;
        if (!wrapped || (other && other != wrapped)) continue;
        const Conf *conf = NULL;
        TyAnswer equal = equatable ? ty_conforms(f->cx, wrapped, equatable, in, &conf) : TY_CANNOT_TELL;
        if (equal == TY_CANNOT_TELL) return TQ_NO(f, "whether an Optional can be compared is not known");
        if (equal == TY_NO) continue;
        *own = !other;
        types[1 - i] = whole;
        return true;
    }
    return true;
}

static bool is_comparison(StrView op) { return sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!="); }

/* In `x ?? 0` the literal is an Int, and not what x is, where the place takes both: then T is the type of the place. */
static bool literal_may_be_other(TqFile *f, TqNode *n, Written w, const TqRef *r) {
    if (!r->subs || r->base != TQ_BASE_NONE || n->role == TQ_ROLE_PLAIN) return false;
    bool literal = false;
    for (uint32_t i = 0; i < w.count; ++i) {
        const AstExpr *e = tq_strip(w.exprs[i]);
        const Ty *t = tq_is_literal(e) ? type_of(f, e) : NULL;
        literal |= t && t != default_literal(f, e);
    }
    if (!literal || (n->parent && n->parent->expr->kind == EXPR_BINARY)) return false;
    const Ty *want = tq_expr_want(f, n), *wrapped = want ? ty_wrapped(f->cx, want) : NULL;
    return !want || want->kind == TY_EXIST || (wrapped && wrapped->kind == TY_EXIST);
}

/* `operands`: their types, NULL for a closure, whose type follows from the operator. */
static const TqCall *library_operator(TqFile *f, TqNode *n, Written w, const Ty *const *operands, bool own) {
    TqCall call = {.kind = TQ_CALL_FUNC};
    if (!tq_find_operator(f, n, operands, w.count, own, &call.callee)) return NULL;
    if (literal_may_be_other(f, n, w, &call.callee))
        return TQ_UNKNOWN(f, "the type of a literal depends on what the place takes");
    const TqCall *kept = finish_call(f, n, &call, NULL);
    if (!kept || !tq_agrees(f, kept->func_type->as.func.result, tc_expr_type(f->mod->tc, n->expr)))
        return kept ? TQ_UNKNOWN(f, "the checker found another result for an operator") : NULL;
    n->call = kept;
    return set_can_throw(f, n, (TqCall *)(uintptr_t)kept) ? kept : NULL;
}

static const TqCall *operator_call(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (e->fold_error) return TQ_UNKNOWN(f, "operators whose order is not settled");
    if (e->kind == EXPR_ASSIGN && sv_eq_cstr(e->as.op_expr.op, "=")) return TQ_UNKNOWN(f, "an assignment is no call");
    if (tq_is_literal(e)) return TQ_UNKNOWN(f, "a sign that belongs to its literal");
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, e);
    Written w = written_args(f, e);
    if (d && d->declaration) {
        TqCall call = {.kind = TQ_CALL_FUNC};
        const Dcl *orig = tq_source_decl(f, d->declaration, d->name);
        call.callee.decl = orig;
        if (!orig) return NULL;
        const Ty *owner = r && r->operator_self ? tq_type_of(f, r->operator_self, n->place) : operator_owner(f, orig, w);
        if (!owner && r && r->operator_self && (is_ambiguous_self(f->why) || is_unwritten_func(f->why) || tq_has_function(f, r->operator_self))) {
            const char *why = f->why;
            owner = operator_owner(f, orig, w);
            if (owner && !tq_agrees(f, owner, r->operator_self)) owner = NULL;
            if (!owner) f->why = why;
        }
        if (dcl_nominal(f->cx, orig)) {
            if (!owner) return TQ_UNKNOWN(f, f->why ? f->why : "the type that an operator belongs to");
            if (!tq_set_base(f, n, &call.callee, TQ_BASE_TYPE, ty_metatype(f->cx, owner))) return NULL;
        }
        if (!tq_substs(f, call.callee.decl, owner, r, e, n->place, &call.callee.subs)) return NULL;
        const TqCall *kept = finish_call_from(f, n, &call, r, orig);
        return kept && set_can_throw(f, n, (TqCall *)(uintptr_t)kept) ? kept : NULL;
    }
    const bool has_own = tq_name_get(&f->mod->operators, e->as.op_expr.op) != NULL;
    const Ty *owners[2] = {NULL, NULL};
    bool closure = false;
    for (uint32_t i = 0; i < w.count; ++i) {
        AstExprKind kind = tq_strip(w.exprs[i])->kind;
        closure |= kind == EXPR_CLOSURE;
        if (kind == EXPR_NIL || kind == EXPR_CLOSURE) continue;
        if (!(owners[i] = type_of(f, w.exprs[i]))) return NULL;
        if (has_own && ty_is_class(f->cx, owners[i], tq_place_sig(f, n->place)))
            return TQ_UNKNOWN(f, "an operator that the module declares as well");
    }
    if (closure) return library_operator(f, n, w, owners, true);
    bool try_own = true;
    if (is_comparison(e->as.op_expr.op) && !settle_optionals(f, w, owners, tq_place_sig(f, n->place), &try_own))
        return NULL;
    const Ty *operands[2] = {owners[0], owners[1]};
    bool nil = !operands[0] || (w.count == 2 && !operands[1]);
    if (has_own) return nil ? TQ_UNKNOWN(f, "an operator that the module declares as well") : library_operator(f, n, w, operands, try_own);
    if (!owners[0]) {
        owners[0] = owners[1];
        owners[1] = NULL;
    }
    bool settled = false;
    const TqCall *own = !try_own ? NULL : exact_call(f, n, e->as.op_expr.op, DCL_FUNC, owners, 2, NULL, &settled);
    return own || nil || settled ? own : library_operator(f, n, w, operands, try_own);
}

const TqCall *tq_expr_call(TqFile *f, TqNode *n) {
    /* While it is found out whether it throws, all else is known already. */
    if (n->call_state == TQ_BUSY) return n->call ? n->call : TQ_UNKNOWN(f, "a call that depends on itself");
    if (n->call_state == TQ_UNASKED && n->expr->kind == EXPR_SUBSCRIPT && !n->expr->as.call.callee && !n->part_base)
        (void)tq_key_path(f, n->parent);
    if (n->call_state == TQ_DONE) return tq_remember(f, n, TQ_ASK_CALL, n->call != NULL), n->call;
    n->call_state = TQ_BUSY;
    const char *before = tq_open_question(f);
    const TqCall *call = NULL;
    if (tq_can_answer(f, n->place)) {
        switch (n->expr->kind) {
            case EXPR_CALL: call = plain_call(f, n); break;
            case EXPR_SUBSCRIPT: call = subscript_call(f, n); break;
            case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_ASSIGN:
                call = operator_call(f, n);
                break;
            default: call = TQ_UNKNOWN(f, "not a call"); break;
        }
    }
    if (call && call->kind == TQ_CALL_FUNC && !may_be_seen(f, call->callee.decl)) call = NULL;
    n->call = call;
    n->call_state = TQ_DONE;
    tq_close_question(f, before, call != NULL);
    tq_remember(f, n, TQ_ASK_CALL, call != NULL);
    return call;
}

/* ---- Types ---- */

static bool has_own_params(TqFile *f, const Dcl *d);

static bool has_labels(const Ty *t) {
    for (uint32_t i = 0; t && t->kind == TY_TUPLE && i < t->as.tuple.count; ++i)
        if (t->as.tuple.elems[i].label.len) return true;
    return false;
}

/* `value[keyPath: path]`: no declaration stands behind it. */
bool tq_applies_key_path(TqFile *f, const TqNode *n) {
    const TcDeclRef *d = n->expr->kind == EXPR_SUBSCRIPT ? tc_expr_decl(f->mod->tc, n->expr) : NULL;
    return d && d->kind == TC_REF_SUBSCRIPT && !d->declaration && sv_eq_cstr(d->name, "keyPath");
}

/* `type(of: self)` is a Self.Type where self is a Self. The checker writes the class. */
static const Ty *type_of_self(TqFile *f, const TqNode *n, const TqCall *c, const Ty *t) {
    const AstExpr *e = n->expr;
    if (!t || !ty_is(t, TY_METATYPE) || !c->callee.decl || e->kind != EXPR_CALL || e->as.call.arg_count != 1) return t;
    const Dcl *cls = ty_decl(t->as.inner);
    const StrView *texts = NULL;
    uint32_t count = 0;
    bool found = false;
    if (!cls || cls->kind != DCL_CLASS || c->callee.decl->file != UINT32_MAX || !dcl_semantics(f->cx, c->callee.decl, &texts, &count)) return t;
    for (uint32_t i = 0; i < count; ++i) found |= sv_eq_cstr(texts[i], "typechecker.type(of:)");
    const Ty *of = found ? type_of(f, e->as.call.args[0].value) : NULL;
    return of && of->kind == TY_SELF && of->as.inner == t->as.inner ? ty_metatype(f->cx, of) : t;
}

static const Ty *declared_result(TqFile *f, TqNode *n);

/* True when the outer tuple labels come directly from the callee's declared return type, not a type argument. */
static bool labels_are_declared(TqFile *f, TqNode *n, const Ty *t) {
    const Ty *res = ty_wrapped(f->cx, declared_result(f, n));
    if (!t || !res || res->kind != TY_TUPLE || t->kind != TY_TUPLE || res->as.tuple.count != t->as.tuple.count)
        return false;
    for (uint32_t i = 0; i < t->as.tuple.count; ++i)
        if (!sv_eq(res->as.tuple.elems[i].label, t->as.tuple.elems[i].label)) return false;
    return true;
}

static bool is_stdlib_coalesce(const Dcl *d) {
    return d && d->file == UINT32_MAX && d->parent && d->parent->kind == DCL_MODULE &&
           sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, "??");
}

static const Ty *call_type(TqFile *f, TqNode *n) {
    if (tq_applies_key_path(f, n)) return applied_type(f, n->expr);
    const TqCall *c = tq_expr_call(f, n);
    if (!c) return NULL;
    if (c->kind == TQ_CALL_CAST) return n->cast_to;
    const Ty *place_self = tq_place_self(f, n->place);
    const Ty *self_base = c->callee.base == TQ_BASE_SUPER && c->callee.decl && c->callee.decl->kind != DCL_INIT &&
                          place_self ? ty_dynamic_self(f->cx, instance_of(place_self)) : c->callee.base_type;
    const Ty *t = type_of_self(f, n, c, result_through(f, c->callee.decl, c->func_type->as.func.result, self_base,
                                                       tq_place_sig(f, n->place)));
    /* A result that says its labels loses them only when it is taken apart. A type argument may be found without them,
     * except for Swift's `??` which never observes T's metadata labels, or when the labels are fixed by the declaration. */
    if (t && n->taken_apart && has_labels(ty_wrapped(f->cx, t)) && c->callee.decl &&
        has_own_params(f, c->callee.decl) && !is_stdlib_coalesce(c->callee.decl) &&
        !labels_are_declared(f, n, ty_wrapped(f->cx, t)))
        return TQ_UNKNOWN(f, "the labels of a tuple that a condition takes apart");
    return t;
}

/* Which element of `want`, a tuple with as many, each one of a tuple in the source becomes. */
static const uint32_t *parts_to(TqFile *f, TqNode *tuple, const Ty *want) {
    if (tuple->to_param) return tuple->to_param;
    const uint32_t count = want->as.tuple.count;
    TyElem *labels = ONE_NEW_N(f->cx->scratch, TyElem, count + 1u);
    for (uint32_t i = 0; i < count; ++i)
        labels[i] = (TyElem){.label = tuple->expr->as.tuple.elems[i].label, .type = ty_void(f->cx)};
    const uint32_t *order = ty_tuple_order(f->cx, ty_tuple(f->cx, labels, count), want);
    if (!order) return TQ_UNKNOWN(f, "the labels of a tuple are not those of its place");
    const TqNode *at = tq_around_parens(tuple);
    const bool chosen = at->role == TQ_ROLE_BRANCH && at->parent && at->parent->expr->kind == EXPR_TERNARY;
    uint32_t *to = ONE_NEW_N(f->cx->arena, uint32_t, count + 1u);
    for (uint32_t i = 0; i < count; ++i) {
        /* Measured: stock finds no type for `c ? (b: 1, a: 2) : p` where an (a: Int, b: Int) is wanted. */
        if (chosen && order[i] != i) return TQ_UNKNOWN(f, "a branch of `?:` with its elements in another order than the place");
        to[order[i]] = i;
    }
    tuple->to_param_count = count;
    return tuple->to_param = to;
}

static const Ty *tuple_type(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (tq_strip(e) != e) return type_of(f, e->as.tuple.elems[0].value);
    if (!e->as.tuple.elem_count) return ty_void(f->cx);          /* no part to convert, so the place has no say in it */
    TyElem *elems = ONE_NEW_N(f->cx->scratch, TyElem, e->as.tuple.elem_count + 1);
    for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) {
        elems[i].label = e->as.tuple.elems[i].label;
        if (!(elems[i].type = type_of(f, e->as.tuple.elems[i].value))) return NULL;
    }
    const Ty *t = ty_tuple(f->cx, elems, e->as.tuple.elem_count);
    /* Its elements are converted one by one, so that it has the type of the place, with the labels there. `()` has none: it
     * can be the result that a place takes its type from. */
    if (!e->as.tuple.elem_count || t->kind != TY_TUPLE) return t;
    TqNode *at = tq_around_parens(n);
    if (at->role == TQ_ROLE_PLAIN || at->role == TQ_ROLE_UNKNOWN) return t;
    while (at->role == TQ_ROLE_BRANCH && at->parent &&
           (at->parent->expr->kind == EXPR_TERNARY || at->parent->expr->kind == EXPR_IF || at->parent->expr->kind == EXPR_SWITCH))
        at = tq_around_parens(at->parent);
    if (tq_wants_nothing(at)) return t;
    const Ty *want = tq_expr_want(f, at), *wrapped = want ? ty_wrapped(f->cx, want) : NULL;
    if (wrapped) want = wrapped;
    if (!want) return NULL;
    if (want->kind != TY_TUPLE || want->as.tuple.count != t->as.tuple.count) return t;
    const uint32_t *to = parts_to(f, n, want);
    if (!to) return NULL;
    bool as_written = true;
    for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
        const TyElem *part = &want->as.tuple.elems[to[i]];
        as_written = as_written && to[i] == i && (!elems[i].label.len || sv_eq(elems[i].label, part->label));
        elems[i].type = part->type;
    }
    return as_written ? want : ty_tuple(f->cx, elems, t->as.tuple.count);
}

/* `Task.yield()`: the arguments of a type that is written without them, where its members of that name are only there
 * for these. */
static const Ty *base_by_member(TqFile *f, const Dcl *type, StrView member) {
    DclList all = {0};
    const GenSig *own = NULL, *sig = NULL;
    const Ty *found = NULL;
    if (!dcl_sig(f->cx, type, &own) || !own || own->depth_count != 1 || !dcl_lookup(f->cx, type, member, &all)) return NULL;
    const Ty **args = ONE_NEW_N(f->cx->scratch, const Ty *, own->param_count);
    for (uint32_t i = 0; i < all.count; ++i) {
        if (all.items[i]->kind == DCL_VAR && !(all.items[i]->flags & DCL_F_STATIC)) continue;
        if (!dcl_sig(f->cx, all.items[i], &sig) || !sig) return NULL;
        for (uint32_t k = 0; k < own->param_count; ++k) {
            const Ty *param = ty_param(f->cx, 0, k, own->params[k].is_pack);
            args[k] = NULL;
            for (uint32_t q = 0; q < sig->req_count; ++q)
                if (sig->reqs[q].kind == GEN_SAME_TYPE && sig->reqs[q].subject == param && !ty_is_dependent(sig->reqs[q].type))
                    args[k] = sig->reqs[q].type;
            if (!args[k]) return NULL;
        }
        const Ty *here = ty_nominal(f->cx, type, args, own->param_count);
        if (found && found != here) return NULL;
        found = here;
    }
    return found;
}

/* `Box` in `Box.Kind.a(1)`: the type around the Box<Int>.Kind that is meant. */
static const Ty *around_nested(TqFile *f, const Dcl *type, const AstExpr *member) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, member);
    const TqNode *n = d && d->kind == TC_REF_TYPE ? tq_node(f, member) : NULL;
    const Ty *t = n ? instance_of(checked_type(f, n)) : NULL;
    const Dcl *nested = ty_is(t, TY_NOMINAL) ? ty_decl(t) : NULL;
    const GenSig *sig = NULL;
    const Dcl *around = nested ? nested->parent : NULL;
    if (!around || (around != type && dcl_nominal(f->cx, around) != type) || !dcl_sig(f->cx, type, &sig) || !sig ||
        t->as.nominal.arg_count < sig->param_count) return NULL;
    return ty_nominal(f->cx, type, t->as.nominal.args, sig->param_count);
}

/* The argument that `type` has for its value parameter `name`. */
static const Ty *value_argument(TqFile *f, const Ty *type, StrView name) {
    const Dcl *d = type ? ty_decl(type) : NULL;
    const GenSig *sig = NULL;
    if (!d || !dcl_sig(f->cx, d, &sig) || !sig) return NULL;
    for (uint32_t depth = 0, at = 0; depth < sig->depth_count; ++depth) {
        for (uint32_t i = 0; i < sig->depth_counts[depth]; ++i, ++at) {
            if (at >= type->as.nominal.arg_count || !sig->params[at].is_value) continue;
            if (sv_eq(dcl_generic_name(f->cx, d, depth, i), name)) return type->as.nominal.args[at];
        }
    }
    return NULL;
}

/* The checker calls it the name of a type that has the type Int. */
const Ty *tq_value_param(TqFile *f, const TqNode *n) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    if (!d || d->kind != TC_REF_TYPE || d->declaration) return NULL;
    const TcType *t = tc_expr_type(f->mod->tc, n->expr);
    if (!t || tc_resolve(f->mod->tc, (TcType *)(uintptr_t)t)->kind != TC_TY_PRIM) return NULL;
    if (n->expr->kind == EXPR_MEMBER)
        return value_argument(f, instance_of(type_of(f, n->expr->as.member.base)), n->expr->as.member.member.name);
    return written(f, n);
}

static const Ty *type_name_type(TqFile *f, const TqNode *n, const TcDeclRef *d) {
    if (tq_value_param(f, n)) return checked_type(f, n);
    const TqNode *p = n->parent;
    while (p && p->expr->kind == EXPR_TUPLE && tq_strip(p->expr) == n->expr) p = p->parent;
    if (p && p->expr->kind == EXPR_SPECIALIZE && tq_strip(p->expr->as.specialize.base) == n->expr) return type_of(f, p->expr);
    const Ty *whole = written(f, n);
    if (whole) return ty_metatype_exact(f->cx, whole);
    const TcType *t = tc_expr_type(f->mod->tc, n->expr);
    const Dcl *decl = t ? named_type(f, n, d) : NULL;
    /* In `Box(value: x)` the call has settled the arguments, also where they are called like those of Box. */
    if (!decl || callee_of(n) || !tq_is_unbound(f, t, decl, n->place)) {
        const Ty *res = checked_type(f, n);
        if (!res && is_ambiguous_self(f->why)) {
            const char *why = f->why;
            const TqNode *call_node = callee_of(n);
            const TqNode *mem_node = NULL;
            if (!call_node && p && p->expr->kind == EXPR_MEMBER && tq_strip(p->expr->as.member.base) == n->expr) {
                mem_node = p;
                call_node = callee_of(p);
            }
            if (call_node && call_node->call_state != TQ_BUSY) {
                const TqCall *call = tq_expr_call(f, (TqNode *)(uintptr_t)call_node);
                if (call && call->kind == TQ_CALL_FUNC && call->callee.base == TQ_BASE_TYPE && call->callee.base_type)
                    return call->callee.base_type;
            } else if (call_node && mem_node && d && d->kind == TC_REF_TYPE) {
                const TcDeclRef *cd = tc_expr_decl(f->mod->tc, call_node->expr);
                const Ty *made = recover_type_from_call(f, (TqNode *)(uintptr_t)call_node, (TqNode *)(uintptr_t)n, d,
                                                        mem_node->expr->as.member.member.name, cd);
                if (made) return ty_metatype(f->cx, made);
            }
            f->why = why;
        }
        return res;
    }
    const bool is_base = p && p->expr->kind == EXPR_MEMBER && tq_strip(p->expr->as.member.base) == n->expr;
    const Ty *made = is_base ? around_nested(f, decl, p->expr) : NULL;
    if (is_base && !made) made = base_by_member(f, decl, p->expr->as.member.member.name);
    return made ? ty_metatype(f->cx, made) : TQ_UNKNOWN(f, "a generic type is named without its arguments");
}

static const Ty *member_type(TqFile *f, TqNode *n) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    if (d && d->kind == TC_REF_SELF && n->expr->kind == EXPR_MEMBER) {
        const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
        if (tc && tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc)->kind == TC_TY_METATYPE) {
            const Ty *base = type_of(f, n->expr->as.member.base);
            if (!base || base->kind != TY_METATYPE) return checked_type(f, n);
        }
        return type_of(f, n->expr->as.member.base);
    }
    if (d && d->kind == TC_REF_TUPLE_ELEMENT && n->expr->kind == EXPR_MEMBER) {
        const Ty *base = type_of(f, n->expr->as.member.base);
        if (!base) return NULL;
        const Ty *inner = ty_wrapped(f->cx, base);
        if (base->kind != TY_TUPLE && inner && inner->kind == TY_TUPLE) base = inner;
        return base->kind == TY_TUPLE && d->index < base->as.tuple.count ? base->as.tuple.elems[d->index].type
                                                                       : TQ_UNKNOWN(f, "an element of a tuple");
    }
    if (n->expr->kind == EXPR_SPECIALIZE) {
        if (recovered_function_name(f, n)) return type_of(f, n->expr->as.specialize.base);
        const Ty *t = specialized(f, n);
        return t ? ty_metatype_exact(f->cx, t) : NULL;
    }
    if (d && d->kind == TC_REF_TYPE) return type_name_type(f, n, d);
    if (tq_asks_isolation(f, n->expr)) {
        const Ty *actor = any_actor(f);
        return actor ? ty_optional(f->cx, actor) : NULL;
    }
    const TqRef *r = tq_expr_ref(f, n);
    if (r && r->dynamic) return type_of(f, r->dynamic);
    return r ? type_through(f, n, r) : NULL;
}

static const Ty *cast_type(TqFile *f, const TqNode *n) {
    StrView op = n->expr->as.cast.op;
    if (sv_eq_cstr(op, "is")) {
        const Dcl *b = dcl_known(f->cx, DCL_K_BOOL);
        return b ? ty_nominal(f->cx, b, NULL, 0) : NULL;
    }
    bool left_out = false;
    const Ty *t = tq_resolve_open(f, n->expr->as.cast.type, n->place, &left_out);
    if (left_out) return checked_type(f, n);                                 /* `x as Set` */
    return t && sv_eq_cstr(op, "as?") ? ty_optional(f->cx, t) : t;
}

static bool is_any_error(OneCx *cx, const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1 && !t->as.exist.superclass && !t->as.exist.any_object &&
           dcl_is_known(cx, t->as.exist.protos[0], DCL_K_ERROR);
}

/* `let f = c ? a : b` with two functions, where nothing asks for a type. Measured on all pairs, and the same as in
 * tc_join_marks: it is the one that throws, or throws more. Where both throw the same it is the one that is not @Sendable, and two that
 * differ only in their actor have no type. In language mode 6 one without @Sendable never becomes one with it, one of an actor always
 * is @Sendable, and only code of that actor may leave it. */
static const Ty *joined_functions(TqFile *f, const TqNode *n, const Ty *a, const Ty *b) {
    const bool strict = f->cx->options->language_mode >= 6;
    const TyFunc *one = &a->as.func, *two = &b->as.func;
    const Ty *to = one->sendable ? b : a;
    if (one->thrown != two->thrown) {
        if (!one->thrown || is_any_error(f->cx, two->thrown)) to = b;
        else if (!two->thrown || is_any_error(f->cx, one->thrown)) to = a;
        else return NULL;
    } else if (one->sendable == two->sendable) {
        return NULL;
    }
    const TyFunc *kept = &to->as.func, *from = to == a ? two : one;
    if (strict && kept->sendable && !from->sendable) return NULL;
    if (kept->iso != from->iso || kept->global_actor != from->global_actor) {
        const bool leaves = from->iso == TY_ISO_GLOBAL_ACTOR;
        if (leaves == (kept->iso == TY_ISO_GLOBAL_ACTOR) || (leaves ? kept : from)->iso != TY_ISO_NONE) return NULL;
        const DclIso here = tq_place_isolation(f, n->place);
        if (leaves && ((strict && kept->sendable) || here.kind != DCL_ISO_GLOBAL_ACTOR || here.actor != from->global_actor)) return NULL;
    }
    /* All else has to be the same. */
    TyFunc same = *from;
    same.thrown = kept->thrown;
    same.sendable = kept->sendable;
    same.iso = kept->iso;
    same.global_actor = kept->global_actor;
    return ty_func(f->cx, &same) == to ? to : NULL;
}

/* In a T! context, even nil can inherit the declaration's implicit unwrap.
 * Keep the optional branch when the destination accepts it. Nested choices
 * and parentheses pass that same context through to their branches. */
static const Ty *optional_choice(TqFile *f, TqNode *n, const Ty *joined) {
    const AstExpr *arms[2] = {tq_strip(n->expr->as.ternary.then_expr), tq_strip(n->expr->as.ternary.else_expr)};
    for (uint32_t i = 0; i < 2; i++) {
        const TcType *t = tc_expr_type(f->mod->tc, arms[i]);
        if (arms[i]->kind != EXPR_TERNARY && (!t || t->kind != TC_TY_OPTIONAL || !t->implicit_unwrap)) continue;
        TqNode *at = tq_around_parens(n);
        while (at->role == TQ_ROLE_BRANCH && at->parent && at->parent->expr->kind == EXPR_TERNARY)
            at = tq_around_parens(at->parent);
        if (tq_wants_nothing(at) || at->want_state == TQ_BUSY ||
            (at->parent && at->parent->call_state == TQ_BUSY)) return NULL;
        const Ty *want = tq_expr_want(f, at);
        if (!want || ty_wrapped(f->cx, want) != joined) return NULL;
        if (arms[i]->kind == EXPR_TERNARY ? type_of(f, arms[i]) == want : tq_agrees(f, want, t)) return want;
    }
    return NULL;
}

/* What the checker joined the branches to; each is converted to it. Of functions it says the type of one
 * branch at most, and the other one need not be @Sendable as that is: branches of one function type, or closures next to nil, have
 * it themselves, and others are converted to what the place wants. */
static const Ty *ternary_type(TqFile *f, TqNode *n) {
    const Ty *found = checked_type(f, n), *joined = returned_self(f, n, found);
    if (joined != found) return joined;
    /* Not taken from one branch: see above. */
    if (ty_is(joined, TY_FUNC) && joined->as.func.sendable) joined = NULL;
    const char *why = f->why;
    const AstExpr *a = n->expr->as.ternary.then_expr, *b = n->expr->as.ternary.else_expr;
    const bool no_a = tq_strip(a)->kind == EXPR_NIL, no_b = tq_strip(b)->kind == EXPR_NIL;
    if (joined && !ty_wrapped(f->cx, joined)) {
        const Ty *optional = optional_choice(f, n, joined);
        if (optional) return optional;
    }
    if (joined) {
        const Ty *cls = self_class(f, n);
        const bool holds = cls && holds_class(joined, cls);
        if (!holds && !ty_is(joined, TY_FUNC)) return joined;
        const Ty *one = holds && !no_a ? type_of(f, a) : NULL, *two = holds && !no_b ? type_of(f, b) : NULL;
        if (holds && ((!one && !no_a) || (!two && !no_b))) return NULL;
        if (holds && (one == two || no_a || no_b || !ty_is(joined, TY_FUNC))) return with_self(f, n, joined, one, two);
    }
    if (no_a && no_b) return NULL;
    const Ty *have = type_of(f, no_a ? b : a), *other = no_a || no_b ? have : type_of(f, b);
    if (!joined && is_ambiguous_self(why) && have && other) {
        const Ty *res = join_self_and_exist(f, n->place, have, other);
        if (res && (no_a || no_b) && !ty_wrapped(f->cx, res)) res = ty_optional(f->cx, res);
        const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
        if (res && tq_agrees(f, res, tc)) return res;
        if (!tq_wants_nothing(n) && n->role != TQ_ROLE_PLAIN && (!n->parent || n->parent->call_state != TQ_BUSY)) {
            const Ty *want = tq_expr_want(f, n);
            const Dcl *proto = enclosing_protocol(f, n->place);
            const Ty *inner = want;
            while (inner && ty_wrapped(f->cx, inner)) inner = ty_wrapped(f->cx, inner);
            if (proto && want && is_plain_exist_of(inner, proto) && tq_agrees(f, want, tc)) return want;
        }
    }
    /* The checker takes the type of the first branch where only @Sendable or the actor differs. */
    if (joined && (have == other || !ty_is(have, TY_FUNC) || !ty_is(other, TY_FUNC))) return joined;
    if (!have || !other) return NULL;
    if (!ty_is(have, TY_FUNC)) return TQ_UNKNOWN(f, why);
    if (have != other) {
        TqNode *at = tq_around_parens(n);
        while (at->role == TQ_ROLE_BRANCH && at->parent &&
               (at->parent->expr->kind == EXPR_TERNARY || at->parent->expr->kind == EXPR_IF || at->parent->expr->kind == EXPR_SWITCH))
            at = tq_around_parens(at->parent);
        const Ty *to = tq_wants_nothing(at) ? NULL : tq_expr_want(f, at), *held = to ? ty_wrapped(f->cx, to) : NULL;
        if (ty_is(held, TY_FUNC)) to = held;
        if (!ty_is(to, TY_FUNC)) to = ty_is(other, TY_FUNC) ? joined_functions(f, n, have, other) : NULL;
        /* Measured: for a place that lets nothing escape the chosen function is converted, not each branch. Made in the branch, what
         * the place gets would end with it. */
        if (ty_is(to, TY_FUNC) && !to->as.func.escaping && have->as.func.escaping && ty_is(other, TY_FUNC) && other->as.func.escaping) {
            TyFunc kept = to->as.func;
            kept.escaping = true;
            to = ty_func(f->cx, &kept);
        }
        return ty_is(to, TY_FUNC) ? to : TQ_UNKNOWN(f, "branches with functions of different types");
    }
    return no_a || no_b ? ty_optional(f->cx, have) : have;
}

static bool branch_types(TqFile *f, const AstStmt *s, const Ty **all);

static bool tail_types(TqFile *f, AstStmt *const *stmts, uint32_t count, const Ty **all) {
    return !count || branch_types(f, stmts[count - 1], all);
}

static bool is_optional_sub(OneCx *cx, const Ty *sub, const Ty *super) {
    while (sub != super && ty_wrapped(cx, super)) super = ty_wrapped(cx, super);
    return sub == super;
}

/* Measured: where the place asks for nothing each branch is typed on its own, and all must have the same type (or one
 * may wrap the other in Optionals). Those that never end do not count. */
static bool branch_types(TqFile *f, const AstStmt *s, const Ty **all) {
    if (s->kind == STMT_EXPR) {
        const Ty *t = type_of(f, s->as.expr);
        if (!t || ty_is_never(f->cx, t) || t == *all) return t != NULL;
        if (*all) {
            if (is_optional_sub(f->cx, *all, t)) { *all = t; return true; }
            if (is_optional_sub(f->cx, t, *all)) return true;
            return TQ_UNKNOWN(f, "branches of different types"), false;
        }
        *all = t;
    } else if (s->kind == STMT_IF) {
        return tail_types(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count, all) &&
               (!s->as.if_stmt.else_if || branch_types(f, s->as.if_stmt.else_if, all)) &&
               tail_types(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, all);
    } else if (s->kind == STMT_SWITCH) {
        for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
            const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
            if (!c->if_config && !c->directive && !tail_types(f, c->stmts, c->stmt_count, all)) return false;
        }
    } else if (s->kind == STMT_DO) {
        return TQ_UNKNOWN(f, "a `do` as the value of a branch"), false;
    }
    return true;
}

static const Ty *choice_type(TqFile *f, TqNode *n) {
    const bool local_some = n->annotation && n->role == TQ_ROLE_BINDING && tq_type_has_some(n->annotation) &&
                            tq_place_owner(f, n->place) && tq_place_owner(f, n->place)->kind != DCL_VAR;
    if (!local_some && !tq_wants_nothing(n) && n->role != TQ_ROLE_BRANCH && n->role != TQ_ROLE_PLAIN) return tq_expr_want(f, n);
    const Ty *all = NULL;
    if (!branch_types(f, n->expr->as.stmt_expr.stmt, &all)) return NULL;
    return all ? all : TQ_UNKNOWN(f, "an `if` or `switch` without a value");
}

static uint32_t ty_opt_depth(OneCx *cx, const Ty *t) {
    uint32_t depth = 0;
    for (const Ty *w; t && (w = ty_wrapped(cx, t)) != NULL; t = w) depth++;
    return depth;
}

static uint32_t tc_opt_depth(TcContext *tc, const TcType *t) {
    uint32_t depth = 0;
    while (t) {
        t = tc_resolve(tc, (TcType *)(uintptr_t)t);
        if (t->kind != TC_TY_OPTIONAL) break;
        depth++;
        t = t->as.inner;
    }
    return depth;
}

static const Ty *unary_type(TqFile *f, const TqNode *n) {
    const AstExpr *e = n->expr;
    const Ty *inner = type_of(f, e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner);
    if (!inner) return NULL;
    const Ty *wrapped = ty_wrapped(f->cx, inner);
    if (e->kind == EXPR_TRY) {
        if (!sv_eq_cstr(e->as.try_expr.qualifier, "?")) return inner;
        if (!wrapped) return ty_optional(f->cx, inner);
        /* A `try?` of a `T?` flattens to `T?`, except when the checker kept `T??`
         * for a member call on the result. */
        const TcType *tc = tc_expr_type(f->mod->tc, e);
        if (tc && tc_opt_depth(f->mod->tc, tc) == ty_opt_depth(f->cx, inner) + 1u) {
            tc = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
            if (tq_agrees(f, inner, tc->as.inner))
                return ty_optional(f->cx, inner);
        }
        return inner;
    }
    if (e->kind != EXPR_OPTIONAL_CHAIN && e->kind != EXPR_FORCE_UNWRAP) return inner;
    return wrapped ? wrapped : TQ_UNKNOWN(f, "something is unwrapped that is no Optional");
}

static const Ty *assign_type(TqFile *f, TqNode *n) {
    if (!sv_eq_cstr(n->expr->as.op_expr.op, "=")) return call_type(f, n);
    return ty_void(f->cx);
}

static const Ty *self_type(TqFile *f, const TqNode *n) {
    return dynamic_self_of(f, n, tq_place_self(f, n->place));
}

/* `[Int]`, `[K: V]`, `T?`, `(A, B)` and `P & Q` parse as literals and operators. */
static const Ty *raw_type(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (tq_is_written_type(f, n)) {
        bool left_out = false;
        const Ty *t = written_open(f, n, &left_out);
        if (left_out) return checked_type(f, n);
        return t ? ty_metatype_exact(f->cx, t) : NULL;
    }
    if (tq_is_literal(e)) {
        const TqNode *call = n->parent;
        while (call && call->expr->kind == EXPR_TUPLE) call = call->parent;
        if (n->role == TQ_ROLE_TUPLE || n->role == TQ_ROLE_ARG)
            if (call && call->expr->kind == EXPR_CALL && call->cast_to) {
                if (call->cast_to->kind == TY_TUPLE && call->call &&
                    call->call->arg_count == call->cast_to->as.tuple.count &&
                    n->index < call->call->arg_count)
                    return call->cast_to->as.tuple.elems[n->index].type;
                return call->cast_to;
            }
        return literal_type(f, n);
    }
    switch (e->kind) {
        case EXPR_IDENT: case EXPR_MEMBER: case EXPR_IMPLICIT_MEMBER: case EXPR_SPECIALIZE: return member_type(f, n);
        case EXPR_SELF: {
            const TcDeclRef *sd = tc_expr_decl(f->mod->tc, e);
            if (sd && sd->kind == TC_REF_METHOD) return member_type(f, n);
            return n->var ? tq_var_type(f, n->var) : self_type(f, n);
        }
        case EXPR_SUPER: {
            if (n->self_var) return TQ_UNKNOWN(f, "stock does not support 'super' where a local has the name 'self'");
            const Ty *self = tq_place_self(f, n->place);
            bool meta = self && self->kind == TY_METATYPE;
            const Ty *super = self ? ty_superclass(f->cx, instance_of(self), tq_place_sig(f, n->place)) : NULL;
            if (!ty_known(super)) return TQ_UNKNOWN(f, "the superclass is not known");
            return meta ? ty_metatype(f->cx, super) : super;
        }
        case EXPR_CALL: case EXPR_SUBSCRIPT: case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX:
            return call_type(f, n);
        case EXPR_ASSIGN: return assign_type(f, n);
        case EXPR_REGEX: return checked_type(f, n);
        case EXPR_TERNARY: return ternary_type(f, n);
        case EXPR_CAST: return cast_type(f, n);
        case EXPR_TRY: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY: case EXPR_INOUT:
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP:
            return unary_type(f, n);
        case EXPR_CLOSURE: {
            const TqClosure *c = tq_closure(f, n);
            return c ? c->type : NULL;
        }
        case EXPR_TUPLE: return tuple_type(f, n);
        case EXPR_KEYPATH: {
            const TqKeyPath *k = tq_key_path(f, n);
            if (!k) return NULL;
            if (!k->as_function) return n->path_type;
            /* Measured: a plain function, carrying parameter-passing modes (inout, variadic, isolated) from context. */
            const TcType *found = tc_expr_type(f->mod->tc, n->expr);
            if (found) found = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)found);
            TyParam root = {.type = k->root};
            TyFunc fn = {.params = &root, .param_count = 1, .result = k->value, .escaping = true};
            if (found && found->kind == TC_TY_FUNC && found->as.func.param_count == 1) {
                const TcFuncParam *fp = &found->as.func.params[0];
                if (fp->is_inout) root.own = TY_OWN_INOUT;
                if (fp->is_variadic) {
                    const Ty *elem = tq_type_of(f, fp->type, n->place);
                    if (!elem) return NULL;
                    root.type = elem;
                    root.variadic = true;
                }
                if (fp->facts.isolated) {
                    root.isolated = true;
                    fn.iso = TY_ISO_PARAM;
                }
            }
            return ty_func(f->cx, &fn);
        }
        case EXPR_TYPE: {
            if (!e->as.type_expr.type) return checked_type(f, n);       /* made by the checker */
            bool left_out = false;
            const Ty *t = tq_resolve_open(f, e->as.type_expr.type, n->place, &left_out);
            if (left_out) return checked_type(f, n);
            return t ? ty_metatype_exact(f->cx, t) : NULL;
        }
        case EXPR_DO: {
            const AstStmt *s = e->as.stmt_expr.stmt, *last;
            last = s->as.do_stmt.body_count ? s->as.do_stmt.body[s->as.do_stmt.body_count - 1] : NULL;
            return last && last->kind == STMT_EXPR && !s->as.do_stmt.catch_count
                ? type_of(f, last->as.expr) : TQ_UNKNOWN(f, "a `do` that gives no value");
        }
        case EXPR_IF: case EXPR_SWITCH: return choice_type(f, n);
        case EXPR_EACH: return each_type(f, n);
        case EXPR_REPEAT: return checked_type(f, n);
        case EXPR_POUND_EXPR:
            if (sv_eq_cstr(e->as.pound.name, "#dsohandle")) {
                const Dcl *pointer = dcl_known(f->cx, DCL_K_UNSAFE_RAW_POINTER);
                return pointer ? dcl_self_type(f->cx, pointer) : TQ_UNKNOWN(f, "UnsafeRawPointer is not known");
            }
            if (sv_eq_cstr(e->as.pound.name, "#isolation")) {
                const Ty *actor = any_actor(f);
                return actor ? ty_optional(f->cx, actor) : NULL;
            }
            if (ast_is_expanded(e) || ast_is_object_literal(e) || tq_is_selector(e)) return checked_type(f, n);     /* the result type of the macro, whatever it stands for has been given */
            return TQ_UNKNOWN(f, "a kind of expression the checker has no reliable type for");
        default: return TQ_UNKNOWN(f, "a kind of expression the checker has no reliable type for");
    }
}

/* `.red` or `.sized(3)`: next to an Optional the checker notes that one, but the member gives what is in it. */
static bool is_dot_member(const AstExpr *e) {
    e = e ? tq_strip(e) : NULL;
    while (e && (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE)) {
        const AstExpr *inner = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner;
        e = inner ? tq_strip(inner) : NULL;
    }
    return e && (e->kind == EXPR_CALL ? tq_strip(e->as.call.callee) : e)->kind == EXPR_IMPLICIT_MEMBER;
}

static bool is_objc_protocol_meta(OneCx *cx, const Ty *meta) {
    if (!ty_is(meta, TY_METATYPE) || !ty_is(meta->as.inner, TY_EXIST)) return false;
    const Ty *t = meta->as.inner;
    if (t->as.exist.proto_count != 1 || t->as.exist.superclass) return false;
    const Dcl *p = t->as.exist.protos[0];
    return (p->flags & DCL_F_OBJC) || dcl_foreign(cx, p) != NULL;
}

static bool is_applied_callback(const TqNode *n) {
    return n->role == TQ_ROLE_ARG && n->parent && n->parent->call && n->parent->applied_callback == n->index + 1u;
}

/* A property looked up on AnyObject has an implicit optional around the getter's result.
 * This layer describes a missing member even when the result itself is optional. */
static bool dynamic_property(TqFile *f, TqNode *n) {
    if (n->expr->kind != EXPR_MEMBER) return false;
    const TqRef *r = tq_expr_ref(f, n);
    return r && r->decl && r->decl->kind == DCL_VAR && r->base_type &&
           is_bare_any_object(instance_of(r->base_type)) &&
           dcl_may_lack(f->cx, r->decl, r->base_type, tq_place_sig(f, n->place));
}

/* What the checker recorded for a node that has another meaning there: the result on a callee, the Optional on a
 * link. */
static bool checker_agrees(TqFile *f, TqNode *n, const Ty *t) {
    if (callee_of(n) || n->role == TQ_ROLE_UNKNOWN) return true;
    const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
    if (!tc || tq_agrees(f, t, tc)) return true;
    tc = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tc);
    /* Only the callback result may change. Check its parameters against the original closure. */
    if (n->expr->kind == EXPR_CLOSURE && is_applied_callback(n) && ty_is(t, TY_FUNC) && tc->kind == TC_TY_FUNC &&
        ty_wrapped(f->cx, t->as.func.result) == ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0)) {
        TyFunc original = t->as.func;
        original.result = tq_type_of(f, tc->as.func.ret, n->place);
        if (original.result && tq_agrees(f, ty_func(f->cx, &original), tc)) return true;
    }
    /* apply_result_context checked the application and any surrounding try with the original type. */
    const AstExpr *site = n->expr->kind == EXPR_TRY ? n->expr->as.try_expr.expr : n->expr;
    const TqNode *fn = site->kind == EXPR_CALL ? tq_node(f, tq_strip(site->as.call.callee)) : NULL;
    if (fn && fn->applied_callback && fn->call && ty_is(fn->type, TY_FUNC) && fn->type->as.func.result == t) return true;
    /* `P.self` of one Objective-C protocol converts to `ObjectiveC.Protocol` when that is expected. */
    if (is_objc_protocol_meta(f->cx, t)) {
        const Dcl *proto_cls = dcl_find_type(f->cx, "ObjectiveC", "Protocol");
        const TcType *want = tc;
        while (want->kind == TC_TY_OPTIONAL) want = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)want->as.inner);
        if (proto_cls && tq_agrees(f, dcl_self_type(f->cx, proto_cls), want)) return true;
    }
    /* `{ k, v in }` for a function of one pair: tq_shape has compared the parts. `{ }` for one of `()` has none. */
    if (n->expr->kind == EXPR_CLOSURE && tc->kind == TC_TY_FUNC && tc->as.func.param_count == 1 &&
        ty_is(t, TY_FUNC) && t->as.func.param_count != 1)
        return t->as.func.param_count || tq_agrees(f, ty_void(f->cx), tc->as.func.params[0].type);
    /* `(a, b)` has the type of its place already, the checker notes what it had before: each element compares itself. */
    if (n->expr->kind == EXPR_TUPLE && tq_strip(n->expr) == n->expr && tc->kind == TC_TY_TUPLE && t->kind == TY_TUPLE)
        return tc->as.tuple.count == t->as.tuple.count;
    if (tc->kind == TC_TY_OPTIONAL && has_chain(f, n)) {
        if (tq_agrees(f, t, tc->as.inner)) return true;
        if (!dynamic_property(f, n)) return false;
    }
    /* It takes the Optional off a T! where that is forced. */
    const Ty *wrapped = ty_wrapped(f->cx, t);
    if (wrapped && tq_agrees(f, wrapped, tc)) return true;
    return tc->kind == TC_TY_OPTIONAL && is_dot_member(n->expr) && tq_agrees(f, t, tc->as.inner);
}

const Ty *tq_expr_type(TqFile *f, TqNode *n) {
    if (n->type_state == TQ_BUSY) return TQ_UNKNOWN(f, "a type that depends on itself");
    if (n->type_state == TQ_DONE) return tq_remember(f, n, TQ_ASK_TYPE, n->type != NULL), n->type;
    n->type_state = TQ_BUSY;
    const char *before = tq_open_question(f);
    const Ty *t = tq_can_answer(f, n->place) ? lift(f, n, raw_type(f, n)) : NULL;
    if (t && !ty_known(t)) t = TQ_UNKNOWN(f, "a type could not be made");
    /* A key path has the type that its place wants, the checker notes its own; tq_key_path has compared that. */
    if (t && !tq_is_literal(tq_strip(n->expr)) && n->expr->kind != EXPR_KEYPATH && !checker_agrees(f, n, t))
        t = TQ_UNKNOWN(f, one_printf(f->cx->arena, "the checker found %s, but the declaration has %s",
                                     tc_ty_str(f->mod->tc, tc_expr_type(f->mod->tc, n->expr)), ty_str(f->cx, t)));
    n->type = t;
    n->type_state = TQ_DONE;
    tq_close_question(f, before, t != NULL);
    tq_remember(f, n, TQ_ASK_TYPE, t != NULL);
    return t;
}

/* ---- Wanted types ---- */

/* `yield x` in a coroutine accessor stands in the tree as a call of `yield`, which no declaration is behind. */
bool tq_is_yield(TqFile *f, const TqNode *n) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_CALL || e->as.call.arg_count != 1 || e->as.call.callee->kind != EXPR_IDENT ||
        !sv_eq_cstr(e->as.call.callee->as.ident.name, "yield") || tc_resolved_call(f->mod->tc, e)) return false;
    const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
    return owner && owner->kind == DCL_ACCESSOR && (owner->acc == DCL_MODIFY || owner->acc == DCL_READ);
}

/* `discard self` in a consuming method of a value type stands in the tree as a call of `discard`,
 * which no declaration is behind. */
bool tq_is_discard(TqFile *f, const TqNode *n) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_CALL || e->as.call.arg_count != 1 || e->as.call.trailer_count || e->as.call.args[0].label.len ||
        e->as.call.callee->kind != EXPR_IDENT || !sv_eq_cstr(e->as.call.callee->as.ident.name, "discard") ||
        e->as.call.args[0].value->kind != EXPR_SELF || tc_resolved_call(f->mod->tc, e)) return false;
    const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
    const Dcl *type = owner ? dcl_nominal(f->cx, owner) : NULL;
    return owner && owner->kind == DCL_FUNC && (owner->flags & DCL_F_CONSUMING) &&
           type && (type->kind == DCL_STRUCT || type->kind == DCL_ENUM);
}

static const Ty *yielded_want(TqFile *f, const TqNode *yield) {
    const Dcl *storage = tq_place_owner(f, yield->place)->parent;
    const Ty *t = dcl_type(f->cx, storage);
    if (ty_known(t) && storage->kind == DCL_SUBSCRIPT) t = t->as.func.result;
    return ty_known(t) ? t : TQ_UNKNOWN(f, "the type of the property around a yield is not known");
}

static bool opens_its_box(const TqCall *c, const AstExpr *e) {
    for (uint32_t i = 0; i < c->arg_count; ++i)
        if (c->args[i].opened && c->args[i].exprs[0] == e) return true;
    return false;
}

static const Ty *argument_want(TqFile *f, TqNode *n) {
    TqNode *call = n->parent;
    if (tq_is_yield(f, call)) return yielded_want(f, call);
    if (tq_is_discard(f, call)) return tq_expr_type(f, n);
    if (tq_applies_key_path(f, call)) return tq_expr_type(f, n);
    const TqCall *c = tq_expr_call(f, call);
    if (!c) return NULL;
    if (c->kind == TQ_CALL_CAST) {
        if (call->cast_to && call->cast_to->kind == TY_TUPLE && c->arg_count == call->cast_to->as.tuple.count &&
            n->index < c->arg_count)
            return call->cast_to->as.tuple.elems[n->index].type;
        return call->cast_to;
    }
    if (n->index >= call->to_param_count) return TQ_UNKNOWN(f, "an argument without a parameter");
    const Ty *want = param_value(&c->func_type->as.func.params[call->to_param[n->index]]);
    while (opens_its_box(c, n->expr) && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    return want;
}

const Ty *tq_fixed_by_default(TqFile *f, const Dcl *func, const DclParam *p, const AstExpr *e) {
    if (!ty_known(p->type) || !(p->type->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return p->type;
    const TcType *want = tc_expr_wanted_type(f->mod->tc, e);
    TqPlace *place = ONE_NEW(f->cx->arena, TqPlace);
    *place = (TqPlace){.resolved = true, .owner = func, .body = place};
    if (want && want->kind == TC_TY_ERROR) return ty_unknown(f->cx);      /* the default is in doubt */
    if (!want || !dcl_sig(f->cx, func, &place->sig)) return p->type;
    const char *before = tq_open_question(f);
    const Ty *t = tq_type_of(f, want, place);
    tq_close_question(f, before, true);
    if (!t || (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return p->type;
    if (!p->autoclosure || p->type->kind != TY_FUNC) return t;
    TyFunc closure = p->type->as.func;      /* `e` is what the closure gives */
    closure.result = t;
    return ty_func(f->cx, &closure);
}

static const Ty *binding_want(TqFile *f, TqNode *n) {
    const TqPlace *p = n->place->body;
    /* `let x: some P` means the `some` of that property. */
    const Dcl *property = n->annotation ? tq_place_owner(f, n->place) : NULL;
    const Ty *own = property && property->kind == DCL_VAR ? dcl_type(f->cx, property) : NULL;
    if (own && own->flags & TY_HAS_OPAQUE && !is_whole_default(n)) return own;
    if (is_lazy_storage(n)) return tq_binding_type(f, n->binding_decl, 0, n->place);
    if (!is_whole_default(n)) {
        if (n->annotation) {
            if (tq_type_has_some(n->annotation)) return tq_expr_type(f, n);
            bool left_out = false;
            const Ty *written = tq_resolve_open(f, n->annotation, n->place, &left_out);
            if (!left_out) return written;
            if (n->binding_decl) {
                for (uint32_t i = 0; i < n->binding_decl->as.var_decl.binding_count; ++i) {
                    if (n->binding_decl->as.var_decl.bindings[i].init == n->expr) {
                        const TcType *found = tc_binding_type(f->mod->tc, n->binding_decl, i);
                        const Ty *t = found ? tq_type_of(f, found, n->place) : NULL;
                        if (t) return t;
                        break;
                    }
                }
            }
        }
        const Ty *t = tq_expr_type(f, n);
        const bool is_weak = n->binding_decl && n->binding_decl->mods & MOD_WEAK;    /* the object may go: an Optional */
        return t && is_weak && !ty_wrapped(f->cx, t) ? ty_optional(f->cx, t) : t;
    }
    const DclParam *params = NULL;
    uint32_t count = 0;
    const Dcl *func = tq_place_owner(f, p);
    if (!func || !dcl_params(f->cx, func, &params, &count) || p->param >= count)
        return TQ_UNKNOWN(f, "the parameters of a declaration are not known");
    TyParam param = {.type = tq_fixed_by_default(f, func, &params[p->param], n->expr), .autoclosure = params[p->param].autoclosure};
    return ty_known(param.type) ? param_value(&param) : TQ_UNKNOWN(f, "the type of a parameter is not known");
}

/* `if let x: T = e` looks into a T?, also where T is an Optional itself. */
static const Ty *unwrapped_want(TqFile *f, TqNode *n) {
    bool left_out = false;
    const Ty *t = tq_resolve_open(f, n->annotation, n->place, &left_out);
    if (left_out) return tq_expr_type(f, n);
    return t ? ty_optional(f->cx, t) : NULL;
}

/* Measured: `x as? T` takes the Optionals off x that T does not have. */
static const Ty *cast_want(TqFile *f, TqNode *n) {
    const AstExpr *cast = n->parent->expr;
    if (sv_eq_cstr(cast->as.cast.op, "as")) return tq_expr_type(f, n->parent);
    const Ty *t = tq_expr_type(f, n);
    if (!t || !sv_eq_cstr(cast->as.cast.op, "as?")) return t;
    bool left_out = false;
    const Ty *to = tq_resolve_open(f, cast->as.cast.type, n->place, &left_out);
    if (left_out && (to = tq_expr_type(f, n->parent))) to = ty_wrapped(f->cx, to);
    if (!to) return NULL;
    uint32_t have = 0, need = 0;
    for (const Ty *w = t; (w = ty_wrapped(f->cx, w)); ) ++have;
    for (const Ty *w = to; (w = ty_wrapped(f->cx, w)); ) ++need;
    for (; have > need; --have) t = ty_wrapped(f->cx, t);
    return t;
}

static const Ty *literal_part(TqFile *f, const TqNode *n) {
    const TqLiteral *lit = tq_expr_literal(f, n->parent);
    if (!lit) return NULL;
    if (n->role == TQ_ROLE_ELEMENT) return lit->raw;
    if (!lit->raw || lit->raw->kind != TY_TUPLE || lit->raw->as.tuple.count != 2)
        return TQ_UNKNOWN(f, "the elements of a dictionary literal");
    return lit->raw->as.tuple.elems[n->role == TQ_ROLE_VALUE].type;
}

const Ty *tq_tuple_part(TqFile *f, TqNode *tuple, const Ty *want, uint32_t index) {
    const uint32_t *to = parts_to(f, tuple, want);
    return to ? want->as.tuple.elems[to[index]].type : NULL;
}

static const Ty *tuple_want(TqFile *f, TqNode *n) {
    TqNode *tuple = n->parent;
    TqNode *at = tq_around_parens(tuple);
    if (tq_strip(tuple->expr) != tuple->expr || at->role == TQ_ROLE_PLAIN) return tq_expr_type(f, n);
    while (at->role == TQ_ROLE_BRANCH && at->parent &&
           (at->parent->expr->kind == EXPR_IF || at->parent->expr->kind == EXPR_SWITCH))
        at = tq_around_parens(at->parent);
    if (tq_wants_nothing(at)) return tq_expr_type(f, n);
    const Ty *want = tq_expr_want(f, at);
    if (!want) return NULL;
    if (ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    if (want->kind != TY_TUPLE) return tq_expr_type(f, n);
    return want->as.tuple.count == tuple->expr->as.tuple.elem_count ? tq_tuple_part(f, tuple, want, n->index)
                                                                   : TQ_UNKNOWN(f, "an element of a tuple");
}

/* A T! is forced where a member of T is used. */
/* `self.init(...)` replaces self and is wanted with its type. */
static const Ty *delegated(TqFile *f, const TqNode *n, const Ty *t) {
    const AstExpr *callee = n->expr->kind == EXPR_CALL ? tq_strip(n->expr->as.call.callee) : NULL;
    if (!t || !callee || callee->kind != EXPR_MEMBER || tq_strip(callee->as.member.base)->kind != EXPR_SELF ||
        !sv_eq_cstr(callee->as.member.member.name, "init")) return t;
    const Ty *self = self_type(f, n), *inst = instance_of(self), *wrapped = ty_wrapped(f->cx, t);
    if (!inst || inst->kind != TY_SELF || (wrapped ? wrapped : t) != inst->as.inner) return t;
    return wrapped ? ty_optional(f->cx, inst) : inst;
}

static const Ty *base_want(TqFile *f, TqNode *n) {
    const Ty *own = tq_expr_type(f, n);
    if (!own || !n->parent || !ty_wrapped(f->cx, own)) return own;
    const AstExpr *p = n->parent->expr;
    if (p->kind == EXPR_INOUT) return tq_expr_want(f, n->parent);
    if (chain_base(p) != n->expr) return own;
    if (p->kind == EXPR_FORCE_UNWRAP || p->kind == EXPR_ASSIGN) return own;
    const TqRef *r = NULL;
    if (p->kind == EXPR_MEMBER) {
        const TcDeclRef *d = tc_expr_decl(f->mod->tc, p);
        if (d && d->kind == TC_REF_SELF) return own;
        if (d && d->kind == TC_REF_TUPLE_ELEMENT) {
            const Ty *inner = ty_wrapped(f->cx, own);
            return inner && inner->kind == TY_TUPLE ? inner : own;
        }
        r = tq_expr_ref(f, n->parent);
    } else if (tq_applies_key_path(f, n->parent)) {
        return own;
    } else if (p->kind == EXPR_SUBSCRIPT) {
        const TqCall *c = tq_expr_call(f, n->parent);
        r = c ? &c->callee : NULL;
    }
    if (p->kind == EXPR_CALL) {                                     /* `f(1)` where f is a function type with `!` */
        const TqCall *c = tq_expr_call(f, n->parent);
        return c && c->kind == TQ_CALL_VALUE ? c->func_type : own;
    }
    if (!r) return TQ_UNKNOWN(f, "what is used of an Optional is not known");
    /* A static member can be selected through an implicitly unwrapped metatype variable. */
    if (r->base == TQ_BASE_TYPE && r->base_type && ty_wrapped(f->cx, own) == r->base_type) return r->base_type;
    return r->base == TQ_BASE_EXPR && r->base_type ? r->base_type : own;
}

static const Ty *result_want(TqFile *f, TqNode *n) {
    const Ty *result = tq_place_result(f, n->place);
    const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
    const bool in_init = owner && owner->kind == DCL_INIT && n->expr->kind != EXPR_NIL;
    /* A single expression in a function without result, or in an init, is not returned. */
    return result && (in_init || ty_is_void(result)) ? tq_expr_type(f, n) : result;
}

static const Ty *thrown_want(TqFile *f, const TqNode *n) {
    const AstStmt *handler = n->place->handler;
    if (handler) {
        bool known = false;
        const Ty *t = tq_thrown_by_stmt(f, handler, &known);
        return known ? t : NULL;
    }
    const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
    const Ty *t = owner && owner->kind != DCL_MODULE ? dcl_type(f->cx, owner) : NULL;
    if (t && t->kind == TY_FUNC && t->as.func.thrown) return t->as.func.thrown;
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    if (!error) return TQ_UNKNOWN(f, "the type of errors that leave here");
    if (!n->place->closure) {
        if (!owner || owner->kind == DCL_MODULE) return ty_exist(f->cx, &error, 1, NULL, false, NULL, 0);
        return TQ_UNKNOWN(f, "the type of errors that leave here");
    }
    /* A closure throws `any Error` unless it says something else or its place gives a typed error. */
    const AstType *written = n->place->closure->as.closure.throws_type;
    if (written) return tq_resolve(f, written, n->place);
    if (!n->place->closure->as.closure.is_throws) {
        const TqShape *s = tq_shape(f, tq_node(f, n->place->closure));
        if (s && s->want_thrown && s->want_thrown->kind != TY_EXIST) return s->want_thrown;
    }
    return ty_exist(f->cx, &error, 1, NULL, false, NULL, 0);
}

/* The library takes every value in an interpolation as it is, but for types. */
static const Ty *segment_want(TqFile *f, TqNode *n) {
    const Ty *own = tq_expr_type(f, n), *text = tq_expr_type(f, n->parent);
    const Dcl *string = dcl_known(f->cx, DCL_K_STRING);
    const Dcl *parts = dcl_find_type(f->cx, "Swift", "DefaultStringInterpolation");
    DclList all = {0};
    if (!own || !text) return NULL;
    if (!string || ty_decl(text) != string || !parts || n->expr->kind == EXPR_TUPLE ||
        own->kind == TY_METATYPE || own->kind == TY_EXIST_META ||
        !dcl_lookup(f->cx, parts, sv_from_cstr("appendInterpolation"), &all))
        return TQ_UNKNOWN(f, "how a value is put into a text is not known");
    for (uint32_t i = 0; i < all.count; ++i)
        if (all.items[i]->file != UINT32_MAX) return TQ_UNKNOWN(f, "the module puts values into texts its own way");
    return own;
}

static const Ty *for_in_array_want(TqFile *f, const TqNode *n) {
    if (n->parent || n->expr->kind != EXPR_ARRAY) return NULL;
    const TqBodyRec *rec = n->place && n->place->body ? n->place->body->rec : NULL;
    uint32_t from = rec ? rec->first_loop : 0;
    uint32_t to = rec ? rec->last_loop : f->loops.count;
    for (uint32_t i = from; i < to && i < f->loops.count; ++i) {
        const AstStmt *s = f->loops.items[i]->stmt;
        if (!s || s->kind != STMT_FOR_IN || s->as.for_in.sequence != n->expr || !s->as.for_in.type) continue;
        if (s->as.for_in.is_case) return NULL;
        bool left_out = false;
        const Ty *elem = tq_resolve_open(f, s->as.for_in.type, n->place, &left_out);
        if (left_out) {
            const TcType *tc = tc_for_in_element_type(f->mod->tc, s);
            elem = tc ? tq_type_of(f, tc, n->place) : NULL;
        }
        const Dcl *array = elem ? dcl_known(f->cx, DCL_K_ARRAY) : NULL;
        return array ? ty_nominal(f->cx, array, &elem, 1) : NULL;
    }
    return NULL;
}

bool tq_has_wildcard(const AstExpr *e) {
    e = tq_strip(e);
    if (e->kind == EXPR_WILDCARD) return true;
    if (e->kind != EXPR_TUPLE) return false;
    for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
        if (tq_has_wildcard(e->as.tuple.elems[i].value)) return true;
    return false;
}

static const Ty *assign_lhs_want(TqFile *f, const AstExpr *to, const Ty *tc_rhs) {
    to = tq_strip(to);
    if (to->kind == EXPR_WILDCARD) return tc_rhs;
    if (to->kind != EXPR_TUPLE || !tc_rhs || tc_rhs->kind != TY_TUPLE ||
        to->as.tuple.elem_count != tc_rhs->as.tuple.count)
        return NULL;
    TyElem *elems = ONE_NEW_N(f->cx->scratch, TyElem, to->as.tuple.elem_count + 1u);
    for (uint32_t i = 0; i < to->as.tuple.elem_count; ++i) {
        const AstExpr *part = tq_strip(to->as.tuple.elems[i].value);
        elems[i].label = to->as.tuple.elems[i].label;
        uint32_t ri = i;
        if (elems[i].label.len) {
            for (uint32_t j = 0; j < tc_rhs->as.tuple.count; ++j)
                if (sv_eq(tc_rhs->as.tuple.elems[j].label, elems[i].label)) { ri = j; break; }
        }
        if (part->kind == EXPR_WILDCARD) elems[i].type = tc_rhs->as.tuple.elems[ri].type;
        else if (part->kind == EXPR_TUPLE && tq_has_wildcard(part))
            elems[i].type = assign_lhs_want(f, part, tc_rhs->as.tuple.elems[ri].type);
        else elems[i].type = type_of(f, part);
        if (!elems[i].type) return NULL;
    }
    return ty_tuple(f->cx, elems, to->as.tuple.elem_count);
}

static const Ty *find_want(TqFile *f, TqNode *n) {
    switch (n->role) {
        case TQ_ROLE_PLAIN: return delegated(f, n, base_want(f, n));
        case TQ_ROLE_ARG: return argument_want(f, n);
        case TQ_ROLE_BINDING: return binding_want(f, n);
        case TQ_ROLE_BOOL: {
            const Dcl *b = dcl_known(f->cx, DCL_K_BOOL);
            return b ? ty_nominal(f->cx, b, NULL, 0) : NULL;
        }
        case TQ_ROLE_RESULT: return delegated(f, n, result_want(f, n));
        case TQ_ROLE_ASSIGNED: {
            const AstExpr *to = tq_strip(n->parent->expr->as.op_expr.lhs);
            if (to->kind == EXPR_WILDCARD) return tq_expr_type(f, n);
            if (to->kind == EXPR_TUPLE && tq_has_wildcard(to)) {
                const Ty *rhs_tc = checked_type(f, n);
                const Ty *want = rhs_tc ? assign_lhs_want(f, to, rhs_tc) : NULL;
                return want ? want : tq_expr_type(f, n);
            }
            return type_of(f, to);
        }
        case TQ_ROLE_ELEMENT: case TQ_ROLE_KEY: case TQ_ROLE_VALUE: return literal_part(f, n);
        case TQ_ROLE_TUPLE: return tuple_want(f, n);
        case TQ_ROLE_BRANCH: return n->parent ? tq_expr_type(f, n->parent) : tq_expr_type(f, n);
        case TQ_ROLE_CAST: return cast_want(f, n);
        case TQ_ROLE_UNWRAPPED: return unwrapped_want(f, n);
        case TQ_ROLE_THROWN: return thrown_want(f, n);
        case TQ_ROLE_UNKNOWN:
            if (n->parent && n->parent->expr->kind == EXPR_STRING_INTERP) return segment_want(f, n);
            if (n->expr->kind == EXPR_ARRAY) {
                const Ty *t = for_in_array_want(f, n);
                if (t) return t;
            }
            break;
    }
    return TQ_UNKNOWN(f, "what this place wants is not worked out");
}

const Ty *tq_expr_want(TqFile *f, TqNode *n) {
    if (n->stands_for) return tq_expr_want(f, n->stands_for);
    if (n->want_state == TQ_BUSY) return TQ_UNKNOWN(f, "a wanted type that depends on itself");
    if (n->want_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        n->want_state = TQ_BUSY;
        n->want = tq_can_answer(f, n->place) ? find_want(f, n) : NULL;
        if (n->want && !ty_known(n->want)) n->want = TQ_UNKNOWN(f, "a type could not be made");
        n->want_state = TQ_DONE;
        tq_close_question(f, before, n->want != NULL);
    }
    tq_remember(f, n, TQ_ASK_WANT, n->want != NULL);
    return n->want;
}

/* `(1...9).contains(x)`: what x is decides about the literals, so that they are known only if the call is. */
static bool open_by_use(TqFile *f, const TqNode *n) {
    const TqNode *at = n;
    if (tq_is_literal(at->expr) && at->parent) at = at->parent;
    if (at->expr->kind == EXPR_TUPLE && at->parent && tq_strip(at->expr)->kind != EXPR_BINARY) return false;
    const AstExpr *op = tq_strip(at->expr);
    if (op->kind != EXPR_BINARY || !tq_is_literal(tq_strip(op->as.op_expr.lhs)) ||
        !tq_is_literal(tq_strip(op->as.op_expr.rhs))) return false;
    while (at->parent && at->parent->expr->kind == EXPR_TUPLE) at = at->parent;
    const TqNode *member = at->parent, *call = member ? member->parent : NULL;
    if (!call || member->expr->kind != EXPR_MEMBER || call->expr->kind != EXPR_CALL ||
        !call->expr->as.call.arg_count || tq_strip(call->expr->as.call.callee) != member->expr) return false;
    return !tq_expr_call(f, (TqNode *)(uintptr_t)call);
}

/* A literal takes the type its place asks for. The checker's own note is older in places, so the place decides. */
const Ty *tq_final_type(TqFile *f, TqNode *n) {
    if (open_by_use(f, n)) return NULL;
    const Ty *t = tq_expr_type(f, n);
    if (!t || n->settled) return t;
    if (tq_strip(n->expr)->kind == EXPR_KEYPATH && t->kind == TY_FUNC && t->as.func.param_count == 1) {
        n->settled = true;
        const Ty *want = tq_expr_want(f, tq_around_parens(n));
        while (want && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
        if (want && want->kind == TY_FUNC && want->as.func.param_count == 1) {
            const TyParam *q = &want->as.func.params[0];
            if (q->own == TY_OWN_INOUT || q->variadic || q->isolated) {
                TyFunc adapted = t->as.func;
                TyParam p = adapted.params[0];
                p.type = q->type;
                p.own = q->own;
                p.variadic = q->variadic;
                p.isolated = q->isolated;
                adapted.params = &p;
                if (p.isolated) adapted.iso = TY_ISO_PARAM;
                n->type = ty_func(f->cx, &adapted);
            }
        }
        return n->type;
    }
    if (!tq_is_literal(n->expr) || n->expr->kind == EXPR_NIL || tq_is_written_type(f, n)) return t;
    n->settled = true;
    const Ty *want = tq_expr_want(f, n);
    const Dcl *proto = NULL;
    const Conf *conf = NULL;
    while (want && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    if (want == t) return t;
    if (!want) n->type = TQ_UNKNOWN(f, "what the place of a literal wants is not known");
    else if (want->kind == TY_NOMINAL && literal_conf(f, n->expr, want, tq_place_sig(f, n->place), &conf, &proto))
        n->type = want;
    return n->type;
}

/* ---- T! and places that can be assigned to ---- */

bool tq_may_force(TqFile *f, TqNode *n, bool *known) {
    const Ty *type = tq_expr_type(f, n);
    *known = type != NULL;
    if (!type || !ty_wrapped(f->cx, type)) return false;
    /* Look through parentheses and inout for the declaration, but use the whole expression's destination. */
    if (n->expr->kind == EXPR_TUPLE || n->expr->kind == EXPR_INOUT) {
        n = tq_node(f, n->expr->kind == EXPR_INOUT ? n->expr->as.unary.inner : tq_strip(n->expr));
        if (!n) return *known = false;
    }
    const Dcl *d = used_decl(f, n, known);
    return d && ((d->flags & DCL_F_IUO) || dynamic_property(f, n));
}

bool tq_expr_forces(TqFile *f, TqNode *n, bool *known) {
    if (!tq_may_force(f, n, known)) return false;
    const Ty *want = tq_expr_want(f, n);
    *known = want != NULL;
    return want && want != tq_expr_type(f, n);
}

/* `self` of a value type can be changed in mutating and consuming functions, inits and setters, and in the closures and
 * local functions in them. In a class it always stays the same object. */
static bool self_is_mutable(TqFile *f, const TqNode *n, bool *out) {
    *out = n->self_var && !n->self_var->is_let;
    if (n->self_var) return true;
    const Dcl *owner = owner_of_self(f, n->place);
    const Dcl *type = owner ? dcl_nominal(f->cx, owner) : NULL;
    if (!type) return TQ_NO(f, "the type of self is not known");
    if (type->kind == DCL_CLASS || type->kind == DCL_ACTOR || (owner->flags & DCL_F_STATIC)) return true;
    *out = owner->kind == DCL_INIT || (owner->flags & (DCL_F_MUTATING | DCL_F_CONSUMING));
    if (owner->kind != DCL_ACCESSOR) return true;
    if (owner->acc == DCL_INIT_ACC) *out = true;        /* it gives the storage its first value, whatever the setter does */
    if (*out) return true;
    DclStorage s = {0};
    if (!dcl_storage(f->cx, owner->parent, &s)) return TQ_NO(f, "how a variable is stored is not known");
    bool writes = owner->acc != DCL_GET && owner->acc != DCL_READ && owner->acc != DCL_BORROW && owner->acc != DCL_ADDRESS;
    *out = writes ? !s.set_nonmutating : s.get_mutating;
    return true;
}

bool tq_may_set(TqFile *f, const TqNode *n, const Dcl *d) {
    if (!dcl_sees_setter(f->cx, d)) return false;
    const uint64_t mods = d->file == f->cx->file && d->ast ? d->ast->mods : 0;
    const Dcl *type = dcl_nominal(f->cx, d);
    if (!(mods & MOD_PRIVATE_SET) || !type) return true;
    for (const Dcl *at = tq_place_owner(f, n->place); at; at = at->parent)
        if (dcl_nominal(f->cx, at) == type) return true;
    return false;
}

static bool member_lvalue(TqFile *f, const TqNode *n, const TqRef *r, const AstExpr *base, bool *out) {
    DclStorage s = {0};
    if (r->decl->kind != DCL_VAR && r->decl->kind != DCL_SUBSCRIPT) return *out = false, true;
    if (!dcl_storage(f->cx, r->decl, &s)) return TQ_NO(f, "how a variable is stored is not known");
    const Ty *inst = instance_of(r->base_type);
    bool on_self = r->base == TQ_BASE_SELF || (base && tq_strip(base)->kind == EXPR_SELF);
    if (!s.settable) {
        /* A `let` gets its value once, in an init of the same type. */
        const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
        *out = on_self && owner && owner->kind == DCL_INIT && (r->decl->flags & DCL_F_LET) && s.stored && !s.init &&
               dcl_nominal(f->cx, owner) == dcl_nominal(f->cx, r->decl);
        return true;
    }
    if (!tq_may_set(f, n, r->decl)) return *out = false, true;
    TqHop hop = {0};
    if (n->awaited && !tq_use_hop(f, (TqNode *)(uintptr_t)n, &hop)) return false;
    if (hop.needed) return *out = false, true;          /* what another actor owns can only be read */
    if (r->base == TQ_BASE_NONE || r->base == TQ_BASE_MODULE || r->base == TQ_BASE_TYPE || r->base == TQ_BASE_SUPER ||
        s.set_nonmutating || (inst && ty_is_class(f->cx, inst, tq_place_sig(f, n->place))))
        return *out = true, true;
    if (on_self && (!base || !tq_strip(base) || !tq_node(f, base)->var)) return self_is_mutable(f, n, out);
    TqNode *b = base ? tq_node(f, base) : NULL;
    return b ? tq_expr_lvalue(f, b, out) : TQ_NO(f, "the base of a member is not known");
}

bool tq_expr_lvalue(TqFile *f, TqNode *n, bool *out) {
    *out = false;
    if (!n) return TQ_NO(f, "an expression outside of every body");
    const AstExpr *e = n->expr;
    switch (e->kind) {
        case EXPR_SELF: return self_is_mutable(f, n, out);
        case EXPR_WILDCARD: return *out = true, true;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_INOUT: case EXPR_UNSAFE:
            return tq_expr_lvalue(f, tq_node(f, e->as.unary.inner), out);
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) {
                if (!tq_expr_lvalue(f, tq_node(f, e->as.tuple.elems[i].value), out)) return false;
                if (!*out) return true;
            }
            return true;
        case EXPR_SUBSCRIPT: {
            if (tq_applies_key_path(f, n)) {
                const Dcl *path = ty_decl(applied_path(f, e));
                if (!path) return TQ_NO(f, "the type of a key path is not known");
                *out = path == dcl_known(f->cx, DCL_K_REFERENCE_WRITABLE_KEY_PATH);
                return path == dcl_known(f->cx, DCL_K_WRITABLE_KEY_PATH) ? tq_expr_lvalue(f, tq_node(f, e->as.call.callee), out) : true;
            }
            const TqCall *c = tq_expr_call(f, n);
            return c && member_lvalue(f, n, &c->callee, e->as.call.callee, out);
        }
        case EXPR_IDENT: case EXPR_MEMBER: break;
        default: return true;
    }
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    if (d && d->kind == TC_REF_TUPLE_ELEMENT && e->kind == EXPR_MEMBER)
        return tq_expr_lvalue(f, tq_node(f, e->as.member.base), out);
    if (tq_asks_isolation(f, e)) return true;
    if (n->var && d && d->kind == TC_REF_VAR && !(n->var->binding && n->var->binding->accessor_count)) {
        if (n->var->kind == TQ_VAR_PARAM || n->var->kind == TQ_VAR_CLOSURE_PARAM)
            return tq_param_is_mutable(f, n->var, out);
        /* A `let` without a value gets it later, in the same body. The checker sees to it that this happens once. */
        *out = !n->var->is_let || (n->var->binding && !n->var->binding->init && n->var->place->body == n->place->body);
        return true;
    }
    const TqRef *r = tq_expr_ref(f, n);
    return r && member_lvalue(f, n, r, written_base_of(e), out);
}

/* ---- A literal beside a value where everything is taken ----
 * Measured with 270 forms, both language modes. In print(x ?? 0) the literal is what x is, if the Optional of x is there
 * before the operator is looked at. That of `p?.x`, `try? x` and `x.map { }` is put around the value; then a literal that
 * would become something else than usual keeps its usual type, and both become an Any. */

static const Ty *result_param(TqFile *f, const TqCall *call) {
    const Ty *t = call && call->kind == TQ_CALL_FUNC ? dcl_type(f->cx, call->callee.decl) : NULL;
    if (!t || t->kind != TY_FUNC || !call->callee.subs) return NULL;
    const Ty *result = t->as.func.result, *wrapped = ty_wrapped(f->cx, result);
    if (wrapped) result = wrapped;
    return result->kind == TY_PARAM ? result : NULL;
}

/* Whether a literal in `e` becomes a `t` that it would not be alone. */
static bool is_unusual(TqFile *f, const AstExpr *e, const Ty *t) {
    e = tq_strip(e);
    if (e->kind == EXPR_BINARY) return is_unusual(f, e->as.op_expr.lhs, t) || is_unusual(f, e->as.op_expr.rhs, t);
    if (e->kind == EXPR_TERNARY)
        return is_unusual(f, e->as.ternary.then_expr, t) || is_unusual(f, e->as.ternary.else_expr, t);
    if (!tq_is_literal(e) || e->kind == EXPR_NIL) return false;
    if (e->kind == EXPR_ARRAY) return e->as.array.elem_count != 0;
    if (e->kind == EXPR_DICT) return e->as.dict.elem_count != 0;
    while (ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    return default_literal(f, e) != t;
}

static uint32_t params_outside(TqFile *f, const Dcl *d) {
    const Dcl *nominal = dcl_nominal(f->cx, d);
    const GenSig *outer = NULL;
    return nominal && dcl_sig(f->cx, nominal, &outer) && outer ? outer->param_count : 0;
}

/* True as well if that is not known. */
static bool has_own_params(TqFile *f, const Dcl *d) {
    const GenSig *own = NULL;
    return !dcl_sig(f->cx, d, &own) || (own && own->param_count > params_outside(f, d));
}

/* An argument of just this type, or what a closure gives, is only a hint for the parameter while the call is solved. */
static bool is_only_hinted(TqFile *f, const Ty *func, const Ty *param) {
    for (uint32_t i = 0; i < func->as.func.param_count; ++i) {
        const Ty *t = func->as.func.params[i].type;
        if (t->kind == TY_FUNC) t = t->as.func.result;
        if (t == param || ty_wrapped(f->cx, t) == param) return true;
    }
    return false;
}

static bool is_outer_param(TqFile *f, const Dcl *d, const Ty *param) {
    if (!d || !param || param->kind != TY_PARAM) return false;
    const GenSig *own = NULL;
    if (!dcl_sig(f->cx, d, &own) || !own) return false;
    uint32_t at = param->as.param.index;
    for (uint32_t depth = 0; depth < param->as.param.depth && depth < own->depth_count; ++depth)
        at += own->depth_counts[depth];
    return at < params_outside(f, d);
}

static bool result_uses_own_params(TqFile *f, const Dcl *d, const Ty *t) {
    if (!t || !ty_is_dependent(t)) return false;
    switch (t->kind) {
        case TY_PARAM: return !is_outer_param(f, d, t);
        case TY_ASSOC: return result_uses_own_params(f, d, t->as.assoc.base);
        case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: return result_uses_own_params(f, d, t->as.inner);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (result_uses_own_params(f, d, t->as.tuple.elems[i].type)) return true;
            return false;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (result_uses_own_params(f, d, t->as.func.params[i].type)) return true;
            return result_uses_own_params(f, d, t->as.func.result) || result_uses_own_params(f, d, t->as.func.thrown);
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                if (result_uses_own_params(f, d, t->as.nominal.args[i])) return true;
            return false;
        default: return true;
    }
}

/* Whether all types in front of a member are settled without the call around it. */
static bool is_firm(TqFile *f, const AstExpr *e) {
    for (;;) {
        e = tq_strip(e);
        TqNode *n = e ? tq_node(f, e) : NULL;
        if (!n) return !e;
        if (e->kind == EXPR_IDENT || e->kind == EXPR_SELF || e->kind == EXPR_CAST) return true;
        if (e->kind == EXPR_SPECIALIZE) {
            if (leaves_args_out(f, n)) return false;
            e = e->as.specialize.base;
            continue;
        }
        if (e->kind == EXPR_MEMBER) {
            e = e->as.member.base;
            continue;
        }
        if (e->kind == EXPR_FORCE_UNWRAP || e->kind == EXPR_OPTIONAL_CHAIN || e->kind == EXPR_AWAIT) {
            e = e->as.unary.inner;
            continue;
        }
        if (e->kind == EXPR_TRY) {
            e = e->as.try_expr.expr;
            continue;
        }
        const TqCall *call = e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT ? tq_expr_call(f, n) : NULL;
        if (!call || (call->kind != TQ_CALL_FUNC && call->kind != TQ_CALL_VALUE)) return false;
        const Dcl *d = call->kind == TQ_CALL_FUNC ? call->callee.decl : NULL;
        const Ty *t = d ? dcl_type(f->cx, d) : NULL;
        const bool specialized = e->kind == EXPR_CALL && tq_strip(e->as.call.callee)->kind == EXPR_SPECIALIZE;
        if (d && d->kind == DCL_INIT) return specialized || !params_outside(f, d);
        if (d && (!ty_is(t, TY_FUNC) || (!specialized && result_uses_own_params(f, d, t->as.func.result)))) return false;
        e = specialized ? tq_strip(e->as.call.callee)->as.specialize.base : e->as.call.callee;
    }
}

/* The Optional that a member gives, as declared: `declared`. */
static There member_there(TqFile *f, const Dcl *d, const Ty *declared, const AstExpr *base) {
    const Ty *in = declared ? ty_wrapped(f->cx, declared) : NULL;
    if (!ty_known(declared)) return THERE_UNKNOWN;
    if (!in || !ty_is_dependent(in)) return THERE;
    if (has_own_params(f, d)) return THERE_UNKNOWN;
    return is_firm(f, base) ? THERE : THERE_UNKNOWN;
}

/* The Optional that a call gives may be made for a generic parameter of its own. */
static There call_there(TqFile *f, TqNode *n) {
    const TqCall *call = tq_expr_call(f, n);
    if (!call || call->kind == TQ_CALL_VALUE) return call ? THERE : THERE_UNKNOWN;
    if (call->kind != TQ_CALL_FUNC) return THERE_UNKNOWN;
    const Dcl *d = call->callee.decl;
    const Ty *t = dcl_type(f->cx, d), *result = ty_is(t, TY_FUNC) ? t->as.func.result : NULL;
    if (!result) return THERE_UNKNOWN;
    if (d->kind == DCL_INIT) return !has_own_params(f, d) && !params_outside(f, d) ? THERE : THERE_UNKNOWN;
    const Ty *in = ty_wrapped(f->cx, result);
    if (in && in->kind == TY_PARAM && has_own_params(f, d)) {
        uint32_t at = in->as.param.index;
        const GenSig *own = NULL;
        if (!dcl_sig(f->cx, d, &own) || !own) return THERE_UNKNOWN;
        for (uint32_t depth = 0; depth < in->as.param.depth; ++depth) at += own->depth_counts[depth];
        if (at >= params_outside(f, d)) return is_only_hinted(f, t, in) ? THERE_NOT : THERE_UNKNOWN;
        return THERE_UNKNOWN;
    }
    return member_there(f, d, result, n->expr->kind == EXPR_CALL ? n->expr->as.call.callee : NULL);
}

static There is_there_before(TqFile *f, const AstExpr *e) {
    e = tq_strip(e);
    TqNode *n = e ? tq_node(f, e) : NULL;
    if (!n) return THERE_UNKNOWN;
    if (has_chain(f, n)) {
        const Ty *raw = raw_type(f, n);
        if (!raw || !ty_wrapped(f->cx, raw)) return raw ? THERE_NOT : THERE_UNKNOWN;
    }
    switch (e->kind) {
        case EXPR_IDENT: case EXPR_SELF: case EXPR_CAST: return THERE;
        case EXPR_SUBSCRIPT: return is_firm(f, e) ? THERE : THERE_UNKNOWN;
        case EXPR_MEMBER: {
            const TqRef *r = tq_expr_ref(f, n);
            if (!r) return is_firm(f, e) ? THERE : THERE_UNKNOWN;
            return r->dynamic ? THERE_UNKNOWN : member_there(f, r->decl, dcl_type(f->cx, r->decl), e->as.member.base);
        }
        case EXPR_CALL: return call_there(f, n);
        case EXPR_TRY: return sv_eq_cstr(e->as.try_expr.qualifier, "?") ? THERE_NOT : THERE_UNKNOWN;
        default: return THERE_UNKNOWN;
    }
}

/* Whether all operands are; `*own` becomes the type of the first value, without its Optional. */
static There all_there(TqFile *f, const AstExpr *e, const Ty **own) {
    e = tq_strip(e);
    const AstExpr *a = e->kind == EXPR_BINARY ? e->as.op_expr.lhs : e->kind == EXPR_TERNARY ? e->as.ternary.then_expr : NULL;
    const AstExpr *b = e->kind == EXPR_BINARY ? e->as.op_expr.rhs : e->kind == EXPR_TERNARY ? e->as.ternary.else_expr : NULL;
    if (a && b) {
        There one = all_there(f, a, own), two = all_there(f, b, own);
        return one == two ? one : one == THERE_UNKNOWN || two == THERE_UNKNOWN ? THERE_UNKNOWN : THERE_NOT;
    }
    if (tq_is_literal(e)) return THERE;
    if (!*own) *own = type_of(f, e);
    if (*own && ty_wrapped(f->cx, *own)) *own = ty_wrapped(f->cx, *own);
    return is_there_before(f, e);
}

/* A call that puts an Optional around its own parameter takes what the place wants for it: in print(first(x) ?? 0) with
 * func first<T>(_ t: T) -> T? the T is Any. Everything else in `e` can be anything. */
static bool calls_give(TqFile *f, const AstExpr *e, const Ty *t) {
    e = tq_strip(e);
    if (e->kind == EXPR_BINARY) return calls_give(f, e->as.op_expr.lhs, t) && calls_give(f, e->as.op_expr.rhs, t);
    if (e->kind == EXPR_TERNARY)
        return calls_give(f, e->as.ternary.then_expr, t) && calls_give(f, e->as.ternary.else_expr, t);
    TqNode *n = e->kind == EXPR_CALL ? tq_node(f, e) : NULL;
    if (!n || has_chain(f, n)) return true;
    const Ty *type = type_of(f, e);
    return call_there(f, n) == THERE || (type && ty_wrapped(f->cx, type) == t);
}

/* The literal question is open for `n`: beside its value of type `*own` one of its literals would be unusual. */
static bool asks_about_literal(TqFile *f, const TqNode *n, const TqCall *call, const Ty **own, There *there) {
    *own = NULL;
    if (n->expr->kind != EXPR_BINARY || !result_param(f, call)) return false;
    *there = all_there(f, n->expr, own);
    return *own && is_unusual(f, n->expr, *own);
}

static bool literal_decides(TqFile *f, const TqNode *n, const TqCall *call) {
    const Ty *own;
    There there;
    return asks_about_literal(f, n, call, &own, &there);
}

static bool same_head(const Ty *a, const Ty *b);

/* Whether `param` is in `t` where what holds it can be made for another type as well. A tuple is converted by its parts. */
static bool holds_param(const Ty *t, const Ty *param) {
    if (t == param) return true;
    if (t->kind == TY_FUNC) return holds_param(t->as.func.result, param);
    for (uint32_t i = 0; t->kind == TY_NOMINAL && i < t->as.nominal.arg_count; ++i)
        if (holds_param(t->as.nominal.args[i], param)) return true;
    return false;
}

/* Checks that every return statement directly inside a multi-statement closure gives `wanted` (or its unwrapped type
 * when the closure's declared result is T?). */
static bool returns_show(TqFile *f, AstStmt *const *stmts, uint32_t count, const Ty *wanted, bool optional, bool *found) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstStmt *s = stmts[i];
        if (!s) continue;
        switch (s->kind) {
            case STMT_RETURN: {
                if (!s->as.expr) return false;
                const Ty *have = type_of(f, s->as.expr);
                if (!have || (have != wanted && !(optional && ty_optional(f->cx, have) == wanted))) return false;
                if (tq_strip(s->as.expr)->kind != EXPR_NIL) *found = true;
                break;
            }
            case STMT_IF:
                if (!returns_show(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count, wanted, optional, found)) return false;
                if (s->as.if_stmt.else_if && !returns_show(f, &s->as.if_stmt.else_if, 1, wanted, optional, found)) return false;
                if (!returns_show(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, wanted, optional, found)) return false;
                break;
            case STMT_GUARD:
                if (!returns_show(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count, wanted, optional, found)) return false;
                break;
            case STMT_SWITCH:
                for (uint32_t c = 0; c < s->as.switch_stmt.case_count; ++c)
                    if (!returns_show(f, s->as.switch_stmt.cases[c].stmts, s->as.switch_stmt.cases[c].stmt_count, wanted, optional, found))
                        return false;
                break;
            case STMT_DO:
                if (!returns_show(f, s->as.do_stmt.body, s->as.do_stmt.body_count, wanted, optional, found)) return false;
                for (uint32_t c = 0; c < s->as.do_stmt.catch_count; ++c)
                    if (!returns_show(f, s->as.do_stmt.catches[c].body, s->as.do_stmt.catches[c].body_count, wanted, optional, found))
                        return false;
                break;
            case STMT_FOR_IN:
                if (!returns_show(f, s->as.for_in.body, s->as.for_in.body_count, wanted, optional, found)) return false;
                break;
            case STMT_WHILE:
                if (!returns_show(f, s->as.while_stmt.body, s->as.while_stmt.body_count, wanted, optional, found)) return false;
                break;
            case STMT_REPEAT_WHILE:
                if (!returns_show(f, s->as.repeat_while.body, s->as.repeat_while.body_count, wanted, optional, found)) return false;
                break;
            case STMT_LABELED:
                if (s->as.labeled.stmt && !returns_show(f, &s->as.labeled.stmt, 1, wanted, optional, found)) return false;
                break;
            default: break;
        }
    }
    return true;
}

static bool holds_param_invariantly(OneCx *cx, const Ty *t, const Ty *param, bool invariant);

/* Measured: where the place is an Any or asks for nothing, T is what a closure gives for a result holding T:
 * the type written in it, or that of its one value (or of its returns when no place asks for a type), if this has a
 * type of its own. */
static bool closure_param_shows(TqFile *f, const TqNode *n, const AstExpr *closure, const Ty *place, const Ty *asks,
                                const Ty *param, bool no_place) {
    for (uint32_t k = 0; k < place->as.func.param_count && k < asks->as.func.param_count && k < closure->as.closure.param_count; ++k) {
        const Ty *pw = param_value(&place->as.func.params[k]);
        if (!mentions_param(pw, param)) continue;
        const AstType *written = closure->as.closure.params[k].type;
        if (!written) continue;
        bool left_out = false;
        const Ty *have = tq_resolve_open(f, written, n->place, &left_out);
        if (left_out || !have) continue;
        const Ty *aw = param_value(&asks->as.func.params[k]);
        /* An explicit invariant input such as Box<T> fixes T even when
         * the enclosing call also receives a result type. */
        if (have == aw && holds_param_invariantly(f->cx, pw, param, false)) return true;
        if (!no_place) continue;
        if ((pw == param && have == aw) ||
            (ty_wrapped(f->cx, pw) == param && (have == aw || ty_optional(f->cx, have) == aw)))
            return true;
    }
    if (!no_place) return false;
    const AstStmt *s = closure->as.closure.body_count == 1 ? closure->as.closure.body[0] : NULL;
    const AstExpr *val = s && (s->kind == STMT_EXPR || s->kind == STMT_RETURN) ? tq_strip(s->as.expr) : NULL;
    if (!val || val->kind != EXPR_CALL) return false;
    TqNode *cn = tq_node(f, val);
    const TqCall *cc = cn ? tq_expr_call(f, cn) : NULL;
    if (!cc || cc->kind != TQ_CALL_FUNC || !cc->callee.decl) return false;
    const Ty *cdecl = dcl_type(f->cx, cc->callee.decl);
    if (!ty_is(cdecl, TY_FUNC)) return false;
    for (uint32_t k = 0; k < place->as.func.param_count && k < asks->as.func.param_count; ++k) {
        if (!mentions_param(param_value(&place->as.func.params[k]), param)) continue;
        char dollar[16];
        snprintf(dollar, sizeof dollar, "$%u", k);
        StrView pname = sv_from_cstr(dollar);
        if (k < closure->as.closure.param_count) {
            const AstClosureParam *cp = &closure->as.closure.params[k];
            pname = cp->second_name.name.len ? cp->second_name.name : cp->first_name.name;
        }
        if (!pname.len) continue;
        for (uint32_t a = 0; a < cc->arg_count && a < cdecl->as.func.param_count; ++a) {
            if (cc->args[a].count != 1) continue;
            const AstExpr *ae = tq_strip(cc->args[a].exprs[0]);
            if (!ae || ae->kind != EXPR_IDENT || !sv_eq(ae->as.ident.name, pname)) continue;
            const Ty *cw = param_value(&cdecl->as.func.params[a]);
            if (!ty_is_dependent(cw) && cw == param_value(&asks->as.func.params[k])) return true;
        }
    }
    return false;
}

static bool closure_shows(TqFile *f, const TqNode *n, const Ty *declared, const Ty *param, bool no_place) {
    const TqCall *call = n->call;
    for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count; ++p) {
        const Ty *place = param_value(&declared->as.func.params[p]), *asks = param_value(&call->func_type->as.func.params[p]);
        const Ty *pw = ty_wrapped(f->cx, place), *aw = ty_wrapped(f->cx, asks);
        if (pw && pw->kind == TY_FUNC && aw && aw->kind == TY_FUNC) place = pw, asks = aw;
        const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
        if (!arg || arg->kind != EXPR_CLOSURE || place->kind != TY_FUNC || asks->kind != TY_FUNC) continue;
        if (closure_param_shows(f, n, arg, place, asks, param, no_place)) return true;
        const Ty *result = place->as.func.result, *wanted = asks->as.func.result;
        const bool opt_result = ty_wrapped(f->cx, result) == param;
        if (result != param && !opt_result && !mentions_param(result, param)) continue;
        if (arg->as.closure.ret_type) {
            bool left_out = false;
            const Ty *ret = tq_resolve_open(f, arg->as.closure.ret_type, n->place, &left_out);
            if (!left_out) return ret && (ret == wanted || (opt_result && ty_optional(f->cx, ret) == wanted));
        }
        const AstStmt *s = arg->as.closure.body_count == 1 ? arg->as.closure.body[0] : NULL;
        const AstExpr *value = s && (s->kind == STMT_EXPR || s->kind == STMT_RETURN) ? tq_strip(s->as.expr) : NULL;
        if (value) {
            const bool is_branch = value->kind == EXPR_IF || value->kind == EXPR_SWITCH;
            if (!is_branch) {
                if (is_there_before(f, value) != THERE && !expr_settles_itself(f, n, value)) return false;
                const Ty *have = type_of(f, value);
                return have && (have == wanted || (opt_result && ty_optional(f->cx, have) == wanted));
            }
            if (no_place) {
                const Ty *have = type_of(f, value);
                return have && (have == wanted || (opt_result && ty_optional(f->cx, have) == wanted));
            }
            return false;
        }
        if (no_place && arg->as.closure.body_count > 0) {
            bool found = false;
            return returns_show(f, arg->as.closure.body, arg->as.closure.body_count, wanted, opt_result, &found) && found;
        }
        return false;
    }
    return false;
}

/* Measured: in `let a: Any = make { let x = 1; return x }` nobody but the place says what the result T is, since the statements of a
 * closure are read after the call is settled. A closure with one value, or with a written result, says it by itself. */
static bool closures_wait(const TqCall *call, const Ty *declared, const Ty *param) {
    bool waits = false;
    for (uint32_t p = 0; p < declared->as.func.param_count; ++p) {
        const Ty *place = param_value(&declared->as.func.params[p]);
        if (!mentions_param(place, param)) continue;
        const AstExpr *arg = p < call->arg_count && call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
        if (arg && arg->kind == EXPR_NIL) continue;
        /* A parameter occurring only in inferred inputs to a callback
         * comes from the call's result, even for a single expression. */
        if (arg && arg->kind == EXPR_CLOSURE && place->kind == TY_FUNC &&
            !mentions_param(place->as.func.result, param) && !mentions_param(place->as.func.thrown, param)) {
            for (uint32_t k = 0; k < arg->as.closure.param_count; ++k)
                if (arg->as.closure.params[k].type) return false;
            waits = true;
            continue;
        }
        if (!holds_param(place, param)) continue;
        if (!arg || arg->kind != EXPR_CLOSURE || place->kind != TY_FUNC || arg->as.closure.ret_type || !arg->as.closure.body_count) return false;
        const AstStmt *only = arg->as.closure.body_count == 1 ? arg->as.closure.body[0] : NULL;
        const AstExpr *value = only && (only->kind == STMT_EXPR || only->kind == STMT_RETURN) ? only->as.expr : NULL;
        const bool branches = value && (value->kind == EXPR_IF || value->kind == EXPR_SWITCH || value->kind == EXPR_DO);
        if (only && (only->kind == STMT_EXPR || only->kind == STMT_RETURN) && !branches) return false;
        waits = true;
    }
    return waits;
}

/* The call behind `e` whose result is a T that only the place can say. */
static bool waits_for_place(TqFile *f, TqNode *n) {
    const TqCall *call = n && n->expr->kind == EXPR_CALL ? tq_expr_call(f, n) : NULL;
    if (!call || call->kind != TQ_CALL_FUNC || !call->callee.subs) return false;
    const Ty *declared = dcl_type(f->cx, call->callee.decl), *result = ty_is(declared, TY_FUNC) ? declared->as.func.result : NULL;
    return result && result->kind == TY_PARAM && closures_wait(call, declared, result);
}

/* Measured: in `c ? make { let x = 1; return x } : 0` the T joins the other branch, whatever the place takes, if that has a type of
 * its own, and behind ?? it is what is in the Optional in front. */
static bool other_side_shows(TqFile *f, TqNode *n) {
    if (!waits_for_place(f, n)) return false;
    for (const TqNode *at = n, *up = n->parent; up; at = up, up = up->parent) {
        const AstExpr *e = up->expr;
        if (e->kind == EXPR_BINARY && sv_eq_cstr(e->as.op_expr.op, "??") && tq_strip(e->as.op_expr.rhs) == tq_strip(at->expr)) {
            const Ty *front = type_of(f, e->as.op_expr.lhs);
            return !front || ty_wrapped(f->cx, front) != type_of(f, n->expr);
        }
        if (e->kind == EXPR_TERNARY && at->role == TQ_ROLE_BRANCH) {
            const bool first = tq_strip(e->as.ternary.then_expr) == tq_strip(at->expr);
            const AstExpr *other = tq_strip(first ? e->as.ternary.else_expr : e->as.ternary.then_expr);
            if (other->kind != EXPR_NIL && !waits_for_place(f, tq_node(f, other))) {
                const Ty *other_ty = type_of(f, other), *have = type_of(f, n->expr);
                if (!other_ty || !have) return true;
                if (other_ty != have) {
                    const Ty *want = tq_expr_want(f, whole_value((TqNode *)(uintptr_t)up));
                    const Ty *inner = have;
                    while (inner && ty_wrapped(f->cx, inner)) inner = ty_wrapped(f->cx, inner);
                    const bool lit_in_opt = tq_is_literal(other) && other->kind != EXPR_ARRAY && other->kind != EXPR_DICT &&
                                            want == have && inner == other_ty;
                    if (!lit_in_opt) return true;
                }
            }
        } else if (!(e->kind == EXPR_TUPLE && tq_strip(e) != e) && e->kind != EXPR_TRY && e->kind != EXPR_AWAIT) return false;
    }
    return false;
}

/* Whether a generic parameter can be constrained by any argument or thrown type of the callee. */
static bool mentions_in_params(const TqCall *call, const Ty *declared, const Ty *param) {
    if (!declared || declared->kind != TY_FUNC) return true;
    for (uint32_t i = 0; i < declared->as.func.param_count; ++i) {
        if (call && i < call->arg_count && call->args[i].kind == TQ_ARG_DEFAULT) continue;
        if (mentions_param(param_value(&declared->as.func.params[i]), param)) return true;
    }
    return mentions_param(declared->as.func.thrown, param);
}

/* The outer call can still be choosing its arguments. Read the recorded parameter, including an
 * autoclosure's result, without asking its arguments for their types again. */
static bool wants_optional_any(TqFile *f, const TqNode *site) {
    const TcType *tc = tc_expr_wanted_type(f->mod->tc, site->expr);
    if (!tc && site->role == TQ_ROLE_ARG && site->parent) {
        const TcCallResolution *outer = tc_resolved_call(f->mod->tc, site->parent->expr);
        if (!outer || site->index >= outer->argument_count || !outer->parameter_types ||
            outer->substitution_count != outer->receiver_substitution_count) return false;
        const uint32_t p = outer->argument_to_parameter ? outer->argument_to_parameter[site->index] : site->index;
        if (p >= outer->parameter_count) return false;
        tc = outer->parameter_types[p];
        if (outer->parameter_autoclosure && outer->parameter_autoclosure[p]) {
            if (!tc || tc->kind != TC_TY_FUNC) return false;
            tc = tc->as.func.ret;
        }
    }
    return tc && tc->kind == TC_TY_OPTIONAL && tc->as.inner && tc->as.inner->kind == TC_TY_ANY;
}

/* In `let x: Any? = make(f)(i)`, if make takes a function returning T? and returns one too,
 * the immediate application fixes T to Any. Storing the function first or using `try?` breaks that link. */
static bool apply_result_context(TqFile *f, TqNode *n, TqCall *call) {
    const Substs *subs = call->callee.subs;
    const TqNode *site = subs ? callee_of(n) : NULL;
    if (!site || subs->sig->req_count || call->callee.decl->kind != DCL_FUNC ||
        !call->callee.decl->parent || call->callee.decl->parent->kind != DCL_MODULE) return true;
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    if (!ty_is(declared, TY_FUNC)) return true;
    const Ty *fn = declared->as.func.result;
    const Ty *param = ty_is(fn, TY_FUNC) ? ty_wrapped(f->cx, fn->as.func.result) : NULL;
    if (!ty_is(param, TY_PARAM) || mentions_in_params(NULL, fn, param) || mentions_param(declared->as.func.thrown, param)) return true;
    const TqNode *context = site->parent && site->parent->expr->kind == EXPR_TRY ? site->parent : site;
    if (!wants_optional_any(f, context)) return true;

    /* Only a single covariant callback result can change. Check the old type before replacing it. */
    const uint32_t k = param->as.param.index, count = subs->sig->param_count;
    if (param->as.param.depth || k >= count || !ty_is(subs->types[k], TY_NOMINAL)) return true;
    const Ty *was = ty_optional(f->cx, subs->types[k]);
    const TcType *applied = tc_expr_type(f->mod->tc, site->expr);
    const TcType *around = context == site ? applied : tc_expr_type(f->mod->tc, context->expr);
    if (!applied || !around || !tq_agrees(f, was, applied) || !tq_agrees(f, was, around)) return true;
    const TqNode *callback = NULL;
    for (uint32_t i = 0; i < declared->as.func.param_count; ++i) {
        const Ty *at = declared->as.func.params[i].type;
        if (!mentions_param(at, param)) continue;
        if (callback || !ty_is(at, TY_FUNC) || mentions_in_params(NULL, at, param) || ty_wrapped(f->cx, at->as.func.result) != param ||
            i >= call->arg_count || call->args[i].count != 1) return true;
        const AstExpr *arg = tq_strip(call->args[i].exprs[0]);
        if (arg->kind != EXPR_IDENT && arg->kind != EXPR_CALL && !(arg->kind == EXPR_CLOSURE && only_value(arg))) return true;
        callback = tq_node(f, arg);
        if (!callback || callback->parent != n || callback->role != TQ_ROLE_ARG) return true;
        if (arg->kind == EXPR_CLOSURE) {
            const TcType *before = tc_expr_type(f->mod->tc, arg);
            if (!before || before->kind != TC_TY_FUNC || !tq_agrees(f, was, before->as.func.ret)) return true;
        } else if (!ty_is(callback->type, TY_FUNC) || callback->type->as.func.result != was) return true;
    }
    if (!callback) return true;
    if (context != site && context->expr->as.try_expr.qualifier.len) {
        if (sv_eq_cstr(context->expr->as.try_expr.qualifier, "?")) n->applied_callback = callback->index + 1u;
        return true;
    }
    const Ty **types = ONE_NEW_N(f->cx->scratch, const Ty *, count);
    memcpy(types, subs->types, count * sizeof(*types));
    types[k] = ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0);
    const GenSig *in = tq_place_sig(f, n->place);
    const Substs *adjusted = ty_substs(f->cx, subs->sig, types, in);
    if (!adjusted || !tq_holds(f->cx, subs->sig, adjusted, in, false))
        return TQ_NO(f, "the type of an applied function does not meet a requirement");
    TqCall changed = *call;
    changed.callee.subs = adjusted;
    if (!set_func_type(f, n, &changed)) return false;
    *call = changed;
    n->applied_callback = callback->index + 1u;
    return true;
}

/* Measured with 60 forms: in `let a: [Any] = make { 1 }` with func make<T>(_ f: () -> T) -> [T] the T is Any, and so for
 * every result that holds a T, also T? and () -> T. A plain T is what the arguments are, unless they have no type
 * in common: in `let a: Any = pick("a", NSNull())` it is what the place wants. */
static bool binary_has_literal(const AstExpr *e) {
    e = tq_strip(e);
    if (e->kind == EXPR_BINARY) return binary_has_literal(e->as.op_expr.lhs) || binary_has_literal(e->as.op_expr.rhs);
    if (e->kind == EXPR_TERNARY) return binary_has_literal(e->as.ternary.then_expr) || binary_has_literal(e->as.ternary.else_expr);
    return tq_is_literal(e);
}

static bool place_shows(TqFile *f, TqNode *n) {
    const TqCall *call = n->call;
    TqNode *whole = whole_value(n);
    const Ty *declared = dcl_type(f->cx, call->callee.decl), *want = tq_expr_want(f, whole);
    const Ty *result = ty_is(declared, TY_FUNC) ? declared->as.func.result : NULL, *made = call->func_type->as.func.result;
    if (!result || (!want && !tq_wants_nothing(whole))) return false;
    const Ty *core = want;
    while (core && core != made && !same_head(core, made) && ty_wrapped(f->cx, core)) core = ty_wrapped(f->cx, core);
    if (n->expr->kind == EXPR_BINARY && core && core->kind == TY_EXIST && !binary_has_literal(n->expr) &&
        tq_agrees(f, core, tc_expr_type(f->mod->tc, n->expr)))
        return true;
    if (!core || (core != made && core->kind == TY_EXIST)) {
        for (const TqOpenArg *a = n->open_args; a; a = a->next) {
            const bool no_place = !core || result != a->param;
            if (!((no_place && a->apart) || closure_shows(f, n, declared, a->param, no_place))) return false;
        }
        return true;
    }
    while (want != made && !same_head(want, made) && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    for (const TqOpenArg *a = n->open_args; a; a = a->next) {
        if (!holds_param(result, a->param)) {
            /* In make<T>() -> (T) -> R, the callback's expected input
             * fixes T even when the callback gains throws or loses escaping. */
            if (ty_is(result, TY_FUNC) && ty_is(want, TY_FUNC) && ty_is(made, TY_FUNC) &&
                want->as.func.param_count == result->as.func.param_count &&
                made->as.func.param_count == result->as.func.param_count && !mentions_in_params(call, declared, a->param)) {
                bool shown = false;
                for (uint32_t i = 0; i < result->as.func.param_count; ++i)
                    if (result->as.func.params[i].type == a->param &&
                        made->as.func.params[i].type == want->as.func.params[i].type) shown = true;
                if (shown) continue;
            }
            if (result->kind == TY_TUPLE && mentions_param(result, a->param)) {
                if (want != made ||
                    (!a->apart && !closures_wait(call, declared, a->param) && !closure_shows(f, n, declared, a->param, false)))
                    return false;
                continue;
            }
            if (!a->apart && !closure_shows(f, n, declared, a->param, true)) return false;
            continue;
        }
        if (want != made ||
            (result == a->param && !a->apart && !closures_wait(call, declared, a->param) &&
             !closure_shows(f, n, declared, a->param, false) && mentions_in_params(call, declared, a->param)))
            return false;
    }
    return true;
}

/* Measured: in `let a: Any = two(1, two(1.5, 1))` the inner T stays Double, in two(1.5, two(1, 2.5)) it is Any. What decides
 * that is not known. */
static bool price_is_unsure(TqFile *f, TqNode *n) {
    const TcCallResolution *r = tc_resolved_call(f->mod->tc, n->expr);
    const TqNode *up = whole_value(n)->parent;
    const TcCallResolution *around = r && r->by_price && up ? tc_resolved_call(f->mod->tc, up->expr) : NULL;
    return around && around->by_price;
}

/* Whether every literal in `e` can conform to `t` (returns true if unknown). */
static bool literals_fit(TqFile *f, const AstExpr *e, const Ty *t, const GenSig *in) {
    e = tq_strip(e);
    if (e->kind == EXPR_BINARY) return literals_fit(f, e->as.op_expr.lhs, t, in) && literals_fit(f, e->as.op_expr.rhs, t, in);
    if (e->kind == EXPR_TERNARY) return literals_fit(f, e->as.ternary.then_expr, t, in) && literals_fit(f, e->as.ternary.else_expr, t, in);
    if (!tq_is_literal(e) || e->kind == EXPR_NIL) return true;
    while (ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    DclKnown protos[3];
    uint32_t count = literal_protocols(f, e, protos);
    for (uint32_t i = 0; i < count; ++i) {
        const Dcl *proto = dcl_known(f->cx, protos[i]);
        if (!proto) return true;
        const Conf *conf = NULL;
        TyAnswer a = ty_conforms(f->cx, t, proto, in, &conf);
        if (a != TY_NO) return true;
    }
    return count == 0;
}

static bool find_settled(TqFile *f, TqNode *n) {
    const Ty *own = NULL;
    There there = THERE_UNKNOWN;
    if (n->open_args && price_is_unsure(f, n)) return TQ_NO(f, "which of two calls inside each other takes its type argument from the place");
    if (n->open_args && !place_shows(f, n)) return TQ_NO(f, "a type argument may come from the place around the call");
    if (!asks_about_literal(f, n, n->call, &own, &there)) return true;
    const Ty *want = tq_expr_want(f, n);
    const Ty *made = ty_subst(f->cx, result_param(f, n->call), n->call->callee.subs, tq_place_sig(f, n->place));
    while (want && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    bool ok = !want || want->kind != TY_EXIST ? made->kind != TY_EXIST || (made == own && there == THERE)
            : (made == own && there == THERE) ||
              (made == want && ((there == THERE_NOT && calls_give(f, n->expr, want)) ||
                                !literals_fit(f, n->expr, own, tq_place_sig(f, n->place))));
    return ok || TQ_NO(f, "a type argument may come from the place around the call");
}

/* ---- Type arguments that come from the place ----
 * Measured with 210 forms: in `let a: Any? = pair(x).first` with a `first` of type T? the T is Any, all the way back to the
 * argument x. The same for [T] in [Any], and for a superclass. A plain T is what x is, and the value is converted. */

static bool same_head(const Ty *a, const Ty *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == TY_TUPLE) return a->as.tuple.count == b->as.tuple.count;
    return a->kind == TY_FUNC || (a->kind == TY_NOMINAL && ty_decl(a) == ty_decl(b));
}

bool tq_same_without_tuple_labels(OneCx *cx, const Ty *a, const Ty *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == TY_TUPLE) {
        if (a->as.tuple.count != b->as.tuple.count) return false;
        for (uint32_t i = 0; i < a->as.tuple.count; ++i) {
            const TyElem *ea = &a->as.tuple.elems[i], *eb = &b->as.tuple.elems[i];
            if (ea->label.len && eb->label.len && !sv_eq(ea->label, eb->label)) return false;
            if (!tq_same_without_tuple_labels(cx, ea->type, eb->type)) return false;
        }
        return true;
    }
    if (a->kind == TY_NOMINAL && a->as.nominal.decl == b->as.nominal.decl &&
        a->as.nominal.arg_count == b->as.nominal.arg_count) {
        for (uint32_t i = 0; i < a->as.nominal.arg_count; ++i)
            if (!tq_same_without_tuple_labels(cx, a->as.nominal.args[i], b->as.nominal.args[i])) return false;
        return a->as.nominal.arg_count > 0;
    }
    const Ty *wa = ty_wrapped(cx, a), *wb = ty_wrapped(cx, b);
    return wa && wb && tq_same_without_tuple_labels(cx, wa, wb);
}

/* What the declaration behind `n` gives. NULL: a value that is called, or not known. */
static const Ty *declared_result(TqFile *f, TqNode *n) {
    if (n->expr->kind == EXPR_MEMBER) {
        const TqRef *r = tq_expr_ref(f, n);
        return r && r->decl ? dcl_type(f->cx, r->decl) : NULL;
    }
    const TqCall *call = tq_expr_call(f, n);
    const Ty *t = call && call->kind == TQ_CALL_FUNC ? dcl_type(f->cx, call->callee.decl) : NULL;
    return ty_is(t, TY_FUNC) ? t->as.func.result : NULL;
}

/* The callee is a value of its own; the method in front of the arguments is not. */
static const AstExpr *in_front(const AstExpr *e) {
    if (e->kind == EXPR_BINARY) return NULL;
    if (e->kind == EXPR_MEMBER) return e->as.member.base;
    const AstExpr *callee = tq_strip(e->as.call.callee);
    return e->kind == EXPR_CALL && callee->kind == EXPR_MEMBER ? callee->as.member.base
         : e->kind == EXPR_CALL && callee->kind != EXPR_CALL ? NULL : callee;
}

static bool is_a_class(TqFile *f, const TqNode *n, const Ty *t) {
    return ty_is(t, TY_NOMINAL) && ty_is_class(f->cx, t, tq_place_sig(f, n->place));
}

/* The one value that a closure gives. NULL: it has more statements, or its result is written. */
static const AstExpr *only_value(const AstExpr *closure) {
    if (closure->as.closure.ret_type || closure->as.closure.body_count != 1) return NULL;
    const AstStmt *s = closure->as.closure.body[0];
    return s->kind == STMT_EXPR || s->kind == STMT_RETURN ? s->as.expr : NULL;
}

/* Whether `front` can widen its element class type from an outer closure: an array/dict literal (directly or inside an
 * init/call argument like `Array([derived])`), or a call whose own generic result waits on a multi-statement closure. */
static bool front_may_widen(TqFile *f, const AstExpr *front, unsigned depth) {
    front = front ? tq_strip(front) : NULL;
    if (!front || depth > 12u) return false;
    if (front->kind == EXPR_ARRAY || front->kind == EXPR_DICT) return true;
    if (front->kind == EXPR_FORCE_UNWRAP || front->kind == EXPR_OPTIONAL_CHAIN || front->kind == EXPR_AWAIT)
        return front_may_widen(f, front->as.unary.inner, depth + 1u);
    if (front->kind == EXPR_TRY) return front_may_widen(f, front->as.try_expr.expr, depth + 1u);
    if (front->kind == EXPR_TERNARY)
        return front_may_widen(f, front->as.ternary.then_expr, depth + 1u) ||
               front_may_widen(f, front->as.ternary.else_expr, depth + 1u);
    if (front->kind == EXPR_CALL || front->kind == EXPR_SUBSCRIPT) {
        TqNode *fn = tq_node(f, front);
        const TqCall *fc = fn ? tq_expr_call(f, fn) : NULL;
        if (fc && fc->kind == TQ_CALL_FUNC) {
            const Ty *decl = dcl_type(f->cx, fc->callee.decl);
            if (ty_is(decl, TY_FUNC) && fc->callee.subs) {
                for (uint32_t k = 0; k < fc->callee.subs->sig->param_count; ++k) {
                    const Ty *p = param_at(f, fc->callee.subs->sig, k);
                    if (mentions_param(decl->as.func.result, p) && closures_wait(fc, decl, p)) return true;
                }
            }
            for (uint32_t i = 0; i < fc->arg_count; ++i)
                for (uint32_t j = 0; j < fc->args[i].count; ++j)
                    if (front_may_widen(f, fc->args[i].exprs[j], depth + 1u)) return true;
        }
        const AstExpr *prev = in_front(front);
        if (prev && front_may_widen(f, prev, depth + 1u)) return true;
    }
    return false;
}

/* `let b: [Base] = [derived].map { $0 }`: the literal is a [Base] then, because the closure gives what it takes. One with
 * more statements is only looked at when the literal has its type (measured). */
static bool closure_widens(TqFile *f, const TqNode *n, const TqCall *call, const AstExpr *front) {
    if (!front_may_widen(f, front, 0)) return false;
    const Ty *base = type_of(f, front);
    bool classes = false;
    for (uint32_t i = 0; ty_is(base, TY_NOMINAL) && i < base->as.nominal.arg_count; ++i)
        classes |= is_a_class(f, n, base->as.nominal.args[i]);
    for (uint32_t p = 0; classes && p < call->arg_count; ++p) {
        const Ty *want = call->func_type->as.func.params[p].type;
        const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
        if (!arg || arg->kind != EXPR_CLOSURE || want->kind != TY_FUNC || arg->as.closure.ret_type) continue;
        const AstExpr *value = only_value(arg);
        const Ty *given = want->as.func.result, *inside = ty_wrapped(f->cx, given);
        const Ty *vt = value ? type_of(f, value) : NULL;
        if (vt && is_a_class(f, n, inside ? inside : given) && vt != given && (!inside || vt != inside)) return true;
    }
    return false;
}

/* `let b: Base = [derived][0]`: the literal stays a [Derived]. */
static bool element_widens(TqFile *f, const TqNode *n, const AstExpr *front, const Ty *made) {
    const Ty *inside = made;
    front = tq_strip(front);
    if (front->kind != EXPR_ARRAY && front->kind != EXPR_DICT) return false;
    while (ty_wrapped(f->cx, inside)) inside = ty_wrapped(f->cx, inside);
    if (inside->kind != TY_EXIST && !is_a_class(f, n, inside)) return false;
    const uint32_t count = front->kind == EXPR_ARRAY ? front->as.array.elem_count : front->as.dict.elem_count;
    for (uint32_t i = 0; i < count; ++i)
        if (type_of(f, front->kind == EXPR_ARRAY ? front->as.array.elems[i] : front->as.dict.elems[i].value) == made)
            return false;
    return true;
}

/* One side of `a ?? b` has to be converted, so that both could as well become what the place takes. */
static bool sides_differ(TqFile *f, const TqCall *call) {
    for (uint32_t p = 0; p < call->arg_count; ++p) {
        const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
        if (arg && !tq_is_literal(arg) && type_of(f, arg) != param_value(&call->func_type->as.func.params[p])) return true;
    }
    return false;
}

/* The expression around `n` that has the same value: (x), try x, await x, or c ? x : y. */
static TqNode *whole_value(TqNode *n) {
    for (TqNode *up = n->parent; up; up = up->parent) {
        const AstExpr *e = up->expr;
        const bool same = (e->kind == EXPR_TUPLE && tq_strip(e) != e) || (e->kind == EXPR_TERNARY && n->role == TQ_ROLE_BRANCH) ||
                          e->kind == EXPR_TRY || e->kind == EXPR_AWAIT;
        if (!same) break;
        n = up;
    }
    return n;
}

/* An argument fixes `param`: a struct or enum that is not converted when its elements are. */
static bool argument_fixes(TqFile *f, const TqCall *call, const Ty *param) {
    static const DclKnown lists[] = {DCL_K_ARRAY, DCL_K_SET, DCL_K_DICTIONARY, DCL_K_OPTIONAL};
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
        if (declared->as.func.params[p].type != param || call->args[p].count != 1) continue;
        const AstExpr *arg = tq_strip(call->args[p].exprs[0]);
        const Ty *t = settles_itself(arg) ? type_of(f, arg) : NULL;
        const Dcl *d = ty_is(t, TY_NOMINAL) && t == call->func_type->as.func.params[p].type ? ty_decl(t) : NULL;
        bool stays = d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM);
        for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i) stays = stays && d != dcl_known(f->cx, lists[i]);
        if (stays) return true;
    }
    return false;
}

/* Measured: in `let a: [Base] = all(Derived.self)` with the parameter T.Type (or `[T].Type`, `T?.Type`, etc.) and the result [T] the T is Derived. */
static bool argument_names(TqFile *f, const TqCall *call, const Ty *param) {
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
        const Ty *place = declared->as.func.params[p].type;
        if (ty_is(place, TY_METATYPE) && mentions_param(place->as.inner, param) && call->args[p].count == 1) return true;
    }
    return false;
}

static bool is_covariant_container(OneCx *cx, const Dcl *d) {
    static const DclKnown lists[] = {DCL_K_ARRAY, DCL_K_SET, DCL_K_DICTIONARY, DCL_K_OPTIONAL};
    for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i)
        if (d == dcl_known(cx, lists[i])) return true;
    return false;
}

/* Whether `t` holds `param` in an invariant generic nominal (like Box<T> or KeyPath<R, T>, not Array/Set/Dictionary/Optional). */
static bool holds_param_invariantly(OneCx *cx, const Ty *t, const Ty *param, bool invariant) {
    if (!t || !ty_is_dependent(t)) return false;
    if (t == param) return invariant;
    if (t->kind == TY_NOMINAL) {
        const bool next = invariant || !is_covariant_container(cx, ty_decl(t));
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (holds_param_invariantly(cx, t->as.nominal.args[i], param, next)) return true;
        return false;
    }
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (holds_param_invariantly(cx, t->as.tuple.elems[i].type, param, invariant)) return true;
        return false;
    }
    return false;
}

/* Whether `arg` fixes `param` through an inout, invariant generic, or contravariant function parameter. */
static bool argument_fixes_param(TqFile *f, const TqCall *call, const Ty *param) {
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
        if (call->args[p].count != 1) continue;
        const TyParam *dp = &declared->as.func.params[p];
        const Ty *place = dp->type;
        if (!mentions_param(place, param)) continue;
        const AstExpr *arg = tq_strip(call->args[p].exprs[0]);
        /* An inout parameter is invariant in its type. */
        if (dp->own == TY_OWN_INOUT) return true;
        /* An invariant generic argument whose own type is firm (or a key path with fixed root) fixes T. */
        if (holds_param_invariantly(f->cx, place, param, false)) {
            const bool fixed_kp = arg->kind == EXPR_KEYPATH && ty_is(place, TY_NOMINAL) &&
                                  place->as.nominal.arg_count == 2 && !ty_is_dependent(place->as.nominal.args[0]);
            if (fixed_kp || is_firm(f, arg)) return true;
        }
        /* A contravariant parameter of a function argument cannot widen with the result. */
        const Ty *fn = ty_wrapped(f->cx, place) ? ty_wrapped(f->cx, place) : place;
        if (fn->kind == TY_FUNC) {
            for (uint32_t i = 0; i < fn->as.func.param_count; ++i) {
                if (!mentions_param(fn->as.func.params[i].type, param)) continue;
                if (arg->kind == EXPR_CLOSURE) {
                    if (i < arg->as.closure.param_count && arg->as.closure.params[i].type) return true;
                } else if (is_firm(f, arg)) {
                    return true;
                }
            }
        }
    }
    return false;
}

/* Measured: in `let a: [Base] = Array(derived.values)` the parameter S stays what the argument is, and with it S.Element. */
static bool arguments_fix(TqFile *f, const TqCall *call, const Ty *t) {
    if (!ty_is_dependent(t)) return true;
    if (t->kind == TY_ASSOC) {
        const Ty *base = t->as.assoc.base;
        while (base->kind == TY_ASSOC) base = base->as.assoc.base;
        return base->kind == TY_PARAM && (is_outer_param(f, call->callee.decl, base) || argument_fixes(f, call, base) ||
                                          argument_names(f, call, base) || argument_fixes_param(f, call, base));
    }
    if (t->kind == TY_NOMINAL) {
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (!arguments_fix(f, call, t->as.nominal.args[i])) return false;
        return true;
    }
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (!arguments_fix(f, call, t->as.tuple.elems[i].type)) return false;
        return true;
    }
    if (t->kind == TY_FUNC) {
        for (uint32_t i = 0; i < t->as.func.param_count; ++i)
            if (!arguments_fix(f, call, t->as.func.params[i].type)) return false;
        return arguments_fix(f, call, t->as.func.result) &&
               (!t->as.func.thrown || arguments_fix(f, call, t->as.func.thrown));
    }
    if (t->kind == TY_PARAM && (is_outer_param(f, call->callee.decl, t) || argument_names(f, call, t) ||
                                argument_fixes_param(f, call, t)))
        return true;
    const GenSig *sig = call->callee.subs ? call->callee.subs->sig : NULL;
    for (uint32_t i = 0; t->kind == TY_PARAM && sig && i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_SAME_TYPE || (r->subject != t && r->type != t)) continue;
        const Ty *other = r->subject == t ? r->type : r->subject;
        if (other->kind == TY_ASSOC && arguments_fix(f, call, other)) return true;
    }
    return false;
}

/* Whether `have` and `want` are the same function type except that `have` is @Sendable while `want` is not
 * (a pure widening conversion, e.g. a Swift 6 @MainActor closure passed to a Swift 5 @MainActor parameter). */
static bool same_func_dropping_sendable(const Ty *have, const Ty *want) {
    if (!have || !want || have->kind != TY_FUNC || want->kind != TY_FUNC) return false;
    const TyFunc *a = &have->as.func, *b = &want->as.func;
    if (!a->sendable || b->sendable) return false;
    if (a->param_count != b->param_count || a->result != b->result || a->thrown != b->thrown ||
        a->async != b->async || a->rep != b->rep || a->escaping != b->escaping ||
        a->sending_result != b->sending_result || a->iso != b->iso || a->global_actor != b->global_actor)
        return false;
    for (uint32_t i = 0; i < a->param_count; ++i) {
        const TyParam *p = &a->params[i], *q = &b->params[i];
        if (p->type != q->type || p->own != q->own || p->variadic != q->variadic ||
            p->autoclosure != q->autoclosure || p->isolated != q->isolated || p->sending != q->sending)
            return false;
    }
    return true;
}

/* Whether `have` widens to `want` solely through covariant Swift conversions that do not change generic inference
 * (dropping @Sendable, Optional wrapping, covariant containers, or adding/dropping tuple labels). */
static bool covariant_widens_param(OneCx *cx, const Ty *have, const Ty *want) {
    if (!have || !want) return false;
    if (have == want || same_func_dropping_sendable(have, want)) return true;
    const Ty *inner = ty_wrapped(cx, want);
    if (inner && covariant_widens_param(cx, have, inner)) return true;
    if (have->kind == TY_NOMINAL && want->kind == TY_NOMINAL &&
        ty_decl(have) == ty_decl(want) && is_covariant_container(cx, ty_decl(have)) &&
        have->as.nominal.arg_count == want->as.nominal.arg_count) {
        for (uint32_t i = 0; i < have->as.nominal.arg_count; ++i)
            if (!covariant_widens_param(cx, have->as.nominal.args[i], want->as.nominal.args[i]))
                return false;
        return true;
    }
    if (have->kind == TY_TUPLE && want->kind == TY_TUPLE &&
        have->as.tuple.count == want->as.tuple.count) {
        for (uint32_t i = 0; i < have->as.tuple.count; ++i) {
            const TyElem *a = &have->as.tuple.elems[i], *b = &want->as.tuple.elems[i];
            if (a->label.len && b->label.len && !sv_eq(a->label, b->label)) return false;
            if (!covariant_widens_param(cx, a->type, b->type)) return false;
        }
        return true;
    }
    return false;
}

/* Whether `have` and `want` already agree at every unfixed dependent position of the declared result `t`
 * (e.g. only tuple labels, function effects like throws/async, Optional wrapping, or covariant @Sendable widening differ). */
static bool place_agrees_on_params(TqFile *f, const TqCall *call, const Ty *t, const Ty *have, const Ty *want, bool covariant) {
    if (!t || !ty_is_dependent(t) || have == want) return true;
    if (call && arguments_fix(f, call, t)) return true;
    if (covariant && t->kind == TY_PARAM && covariant_widens_param(f->cx, have, want)) return true;
    if (t->kind == TY_NOMINAL && have->kind == TY_NOMINAL && want->kind == TY_NOMINAL &&
        ty_decl(t) == ty_decl(have) && ty_decl(have) == ty_decl(want) &&
        t->as.nominal.arg_count == have->as.nominal.arg_count && have->as.nominal.arg_count == want->as.nominal.arg_count) {
        const bool next = covariant && is_covariant_container(f->cx, ty_decl(t));
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (!place_agrees_on_params(f, call, t->as.nominal.args[i], have->as.nominal.args[i], want->as.nominal.args[i], next))
                return false;
        return true;
    }
    if (t->kind == TY_TUPLE && have->kind == TY_TUPLE && want->kind == TY_TUPLE &&
        t->as.tuple.count == have->as.tuple.count && have->as.tuple.count == want->as.tuple.count) {
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (!place_agrees_on_params(f, call, t->as.tuple.elems[i].type, have->as.tuple.elems[i].type, want->as.tuple.elems[i].type, covariant))
                return false;
        return true;
    }
    if (t->kind == TY_FUNC && have->kind == TY_FUNC && want->kind == TY_FUNC &&
        t->as.func.param_count == have->as.func.param_count && have->as.func.param_count == want->as.func.param_count) {
        for (uint32_t i = 0; i < t->as.func.param_count; ++i)
            if (!place_agrees_on_params(f, call, t->as.func.params[i].type, have->as.func.params[i].type, want->as.func.params[i].type, !covariant))
                return false;
        if (!place_agrees_on_params(f, call, t->as.func.result, have->as.func.result, want->as.func.result, covariant)) return false;
        if (t->as.func.thrown && ty_is_dependent(t->as.func.thrown)) {
            if (!have->as.func.thrown || !want->as.func.thrown) return false;
            return place_agrees_on_params(f, call, t->as.func.thrown, have->as.func.thrown, want->as.func.thrown, covariant);
        }
        return true;
    }
    return false;
}

/* A name, or a member of one: it has its type wherever it stands. */
static bool is_named_value(const AstExpr *e) {
    while (e && e->kind == EXPR_MEMBER) e = e->as.member.base ? tq_strip(e->as.member.base) : NULL;
    return e && (e->kind == EXPR_SELF || (e->kind == EXPR_IDENT && !is_operator_name(e)));
}

/* Measured: in `let a: any P = x.with(\.scale, 3).more()` with the parameters KeyPath<Sizes, V> and V, the V is what the path
 * leads to, a Double. So it is for each type with an argument V but the collections, which are converted with their elements. */
static bool other_argument_says(TqFile *f, const TqCall *call, const Ty *declared, uint32_t but, const Ty *param) {
    static const DclKnown lists[] = {DCL_K_ARRAY, DCL_K_SET, DCL_K_DICTIONARY, DCL_K_OPTIONAL};
    for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count; ++p) {
        const Ty *box = declared->as.func.params[p].type;
        if (p == but || call->args[p].count != 1 || !ty_is(box, TY_NOMINAL)) continue;
        const AstExpr *arg = tq_strip(call->args[p].exprs[0]);
        const uint32_t count = box->as.nominal.arg_count;
        const bool path = arg->kind == EXPR_KEYPATH && count == 2 && !ty_is_dependent(box->as.nominal.args[0]);
        bool says = path || is_named_value(arg);
        for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i) says = says && ty_decl(box) != dcl_known(f->cx, lists[i]);
        for (uint32_t i = 0; says && i < count; ++i) if (box->as.nominal.args[i] == param) return true;
    }
    return false;
}

/* A literal given for a plain T, or in a list of them, is not what it would be alone. The "#" of split(separator:) is a Character
 * because the text in front says so, not T. */
static bool has_unusual_literal(TqFile *f, const TqCall *call, const Ty *declared) {
    if (!ty_is(declared, TY_FUNC)) return true;
    for (uint32_t p = 0; p < declared->as.func.param_count && p < call->arg_count; ++p) {
        const Ty *open = param_value(&declared->as.func.params[p]), *t = param_value(&call->func_type->as.func.params[p]);
        const bool list = ty_is(open, TY_NOMINAL) && ty_decl(open) == dcl_known(f->cx, DCL_K_ARRAY) && ty_is(t, TY_NOMINAL);
        if (list) open = open->as.nominal.args[0], t = t->as.nominal.args[0];
        if (open->kind != TY_PARAM || other_argument_says(f, call, declared, p, open)) continue;
        for (uint32_t i = 0; i < call->args[p].count; ++i) {
            const AstExpr *arg = tq_strip(call->args[p].exprs[i]);
            if (!list || arg->kind != EXPR_ARRAY) {
                if (is_unusual(f, arg, t)) return true;
                continue;
            }
            for (uint32_t k = 0; k < arg->as.array.elem_count; ++k) if (is_unusual(f, arg->as.array.elems[k], t)) return true;
        }
    }
    return false;
}

/* Measured with 27 forms: in `let a: Any = Box(1.5, 1).x` the T is Any, because the 1 would not become an Int, and so through
 * every member, index and tuple between the call and the place. */
static bool price_in_front(TqFile *f, const AstExpr *e) {
    e = e ? tq_strip(e) : NULL;
    TqNode *n = e ? tq_node(f, e) : NULL;
    if (!n) return false;
    if (e->kind == EXPR_TUPLE) {
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i) if (price_in_front(f, e->as.tuple.elems[i].value)) return true;
        return false;
    }
    if (e->kind == EXPR_ARRAY) {
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i) if (price_in_front(f, e->as.array.elems[i])) return true;
        return false;
    }
    if (e->kind == EXPR_FORCE_UNWRAP || e->kind == EXPR_OPTIONAL_CHAIN) return price_in_front(f, e->as.unary.inner);
    if (e->kind != EXPR_MEMBER && e->kind != EXPR_CALL && e->kind != EXPR_SUBSCRIPT) return false;
    const TqCall *call = e->kind == EXPR_MEMBER ? NULL : tq_expr_call(f, n);
    if (e->kind == EXPR_CALL && call && call->kind == TQ_CALL_FUNC && call->callee.subs && e->as.call.callee->kind != EXPR_SPECIALIZE) {
        const Ty *declared = dcl_type(f->cx, call->callee.decl);
        const bool holds = !ty_is(declared, TY_FUNC) || ty_is_dependent(declared->as.func.result);
        if (holds && has_unusual_literal(f, call, declared)) return true;
        for (uint32_t i = 0; holds && i < e->as.call.arg_count; ++i) if (price_in_front(f, e->as.call.args[i].value)) return true;
    }
    const Ty *t = declared_result(f, n);
    return (!t || ty_is_dependent(t)) && price_in_front(f, in_front(e));
}

static bool place_decides_for(TqFile *f, TqNode *n, const Ty *want);

/* Measured: in `let a: Any? = same(opt(x))` with same<T>(_: T) -> T and opt<T>(_: T) -> T? the place reaches opt, whose T is Any.
 * A variable beside it, two(opt(x), y), keeps the type it has. */
static bool reaches_argument(TqFile *f, const TqCall *call, const Ty *want) {
    const Ty *declared = dcl_type(f->cx, call->callee.decl);
    for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
        if (declared->as.func.params[p].type != declared->as.func.result || call->args[p].count != 1) continue;
        const AstExpr *arg = tq_strip(call->args[p].exprs[0]);
        if (arg->kind == EXPR_IDENT && type_of(f, arg) == call->func_type->as.func.result) return false;
    }
    for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
        if (declared->as.func.params[p].type != declared->as.func.result) continue;
        for (uint32_t i = 0; i < call->args[p].count; ++i) {
            const AstExpr *arg = tq_strip(call->args[p].exprs[i]);
            TqNode *at = tq_node(f, arg);
            if (at && place_decides_for(f, at, want)) return true;
        }
    }
    return false;
}

static bool place_decides(TqFile *f, TqNode *n) {
    const Ty *want = tq_expr_want(f, whole_value(n));
    return want && place_decides_for(f, n, want);
}

static bool literal_collection_receiver(const AstExpr *e) {
    e = e ? tq_strip(e) : NULL;
    if (!e || e->kind != EXPR_ARRAY || !e->as.array.elem_count) return false;
    for (uint32_t i = 0; i < e->as.array.elem_count; ++i) {
        const AstExpr *el = tq_strip(e->as.array.elems[i]);
        if (!el || (el->kind != EXPR_STRING && el->kind != EXPR_INT && el->kind != EXPR_FLOAT && el->kind != EXPR_BOOL))
            return false;
    }
    return true;
}

static bool expr_uses_non_optional_member(OneCx *cx, const AstExpr *e, StrView name) {
    if (!e) return false;
    e = tq_strip(e);
    switch (e->kind) {
        case EXPR_MEMBER: {
            const AstExpr *base = e->as.member.base ? tq_strip(e->as.member.base) : NULL;
            if (base && base->kind == EXPR_IDENT && sv_eq(base->as.ident.name, name)) {
                const Dcl *opt = dcl_known(cx, DCL_K_OPTIONAL);
                const Dcl *queue[32];
                uint32_t head = 0, tail = 0;
                if (!opt) return false;
                queue[tail++] = opt;
                while (head < tail) {
                    const Dcl *cur = queue[head++];
                    DclList found = {0};
                    if (!dcl_lookup(cx, cur, e->as.member.member.name, &found) || found.count) return false;
                    const DclConf *const *confs = NULL;
                    uint32_t count = 0;
                    if (!dcl_conformances(cx, cur, &confs, &count)) return false;
                    for (uint32_t i = 0; i < count; ++i) {
                        const Dcl *p = confs[i] ? confs[i]->proto : NULL;
                        if (!p) return false;
                        bool seen = false;
                        for (uint32_t j = 0; j < tail && !seen; ++j) seen = queue[j] == p;
                        if (!seen) {
                            if (tail == 32u) return false;
                            queue[tail++] = p;
                        }
                    }
                }
                return true;
            }
            return expr_uses_non_optional_member(cx, base, name);
        }
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY:
            return expr_uses_non_optional_member(cx, e->as.op_expr.lhs, name) ||
                   expr_uses_non_optional_member(cx, e->as.op_expr.rhs, name);
        case EXPR_TRY: return expr_uses_non_optional_member(cx, e->as.try_expr.expr, name);
        case EXPR_AWAIT: return expr_uses_non_optional_member(cx, e->as.unary.inner, name);
        case EXPR_TERNARY:
            return expr_uses_non_optional_member(cx, e->as.ternary.cond, name) ||
                   expr_uses_non_optional_member(cx, e->as.ternary.then_expr, name) ||
                   expr_uses_non_optional_member(cx, e->as.ternary.else_expr, name);
        case EXPR_CALL:
            if (expr_uses_non_optional_member(cx, e->as.call.callee, name)) return true;
            for (uint32_t i = 0; i < e->as.call.arg_count; ++i)
                if (expr_uses_non_optional_member(cx, e->as.call.args[i].value, name)) return true;
            return false;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                if (expr_uses_non_optional_member(cx, e->as.tuple.elems[i].value, name)) return true;
            return false;
        default: return false;
    }
}

static bool place_decides_for(TqFile *f, TqNode *n, const Ty *want) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_MEMBER && e->kind != EXPR_CALL && e->kind != EXPR_SUBSCRIPT && e->kind != EXPR_BINARY) return false;
    const Ty *have = type_of(f, e), *inside = want;
    if (!have) return false;
    while (ty_wrapped(f->cx, inside)) inside = ty_wrapped(f->cx, inside);
    if (inside->kind == TY_EXIST && want != have && e->kind != EXPR_BINARY && in_front(e)) {
        const Ty *given = declared_result(f, n);
        const AstExpr *before = tq_strip(in_front(e));
        if ((!given || ty_is_dependent(given) || before->kind == EXPR_TUPLE) && price_in_front(f, before))
            return !TQ_NO(f, "the place reaches a call with a literal, in front of a member, an index or a tuple");
    }
    while (want != have && !same_head(want, have) && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    const AstExpr *front = in_front(e);
    const TqCall *call = e->kind == EXPR_MEMBER ? NULL : tq_expr_call(f, n);
    const bool is_func = call && call->kind == TQ_CALL_FUNC, firm = !front || is_firm(f, front);
    if (!firm && is_func && closure_widens(f, n, call, front)) return true;
    if (!firm && e->kind == EXPR_SUBSCRIPT && element_widens(f, n, front, have)) return true;
    const Ty *own = NULL;
    if (e->kind == EXPR_BINARY && want != have && want->kind == TY_EXIST && result_param(f, call) && sides_differ(f, call) &&
        binary_has_literal(e))
        return all_there(f, e, &own) != THERE;
    if (e->kind == EXPR_BINARY && want != have && is_a_class(f, n, want) && is_a_class(f, n, have) &&
        result_param(f, call) && sides_differ(f, call)) {
        for (uint32_t p = 0; p < call->arg_count; ++p) {
            const AstExpr *arg = call->args[p].count == 1 ? tq_strip(call->args[p].exprs[0]) : NULL;
            const AstExpr *af = arg && (arg->kind == EXPR_CALL || arg->kind == EXPR_MEMBER || arg->kind == EXPR_SUBSCRIPT)
                              ? in_front(arg) : NULL;
            if (af && !is_firm(f, af)) return true;
        }
    }
    if (want == have || !same_head(want, have) || tq_same_without_tuple_labels(f->cx, have, want)) return false;
    own = NULL;
    if (e->kind == EXPR_BINARY) {
        if (result_param(f, call) && all_there(f, e, &own) == THERE) return false;
    } else if (e->kind == EXPR_CALL && tq_strip(e->as.call.callee)->kind == EXPR_SPECIALIZE) {
        return false;
    } else if (firm && (!is_func || !has_own_params(f, call->callee.decl))) return false;
    const Ty *t = declared_result(f, n);
    /* A constrained T? can convert to an optional existential even when
     * that existential is not itself a possible substitution for T. */
    if (t && is_func && call->callee.subs) {
        const Ty *param = ty_wrapped(f->cx, t), *box = ty_wrapped(f->cx, want);
        if (ty_is(param, TY_PARAM) && ty_is(box, TY_EXIST) && ty_wrapped(f->cx, have)) {
            const GenSig *sig = call->callee.subs->sig;
            for (uint32_t i = 0; i < sig->req_count; ++i) {
                const GenReq *req = &sig->reqs[i];
                const Conf *conf = NULL;
                if (req->subject == param && req->kind == GEN_CONFORMS &&
                    ty_conforms(f->cx, box, req->proto, tq_place_sig(f, n->place), &conf) == TY_NO) return false;
            }
        }
    }
    /* The callback used to make a function was solved before its result widened. */
    if (is_applied_callback(n) && ty_is(t, TY_FUNC) && ty_is(t->as.func.result, TY_PARAM) &&
        ty_is(want, TY_FUNC) && ty_wrapped(f->cx, want->as.func.result) == ty_exist(f->cx, NULL, 0, NULL, false, NULL, 0))
        return false;
    if (front && call && call->kind == TQ_CALL_VALUE && n->parent && n->parent->expr->kind == EXPR_TRY &&
        sv_eq_cstr(n->parent->expr->as.try_expr.qualifier, "?")) {
        const TqNode *fn = tq_node(f, tq_strip(front));
        if (fn && fn->applied_callback) return false;
    }
    if (t && is_func && ((firm && arguments_fix(f, call, t)) ||
                         ((firm || literal_collection_receiver(front)) && place_agrees_on_params(f, call, t, have, want, true))))
        return false;
    /* When a non-generic-result method like `_ArrayProtocol.filter` returns `[Self.Element]`
     * from a non-firm receiver and the outer type only wraps the element in Optional, a closure
     * parameter that accesses a member absent on Optional proves Element cannot widen. */
    if (t && is_func && !firm && !result_uses_own_params(f, call->callee.decl, t) &&
        place_agrees_on_params(f, call, t, have, want, true) &&
        t->kind == TY_NOMINAL && have->kind == TY_NOMINAL && want->kind == TY_NOMINAL &&
        ty_decl(t) == ty_decl(have) && ty_decl(have) == ty_decl(want) &&
        is_covariant_container(f->cx, ty_decl(have)) &&
        t->as.nominal.arg_count == 1 && have->as.nominal.arg_count == 1 && want->as.nominal.arg_count == 1 &&
        !ty_wrapped(f->cx, have->as.nominal.args[0]) &&
        want->as.nominal.args[0] == ty_optional(f->cx, have->as.nominal.args[0])) {
        const Ty *declared = dcl_type(f->cx, call->callee.decl);
        const Ty *decl_el = t->as.nominal.args[0];
        const Ty *have_el = have->as.nominal.args[0];
        for (uint32_t p = 0; ty_is(declared, TY_FUNC) && p < declared->as.func.param_count && p < call->arg_count; ++p) {
            if (call->args[p].count != 1) continue;
            const AstExpr *arg = tq_strip(call->args[p].exprs[0]);
            const Ty *dp = param_value(&declared->as.func.params[p]);
            const Ty *fp = param_value(&call->func_type->as.func.params[p]);
            if (!arg || arg->kind != EXPR_CLOSURE || dp->kind != TY_FUNC || fp->kind != TY_FUNC ||
                dp->as.func.param_count != 1 || fp->as.func.param_count != 1 ||
                dp->as.func.params[0].type != decl_el || fp->as.func.params[0].type != have_el) continue;
            const StrView pname = arg->as.closure.param_count == 1
                ? (arg->as.closure.params[0].second_name.name.len
                    ? arg->as.closure.params[0].second_name.name
                    : arg->as.closure.params[0].first_name.name)
                : arg->as.closure.param_count == 0 ? sv_from_cstr("$0") : (StrView){0};
            if (pname.len && !sv_eq_cstr(pname, "_") &&
                expr_uses_non_optional_member(f->cx, only_value(arg), pname))
                return false;
        }
    }
    if (t && t->kind == TY_TUPLE && is_func && firm) {
        const Ty *declared = dcl_type(f->cx, call->callee.decl);
        bool tuple_takes = false;
        for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
            const Ty *el = t->as.tuple.elems[i].type;
            if (!ty_is_dependent(el) || arguments_fix(f, call, el)) continue;
            if (el->kind != TY_PARAM || (ty_is(declared, TY_FUNC) && closures_wait(call, declared, el))) tuple_takes = true;
        }
        return tuple_takes;
    }
    if (t && t->kind == TY_PARAM && is_func && reaches_argument(f, call, want))
        return !TQ_NO(f, "the place reaches a call that is an argument of another");
    return !t || (ty_is_dependent(t) && t->kind != TY_PARAM);
}

const Ty *tq_final_want(TqFile *f, TqNode *n) {
    if (open_by_use(f, n)) return NULL;
    const char *before = tq_open_question(f);
    f->why = NULL;
    const bool decides = place_decides(f, n);
    if (decides && !(f->why && !strncmp(f->why, "the place reaches", 17))) (void)TQ_NO(f, "a type argument may come from the place around the call");
    tq_close_question(f, before, !decides);
    return decides ? NULL : tq_expr_want(f, n);
}

/* Asked when the closures among the arguments have their types. */
static bool shows_self(TqFile *f, const TqNode *n) {
    const Written w = written_args(f, n->expr);
    for (uint32_t i = 0; n->may_hide_self && i < w.count; ++i) {
        const AstExpr *arg = tq_strip(w.exprs[i]);
        const TqNode *a = settles_itself(arg) ? NULL : tq_node(f, arg);
        if (a && gives_self(f, a)) return TQ_NO(f, "a type argument that a closure or a literal makes of Self");
    }
    return true;
}

bool tq_call_is_settled(TqFile *f, TqNode *n) {
    const bool may_be_open = n->expr->kind == EXPR_BINARY || n->open_args;
    const bool may_join = n->call && waits_for_place(f, n);
    if ((!may_be_open && !may_join && !n->may_hide_self) || !n->call) return true;
    const char *before = tq_open_question(f);
    bool settled = shows_self(f, n) && (!may_be_open || find_settled(f, n));
    if (settled && may_join && other_side_shows(f, n)) settled = TQ_NO(f, "a type argument may come from the other side of a choice");
    tq_close_question(f, before, settled);
    return settled;
}
