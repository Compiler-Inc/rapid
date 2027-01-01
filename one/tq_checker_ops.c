/*
 * tq_checker_ops.c: which operator or subscript a use means, where the checker knows only its name.
 *
 * Every operator of that name that can take exactly these operands is a candidate: those of the types of the operands,
 * of the protocols these conform to, and the global ones. The one that is more special than all others is meant, as the
 * language has it. No conversion is tried, and a tie has no answer.
 *
 * The same holds for a subscript, whose candidates are those of the type before the brackets. That type has to be the
 * Self of the candidate, or the type that it is declared in.
 */
#include "dcl_in.h"
#include "tq_checker.h"

typedef struct Candidate {
    const Dcl *decl;
    const GenSig *sig;
    const Ty *type;                 /* as declared */
    const Ty *self;                 /* of a subscript: the type that it is a member of, as declared */
    const Substs *subs;             /* NULL without a signature */
    bool requirement, extends_protocol;
} Candidate;

typedef struct Search {
    TqFile *f;
    StrView name;
    const Ty *const *operands;
    uint32_t count;
    AstExprKind fix;                /* BINARY, PREFIX, POSTFIX; IDENT for one operand of an operator as a value */
    const Ty *base;                 /* of a subscript; NULL for operators */
    const AstExpr *index;           /* the use of a subscript, for its labels */
    const GenSig *in;
    TqDcls decls;
    ONE_VEC(Candidate) fits;
} Search;

static const Ty *param_value(const TyParam *p) {
    return p->autoclosure && p->type->kind == TY_FUNC ? p->type->as.func.result : p->type;
}

/* ---- Where to look ---- */

/* Everything that a type or protocol conforms to, itself included if it is one. */
typedef struct Protocols {
    TqDcls all;
    const char *why;                /* not known */
} Protocols;

static bool add_protocol(TqFile *f, const Dcl *proto, Protocols *p) {
    const GenReq *reqs = NULL;
    uint32_t count = 0;
    for (uint32_t i = 0; i < p->all.count; ++i)
        if (p->all.items[i] == proto) return true;
    if (proto->flags & DCL_F_MARKER) return true;
    *ONE_PUSH(f->cx->arena, &p->all) = proto;
    if (!dcl_proto_reqs(f->cx, proto, &reqs, &count))
        return tq_unknown_dcl(f, proto, "what a protocol inherits is not known") != NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (reqs[i].kind == GEN_CONFORMS && reqs[i].subject->kind == TY_PARAM && !add_protocol(f, reqs[i].proto, p))
            return false;
    return true;
}

/* What the image says that a type states. Whether it holds for given arguments is asked later. */
static bool add_image_protocols(TqFile *f, const Dcl *type, Protocols *p) {
    DclVec stated = {0};
    if (!dcl_image_protocols(f->cx, type, &stated))
        return tq_unknown_dcl(f, type, "the conformances of a type are not known") != NULL;
    for (uint32_t i = 0; i < stated.count; ++i)
        if (!add_protocol(f, stated.items[i], p)) return false;
    return true;
}

static bool find_protocols(TqFile *f, const Dcl *type, Protocols *p) {
    const DclConf *const *confs = NULL;
    uint32_t count = 0;
    if (type->kind == DCL_PROTOCOL) return add_protocol(f, type, p);
    const bool image = dcl_from_image(type);                    /* a type of a header states them in its text */
    if (image && !add_image_protocols(f, type, p)) return false;
    if (!dcl_conformances(f->cx, type, &confs, &count))
        return image || tq_unknown_dcl(f, type, "the conformances of a type are not known") != NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (!add_protocol(f, confs[i]->proto, p)) return false;
    return true;
}

static const Protocols *protocols_of(TqFile *f, const Dcl *type) {
    Protocols *p = tq_map_get(&f->protocols, type);
    if (!p) {
        p = ONE_NEW(f->cx->arena, Protocols);
        p->why = find_protocols(f, type, p) ? NULL : f->why;
        tq_map_put(f->cx->arena, &f->protocols, type, p);
    }
    return p->why ? TQ_UNKNOWN(f, p->why) : p;
}

