/*
 * em_conf.c: how a type conforms while the program runs: its witness table for a protocol.
 *
 * A declared conformance has a table that is a symbol, or one that the runtime makes. Of the second kind this object asks
 * once and keeps the answer, unless the type depends on something. What is only known from a requirement, `T: Hashable`,
 * comes with what the function got: the table is there itself, or another one leads to it. A table has those of the
 * protocols that its own inherits, and the runtime finds in it those of the associated types.
 */
#include <string.h>

#include "em_memo.h"
#include "em_meta.h"
#include "em_regcache.h"
#include "rec_conf.h"
#include "sym_priv.h"
#include "sym_rt.h"
#include "ty_table.h"

static bool is_local_sym(const char *s) { return s && s[0] == 'l' && s[1] == '_'; }

static const char *prefix_u(OneCx *cx, Arena *arena, const char *s, char *buf, size_t buf_sz) {
    const size_t len = strlen(s);
    if (len + 1u < buf_sz) {
        buf[0] = '_';
        memcpy(buf + 1, s, len + 1u);
        return buf;
    }
    return one_printf(arena ? arena : cx->scratch, "_%s", s);
}

static const char *obj_sym(OneCx *cx, const char *s) {
    return is_local_sym(s) ? s : one_printf(cx->scratch, "_%s", s);
}

static void emit_call_type_accessor(MeBuilder *me, int text, OneCx *cx, const char *acc) {
    if (is_local_sym(acc)) {
        me_emit_bl(me, text, acc);
    } else {
        me_emit_u32(me, text, me_movz_x(0, 0));
        me_emit_bl(me, text, one_printf(cx->scratch, "_%s", acc));
    }
}

static const char *unique_local_cache(OneCx *cx, MeBuilder *me, const char *prefix, const char *base, int data) {
    if (base && !strncmp(base, "l_ow_", 5)) {
        const char *cand = one_printf(cx->arena, "%s%s", prefix, base + 5);
        if (me_find_sym(me, cand) < 0) return cand;
    }
    uint32_t hint = (uint32_t)(me->secs[data].len / 8u);
    const char *cand = one_printf(cx->arena, "%s%u", prefix, hint);
    for (uint32_t k = 0; me_find_sym(me, cand) >= 0; k++)
        cand = one_printf(cx->arena, "%s%u_%u", prefix, hint, k);
    return cand;
}

static bool no_route(EmFn *e, OneWhy why, const Ty *t, const Dcl *proto) {
    return one_refuse(e->cx, ONE_EMIT, why, ONE_CAP_PROTOCOLS, em_type_place(e), "how the witness table of %s for %s is found",
                      ty_str(e->cx, t), dcl_full_name(e->cx, proto));
}

/* ---- From one table to another ---- */

/* The table of `type` for `proto`. Without `from` it is at hand. */
typedef struct Route {
    const Ty *type;
    const Dcl *proto;
    const struct Route *from;
    const DclReq *entry;            /* of from->proto */
    uint32_t number;                /* the word of that entry; at hand: which of the tables of an opened or opaque type */
} Route;

typedef struct Search {
    OneCx *cx;
    const GenSig *sig;
    ONE_VEC(const Route *) routes;  /* in the order of their length; each table is there once */
    bool unsure;                    /* something about a protocol or type was not known */
} Search;

/* `protocol P { associatedtype A: P }` gives tables without end. A signature that needs so long a way is not real. */
enum { MOST_ROUTES = 4096 };

static void add(Search *s, Route r) {
    if (!ty_known(r.type)) { s->unsure = true; return; }
    if (!ty_is_param_like(r.type) || !rec_has_table(s->cx, r.proto) || s->routes.count >= MOST_ROUTES) return;
    for (uint32_t i = 0; i < s->routes.count; i++)
        if (s->routes.items[i]->type == r.type && s->routes.items[i]->proto == r.proto) return;
    Route *kept = ONE_NEW(s->cx->arena, Route);
    *kept = r;
    *ONE_PUSH(s->cx->arena, &s->routes) = kept;
}

/* `t` of a protocol's own requirements, for `self`. */
static const Ty *for_self(OneCx *cx, const GenSig *sig, const Ty *t, const Ty *self) {
    if (t->kind == TY_PARAM) return self;
    if (t->kind != TY_ASSOC) return ty_unknown(cx);
    const Ty *base = for_self(cx, sig, t->as.assoc.base, self);
    return ty_known(base) ? ty_reduce(cx, ty_assoc(cx, base, t->as.assoc.assoc, sig), sig) : base;
}

static bool is_table(OneCx *cx, const GenReq *r) { return r->kind == GEN_CONFORMS && rec_has_table(cx, r->proto); }

/* What the head of the type, a parameter, an opened or an opaque type, brings along. */
static void add_given(Search *s, const Ty *head) {
    OneCx *cx = s->cx;
    const GenSig *sig = s->sig;
    uint32_t n = 0;
    switch (head->kind) {
    case TY_OPENED: {
        const Ty *exist = head->as.opened.exist;
        while (ty_is(exist, TY_EXIST_META)) exist = exist->as.inner;
        for (uint32_t i = 0; ty_is(exist, TY_EXIST) && i < exist->as.exist.proto_count; i++) {
            const Dcl *p = exist->as.exist.protos[i];
            if (rec_has_table(cx, p)) add(s, (Route){.type = head, .proto = p, .number = n++});
        }
        return;
    }
    case TY_PACK_ELEMENT:
        for (uint32_t i = 0; sig && i < sig->req_count; i++) {
            const GenReq *r = &sig->reqs[i];
            if (is_table(cx, r) && r->subject == head->as.pack_element.pack)
                add(s, (Route){.type = head, .proto = r->proto, .number = n++});
        }
        return;
    case TY_OPAQUE: {
        const Dcl *owner = head->as.opaque.owner;
        const GenSig *of = dcl_opaque_sig(cx, owner);
        if (!of) { s->unsure = true; return; }
        n = dcl_opaque_count(cx, owner);                 /* the types come before the tables */
        for (uint32_t i = 0; i < of->req_count; i++) {
            const Ty *of_whom = ty_head(of->reqs[i].subject);
            if (!is_table(cx, &of->reqs[i]) || of_whom->kind != TY_PARAM || of_whom->as.param.depth + 1u != of->depth_count)
                continue;
            if (of->reqs[i].subject == of_whom && of_whom->as.param.index == head->as.opaque.index)
                add(s, (Route){.type = head, .proto = of->reqs[i].proto, .number = n});
            n++;
        }
        return;
    }
    default:
        for (uint32_t i = 0; sig && i < sig->req_count; i++)
            if (is_table(cx, &sig->reqs[i])) add(s, (Route){.type = sig->reqs[i].subject, .proto = sig->reqs[i].proto});
        return;
    }
}

