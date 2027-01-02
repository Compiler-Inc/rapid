/*
 * rec_conf.c: conformance records and witness tables of this file, and the functions that ask the runtime for a table
 * once. dcl.h says who conforms and through what, conf_record.c writes; here one is turned into the other.
 *
 * A conformance is described together with all conformances that its table refers to, since the form of a table depends
 * on theirs. Two of them may refer to each other, so each is noted before it is filled in.
 */
#include "em_internal.h"
#include "em_meta.h"
#include "rec_conf.h"

#include "sym_priv.h"

#include <string.h>

typedef struct Known { const DclConf *conf; ConfConformance *is; } Known;

typedef struct Describe {
    EmModule *em;
    OneCx *cx;
    SrcLoc loc;
    ONE_VEC(Known) known;            /* also the list of those still to be filled in, from `next` on */
    uint32_t next;
    const Conf *self;                /* that of the first */
    const Conf *const *needs;        /* and what meets each of its requirements, NULL if that has no table */
} Describe;

#define refuse(d, why, ...) rec_conf_refuse((d)->em, ONE_WHY_##why, (d)->loc, __VA_ARGS__)

static const char *conf_text(OneCx *cx, const DclConf *c) {
    return one_printf(cx->arena, "%s: %s", dcl_full_name(cx, c->type), dcl_full_name(cx, c->proto));
}

static const ConfConformance *described(Describe *d, const DclConf *conf) {
    for (uint32_t i = 0; i < d->known.count; i++)
        if (d->known.items[i].conf == conf) return d->known.items[i].is;
    ConfConformance *is = ONE_NEW(d->cx->arena, ConfConformance);
    *ONE_PUSH(d->cx->arena, &d->known) = (Known){conf, is};
    return is;
}

/* ---- Conditions ---- */

/* Packs and values are the same for the type and for its conformance. `extension Optional: P where Wrapped: P` wants
 * copyable parameters although the type does not; the record does not say so (measured). */
static bool same_params(const GenSig *conf, const GenSig *type) {
    if (conf->param_count != type->param_count || conf->depth_count != type->depth_count) return false;
    for (uint32_t i = 0; i < conf->param_count; i++) {
        const GenParam *p = &conf->params[i], *q = &type->params[i];
        if (p->is_pack != q->is_pack || p->is_value != q->is_value || (p->not_copyable && !q->not_copyable) ||
            (p->not_escapable && !q->not_escapable)) return false;
    }
    return true;
}

/* Does the conformance want a parameter to be copyable or to escape that the type leaves free? The record is silent on it. */
static bool wants_plainer_params(const GenSig *conf, const GenSig *type) {
    for (uint32_t i = 0; i < conf->param_count; i++) {
        const GenParam *p = &conf->params[i], *q = &type->params[i];
        if ((q->not_copyable && !p->not_copyable) || (q->not_escapable && !p->not_escapable)) return true;
    }
    return false;
}

/* What the conformance demands and the type does not. */
static bool describe_conditions(Describe *d, const DclConf *conf, ConfConformance *out) {
    OneCx *cx = d->cx;
    const GenSig *type_sig;
    if (!dcl_sig(cx, conf->type, &type_sig))
        return refuse(d, UNKNOWN, "the parameters of '%s' are not known", dcl_full_name(cx, conf->type));
    if (!conf->sig) return !type_sig || refuse(d, BUG, "%s: conforms without its parameters", conf_text(cx, conf));
    if (!type_sig || !same_params(conf->sig, type_sig))
        return refuse(d, TODO, "%s: conditions on what the parameters are", conf_text(cx, conf));
    out->sig = sym_rt_sig(cx, conf->sig, NULL, 0);
    if (!out->sig) return refuse(d, UNKNOWN, "%s: %s", conf_text(cx, conf), sym_rt_why(cx));
    if (out->sig->nreqs != conf->sig->req_count) return refuse(d, BUG, "a signature has two lengths");
    RtRequirement *reqs = ONE_NEW_N(cx->arena, RtRequirement, conf->sig->req_count + 1u);
    SymM *m = sym_begin(cx);
    for (uint32_t i = 0; i < conf->sig->req_count; i++)
        if (!sym_req_holds(m, &conf->sig->reqs[i], type_sig)) reqs[out->nconditions++] = out->sig->reqs[i];
    const bool sure = !m->bad;
    sym_end(m);
    out->conditions = reqs;
    if (!sure) return refuse(d, UNKNOWN, "%s: the conditions are not known", conf_text(cx, conf));
    return (conf->conditional ? out->nconditions || wants_plainer_params(conf->sig, type_sig) : !out->nconditions) ||
           refuse(d, BUG, "%s: whether it has conditions has two answers", conf_text(cx, conf));
}