/* Whether it was not there yet. */
static bool add_once(Arena *arena, const Dcl *d, TqDcls *out) {
    for (uint32_t i = 0; i < out->count; ++i)
        if (out->items[i] == d) return false;
    *ONE_PUSH(arena, out) = d;
    return true;
}

static bool add_members(TqFile *f, const Dcl *owner, StrView name, TqDcls *out) {
    DclList all = {0};
    if (!dcl_lookup(f->cx, owner, name, &all)) return TQ_NO(f, "the members of a type are not known");
    for (uint32_t i = 0; i < all.count; ++i) add_once(f->cx->arena, all.items[i], out);
    return true;
}

/* An operator that this module declares is seen for operands of any type, in whatever type it stands. */
static bool add_own(TqFile *f, StrView name, TqDcls *out) {
    for (const TqOperator *op = tq_name_get(&f->mod->operators, name); op; op = op->next) {
        const Dcl *d = tq_source_decl(f, op->decl, name);
        if (!d) return false;
        add_once(f->cx->arena, d, out);
    }
    return true;
}

static bool add_protocol_members(TqFile *f, const Dcl *of, StrView name, TqDcls *out) {
    const Protocols *p = protocols_of(f, of);
    for (uint32_t i = 0; p && i < p->all.count; ++i)
        if (!add_members(f, p->all.items[i], name, out)) return false;
    return p != NULL;
}

/* ---- What is promised about a parameter or an associated type ---- */

/* The requirements of `sig` on `subject` itself. */
static void add_stated(TqFile *f, const GenSig *sig, const Ty *subject, TqDcls *out) {
    for (uint32_t i = 0; sig && i < sig->req_count; ++i)
        if (sig->reqs[i].kind == GEN_CONFORMS && sig->reqs[i].subject == subject) add_once(f->cx->scratch, sig->reqs[i].proto, out);
}

static bool add_promised(TqFile *f, const Ty *t, const GenSig *in, TqDcls *out);

/* What the protocols that `base` conforms to demand of `t`, which starts with `base`: `Self.Drops: Collection`. */
static bool add_demanded(TqFile *f, const Ty *base, const Ty *t, const GenSig *in, TqDcls *out) {
    TqDcls all = {0};
    if (!add_promised(f, base, in, &all)) return false;
    for (uint32_t i = 0; i < all.count; ++i) {
        const GenSig *sig = ty_req_sig(f->cx, all.items[i]);
        if (!sig) return tq_unknown_dcl(f, all.items[i], "what a protocol demands is not known") != NULL;
        const Ty *self = ty_param(f->cx, 0, 0, false);
        const Substs *subs = NULL;
        for (uint32_t k = 0; k < sig->req_count; ++k) {
            const GenReq *r = &sig->reqs[k];
            if (r->kind != GEN_CONFORMS) continue;
            if (r->subject == self) {
                add_once(f->cx->scratch, r->proto, &all);
                continue;
            }
            if (!subs && !(subs = ty_substs(f->cx, sig, &base, in))) return TQ_NO(f, "a conformance is not known");
            const Ty *subject = ty_subst(f->cx, r->subject, subs, in);
            if (!ty_known(subject)) return TQ_NO(f, "what a protocol demands is not known");
            if (subject == t) add_once(f->cx->scratch, r->proto, out);
        }
    }
    return true;
}

/* The protocols that `t` conforms to, since `in` or a protocol says so; those that these inherit may be left out. */
static bool add_promised(TqFile *f, const Ty *t, const GenSig *in, TqDcls *out) {
    if (t->kind == TY_OPAQUE) {
        const GenSig *sig = dcl_opaque_sig(f->cx, t->as.opaque.owner);
        if (!sig) return tq_unknown_dcl(f, t->as.opaque.owner, "what an opaque type promises is not known") != NULL;
        add_stated(f, sig, ty_param(f->cx, sig->depth_count - 1, t->as.opaque.index, false), out);
        return true;
    }
    add_stated(f, in, t, out);
    for (const Ty *base = t; base->kind == TY_ASSOC;) {
        base = base->as.assoc.base;
        if (!add_demanded(f, base, t, in, out)) return false;
    }
    return true;
}

