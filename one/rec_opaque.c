/*
 * rec_opaque.c: the record of a declaration with `some` results: what the runtime asks when it needs the type behind
 * one, or its witness table for a protocol that is promised.
 *
 * Measured with the stock compiler (6.4.4): the record has the signature of the declaration with one more depth for the
 * results. Behind it stand the types, in terms of the declaration's own parameters, then a table for each promise that
 * has one, in the order of the signature. A table is given as a function: it gets the address of the generic arguments,
 * one word each. Where `#available` gives several types, each type is such a function too: it asks which system runs.
 * The context is the module, unless there are parameters around; then the runtime has to find them.
 * The requirements have their usual order, only that those on the results come last, even after `T.Element: P`.
 */
#include "em_meta.h"
#include "rec_conf.h"
#include "rt_source.h"

#include <string.h>

enum { WORD = 8, KIND_ANONYMOUS = 2, KIND_OPAQUE = 4, UNIQUE = 0x40, GENERIC = 0x80, MOST_PARTS = 0xFFFF, MOST_WORDS = 500 };

typedef struct Opaque {
    EmFn e;                          /* the function that is being written; before that only a place for refusals */
    IrFunc f;
    EmFnState state;
    const Dcl *owner;
    const char *symbol;              /* of the record, without the underscore of the object file */
    const GenSig *outer, *whole;     /* of the declaration, NULL if it is not generic; with the results */
    const Substs **behind;           /* for each choice what stands for each parameter of `whole` */
    uint32_t *versions, choices;     /* the least system of each; the last one is for all, 0 */
} Opaque;

#define refuse(w, why, ...) rec_conf_refuse((w)->e.em, ONE_WHY_##why, (w)->f.loc, __VA_ARGS__)

static const char *object_name(OneCx *cx, const char *symbol) { return one_printf(cx->arena, "_%s", symbol); }

static bool is_defined(EmModule *em, const char *name) {
    const int at = me_find_sym(em->me, name);
    return at >= 0 && em->me->syms[at].sec_idx >= 0;
}

static void refer(MeBuilder *me, int section, const char *to, const char *base, size_t start) {
    me_emit_rel32(me, section, to, base, -(int64_t)(me->secs[section].len - start));
}

/* What stands around a record. One of another module is reached through a pointer, and bit 0 says so. */
typedef struct Around { const char *symbol; bool by_pointer; } Around;

static void refer_around(MeBuilder *me, int section, Around to, const char *base, size_t start) {
    me_emit_rel32(me, section, to.symbol, base, (to.by_pointer ? 1 : 0) - (int64_t)(me->secs[section].len - start));
}

/* ---- What is behind the results ---- */

static bool find_types(Opaque *w) {
    OneCx *cx = w->e.cx;
    const char *who = dcl_full_name(cx, w->owner);
    if (!dcl_sig(cx, w->owner, &w->outer) || !(w->whole = dcl_opaque_sig(cx, w->owner)))
        return refuse(w, UNKNOWN, "what '%s' promises about its opaque result is not known", who);
    const uint32_t before = w->outer ? w->outer->param_count : 0, count = w->whole->param_count - before;
    const Substs *own = w->outer ? ty_substs_identity(cx, w->outer) : NULL;
    if (w->outer && !own) return refuse(w, UNKNOWN, "the parameters of '%s' are not known", who);
    const DclBehind **all = ONE_NEW_N(cx->scratch, const DclBehind *, count + 1u);
    w->choices = 1;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t n;
        if (!dcl_opaque_choices(cx, w->owner, i, &all[i], &n) || !n)
            return refuse(w, UNKNOWN, "the type behind the opaque result of '%s' is not known", who);
        if (n > 1 && count > 1) return refuse(w, TODO, "several opaque results of '%s' that depend on the system", who);
        w->choices = n;
    }
    w->behind = ONE_NEW_N(cx->arena, const Substs *, w->choices);
    w->versions = ONE_NEW_N(cx->arena, uint32_t, w->choices);
    for (uint32_t c = 0; c < w->choices; c++) {
        const Ty **types = ONE_NEW_N(cx->arena, const Ty *, w->whole->param_count);
        for (uint32_t i = 0; i < before; i++) types[i] = own->types[i];
        for (uint32_t i = 0; i < count; i++) {
            types[before + i] = rec_look_behind(cx, all[i][c].type, w->outer);
            if (!ty_known(types[before + i]))
                return refuse(w, UNKNOWN, "the type behind the opaque result of '%s' is not known", who);
        }
        w->versions[c] = count ? all[0][c].version : 0;
        w->behind[c] = ty_substs(cx, w->whole, types, w->outer);
        if (!w->behind[c]) return refuse(w, UNKNOWN, "how the type behind the opaque result of '%s' conforms is not known", who);
        if (!w->versions[c]) w->choices = c + 1u;                   /* nobody gets behind this one */
    }
    return true;
}