static void add_reached(Search *s, const Route *from) {
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(s->cx, from->proto, &reqs, &count)) { s->unsure = true; return; }
    for (uint32_t i = 0; i < count; i++) {
        Route r = {.type = from->type, .proto = reqs[i].proto, .from = from, .entry = &reqs[i], .number = i + 1u};
        if (reqs[i].kind != DCL_REQ_BASE && reqs[i].kind != DCL_REQ_ASSOC_CONF) continue;
        if (reqs[i].kind == DCL_REQ_ASSOC_CONF) r.type = for_self(s->cx, s->sig, reqs[i].subject, from->type);
        add(s, r);
    }
}

/* The shortest way. NULL: there is none. */
static const Route *find_route(Search *s, const Ty *t, const Dcl *proto) {
    add_given(s, ty_head(t));
    for (uint32_t i = 0; i < s->routes.count; i++) {
        const Route *r = s->routes.items[i];
        if (r->type == t && r->proto == proto) return r;
        add_reached(s, r);
    }
    return NULL;
}

/* ---- Concrete cached witness helpers (including opaque types) ---- */

static uint32_t typeref_len(const MeBuilder *me, const char *symbol) {
    int s = me_find_sym((MeBuilder *)(uintptr_t)me, symbol);
    if (s < 0 || me->syms[s].sec_idx < 0) return 0;
    const MeSec *sec = &me->secs[me->syms[s].sec_idx];
    size_t start = (size_t)me->syms[s].sec_off, at = start;
    while (at < sec->len && sec->data[at]) at += sec->data[at] < 0x18 ? 5 : sec->data[at] < 0x20 ? 9 : 1;
    return at < sec->len ? (uint32_t)(at - start) : 0;
}

static bool is_any_error_conf(OneCx *cx, const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1 && !t->as.exist.superclass && !t->as.exist.any_object &&
           t->as.exist.protos[0] == dcl_known(cx, DCL_K_ERROR);
}

static bool has_newer_name_conf(OneCx *cx, const Ty *t) {
    enum { MACOS = 1 };
    const OneOptions *o = cx->options;
    const uint32_t known = (o->platform == MACOS ? 15u : 18u) << 16, caller = 26u << 16;
    if (!t || o->min_os >= caller) return false;
    switch (t->kind) {
    case TY_NOMINAL: {
        const GenSig *sig;
        const Dcl *d = t->as.nominal.decl;
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) if (has_newer_name_conf(cx, t->as.nominal.args[i])) return true;
        if (o->min_os >= known || dcl_module_of(d) == dcl_module_of(dcl_known(cx, DCL_K_INT))) return false;
        if (!dcl_sig(cx, d, &sig)) return true;
        for (uint32_t i = 0; sig && i < sig->param_count; i++)
            if (sig->params[i].not_copyable || sig->params[i].not_escapable) return true;
        for (uint32_t i = 0; sig && i < sig->req_count; i++) if (sig->reqs[i].kind == GEN_INVERSE) return true;
        return false;
    }
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) if (has_newer_name_conf(cx, t->as.tuple.elems[i].type)) return true;
        return false;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) if (has_newer_name_conf(cx, t->as.pack.elems[i])) return true;
        return false;
    case TY_FUNC: {
        const TyFunc *f = &t->as.func;
        if (f->iso == TY_ISO_CALLER) return true;
        bool sending = f->sending_result;
        for (uint32_t i = 0; i < f->param_count; i++) {
            if (has_newer_name_conf(cx, f->params[i].type)) return true;
            sending |= f->params[i].sending;
        }
        if (o->min_os < known && (sending || f->iso == TY_ISO_ERASED ||
                                  (f->thrown && !is_any_error_conf(cx, f->thrown)))) return true;
        return has_newer_name_conf(cx, f->result) || has_newer_name_conf(cx, f->thrown);
    }
    case TY_OPAQUE: {
        const Substs *subs = t->as.opaque.subs;
        for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++)
            if (has_newer_name_conf(cx, subs->types[i])) return true;
        return false;
    }
    case TY_METATYPE: case TY_EXIST_META: return has_newer_name_conf(cx, t->as.inner);
    default: return false;
    }
}

typedef struct PtrMemo {
    const void **keys;
    uint8_t *vals;               /* 0=unseen, 1=false, 2=true */
    uint32_t cap, used;
} PtrMemo;

struct EmConfCache {
    PtrMemo access_type;
    PtrMemo opaque_conf;
    PtrMemo source_conf;
};

static uint32_t ptr_hash(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    return (uint32_t)(x ^ (x >> 33));
}

static uint8_t memo_get(const PtrMemo *m, const void *k) {
    if (!m->cap || !k) return 0;
    const uint32_t mask = m->cap - 1u;
    uint32_t at = ptr_hash(k) & mask;
    while (m->keys[at]) {
        if (m->keys[at] == k) return m->vals[at];
        at = (at + 1u) & mask;
    }
    return 0;
}