/* Of what has no declaration of its own: members of the protocols and of the superclass that are promised. */
static bool add_promised_members(TqFile *f, const Ty *t, const GenSig *in, StrView name, TqDcls *out) {
    TqDcls all = {0};
    if (!add_promised(f, t, in, &all)) return false;
    for (uint32_t i = 0; i < all.count; ++i)
        if (!add_protocol_members(f, all.items[i], name, out)) return false;
    const Ty *super = ty_superclass(f->cx, t, in);
    if (super && !ty_known(super)) return TQ_NO(f, "the superclass is not known");
    return !super || tq_reachable(f, super, in, name, true, out);
}

bool tq_reachable(TqFile *f, const Ty *t, const GenSig *in, StrView name, bool protocols, TqDcls *out) {
    if (t->kind == TY_SELF) t = t->as.inner;
    if (t->kind == TY_PARAM || t->kind == TY_ASSOC || t->kind == TY_OPAQUE)
        return !protocols || add_promised_members(f, t, in, name, out);
    for (; t && t->kind == TY_NOMINAL; t = ty_superclass(f->cx, t, in))
        if (!add_members(f, t->as.nominal.decl, name, out) ||
            (protocols && !add_protocol_members(f, t->as.nominal.decl, name, out)))
            return false;
    return true;
}

/* ---- Which of them fit ---- */

static uint32_t flat_index(const GenSig *sig, const Ty *param) {
    uint32_t at = param->as.param.index;
    for (uint32_t d = 0; d < param->as.param.depth && d < sig->depth_count; ++d) at += sig->depth_counts[d];
    return at;
}

bool tq_match(const Ty *want, const Ty *have, const GenSig *sig, const Ty **types) {
    if (want->kind == TY_PARAM) {
        uint32_t at = sig ? flat_index(sig, want) : 0;
        if (!sig || at >= sig->param_count || (types[at] && types[at] != have)) return false;
        types[at] = have;
        return true;
    }
    if (want->kind == TY_NOMINAL) {
        if (have->kind != TY_NOMINAL || have->as.nominal.decl != want->as.nominal.decl) return false;
        for (uint32_t i = 0; i < want->as.nominal.arg_count; ++i)
            if (!tq_match(want->as.nominal.args[i], have->as.nominal.args[i], sig, types)) return false;
        return true;
    }
    if (want->kind == TY_METATYPE && have->kind == TY_METATYPE)
        return tq_match(want->as.inner, have->as.inner, sig, types);
    if (want->kind == TY_TUPLE && have->kind == TY_TUPLE) {
        if (want->as.tuple.count != have->as.tuple.count) return false;
        for (uint32_t i = 0; i < want->as.tuple.count; ++i) {
            const TyElem *ew = &want->as.tuple.elems[i], *eh = &have->as.tuple.elems[i];
            if (ew->label.len && eh->label.len && !sv_eq(ew->label, eh->label)) return false;
            if (!tq_match(ew->type, eh->type, sig, types)) return false;
        }
        return true;
    }
    if (want->kind == TY_FUNC && have->kind == TY_FUNC && ty_is_dependent(want)) {      /* its parts may still convert */
        const TyFunc *a = &want->as.func, *b = &have->as.func;
        for (uint32_t i = 0; a->param_count == b->param_count && i < a->param_count; ++i)
            (void)tq_match(a->params[i].type, b->params[i].type, sig, types);
        (void)tq_match(a->result, b->result, sig, types);
        if (a->thrown && b->thrown) (void)tq_match(a->thrown, b->thrown, sig, types);
    }
    return ty_is_dependent(want) || want == have;
}