/* A promise about a result, not a condition on the parameters around it. */
static bool is_promise(const Opaque *w, const GenReq *r) {
    const Ty *t = r->subject;
    while (t->kind == TY_ASSOC) t = t->as.assoc.base;
    return t->kind == TY_PARAM && t->as.param.depth + 1u == w->whole->depth_count;
}

/* ---- Records that are named here ---- */

static bool ask_for(Opaque *w, const Ty *t);

static bool ask_for_each(Opaque *w, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (!ask_for(w, types[i])) return false;
    return true;
}

/* em_type_records, and the associated types that a name may have here, where the parameters around are known. */
static bool ask_for(Opaque *w, const Ty *t) {
    SymLink link;
    if (!t || !(t->flags & TY_HAS_ASSOC)) return em_type_records(&w->e, t);
    switch (t->kind) {
    case TY_ASSOC: return em_type_record(&w->e, t->as.assoc.assoc->parent, t, &link) && ask_for(w, t->as.assoc.base);
    case TY_NOMINAL:
        return ask_for_each(w, t->as.nominal.args, t->as.nominal.arg_count) && em_type_record(&w->e, t->as.nominal.decl, t, &link);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (!ask_for(w, t->as.tuple.elems[i].type)) return false;
        return true;
    case TY_PACK: return ask_for_each(w, t->as.pack.elems, t->as.pack.count);
    case TY_METATYPE: case TY_PACK_EXPANSION: return ask_for(w, t->as.inner);
    case TY_OPAQUE:
        if (!ask_for_each(w, t->as.opaque.subs->types, t->as.opaque.subs->sig->param_count)) return false;
        if (!sym_link_data(w->e.cx, t->as.opaque.owner, NULL, &link)) break;
        return !link.defined_here || rq_opaque_descriptor(w->e.cx, t->as.opaque.owner, t->as.opaque.index, w->f.loc);
    default: break;
    }
    return refuse(w, TODO, "a type with associated types in an opaque result: %s", ty_str(w->e.cx, t));
}

static bool ask_for_all(Opaque *w) {
    SymLink link;
    for (uint32_t i = 0; i < w->whole->req_count; i++) {
        const GenReq *r = &w->whole->reqs[i];
        if (!ask_for(w, r->subject) || (r->type && !ask_for(w, r->type))) return false;
        if (r->proto && !(r->proto->flags & DCL_F_MARKER) && !em_type_record(&w->e, r->proto, r->subject, &link)) return false;
    }
    for (uint32_t c = 0; c < w->choices; c++)
        for (uint32_t i = w->outer ? w->outer->param_count : 0; i < w->whole->param_count; i++)
            if (!ask_for(w, w->behind[c]->types[i])) return false;
    return true;
}

/* ---- Contexts ---- */

static const char *rt_failed(Opaque *w) {
    const char *why = sym_rt_why(w->e.cx);
    refuse(w, UNKNOWN, "the record of the opaque result of '%s': %s", dcl_full_name(w->e.cx, w->owner), why ? why : "not known");
    return NULL;
}

static Around context(Opaque *w, const Dcl *d);