/* ---- Opaque types ---- */

const Ty *rec_look_behind(OneCx *cx, const Ty *t, const GenSig *in) {
    if (!t || !(t->flags & TY_HAS_OPAQUE)) return t;
    switch (t->kind) {
    case TY_OPAQUE: {
        const Ty *u = dcl_opaque_underlying(cx, t->as.opaque.owner, t->as.opaque.index);
        if (u) return ty_known(u) ? rec_look_behind(cx, ty_subst(cx, u, t->as.opaque.subs, in), in) : u;
        const Substs *subs = t->as.opaque.subs;
        if (!subs || !subs->sig) return t;
        const Ty **types = ONE_NEW_N(cx->arena, const Ty *, subs->sig->param_count);
        bool same = true;
        for (uint32_t i = 0; i < subs->sig->param_count; i++) {
            types[i] = rec_look_behind(cx, subs->types[i], in);
            if (!ty_known(types[i])) return ty_unknown(cx);
            same &= types[i] == subs->types[i];
        }
        if (!same) subs = ty_substs(cx, subs->sig, types, in);
        return same ? t : subs ? ty_opaque(cx, t->as.opaque.owner, t->as.opaque.index, subs) : ty_unknown(cx);
    }
    case TY_METATYPE: return ty_metatype_exact(cx, rec_look_behind(cx, t->as.inner, in));
    case TY_ASSOC: return ty_assoc(cx, rec_look_behind(cx, t->as.assoc.base, in), t->as.assoc.assoc, in);
    case TY_NOMINAL: {
        const Ty **args = ONE_NEW_N(cx->arena, const Ty *, t->as.nominal.arg_count);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++)
            args[i] = rec_look_behind(cx, t->as.nominal.args[i], in);
        return ty_nominal(cx, t->as.nominal.decl, args, t->as.nominal.arg_count);
    }
    case TY_TUPLE: {
        TyElem *elems = ONE_NEW_N(cx->arena, TyElem, t->as.tuple.count);
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            elems[i] = (TyElem){t->as.tuple.elems[i].label, rec_look_behind(cx, t->as.tuple.elems[i].type, in)};
        return ty_tuple(cx, elems, t->as.tuple.count);
    }
    case TY_FUNC: {
        TyFunc f = t->as.func;
        TyParam *params = ONE_NEW_N(cx->arena, TyParam, f.param_count + 1u);
        for (uint32_t i = 0; i < f.param_count; i++) {
            params[i] = f.params[i];
            params[i].type = rec_look_behind(cx, params[i].type, in);
        }
        f.params = params;
        f.result = rec_look_behind(cx, f.result, in);
        f.thrown = rec_look_behind(cx, f.thrown, in);
        return ty_func(cx, &f);
    }
    case TY_PACK: {
        const Ty **elems = ONE_NEW_N(cx->arena, const Ty *, t->as.pack.count + 1u);
        for (uint32_t i = 0; i < t->as.pack.count; i++) elems[i] = rec_look_behind(cx, t->as.pack.elems[i], in);
        return ty_pack(cx, elems, t->as.pack.count);
    }
    case TY_PACK_EXPANSION: return ty_pack_expansion(cx, rec_look_behind(cx, t->as.inner, in));
    default: return ty_unknown(cx);  /* an existential around it: not seen yet */
    }
}

/* ---- Conformances that the table refers to ---- */