/* Swift allows implicit tuple-label conversion on Sequence Element requirements
 * (e.g. Dictionary or LazyFilterSequence yielding (key: K, value: V) for S.Element == (K, V)). */
static bool is_sequence_element_req(OneCx *cx, const GenReq *r, const Substs *subs, const GenSig *in) {
    const Ty *assoc = r->subject->kind == TY_ASSOC && r->type->kind != TY_ASSOC ? r->subject
                    : r->type->kind == TY_ASSOC && r->subject->kind != TY_ASSOC ? r->type
                                                                                : NULL;
    if (!assoc || !sv_eq_cstr(assoc->as.assoc.assoc->name, "Element")) return false;
    const Ty *base = ty_subst(cx, assoc->as.assoc.base, subs, in);
    const Dcl *seq = dcl_known(cx, DCL_K_SEQUENCE);
    return base && seq && ty_conforms(cx, base, seq, in, NULL) == TY_YES;
}

static bool same_for_req(OneCx *cx, const Ty *a, const Ty *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    const Ty *wa = ty_wrapped(cx, a), *wb = ty_wrapped(cx, b);
    if (wa && wb) return same_for_req(cx, wa, wb);
    if (a->kind != TY_TUPLE || b->kind != TY_TUPLE || a->as.tuple.count != b->as.tuple.count) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; ++i) {
        const TyElem *ea = &a->as.tuple.elems[i], *eb = &b->as.tuple.elems[i];
        if (ea->label.len && eb->label.len && !sv_eq(ea->label, eb->label)) return false;
        if (!same_for_req(cx, ea->type, eb->type)) return false;
    }
    return true;
}

bool tq_holds(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in, bool strict) {
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind == GEN_CONFORMS || r->kind == GEN_INVERSE) continue;
        if (r->kind != GEN_SAME_TYPE) {
            if (strict) return false;
        } else {
            const Ty *a = ty_subst(cx, r->subject, subs, in), *b = ty_subst(cx, r->type, subs, in);
            if (a != b && (strict || !is_sequence_element_req(cx, r, subs, in) || !same_for_req(cx, a, b))) return false;
        }
    }
    return true;
}

static bool tuple_fits(const Ty *want, const Ty *have) {
    if (want == have) return true;
    if (!want || !have || want->kind != TY_TUPLE || have->kind != TY_TUPLE ||
        want->as.tuple.count != have->as.tuple.count)
        return false;
    for (uint32_t i = 0; i < want->as.tuple.count; ++i) {
        const TyElem *ew = &want->as.tuple.elems[i], *eh = &have->as.tuple.elems[i];
        if (ew->label.len && eh->label.len && !sv_eq(ew->label, eh->label)) return false;
        if (!tuple_fits(ew->type, eh->type)) return false;
    }
    return true;
}

/* Whether `c` can be called with values of the types `have`, on a value of `base` if it is a subscript.
 * NULL: a closure, which is given a function type only. */
static bool takes_types(OneCx *cx, const Candidate *c, const Ty *base, const Ty *const *have, uint32_t count,
                        const GenSig *in, const Substs **out) {
    const TyFunc *func = &c->type->as.func;
    uint32_t params = c->sig ? c->sig->param_count : 0;
    const Ty **types = ONE_NEW_N(cx->scratch, const Ty *, params + 1);
    if (c->self && !tq_match(c->self, base, c->sig, types)) return false;
    const Dcl *ah = dcl_known(cx, DCL_K_ANY_HASHABLE);
    for (uint32_t i = 0; i < count; ++i) {
        const Ty *pt = param_value(&func->params[i]);
        if (have[i] && !tq_match(pt, have[i], c->sig, types)) {
            const Ty *bound = c->sig && pt->kind == TY_PARAM ? types[flat_index(c->sig, pt)] : pt;
            const Dcl *hashable = ah && bound && ty_decl(bound) == ah ? dcl_known(cx, DCL_K_HASHABLE) : NULL;
            if (!hashable || ty_conforms(cx, have[i], hashable, in, NULL) != TY_YES) return false;
        }
    }
    for (uint32_t i = 0; i < params; ++i)
        if (!types[i]) return false;
    *out = c->sig ? ty_substs(cx, c->sig, types, in) : NULL;
    if (c->sig && (!*out || !tq_holds(cx, c->sig, *out, in, true))) return false;
    if (c->self && ty_subst(cx, c->self, *out, in) != base) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const Ty *want = ty_subst(cx, param_value(&func->params[i]), *out, in);
        if (have[i] ? !tuple_fits(want, have[i]) &&
                      !(ah && ty_decl(want) == ah && ty_conforms(cx, have[i], dcl_known(cx, DCL_K_HASHABLE), in, NULL) == TY_YES)
                    : want->kind != TY_FUNC) return false;
    }
    return true;
}