static void memo_put(Arena *arena, PtrMemo *m, const void *k, bool v) {
    if (!k) return;
    if (m->used * 2u >= m->cap) {
        const uint32_t cap = m->cap ? m->cap * 2u : 64u;
        const void **keys = ONE_NEW_N(arena, const void *, cap);
        uint8_t *vals = ONE_NEW_N(arena, uint8_t, cap);
        const uint32_t mask = cap - 1u;
        for (uint32_t i = 0; i < m->cap; i++) {
            if (!m->keys[i]) continue;
            uint32_t at = ptr_hash(m->keys[i]) & mask;
            while (keys[at]) at = (at + 1u) & mask;
            keys[at] = m->keys[i];
            vals[at] = m->vals[i];
        }
        m->keys = keys;
        m->vals = vals;
        m->cap = cap;
    }
    const uint32_t mask = m->cap - 1u;
    uint32_t at = ptr_hash(k) & mask;
    while (m->keys[at] && m->keys[at] != k) at = (at + 1u) & mask;
    if (!m->keys[at]) { m->keys[at] = k; m->used++; }
    m->vals[at] = v ? 2u : 1u;
}

static struct EmConfCache *conf_cache_of(EmModule *em) {
    if (!em->conf_cache) em->conf_cache = ONE_NEW(em->cx->arena, struct EmConfCache);
    return em->conf_cache;
}

static bool can_access_type(EmModule *em, const Ty *t) {
    OneCx *cx = em->cx;
    if (!t || ty_is_dependent(t) || !em->rt || em->rt->error || has_newer_name_conf(cx, t)) return false;
    struct EmConfCache *cc = conf_cache_of(em);
    const uint8_t cached = memo_get(&cc->access_type, t);
    if (cached) return cached == 2u;
    bool ok = false;
    if (t->kind == TY_NOMINAL && !t->as.nominal.arg_count && !dcl_foreign(cx, t->as.nominal.decl)) {
        SymLink link;
        if (sym_metadata_accessor(cx, t->as.nominal.decl) && sym_link_data(cx, t->as.nominal.decl, NULL, &link))
            ok = !link.defined_here || sym_metadata(cx, t->as.nominal.decl) != NULL;
    } else if (sym_metadata_access(cx, t)) {
        const RtType *rt = sym_rt_type(cx, t, NULL, NULL, 0);
        const char *type = rt ? rt_typeref(em->rt, rt, NULL) : NULL;
        const uint32_t len = type ? typeref_len(em->me, type) : 0;
        if (!len || len > 0xFFFF) {
            if (em->rt->error && me_ok(em->me)) em->rt->error = NULL;
        } else {
            ok = true;
        }
    }
    if (!em->rt->error) memo_put(cx->arena, &cc->access_type, t, ok);
    return ok;
}

static bool can_source_conf(EmModule *em, const Conf *c);

static bool can_cache_opaque_route(EmModule *em, const Route *r) {
    OneCx *cx = em->cx;
    if (!r) return false;
    if (!r->from) {
        if (r->type->kind != TY_OPAQUE || ty_is_dependent(r->type)) return false;
        const Dcl *owner = r->type->as.opaque.owner;
        const Substs *subs = r->type->as.opaque.subs;
        SymLink link;
        if (!sym_opaque_descriptor(cx, owner, r->type->as.opaque.index) || !sym_link_data(cx, owner, NULL, &link))
            return false;
        if (!subs || !subs->sig) return true;
        const AbiCall *words = keypath_words(cx, subs->sig, subs, NULL);
        if (!words || words->arg_count > 500) return false;
        for (uint32_t i = 0; i < words->arg_count; i++) {
            const AbiArg *a = &words->args[i];
            if (a->kind == ABI_ARG_METADATA && a->type) {
                if (!can_access_type(em, a->type)) return false;
            } else if (a->kind == ABI_ARG_WITNESS && a->conf) {
                if (!can_source_conf(em, a->conf)) return false;
            } else if (a->kind == ABI_ARG_GENERIC_VALUE && ty_is(a->type, TY_INTEGER)) {
                continue;
            } else {
                return false;
            }
        }
        return true;
    }
    if (r->entry->kind == DCL_REQ_BASE) return can_cache_opaque_route(em, r->from);
    if (r->entry->kind == DCL_REQ_ASSOC_CONF) {
        const RtDecl *record = em->rt ? sym_rt_decl(cx, r->from->proto) : NULL;
        const char *first = record ? rt_symbol(em->rt, record, RT_SYM_PROTOCOL_REQS_BASE) : NULL;
        const char *req = sym_requirement(cx, r->from->proto, r->entry);
        SymLink link;
        return first && first[0] == '_' && req && sym_link_data(cx, r->from->proto, NULL, &link) &&
               can_access_type(em, r->from->type) && can_access_type(em, r->type) &&
               can_cache_opaque_route(em, r->from);
    }
    return false;
}

static bool can_cache_opaque_conf(EmModule *em, const Conf *c) {
    if (!c || c->kind != CONF_ABSTRACT || ty_is_dependent(c->type) || !ty_is_param_like(c->type)) return false;
    if (em->rt && em->rt->error) return false;
    struct EmConfCache *cc = conf_cache_of(em);
    const uint8_t cached = memo_get(&cc->opaque_conf, c);
    if (cached) return cached == 2u;
    Search s = {.cx = em->cx, .sig = NULL};
    const Route *r = find_route(&s, c->type, c->proto);
    const bool ok = r && can_cache_opaque_route(em, r);
    if (!em->rt || !em->rt->error) memo_put(em->cx->arena, &cc->opaque_conf, c, ok);
    return ok;
}