/* The runtime lays out the tables for a protocol that may grow, except where the protocol's own module has done so. */
static bool made_at_run_time(OneCx *cx, const DclConf *conf) {
    if (!(conf->proto->flags & DCL_F_RESILIENT)) return false;
    const Dcl *module = dcl_module_of(conf->where);
    return module != dcl_module_of(conf->proto) || (module != dcl_this_module(cx) && conf->sig);
}

const char *rec_table_of_itself(OneCx *cx, const Conf *c) {
    const char *record = sym_protocol(cx, c->proto);
    const size_t n = record ? strlen(record) : 0;
    if (n < 3 || dcl_module_of(c->proto) == dcl_this_module(cx)) return NULL;
    return one_printf(cx->arena, "%.*sWS", (int)n - 2, record);
}

static bool describe_ref(Describe *d, const DclConf *conf, const Conf *c, ConfRef *out) {
    OneCx *cx = d->cx;
    while (c->kind == CONF_INHERITED) c = c->base;
    if (c->kind == CONF_ABSTRACT) {
        out->table = CONF_TABLE_DEPENDENT;
        return true;
    }
    const char *itself = c->kind == CONF_SELF ? rec_table_of_itself(cx, c) : NULL;
    if (itself) {
        out->table = CONF_TABLE_CONSTANT;
        out->symbol = one_printf(cx->arena, "_%s", itself);
        return true;
    }
    if (c->kind != CONF_CONCRETE)
        return refuse(d, TODO, "%s: needs a conformance that no declaration states", conf_text(cx, conf));
    if (c->stated->unavailable) return refuse(d, UNKNOWN, "%s: needs an unavailable conformance", conf_text(cx, conf));
    if (dcl_module_of(c->stated->where) == dcl_this_module(cx)) {
        out->own = described(d, c->stated);
        return true;
    }
    SymLink link;
    if (!sym_link_data(cx, c->stated->type, c->stated, &link))
        return refuse(d, TODO, "%s: needs a conformance that is newer than the oldest system", conf_text(cx, conf));
    if (link.weak_import && sym_conformance_since(cx, conf) < sym_conformance_since(cx, c->stated))
        return refuse(d, TODO, "%s: needs a conformance that is newer than the oldest system", conf_text(cx, conf));
    const TyAnswer whole = sym_table_is_whole(cx, c->stated);
    const char *symbol = whole == TY_YES ? sym_witness_table(cx, c->stated) : NULL;
    if (symbol) {
        out->table = CONF_TABLE_CONSTANT;
        out->symbol = one_printf(cx->arena, "_%s", symbol);
        out->weak_import = link.weak_import;
    } else if (whole == TY_NO) {
        out->table = CONF_TABLE_DEPENDENT;
    }                                /* else not known: conf_record.c decides whether that matters */
    return true;
}