/* The checker left the receiver of this call unknown. Only accept a unique visible method
 * with exact argument types, in order, and defaults for the omitted trailing parameters. */
bool tq_method_on_result(TqFile *f, const TqNode *n, const AstExpr *call, const Ty *base, TqRef *out) {
    if (call->as.call.trailer_count || tq_is_labelled_name(call)) return false;
    const Dcl *scope = tq_place_owner(f, n->place);
    if (!scope) return false;
    OneCx *cx = f->cx;
    const GenSig *in = tq_place_sig(f, n->place);
    const uint32_t count = call->as.call.arg_count;
    const Ty **have = ONE_NEW_N(cx->scratch, const Ty *, count + 1);
    for (uint32_t i = 0; i < count; ++i) {
        TqNode *arg = tq_node(f, call->as.call.args[i].value);
        if (!arg || !(have[i] = tq_expr_type(f, arg))) return false;
    }
    TqDcls all = {0};
    if (!tq_reachable(f, base, in, n->expr->as.member.member.name, true, &all)) return false;
    TqRef match = {0};
    bool ambiguous = false, own = false;
    for (uint32_t i = 0; i < all.count; ++i) {
        const Dcl *d = all.items[i];
        if (d->kind != DCL_FUNC || (d->flags & (DCL_F_STATIC | DCL_F_UNAVAILABLE))) continue;
        if (!dcl_sees(d, scope) || !dcl_imports_home_of(cx, cx->file, d)) continue;
        const DclParam *params = NULL;
        uint32_t total;
        if (!dcl_params(cx, d, &params, &total)) return false;
        if (total < count) continue;
        uint32_t j = 0;
        while (j < count && sv_eq(params[j].label, call->as.call.args[j].label)) ++j;
        if (j != count) continue;
        while (j < total && params[j].def != DCL_DEF_NONE) ++j;
        if (j != total) continue;
        if (d->flags & (DCL_F_MUTATING | DCL_F_ASYNC | DCL_F_THROWS)) return false;
        for (j = 0; j < total; ++j)
            if (params[j].variadic || params[j].autoclosure || params[j].own == TY_OWN_INOUT) return false;
        Candidate c = {.type = dcl_type(cx, d), .self = dcl_self_type(cx, d->parent)};
        if (!ty_is(c.type, TY_FUNC) || c.type->as.func.param_count != total || !ty_known(c.self) ||
            !dcl_sig(cx, d, &c.sig)) return false;
        if (!takes_types(cx, &c, base, have, count, in, &c.subs)) continue;
        /* As in library lookup, the type's own methods come before a protocol's. */
        bool concrete = dcl_nominal(cx, d) == ty_decl(base);
        if (own && !concrete) continue;
        ambiguous = match.decl && own == concrete;
        own = concrete;
        match = (TqRef){.decl = d, .subs = c.subs};
    }
    const Dcl *chosen = match.decl;
    if (ambiguous || !chosen || !tq_set_base(f, n, &match, TQ_BASE_EXPR, base) || match.decl != chosen) return false;
    *out = match;
    return true;
}