static bool can_cache_concrete_conf(EmModule *em, const Conf *c) {
    OneCx *cx = em->cx;
    if (!c || c->kind != CONF_CONCRETE || ty_is_dependent(c->type) || !c->stated) return false;
    if (!can_access_type(em, c->type)) return false;
    const GenSig *sig = c->stated->sig;
    if (!sig) return true;
    const SymCondition *all;
    uint32_t count;
    if (!c->subs || c->subs->sig != sig || !sym_conditions(cx, c->stated, &all, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const Conf *met = c->subs->confs[all[i].conf];
        if (!met) return false;
        if (met->kind == CONF_PACK) {
            for (uint32_t k = 0; k < met->elem_count; k++)
                if (!can_source_conf(em, met->elems[k])) return false;
        } else if (!can_source_conf(em, met)) {
            return false;
        }
    }
    return true;
}

static bool can_source_conf(EmModule *em, const Conf *c) {
    if (!c) return false;
    while (c->kind == CONF_INHERITED) c = c->base;
    if (em->rt && em->rt->error) return false;
    struct EmConfCache *cc = conf_cache_of(em);
    const uint8_t cached = memo_get(&cc->source_conf, c);
    if (cached) return cached == 2u;
    bool ok = false;
    if (c->kind == CONF_SELF) ok = rec_table_of_itself(em->cx, c) != NULL;
    else if (c->kind == CONF_ABSTRACT) ok = can_cache_opaque_conf(em, c);
    else if (c->kind == CONF_CONCRETE && !ty_is_dependent(c->type)) {
        SymLink link;
        if (sym_link_data(em->cx, c->stated->type, c->stated, &link)) {
            if (sym_table_is_whole(em->cx, c->stated) == TY_YES && sym_witness_table(em->cx, c->stated)) ok = true;
            else ok = can_cache_concrete_conf(em, c);
        }
    }
    if (!em->rt || !em->rt->error) memo_put(em->cx->arena, &cc->source_conf, c, ok);
    return ok;
}

static bool load_given(EmFn *e, const Route *r) {
    EmMem type, tables;
    uint32_t count;
    bool found;
    switch (r->type->kind) {
    case TY_OPENED: case TY_PACK_ELEMENT:
        if (!em_opened_place(e, r->type, &type, &tables, &count)) return false;
        if (r->number >= count) return no_route(e, ONE_WHY_BUG, r->type, r->proto);
        em_load(e, 0, em_at(tables, 8 * (int64_t)r->number), 8);
        return em_ok(e);
    case TY_OPAQUE: return em_opaque(e, r->type, 1, r->number);
    default:
        if (!em_lookup_generic(e, 0, ABI_ARG_WITNESS, r->type, r->proto, &found)) return false;
        return found || no_route(e, ONE_WHY_UNKNOWN, r->type, r->proto);
    }
}

/* x0 = the table at the end of the way. */
static bool follow(EmFn *e, const Route *r) {
    if (!r->from) return load_given(e, r);
    if (r->entry->kind == DCL_REQ_BASE) {
        if (!follow(e, r->from)) return false;
        em_load(e, 0, (EmMem){0, 8 * (int64_t)r->number}, 8);
        return em_ok(e);
    }
    const uint32_t room = em_parts_open(e, 3);
    if (!follow(e, r->from)) return false;
    em_store(e, 0, em_part(0), 8);
    if (!em_part_type(e, 1, r->from->type, 1) || !em_part_type(e, 2, r->type, 1) ||
        !em_requirement(e, r->from->proto, r->entry, r->type)) return false;
    for (int i = 0; i < 3; i++) em_load(e, i, em_part((uint32_t)i), 8);
    em_runtime(e, "swift_getAssociatedConformanceWitness");
    em_parts_close(e, room);
    return em_ok(e);
}

static bool conditions_recorded(EmFn *e, const Conf *c);

static bool record_opaque_route(EmFn *e, const Route *r) {
    if (!r) return false;
    if (!r->from) {
        if (r->type->kind != TY_OPAQUE) return false;
        const Dcl *owner = r->type->as.opaque.owner;
        const Substs *subs = r->type->as.opaque.subs;
        SymLink link;
        if (!sym_link_data(e->cx, owner, NULL, &link)) return false;
        if (link.defined_here && !rq_opaque_descriptor(e->cx, owner, r->type->as.opaque.index, em_type_place(e)))
            return false;
        if (!subs || !subs->sig) return true;
        const AbiCall *words = keypath_words(e->cx, subs->sig, subs, NULL);
        if (!words) return false;
        for (uint32_t i = 0; i < words->arg_count; i++) {
            const AbiArg *a = &words->args[i];
            if (a->kind == ABI_ARG_METADATA && a->type) {
                if (!em_type_records(e, a->type)) return false;
            } else if (a->kind == ABI_ARG_WITNESS && a->conf) {
                const Conf *met = a->conf;
                while (met->kind == CONF_INHERITED) met = met->base;
                if (met->kind == CONF_ABSTRACT) {
                    Search s = {.cx = e->cx, .sig = NULL};
                    if (!record_opaque_route(e, find_route(&s, met->type, met->proto))) return false;
                } else if (met->kind == CONF_CONCRETE) {
                    SymLink mlink;
                    if (!sym_link_data(e->cx, met->stated->type, met->stated, &mlink)) return false;
                    if (mlink.defined_here && !rq_witness_table(e->cx, met->stated, em_type_place(e))) return false;
                    if (!conditions_recorded(e, met)) return false;
                }
            }
        }
        return true;
    }
    if (r->entry->kind == DCL_REQ_BASE) return record_opaque_route(e, r->from);
    if (r->entry->kind == DCL_REQ_ASSOC_CONF) {
        SymLink link;
        return em_type_record(e, r->from->proto, r->type, &link) &&
               em_type_records(e, r->from->type) && em_type_records(e, r->type) &&
               record_opaque_route(e, r->from);
    }
    return false;
}

static bool from_requirement(EmFn *e, const Conf *c) {
    Search s = {.cx = e->cx, .sig = e->f->generics};
    const Route *r = ty_is_param_like(c->type) ? find_route(&s, c->type, c->proto) : NULL;
    if (!r) return no_route(e, s.unsure ? ONE_WHY_UNKNOWN : ONE_WHY_BUG, c->type, c->proto);
    if (!ty_is_dependent(c->type) && can_cache_opaque_route(e->em, r) && record_opaque_route(e, r)) {
        const char *access = rq_witness_table_access(e->cx, c, em_type_place(e));
        if (access) {
            if (is_local_sym(access)) {
                me_emit_bl(e->em->me, e->em->cg->secs.text, access);
                em_regcache_clear(e);
            } else {
                em_runtime(e, access);
            }
            return em_ok(e);
        }
    }
    return follow(e, r);
}

/* ---- Declared conformances ---- */

/* The conformances that meet the conditions, in the order in which the runtime wants their tables. */
typedef struct Conditions { ONE_VEC(const Conf *) met; } Conditions;

static bool conditions_of(OneCx *cx, OneStage from, SrcLoc loc, const Conf *c, Conditions *out) {
    static const char not_known[] = "the conditions of a conformance are not known";
    const GenSig *sig = c->stated->sig;
    const SymCondition *all;
    uint32_t count;
    *out = (Conditions){0};
    if (!sig) return true;
    if (!c->subs || c->subs->sig != sig || !sym_conditions(cx, c->stated, &all, &count))
        return one_refuse(cx, from, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, loc, "%s: %s", not_known, ty_str(cx, c->type));
    for (uint32_t i = 0; i < count; i++) {
        const Conf *met = c->subs->confs[all[i].conf];
        if (!met) return one_refuse(cx, from, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, loc, "%s: %s", not_known, ty_str(cx, c->type));
        *ONE_PUSH(cx->arena, &out->met) = met;
    }
    return true;
}

/* The runtime looks for the table that it has, or makes it. For a condition on a parameter pack it wants an array of tables. */
static bool ask_runtime(EmFn *e, const Conf *c, const char *record, bool here) {
    Conditions of;
    if (!conditions_of(e->cx, ONE_EMIT, em_type_place(e), c, &of) || !em_parts_fit(e, of.met.count + 1u, c->type)) return false;
    const uint32_t room = em_parts_open(e, of.met.count + 1u);
    if (!em_part_type(e, of.met.count, c->type, 1)) return false;
    uint32_t opened = 0;
    for (uint32_t i = 0; i < of.met.count; i++) {
        const Conf *met = of.met.items[i];
        const AbiArg tables = {.kind = ABI_ARG_WITNESS_PACK, .type = met->type, .conf = met};
        if (met->kind == CONF_PACK) {
            if (!em_part_pack(e, i, &tables, &opened)) return false;
            continue;
        }
        if (!em_witness_table(e, 0, met)) return false;
        em_store(e, 0, em_at(em_pack_above(e, opened), 8 * (int64_t)i), 8);
    }
    const EmMem parts = em_pack_above(e, opened);
    em_symbol(e, 0, record, here);
    em_load(e, 1, em_at(parts, 8 * (int64_t)of.met.count), 8);
    if (of.met.count) em_lea(e, 2, parts);
    else em_const(e, 2, 0);
    em_runtime(e, "swift_getWitnessTable");
    em_pack_close(e, opened);
    em_parts_close(e, room);
    return em_ok(e);
}

/* The symbol of a table that is used as it is, or NULL. */
static const char *whole_table(OneCx *cx, const DclConf *stated) {
    return sym_table_is_whole(cx, stated) == TY_YES ? sym_witness_table(cx, stated) : NULL;
}

/* With the elements of each array in place of the array. */
static Conditions single_tables(OneCx *cx, const Conditions *of) {
    Conditions all = {0};
    for (uint32_t i = 0; i < of->met.count; i++) {
        const Conf *met = of->met.items[i];
        const bool is_array = met->kind == CONF_PACK;
        for (uint32_t k = 0, n = is_array ? met->elem_count : 1; k < n; k++)
            *ONE_PUSH(cx->arena, &all.met) = is_array ? met->elems[k] : met;
    }
    return all;
}

/* The functions that keep a table are written without a function around, so what their names mention is asked for here. */
static bool conditions_recorded(EmFn *e, const Conf *c) {
    Conditions of;
    if (!em_type_records(e, c->type) || !conditions_of(e->cx, ONE_EMIT, em_type_place(e), c, &of)) return false;
    const Conditions all = single_tables(e->cx, &of);
    for (uint32_t i = 0; i < all.met.count; i++) {
        const Conf *met = all.met.items[i];
        while (met->kind == CONF_INHERITED) met = met->base;
        if (met->kind == CONF_CONCRETE) {
            SymLink mlink;
            if (!sym_link_data(e->cx, met->stated->type, met->stated, &mlink)) return false;
            if (mlink.defined_here && !rq_witness_table(e->cx, met->stated, em_type_place(e))) return false;
            if (!conditions_recorded(e, met)) return false;
        }
        if (met->kind == CONF_ABSTRACT) {
            Search s = {.cx = e->cx, .sig = NULL};
            const Route *r = find_route(&s, met->type, met->proto);
            if (!r || !record_opaque_route(e, r)) return false;
        }
    }
    return true;
}

static bool is_alone(const Conf *c) { return !ty_is_dependent(c->type); }

/* After the code that uses `symbol` of a conformance: a system or a library that does not have it still loads the program. */
static void may_be_missing(EmModule *em, const char *symbol) {
    char buf[256];
    const int at = me_find_sym(em->me, prefix_u(em->cx, NULL, symbol, buf, sizeof(buf)));
    if (at >= 0) em->me->syms[at].is_weak_ref = true;
}

void em_conf_may_be_missing(EmModule *em, const char *symbol) { may_be_missing(em, symbol); }

static bool declared(EmFn *e, const Conf *c) {
    const DclConf *stated = c->stated;
    SymLink link;
    if (!sym_link_data(e->cx, stated->type, stated, &link))
        return EM_NO(e, UNKNOWN, PROTOCOLS, "it is not known who defines a conformance", c->type);
    if (link.defined_here && !rq_witness_table(e->cx, stated, em_type_place(e))) return false;
    const char *table = whole_table(e->cx, stated);
    if (table) {
        em_symbol(e, 0, table, link.defined_here);
        if (link.weak_import) may_be_missing(e->em, table);
        return em_ok(e);
    }
    if (is_alone(c) && (!(c->type->flags & TY_HAS_OPAQUE) || can_cache_concrete_conf(e->em, c))) {
        const char *access = conditions_recorded(e, c) ? rq_witness_table_access(e->cx, c, em_type_place(e)) : NULL;
        if (access) em_runtime(e, access);
        return access && em_ok(e);
    }
    const char *record = sym_conformance(e->cx, stated);
    if (!record) return EM_NO(e, UNKNOWN, PROTOCOLS, "the symbol of a conformance is not known", c->type);
    if (!ask_runtime(e, c, record, link.defined_here)) return false;
    if (link.weak_import) may_be_missing(e->em, record);
    return true;
}

static bool of_itself(EmFn *e, const Conf *c) {
    const char *table = rec_table_of_itself(e->cx, c);
    if (!table) return no_route(e, ONE_WHY_UNKNOWN, c->type, c->proto);
    em_symbol(e, 0, table, false);
    return em_ok(e);
}

/* ---- The function that keeps a table ---- */

typedef struct Source { const char *symbol; bool here, call, weak; } Source;

/* Where the table of a conformance comes from that depends on nothing around. */
static bool source_of(EmModule *em, const Conf *c, SrcLoc loc, Source *out) {
    OneCx *cx = em->cx;
    SymLink link;
    while (c->kind == CONF_INHERITED) c = c->base;
    *out = (Source){0};
    if (c->kind == CONF_SELF) {
        out->symbol = rec_table_of_itself(cx, c);
    } else if (c->kind == CONF_ABSTRACT && can_cache_opaque_conf(em, c)) {
        out->call = true;
        out->symbol = rq_witness_table_access(cx, c, loc);
        out->here = true;
    } else if (c->kind == CONF_CONCRETE && is_alone(c) && sym_link_data(cx, c->stated->type, c->stated, &link)) {
        if (link.defined_here && !rq_witness_table(cx, c->stated, loc)) return false;
        const char *table = whole_table(cx, c->stated);
        out->call = !table;
        out->symbol = out->call ? rq_witness_table_access(cx, c, loc) : table;
        out->here = out->call || link.defined_here;
        out->weak = !out->call && link.weak_import;
    }
    return out->symbol || one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, loc,
                                     "where the witness table of %s for %s is", ty_str(cx, c->type), dcl_full_name(cx, c->proto));
}