/* A function is a context without a name. */
static const char *function_context(Opaque *w, const Dcl *d) {
    OneCx *cx = w->e.cx;
    EmModule *em = w->e.em;
    MeBuilder *me = em->me;
    const int section = em->cg->secs.constg_swiftt;
    const bool subscript = d->kind == DCL_SUBSCRIPT;
    const TlEntry entry = d->kind == DCL_INIT ? TL_ENTRY_INIT : TL_ENTRY_SELF;
    const char *name = subscript ? sym_opaque_descriptor(cx, d, 0) : sym_func(cx, (TlFuncRef){.decl = d, .entry = entry});
    const GenSig *sig;
    if (!name || !dcl_sig(cx, d, &sig)) return refuse(w, UNKNOWN, "a function around an opaque result is not known"), NULL;
    const size_t tail = subscript ? strlen("QOMQ") : 0;
    name = one_printf(cx->arena, "_%.*sMXX", (int)(strlen(name) - tail), name);
    if (is_defined(em, name)) return name;
    const RtGenericSig *params = sig ? sym_rt_sig(cx, sig, NULL, 0) : NULL;
    if (sig && !params) return rt_failed(w);
    const Around up = context(w, d->parent);
    if (!up.symbol) return NULL;
    me_align(me, section, 2);
    const size_t start = me->secs[section].len;
    me_def_here(me, name, section, true, true, true);
    me_emit_u32(me, section, KIND_ANONYMOUS | UNIQUE | (sig ? GENERIC : 0));
    refer_around(me, section, up, name, start);
    return !sig || rt_emit_generic_params(em->rt, section, name, start, params) ? name : NULL;
}

static bool same_requirements(const RtGenericSig *a, const RtGenericSig *b) {
    if (a->nreqs != b->nreqs) return false;
    for (size_t i = 0; i < a->nreqs; i++) {
        const RtRequirement *r = &a->reqs[i], *q = &b->reqs[i];
        if (r->kind != q->kind || r->proto != q->proto || !rt_type_equal(r->subject, q->subject) ||
            !rt_type_equal(r->type, q->type)) return false;
    }
    return true;
}

static Around context(Opaque *w, const Dcl *d) {
    const Around none = {0};
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT)
        return (Around){function_context(w, d), false};
    if (d->kind != DCL_MODULE && d->kind != DCL_EXTENSION && !dcl_is_type(d))
        return refuse(w, TODO, "an opaque result inside '%s'", dcl_full_name(w->e.cx, d)), none;
    RtEmit *rt = w->e.em->rt;
    const RtDecl *r = sym_rt_decl(w->e.cx, d);
    const RtDecl *type = r && r->kind == RT_DECL_EXTENSION && !rt_extension_is_context(r) ? r->extended : r;
    if (type && type->origin == RT_ORIGIN_EXTERNAL && type->kind != RT_DECL_MODULE && type->kind != RT_DECL_EXTENSION) {
        const char *there = rt_symbol(rt, type, RT_SYM_DESCRIPTOR);
        return there ? (Around){rt_indirect_symbol(rt, there), true} : (rt_failed(w), none);
    }
    const char *symbol = r ? rt_emit_context(rt, r) : NULL;
    if (!symbol) return rt_failed(w), none;
    if (r->kind == RT_DECL_EXTENSION && !same_requirements(&r->sig, &r->extended->sig) &&
        !strcmp(symbol, rt_symbol(rt, r->extended, RT_SYM_DESCRIPTOR)))
        return refuse(w, BUG, "an extension of '%s' with other requirements has no context", r->extended->name), none;
    return (Around){symbol, false};
}

/* A property is no context, and one without parameters tells the runtime nothing. */
static Around context_of_record(Opaque *w) {
    const Dcl *d = w->owner->kind == DCL_VAR ? w->owner->parent : w->owner;
    return context(w, w->outer ? d : dcl_module_of(w->owner));
}

/* ---- Functions that give a table or a type ---- */

/* What is asked for: this type or this conformance of the substitutions. */
typedef struct Wanted { bool is_type; uint32_t number; } Wanted;

static bool give(Opaque *w, const Wanted *what, uint32_t choice) {
    const Substs *behind = w->behind[choice];
    return what->is_type ? em_metadata(&w->e, 0, behind->types[what->number]) : em_witness_table(&w->e, 0, behind->confs[what->number]);
}