static bool describe_refs(Describe *d, const DclConf *conf, const Conf *self, const RecProtocol *p, ConfConformance *out) {
    OneCx *cx = d->cx;
    ConfRef *refs = ONE_NEW_N(cx->arena, ConfRef, p->sig->req_count + 1u);
    const RtType **types = ONE_NEW_N(cx->arena, const RtType *, p->is.nassocs + 1u);
    const Conf **needs = ONE_NEW_N(cx->arena, const Conf *, p->sig->req_count + 1u);
    for (uint32_t i = 0; i < p->is.nassocs; i++) {
        const Ty *t = rec_look_behind(cx, ty_witness_type(cx, self, p->assocs[i]->decl, conf->sig), conf->sig);
        types[i] = t && ty_known(t) ? sym_rt_type(cx, t, conf->sig, NULL, 0) : NULL;
        if (!types[i])
            return refuse(d, UNKNOWN, "%s: the type for '%s' is not known%s%s", conf_text(cx, conf), p->is.assocs[i].name,
                          t && ty_known(t) ? ": " : "", t && ty_known(t) ? sym_rt_why(cx) : "");
    }
    for (uint32_t i = 0; i < p->sig->req_count; i++) {
        const GenReq *r = &p->sig->reqs[i];
        if (r->kind != GEN_CONFORMS || !rec_has_table(cx, r->proto)) continue;
        const Conf *c = ty_witness_conf(cx, self, r->subject, r->proto, conf->sig);
        /* a condition that only the signature around it can meet */
        if (!c && ty_is(r->subject, TY_PARAM) && ty_conforms(cx, self->type, r->proto, conf->sig, &c) != TY_YES) c = NULL;
        if (!c) return refuse(d, UNKNOWN, "%s: how it meets a requirement is not known", conf_text(cx, conf));
        if (!describe_ref(d, conf, c, &refs[i])) return false;
        /* a table that names an opaque type has the form of one that depends on something; the code goes behind it */
        const Ty *t = rec_look_behind(cx, c->type, conf->sig);
        if (t != c->type && (!ty_known(t) || ty_conforms(cx, t, r->proto, conf->sig, &c) != TY_YES))
            return refuse(d, UNKNOWN, "%s: how the type behind an opaque one conforms is not known", conf_text(cx, conf));
        needs[i] = c;
    }
    if (!d->next) {
        d->self = self;
        d->needs = needs;
    }
    out->refs = refs;
    out->assoc_types = types;
    return true;
}

/* ---- One conformance, without its witnesses ---- */

static bool describe_isolation(Describe *d, const DclConf *conf, ConfConformance *out) {
    OneCx *cx = d->cx;
    if (conf->iso.kind == DCL_ISO_NONE) return true;
    if (conf->iso.kind != DCL_ISO_GLOBAL_ACTOR)
        return refuse(d, UNKNOWN, "%s: its isolation is not known", conf_text(cx, conf));
    out->global_actor = sym_rt_type(cx, conf->iso.actor, conf->sig, NULL, 0);
    return out->global_actor || refuse(d, UNKNOWN, "%s: %s", conf_text(cx, conf), sym_rt_why(cx));
}

static const RecProtocol *describe(Describe *d, const DclConf *conf, ConfConformance *out) {
    OneCx *cx = d->cx;
    const RecProtocol *p = rec_protocol(d->em, conf->proto, d->loc);
    if (!p) return NULL;
    const Ty *type = dcl_self_type(cx, conf->type);
    const Conf *self = NULL;
    if (!ty_is(type, TY_NOMINAL) || ty_conforms(cx, type, conf->proto, conf->sig, &self) != TY_YES || !self ||
        self->kind != CONF_CONCRETE || self->stated != conf) {
        refuse(d, UNKNOWN, "%s: is not what the type conforms through", conf_text(cx, conf));
        return NULL;
    }
    const Dcl *context = conf->where->kind == DCL_EXTENSION ? conf->where : dcl_module_of(conf->where);
    out->proto = &p->is;
    out->preconcurrency = conf->preconcurrency;
    out->unchecked = conf->unchecked;
    out->imported = conf->where == conf->type && dcl_foreign(cx, conf->type);
    if (!describe_conditions(d, conf, out) || !describe_isolation(d, conf, out)) return NULL;
    if (!(out->type = sym_rt_type(cx, type, conf->sig, NULL, 0)) || !(out->context = sym_rt_decl(cx, context))) {
        refuse(d, UNKNOWN, "%s: %s", conf_text(cx, conf), sym_rt_why(cx));
        return NULL;
    }
    return describe_refs(d, conf, self, p, out) ? p : NULL;
}

/* `conf` and all that it needs. *proto: the protocol of `conf`. */
static ConfConformance *describe_all(Describe *d, const DclConf *conf, const RecProtocol **proto) {
    (void)described(d, conf);
    for (; d->next < d->known.count; d->next++) {
        const Known k = d->known.items[d->next];
        const RecProtocol *p = describe(d, k.conf, k.is);
        if (!p) return NULL;
        if (!d->next) *proto = p;
    }
    return d->known.items[0].is;
}

/* ---- Code that finds tables ---- */