bool em_conf_source(EmModule *em, const Conf *c, SrcLoc loc, const char **sym, bool *here, bool *call, bool *weak) {
    Source s;
    if (!source_of(em, c, loc, &s)) return false;
    *sym = s.symbol;
    *here = s.here;
    *call = s.call;
    *weak = s.weak;
    return true;
}

/* Emits a 64-bit integer immediate into x0. */
static void emit_const_x0(MeBuilder *me, int text, uint64_t val) {
    me_emit_u32(me, text, me_movz_x(0, (uint16_t)val));
    if (val >> 16) me_emit_u32(me, text, 0xF2A00000u | (uint32_t)((val >> 16) & 0xFFFFu) << 5);
    if (val >> 32) me_emit_u32(me, text, 0xF2C00000u | (uint32_t)((val >> 32) & 0xFFFFu) << 5);
    if (val >> 48) me_emit_u32(me, text, 0xF2E00000u | (uint32_t)((val >> 48) & 0xFFFFu) << 5);
}

static bool emit_opaque_route_code(EmModule *em, const Route *r, SrcLoc loc) {
    OneCx *cx = em->cx;
    MeBuilder *me = em->me;
    const int text = em->cg->secs.text;
    if (!r->from) {
        const Dcl *owner = r->type->as.opaque.owner;
        const Substs *subs = r->type->as.opaque.subs;
        const char *desc = sym_opaque_descriptor(cx, owner, r->type->as.opaque.index);
        SymLink link;
        if (!desc || !sym_link_data(cx, owner, NULL, &link))
            return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_OPAQUE, loc, "the record of an opaque type is not known");
        const AbiCall *words = subs && subs->sig ? keypath_words(cx, subs->sig, subs, NULL) : NULL;
        const uint32_t count = words ? words->arg_count : 0;
        const uint32_t frame = (8 * count + 15) & ~15u;
        if (frame) me_emit_u32(me, text, me_sub_imm(31, 31, frame));
        for (uint32_t i = 0; i < count; i++) {
            const AbiArg *a = &words->args[i];
            if (a->kind == ABI_ARG_METADATA && a->type) {
                const char *acc = em_type_accessor(em, a->type, loc);
                if (!acc) return false;
                emit_call_type_accessor(me, text, cx, acc);
            } else if (a->kind == ABI_ARG_WITNESS && a->conf) {
                Source src;
                if (!source_of(em, a->conf, loc, &src)) return false;
                const char *sym = obj_sym(cx, src.symbol);
                if (src.call) me_emit_bl(me, text, sym);
                else if (src.here) me_emit_adr_sym(me, text, 0, sym);
                else cg_emit_got_load_x(me, text, 0, sym);
                if (src.weak) may_be_missing(em, src.symbol);
            } else if (a->kind == ABI_ARG_GENERIC_VALUE && ty_is(a->type, TY_INTEGER)) {
                emit_const_x0(me, text, (uint64_t)a->type->as.integer);
            } else {
                return one_refuse(cx, ONE_DATA, ONE_WHY_UNSUPPORTED, ONE_CAP_OPAQUE, loc, "unsupported opaque generic arg");
            }
            me_emit_u32(me, text, me_str_x_imm(0, 31, 8 * (size_t)i));
        }
        me_emit_u32(me, text, me_add_imm(0, 31, 0));
        const char *dsym = one_printf(cx->scratch, "_%s", desc);
        if (link.defined_here) me_emit_adr_sym(me, text, 1, dsym);
        else cg_emit_got_load_x(me, text, 1, dsym);
        me_emit_u32(me, text, me_movz_x(2, (uint16_t)r->number));
        me_emit_bl(me, text, "_swift_getOpaqueTypeConformance2");
        if (frame) me_emit_u32(me, text, me_add_imm(31, 31, frame));
        return true;
    }
    if (r->entry->kind == DCL_REQ_BASE) {
        if (!emit_opaque_route_code(em, r->from, loc)) return false;
        me_emit_u32(me, text, me_ldr_x_imm(0, 0, 8 * (size_t)r->number));
        return true;
    }
    if (r->entry->kind == DCL_REQ_ASSOC_CONF) {
        const RtDecl *record = em->rt ? sym_rt_decl(cx, r->from->proto) : NULL;
        const char *first = record ? rt_symbol(em->rt, record, RT_SYM_PROTOCOL_REQS_BASE) : NULL;
        const char *req = sym_requirement(cx, r->from->proto, r->entry);
        const char *base_acc = em_type_accessor(em, r->from->type, loc);
        const char *assoc_acc = em_type_accessor(em, r->type, loc);
        SymLink link;
        if (!first || first[0] != '_' || !req || !base_acc || !assoc_acc || !sym_link_data(cx, r->from->proto, NULL, &link))
            return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, loc, "associated conformance witness");
        me_emit_u32(me, text, me_sub_imm(31, 31, 32));
        if (!emit_opaque_route_code(em, r->from, loc)) return false;
        me_emit_u32(me, text, me_str_x_imm(0, 31, 0));
        emit_call_type_accessor(me, text, cx, base_acc);
        me_emit_u32(me, text, me_str_x_imm(0, 31, 8));
        emit_call_type_accessor(me, text, cx, assoc_acc);
        me_emit_u32(me, text, me_str_x_imm(0, 31, 16));
        me_emit_u32(me, text, me_ldr_x_imm(0, 31, 0));
        me_emit_u32(me, text, me_ldr_x_imm(1, 31, 8));
        me_emit_u32(me, text, me_ldr_x_imm(2, 31, 16));
        const char *s1 = one_printf(cx->scratch, "_%s", first + 1);
        const char *s2 = one_printf(cx->scratch, "_%s", req);
        if (link.defined_here) { me_emit_adr_sym(me, text, 3, s1); me_emit_adr_sym(me, text, 4, s2); }
        else { cg_emit_got_load_x(me, text, 3, s1); cg_emit_got_load_x(me, text, 4, s2); }
        me_emit_bl(me, text, "_swift_getAssociatedConformanceWitness");
        me_emit_u32(me, text, me_add_imm(31, 31, 32));
        return true;
    }
    return false;
}