/* Goes to `other` if the system is older. */
static bool ask_system(Opaque *w, uint32_t version, int other) {
    EmFn *e = &w->e;
    const Dcl *question = dcl_known(e->cx, DCL_K_IS_OS_AT_LEAST);
    const char *symbol = question ? sym_func(e->cx, (TlFuncRef){.decl = question}) : NULL;
    if (!symbol) return refuse(w, UNKNOWN, "the library's version check is not there");
    em_const(e, 0, version >> 16);
    em_const(e, 1, version >> 8 & 255u);
    em_const(e, 2, version & 255u);
    em_runtime(e, symbol);
    em_jump_bit(e, 0, 0, true, other);
    return em_ok(e);
}

static bool give_by_system(Opaque *w, const Wanted *what) {
    if (w->choices == 1) return give(w, what, 0);
    EmFn *e = &w->e;
    const int end = em_label(e);
    for (uint32_t c = 0; c < w->choices; c++) {
        const int other = em_label(e);
        if (w->versions[c] && !ask_system(w, w->versions[c], other)) return false;
        if (!give(w, what, c)) return false;
        em_jump(e, end);
        em_place(e, other);
    }
    em_place(e, end);
    return em_ok(e);
}

/* (address of the generic arguments) -> table or metadata. They lie in the frame, where em_recover looks for what a
 * function got. */
static bool write_function(Opaque *w, const char *name, const Wanted *what) {
    EmFn *e = &w->e;
    EmModule *em = e->em;
    MeBuilder *me = em->me;
    const int text = em->cg->secs.text;
    const AbiCall *words = keypath_words(e->cx, w->outer, NULL, NULL);
    if (!words) return refuse(w, UNKNOWN, "how the arguments of '%s' lie in memory is not known", dcl_full_name(e->cx, w->owner));
    if (words->arg_count > MOST_WORDS) return refuse(w, UNSUPPORTED, "an opaque result with so many generic arguments");
    EmPlan plan = {.base = 29, .arguments = ONE_NEW_N(e->cx->arena, uint32_t, words->arg_count + 1u)};
    w->state = (EmFnState){.mark = one_mark(e->cx)};
    e->plan = &plan;
    e->abi = words;
    me_align(me, text, 2);
    const uint32_t start = (uint32_t)me->secs[text].len;
    rec_code_begin(e, name, words->arg_count);
    for (uint32_t i = 0; i < words->arg_count; i++) {
        plan.arguments[i] = WORD * (i + 1);
        em_load(e, 8, (EmMem){0, WORD * (int64_t)i}, WORD);
        em_store(e, 8, em_slot(e, plan.arguments[i]), WORD);
    }
    bool ok = give_by_system(w, what);
    rec_code_end(e);
    ok = ok && em_patch_branches(e);       /* the systems, and the loops over parameter packs */
    e->plan = NULL;
    e->abi = NULL;
    return ok && em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start, .end = em_pc(e), .symbol = name});
}

/* A type reference that means: call this function. */
static const char *function_reference(Opaque *w, uint32_t number, const Wanted *what) {
    MeBuilder *me = w->e.em->me;
    const int section = w->e.em->cg->secs.typeref;
    const char *function = one_printf(w->e.cx->arena, "_%s.%s%u", w->symbol, what->is_type ? "type" : "table", number);
    const char *name = one_printf(w->e.cx->arena, "%s.reference", function);
    if (!write_function(w, function, what)) return NULL;
    me_align(me, section, 1);
    me_def_here(me, name, section, false, false, false);
    me_emit_u8(me, section, 0xFF);
    me_emit_u8(me, section, 9);
    me_emit_rel32(me, section, function, name, -2);
    me_emit_u8(me, section, 0);
    return name;
}

/* ---- The record ---- */