static bool same_fix(const Dcl *d, AstExprKind fix) {
    if (!d->ast) return false;
    AstExprKind own = d->ast->mods & MOD_PREFIX ? EXPR_PREFIX : d->ast->mods & MOD_POSTFIX ? EXPR_POSTFIX : EXPR_BINARY;
    return own == fix || (fix == EXPR_IDENT && own != EXPR_BINARY);
}

bool tq_labels_fit(TqFile *f, const Dcl *subscript, const AstExpr *e) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, subscript, &params, &count) || count != e->as.call.arg_count) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!sv_eq(params[i].label, e->as.call.args[i].label)) return false;
    return true;
}

/* Whether a declaration of that name is of the kind that is looked for. */
static bool is_meant(Search *s, const Dcl *d) {
    if (d->flags & DCL_F_UNAVAILABLE) return false;
    if (!s->base) return d->kind == DCL_FUNC && same_fix(d, s->fix);
    return d->kind == DCL_SUBSCRIPT && !(d->flags & DCL_F_STATIC) && tq_labels_fit(s->f, d, s->index);
}

static bool judge(Search *s, const Dcl *d) {
    OneCx *cx = s->f->cx;
    Candidate c = {.decl = d, .requirement = d->parent && d->parent->kind == DCL_PROTOCOL};
    if (d->parent && d->parent->kind == DCL_EXTENSION) {
        const Dcl *nominal = dcl_nominal(cx, d);
        c.extends_protocol = nominal && nominal->kind == DCL_PROTOCOL;
    }
    if (!is_meant(s, d)) return true;
    if (!dcl_sig(cx, d, &c.sig)) return tq_unknown_dcl(s->f, d, "the signature of an operator is not known") != NULL;
    c.type = dcl_type(cx, d);
    if (!ty_known(c.type)) return tq_unknown_dcl(s->f, d, "the type of an operator is not known") != NULL;
    if (c.type->kind != TY_FUNC || c.type->as.func.param_count != s->count) return true;
    if (s->base) {
        c.self = d->parent ? dcl_self_type(cx, d->parent) : NULL;
        if (!ty_known(c.self)) return tq_unknown_dcl(s->f, d, "the type that a subscript belongs to is not known") != NULL;
    }
    if (takes_types(cx, &c, s->base, s->operands, s->count, s->in, &c.subs)) *ONE_PUSH(cx->scratch, &s->fits) = c;
    return true;
}

/* ---- Which one is meant ---- */

/* The parameters of `a` have all that those of `b` need. */
static bool implies(TqFile *f, const GenSig *a, const GenSig *b) {
    if (!b) return true;
    if (!a || a->param_count != b->param_count) return false;
    const Substs *own = ty_substs_identity(f->cx, a);
    const Substs *subs = own ? ty_substs(f->cx, b, own->types, a) : NULL;
    return subs && tq_holds(f->cx, b, subs, a, true);
}

bool tq_more_special(TqFile *f, const Dcl *a, const Dcl *b) {
    const GenSig *sa = NULL, *sb = NULL;
    if (!dcl_sig(f->cx, a, &sa) || !dcl_sig(f->cx, b, &sb)) return false;
    return implies(f, sa, sb) && !implies(f, sb, sa);
}

/* `b` could be called wherever `a` can. */
static bool within(Search *s, const Candidate *a, const Candidate *b) {
    const Ty **have = ONE_NEW_N(s->f->cx->scratch, const Ty *, s->count + 1);
    const Substs *subs = NULL;
    for (uint32_t i = 0; i < s->count; ++i) have[i] = param_value(&a->type->as.func.params[i]);
    return takes_types(s->f->cx, b, a->self, have, s->count, a->sig, &subs);
}

/* Measured: a requirement goes before the operators in extensions of protocols, even before those of a protocol that
 * inherits from its own: `<` on Double, `<<` on Int. */
static bool beats(Search *s, const Candidate *a, const Candidate *b) {
    if (a->requirement && b->extends_protocol) return true;
    if (b->requirement && a->extends_protocol) return false;
    return within(s, a, b) && !within(s, b, a);
}