/* x0 = the table. The runtime is asked by the first call. */
bool em_write_witness_table_access(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    MeBuilder *me = em->me;
    const Conf *c = item->key.conf;
    const int text = em->cg->secs.text, data = em->cg->secs.data;
    const bool is_priv = item->link.linkage == IR_PRIVATE && is_local_sym(item->symbol);
    const char *name = is_priv ? item->symbol : one_printf(cx->arena, "_%s", item->symbol);
    const char *cache = is_priv ? unique_local_cache(cx, me, "l_owc_", item->symbol, data)
                                : unique_local_cache(cx, me, "l_wc_", NULL, data);
    enum { MOST_CONDITIONS = 500 };                         /* the frame is taken with one instruction */
    Conditions of;
    SymLink link;
    if (em->rt && em->rt->error)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, item->loc, "not tried, since the object is spoilt already");
    if (c->kind == CONF_ABSTRACT && can_cache_opaque_conf(em, c)) {
        Search s = {.cx = cx, .sig = NULL};
        const Route *r = find_route(&s, c->type, c->proto);
        uint32_t start;
        if (!em_define_symbol(em, item->loc, cache, IR_PRIVATE, data, 3, &start)) return false;
        me_emit_u64(me, data, 0);
        if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start, .end = start + 8, .symbol = cache}))
            return false;
        if (!em_define_symbol(em, item->loc, name, item->link.linkage, text, 2, &start)) return false;
        me_emit_adrp(me, text, 8, cache);
        me_emit_ldr_pageoff64(me, text, 0, 8, cache);
        me_emit_u32(me, text, 0xB4000040u);                     /* cbz x0, behind ret */
        me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
        me_emit_u32(me, text, 0xA9BF7BFDu);                     /* stp x29, x30, [sp, #-16]! */
        me_emit_u32(me, text, 0x910003FDu);                     /* mov x29, sp */
        if (!emit_opaque_route_code(em, r, item->loc)) return false;
        me_emit_adr_sym(me, text, 8, cache);
        me_emit_u32(me, text, me_stlr_x(0, 8));                 /* who sees the table sees what is in it */
        me_emit_u32(me, text, 0x910003BFu);                     /* mov sp, x29 */
        me_emit_u32(me, text, 0xA8C17BFDu);                     /* ldp x29, x30, [sp], #16 */
        me_emit_u32(me, text, 0xD65F03C0u);
        if (!me_ok(me)) return em_object_error(cx, me, item->loc);
        return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                                      .end = (uint32_t)me->secs[text].len, .symbol = name});
    }
    if (c->kind != CONF_CONCRETE || !is_alone(c))
        return one_refuse(cx, ONE_DATA, ONE_WHY_BUG, ONE_CAP_PROTOCOLS, item->loc, "a function that keeps more than one table");
    if (!conditions_of(cx, ONE_DATA, item->loc, c, &of)) return false;
    /* The words for the conditions come first, then the elements of the arrays. */
    const Conditions all = single_tables(cx, &of);
    if (of.met.count + all.met.count > MOST_CONDITIONS)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNSUPPORTED, ONE_CAP_PROTOCOLS, item->loc, "a conformance with so many conditions");
    const char *record = sym_conformance(cx, c->stated), *type = em_type_accessor(em, c->type, item->loc);
    if (!record || !type || !sym_link_data(cx, c->stated->type, c->stated, &link))
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, item->loc, "how the witness table of %s for %s is found",
                          ty_str(cx, c->type), dcl_full_name(cx, c->proto));
    Source *from = ONE_NEW_N(cx->arena, Source, all.met.count + 1u);
    for (uint32_t i = 0; i < all.met.count; i++) if (!source_of(em, all.met.items[i], item->loc, &from[i])) return false;

    uint32_t start;
    if (!em_define_symbol(em, item->loc, cache, IR_PRIVATE, data, 3, &start)) return false;
    me_emit_u64(me, data, 0);
    if (!em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = data, .start = start, .end = start + 8, .symbol = cache}))
        return false;
    if (!em_define_symbol(em, item->loc, name, item->link.linkage, text, 2, &start)) return false;
    const uint32_t frame = (8 * (of.met.count + all.met.count) + 15) & ~15u;
    me_emit_adrp(me, text, 8, cache);
    me_emit_ldr_pageoff64(me, text, 0, 8, cache);
    me_emit_u32(me, text, 0xB4000040u);                     /* cbz x0, behind ret */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    me_emit_u32(me, text, 0xA9BF7BFDu);                     /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, 0x910003FDu);                     /* mov x29, sp */
    if (frame) me_emit_u32(me, text, me_sub_imm(31, 31, frame));
    for (uint32_t i = 0, k = 0; i < of.met.count; i++) {
        const Conf *met = of.met.items[i];
        const bool is_array = met->kind == CONF_PACK;
        const uint32_t first = of.met.count + k;
        for (uint32_t n = is_array ? met->elem_count : 1; n; n--, k++) {
            const char *symbol = obj_sym(cx, from[k].symbol);
            if (from[k].call) me_emit_bl(me, text, symbol);
            else if (from[k].here) me_emit_adr_sym(me, text, 0, symbol);
            else cg_emit_got_load_x(me, text, 0, symbol);
            if (from[k].weak) may_be_missing(em, from[k].symbol);
            me_emit_u32(me, text, me_str_x_imm(0, 31, 8 * (size_t)(is_array ? of.met.count + k : i)));
        }
        if (!is_array) continue;
        me_emit_u32(me, text, me_add_imm(0, 31, 8 * first));
        me_emit_u32(me, text, me_str_x_imm(0, 31, 8 * (size_t)i));
    }
    emit_call_type_accessor(me, text, cx, type);
    me_emit_u32(me, text, me_add_imm(1, 0, 0));             /* mov x1, x0 */
    const char *symbol = one_printf(cx->scratch, "_%s", record);
    if (link.defined_here) me_emit_adr_sym(me, text, 0, symbol);
    else cg_emit_got_load_x(me, text, 0, symbol);
    if (link.weak_import) may_be_missing(em, record);
    me_emit_u32(me, text, frame ? me_add_imm(2, 31, 0) : me_movz_x(2, 0));
    me_emit_bl(me, text, "_swift_getWitnessTable");
    me_emit_adr_sym(me, text, 8, cache);
    me_emit_u32(me, text, me_stlr_x(0, 8));                 /* who sees the table sees what is in it */
    me_emit_u32(me, text, 0x910003BFu);                     /* mov sp, x29 */
    me_emit_u32(me, text, 0xA8C17BFDu);                     /* ldp x29, x30, [sp], #16 */
    me_emit_u32(me, text, 0xD65F03C0u);
    if (!me_ok(me)) return em_object_error(cx, me, item->loc);
    return em_range(em, (EmRange){.kind = EM_RANGE_CODE, .section = text, .start = start,
                                  .end = (uint32_t)me->secs[text].len, .symbol = name});
}