/* The runtime wants the tables in the order that the requirements have here. */
static const RtGenericSig *signature_of_record(Opaque *w) {
    OneCx *cx = w->e.cx;
    const RtGenericSig *usual = sym_rt_sig(cx, w->whole, NULL, 0);
    if (!usual) return rt_failed(w), NULL;
    RtGenericSig *sig = ONE_NEW(cx->arena, RtGenericSig);
    RtRequirement *reqs = ONE_NEW_N(cx->arena, RtRequirement, usual->nreqs + 1u);
    size_t n = 0;
    for (int last = 0; last < 2; last++) {
        for (size_t i = 0; i < usual->nreqs; i++) {
            const RtType *t = usual->reqs[i].subject;
            while (t->kind == RT_TY_ASSOC) t = t->result;
            if ((t->kind == RT_TY_PARAM && t->depth + 1u == usual->ndepths) == last) reqs[n++] = usual->reqs[i];
        }
    }
    *sig = *usual;
    sig->reqs = reqs;
    return sig;
}

/* The types, then the tables. */
static const char **parts_of(Opaque *w, uint32_t *count) {
    OneCx *cx = w->e.cx;
    const char **parts = ONE_NEW_N(cx->arena, const char *, w->whole->param_count + w->whole->req_count + 1u);
    const RtGenericSig *own = w->outer ? sym_rt_sig(cx, w->outer, NULL, 0) : NULL;
    if (w->outer && !own) return rt_failed(w), NULL;
    *count = 0;
    for (uint32_t i = w->outer ? w->outer->param_count : 0; i < w->whole->param_count; i++) {
        if (w->choices > 1) {
            if (!(parts[*count] = function_reference(w, *count, &(Wanted){true, i}))) return NULL;
            (*count)++;
            continue;
        }
        const RtType *t = sym_rt_type(cx, w->behind[0]->types[i], w->outer, NULL, 0);
        if (!t) return rt_failed(w), NULL;
        if (!(parts[(*count)++] = rt_typeref(w->e.em->rt, t, own))) return NULL;
    }
    for (uint32_t i = 0, conf = 0; i < w->whole->req_count; i++) {
        const GenReq *r = &w->whole->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const uint32_t number = conf++;
        if (!is_promise(w, r) || !rec_has_table(cx, r->proto)) continue;
        if (!(parts[*count] = function_reference(w, *count, &(Wanted){false, number}))) return NULL;
        (*count)++;
    }
    if (*count <= MOST_PARTS) return parts;
    return refuse(w, UNSUPPORTED, "an opaque result that promises so much"), NULL;
}

/* All results of a declaration are in one record, and each may be asked for. */
bool em_write_opaque_descriptor(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    MeBuilder *me = em->me;
    const int section = em->cg->secs.constg_swiftt;
    const char *name = object_name(cx, item->symbol);
    uint32_t start, count;
    if (!rec_begin(em, item, &start)) return false;
    if (is_defined(em, name)) return true;
    const Dcl *d = item->key.decl;
    Opaque w = {.owner = d->kind == DCL_ACCESSOR ? d->parent : d, .symbol = item->symbol};
    w.f = (IrFunc){.symbol = item->symbol, .loc = item->loc};
    w.state = (EmFnState){.mark = one_mark(cx)};
    w.e = (EmFn){.em = em, .cx = cx, .f = &w.f, .state = &w.state};
    if (!find_types(&w) || !ask_for_all(&w)) return false;
    w.f.generics = w.outer;
    const RtGenericSig *whole = signature_of_record(&w);
    if (!whole) return false;
    const Around up = context_of_record(&w);
    const char **parts = up.symbol ? parts_of(&w, &count) : NULL;
    if (!parts) return rec_finish(em, false, 0, item);
    const IrLinkage as = item->link.linkage;
    const bool weak = as == IR_PUBLIC_NON_ABI || as == IR_SHARED;
    me_align(me, section, 2);
    const size_t at = me->secs[section].len;
    me_def_here(me, name, section, as != IR_PRIVATE, weak, weak || as == IR_HIDDEN);
    me_emit_u32(me, section, KIND_OPAQUE | UNIQUE | GENERIC | count << 16);
    refer_around(me, section, up, name, at);
    const bool ok = rt_emit_generic_params(em->rt, section, name, at, whole);
    for (uint32_t i = 0; ok && i < count; i++) refer(me, section, parts[i], name, at);
    return rec_finish(em, ok, (uint32_t)me->secs[em->cg->secs.text].len, item);
}