void rec_code_begin(EmFn *e, const char *symbol, uint32_t words) {
    MeBuilder *me = e->em->me;
    const int text = e->em->cg->secs.text;
    me_align(me, text, 2);
    me_def_here(me, symbol, text, false, false, false);
    em_word(e, 0xA9BF7BFDu);         /* stp x29, x30, [sp, #-16]! */
    em_word(e, 0x910003FDu);         /* mov x29, sp */
    em_adjust_sp(e, (8 * words + 15) & ~15u, true);
}

bool rec_code_end(EmFn *e) {
    em_word(e, 0x910003BFu);         /* mov sp, x29 */
    em_word(e, 0xA8C17BFDu);         /* ldp x29, x30, [sp], #16 */
    em_word(e, 0xD65F03C0u);         /* ret */
    return em_patch_branches(e) && em_ok(e);
}

/* The words of the frame. */
enum { SELF_METADATA = 1, SELF_TABLE, FRAME_WORDS = SELF_TABLE };

typedef struct Finder {
    EmFn e;
    IrFunc f;
    EmFnState state;
    EmPlan plan;
} Finder;

/* A function that gets the metadata of Self and its table finds everything else there as a witness does. */
static bool begin_finder(EmModule *em, SrcLoc loc, const Dcl *proto, const Ty *type, const GenSig *generics,
                         Finder *k, const char *symbol, int metadata, int table) {
    OneCx *cx = em->cx;
    const IrSlotTy self = {.ty = type, .conv = IR_INDIRECT_IN_GUARANTEED};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_WITNESS, .witness_proto = proto, .generics = generics,
                                           .params = &self, .param_count = 1});
    const AbiCall *abi = sig ? abi_call(cx, sig) : NULL;
    if (!abi) return rec_conf_refuse(em, ONE_WHY_UNKNOWN, loc, "%s: how its arguments are found is not known", symbol);
    k->f = (IrFunc){.symbol = symbol + 1, .loc = loc, .generics = generics};
    k->state = (EmFnState){.mark = one_mark(cx)};
    k->plan = (EmPlan){.base = 29, .arguments = ONE_NEW_N(cx->arena, uint32_t, abi->arg_count + 1u)};
    k->e = (EmFn){.em = em, .cx = cx, .f = &k->f, .state = &k->state, .plan = &k->plan, .abi = abi};
    for (uint32_t i = 0; i < abi->arg_count; i++) {
        if (abi->args[i].kind == ABI_ARG_SELF_METADATA) k->plan.arguments[i] = 8 * SELF_METADATA;
        if (abi->args[i].kind == ABI_ARG_SELF_WITNESS) k->plan.arguments[i] = 8 * SELF_TABLE;
    }
    rec_code_begin(&k->e, symbol, FRAME_WORDS);
    em_store(&k->e, metadata, em_slot(&k->e, 8 * SELF_METADATA), 8);
    em_store(&k->e, table, em_slot(&k->e, 8 * SELF_TABLE), 8);
    return em_ok(&k->e);
}

static bool open_finder(Describe *d, Finder *k, const char *symbol, int metadata, int table) {
    const DclConf *conf = d->known.items[0].conf;
    return begin_finder(d->em, d->loc, conf->proto, d->self->type, conf->sig, k, symbol, metadata, table);
}

bool rec_default_table(EmModule *em, SrcLoc loc, const char *symbol, const Dcl *proto, const GenSig *sig, const Conf *table) {
    Finder k;
    if (!begin_finder(em, loc, proto, ty_param(em->cx, 0, 0, false), sig, &k, symbol, 1, 2) ||
        !em_witness_table(&k.e, 0, table)) return false;
    return rec_code_end(&k.e);
}

/* x0 = the table for a requirement. The one of Self is at hand; the runtime may be making it. */
static bool find_table(Describe *d, Finder *k, size_t requirement) {
    const Conf *c = d->needs[requirement];
    if (!c) return refuse(d, BUG, "%s: a table for a requirement without one", conf_text(d->cx, d->known.items[0].conf));
    if (c != d->self) return em_witness_table(&k->e, 0, c);
    em_load(&k->e, 0, em_slot(&k->e, 8 * SELF_TABLE), 8);
    return em_ok(&k->e);
}