/* ---- All conformances ---- */

bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    OneCx *cx = e->cx;
    if (!conf || conf->flags & TY_HAS_LOWERED)
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_PROTOCOLS, em_type_place(e), "the witness table of a lowered type");
    if (!rec_has_table(cx, conf->proto)) return no_route(e, ONE_WHY_BUG, conf->type, conf->proto);
    const Ty *t = ty_reduce(cx, conf->type, e->f->generics);
    if (ty_known(t) && ty_is_dependent(t)) {
        bool found;
        if (!em_lookup_generic(e, reg, ABI_ARG_WITNESS, t, conf->proto, &found)) return false;
        if (found) return true;
    }
    if (t != conf->type && ty_conforms(cx, t, conf->proto, e->f->generics, &conf) != TY_YES)
        return no_route(e, ONE_WHY_UNKNOWN, t, conf->proto);
    const Dcl *proto = conf->proto;
    if (em_memo_take(e, t, proto, false)) {
        ev_move(e, reg, 0);
        return em_ok(e);
    }
    while (conf->kind == CONF_INHERITED) conf = conf->base;
    EmMemo *memo = em_memo_open(e, t);
    bool ok;
    switch (conf->kind) {
    case CONF_CONCRETE: ok = declared(e, conf); break;
    case CONF_ABSTRACT: ok = from_requirement(e, conf); break;
    case CONF_SELF: ok = of_itself(e, conf); break;
    default: ok = no_route(e, ONE_WHY_TODO, conf->type, conf->proto);
    }
    if (ok) em_memo_keep(e, t, proto, false);
    em_memo_close(e, memo);
    if (!ok) return false;
    ev_move(e, reg, 0);
    return em_ok(e);
}