static const char *operand_text(OneCx *cx, const Ty *t) { return t ? ty_str(cx, t) : "a closure"; }

/* The one that goes before all others. */
static const Candidate *best_of(Search *s) {
    const Candidate *best = s->fits.count ? &s->fits.items[0] : NULL;
    for (uint32_t i = 1; i < s->fits.count; ++i)
        if (beats(s, &s->fits.items[i], best)) best = &s->fits.items[i];
    for (uint32_t i = 0; i < s->fits.count; ++i)
        if (&s->fits.items[i] != best && !beats(s, best, &s->fits.items[i])) return NULL;
    return best;
}

bool tq_find_subscript(TqFile *f, const TqNode *n, const Ty *base, const Ty *const *types, uint32_t count, TqRef *out) {
    const StrView name = sv_from_cstr("subscript");
    Search s = {.f = f, .name = name, .operands = types, .count = count, .in = tq_place_sig(f, n->place), .base = base,
                .index = n->expr};
    if (!tq_reachable(f, base, s.in, name, true, &s.decls)) return false;
    for (uint32_t i = 0; i < s.decls.count; ++i)
        if (!judge(&s, s.decls.items[i])) return false;
    const Candidate *best = best_of(&s);
    if (!best) return TQ_NO(f, s.fits.count ? "several subscripts fit equally well" : "no subscript takes these types");
    out->decl = best->decl;
    out->subs = best->subs;
    return true;
}

bool tq_find_operator(TqFile *f, const TqNode *n, const Ty *const *operands, uint32_t count, bool own, TqRef *out) {
    OneCx *cx = f->cx;
    bool value = n->expr->kind == EXPR_IDENT;
    AstExprKind fix = value && count > 1 ? EXPR_BINARY : n->expr->kind;
    Search s = {.f = f, .name = value ? n->expr->as.ident.name : n->expr->as.op_expr.op, .operands = operands,
                .count = count, .fix = fix == EXPR_ASSIGN ? EXPR_BINARY : fix, .in = tq_place_sig(f, n->place)};
    const Dcl *swift_mod = NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (operands[i] && !(i && operands[i] == operands[0])) {
            if (!tq_reachable(f, operands[i], s.in, s.name, true, &s.decls)) return false;
            if (operands[i]->kind == TY_NOMINAL &&
                !add_members(f, dcl_module_of(operands[i]->as.nominal.decl), s.name, &s.decls))
                return false;
            if (operands[i]->kind == TY_TUPLE) {
                if (!swift_mod) swift_mod = dcl_module(cx, sv_from_cstr("Swift"));
                if (swift_mod && !add_members(f, swift_mod, s.name, &s.decls)) return false;
            }
        }
    if (!add_own(f, s.name, &s.decls)) return false;
    for (uint32_t i = 0; i < s.decls.count; ++i) {
        const Dcl *nominal = own ? NULL : dcl_nominal(cx, s.decls.items[i]);
        if (nominal && nominal->kind != DCL_PROTOCOL) continue;
        if (!judge(&s, s.decls.items[i])) return false;
    }
    if (!s.fits.count)
        return TQ_NO(f, one_printf(cx->arena, "no operator takes %s and %s", operand_text(cx, operands[0]),
                                   count > 1 ? operand_text(cx, operands[1]) : "nothing"));
    const Candidate *best = best_of(&s);
    if (!best) return TQ_NO(f, "several operators fit equally well");
    const Dcl *owner = best->decl->parent && best->decl->parent->kind != DCL_MODULE ? best->decl->parent : NULL;
    out->decl = best->decl;
    out->subs = best->subs;
    if (!owner) return true;
    const Ty *self = dcl_self_type(cx, owner);
    self = ty_known(self) ? ty_subst(cx, self, best->subs, s.in) : NULL;
    if (!ty_known(self)) return TQ_NO(f, "the type that an operator belongs to");
    out->base = TQ_BASE_TYPE;
    out->base_type = ty_metatype(cx, self);
    return true;
}