static bool write_accessor(void *with, const char *symbol, size_t requirement) {
    Finder k;
    if (!open_finder(with, &k, symbol, 1, 2) || !find_table(with, &k, requirement)) return false;
    return rec_code_end(&k.e);
}

static bool write_instantiation(void *with, const char *symbol, const size_t *requirements, const size_t *words, size_t n) {
    Finder k;
    if (!open_finder(with, &k, symbol, 1, 0)) return false;
    for (size_t i = 0; i < n; i++) {
        if (!find_table(with, &k, requirements[i])) return false;
        em_load(&k.e, 9, em_slot(&k.e, 8 * SELF_TABLE), 8);
        em_store(&k.e, 0, (EmMem){9, 8 * (int64_t)words[i]}, 8);
    }
    return rec_code_end(&k.e);
}

/* ---- Witnesses ---- */

static const char *witness(Describe *d, const DclConf *conf, const Dcl *req) {
    OneCx *cx = d->cx;
    const char *thunk = rq_witness_thunk(cx, conf, req, d->loc);
    if (thunk && (req->flags & DCL_F_ASYNC)) thunk = sym_async_pointer(cx, thunk);
    return thunk ? one_printf(cx->arena, "_%s", thunk) : NULL;
}

static bool describe_witnesses(Describe *d, const DclConf *conf, const RecProtocol *p, ConfConformance *out) {
    const char **symbols = ONE_NEW_N(d->cx->arena, const char *, p->is.nmembers + 1u);
    for (uint32_t i = 0; i < p->is.nmembers; i++) {
        symbols[i] = witness(d, conf, p->members[i]->decl);
        if (!symbols[i])
            return refuse(d, UNKNOWN, "%s: the witness of '%s' has no name", conf_text(d->cx, conf),
                          dcl_full_name(d->cx, p->members[i]->decl));
    }
    out->symbols = symbols;
    return true;
}

/* ---- The makers ---- */

static bool is_defined(EmModule *em, const char *symbol) {
    char buf[256];
    const size_t len = symbol ? strlen(symbol) : 0;
    const char *key;
    if (len + 1u < sizeof(buf)) {
        buf[0] = '_';
        memcpy(buf + 1, symbol, len + 1u);
        key = buf;
    } else {
        key = one_printf(em->cx->scratch, "_%s", symbol);
    }
    const int at = me_find_sym(em->me, key);
    return at >= 0 && em->me->syms[at].sec_idx >= 0;
}

/* The names and the form of the table are decided twice, here and in sym_data.c, by which others refer to them. */
static bool has_promised_names(Describe *d, const DclConf *conf) {
    OneCx *cx = d->cx;
    const char *record = sym_conformance(cx, conf), *table = sym_witness_table(cx, conf);
    if (!record || !is_defined(d->em, record)) return refuse(d, BUG, "%s: its record has another name than '%s'", conf_text(cx, conf), record ? record : "?");
    if (table ? !is_defined(d->em, table) : !made_at_run_time(cx, conf) && !dcl_foreign(cx, conf->type))
        return refuse(d, BUG, "%s: its table has another form", conf_text(cx, conf));
    return true;
}

bool em_write_witness_table(EmModule *em, RqItem *item) {
    Describe d = {.em = em, .cx = em->cx, .loc = item->loc};
    const DclConf *conf = item->key.stated;
    const RecProtocol *p = NULL;
    uint32_t start;
    if (!rec_begin(em, item, &start)) return false;
    if (!rec_has_table(d.cx, conf->proto)) return refuse(&d, BUG, "%s has no witness table", conf_text(d.cx, conf));
    ConfConformance *c = describe_all(&d, conf, &p);
    if (!c || !describe_witnesses(&d, conf, p, c)) return false;
    c->code = &(ConfCode){&d, write_accessor, write_instantiation};
    return rec_finish(em, conf_emit_conformance(em->rt, c), start, item) && has_promised_names(&d, conf);
}
