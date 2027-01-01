/*
 * dcl_requirements.c: what a protocol demands, and the entries of its witness tables.
 *
 * The entries: inherited protocols, conformances of associated types, associated types, functions. The first two follow
 * the minimal requirement signature, the others the source. Protocols of Objective-C and marker protocols have no witness
 * table, so they have no entry either. What repeats a requirement of an inherited protocol exactly has none.
 */
#include "dcl_lists.h"

static const Ty *self_param(OneCx *cx) {
    return ty_param(cx, 0, 0, false);
}

/* While `proto` itself is being read its closure is not there yet, so its own members come first. */
static const Dcl *assoc_in(OneCx *cx, const Dcl *proto, StrView name) {
    DclList found;
    if (!dcl_lookup(cx, proto, name, &found)) return NULL;
    for (uint32_t i = 0; i < found.count; i++) {
        if (found.items[i]->kind == DCL_ASSOC && found.items[i]->parent == proto) return found.items[i];
    }
    return NULL;
}

const GenSig *dcl_req_sig(OneCx *cx, const Dcl *proto) {
    return ty_req_sig(cx, proto);
}

/* ---- Inherited protocols ---- */

bool dl_closure(OneCx *cx, const Dcl *proto, DclList *out) {
    DlCell *c = dl_cell(cx, proto, DL_CLOSURE);
    if (dl_open(cx, c)) {
        DlOnce all = {0};
        bool known = true;
        dl_add_once(dl_arena(cx), &all, proto);
        for (uint32_t i = 0; known && i < all.list.count; i++) {
            const GenReq *reqs;
            uint32_t count;
            known = dcl_proto_reqs(cx, all.list.items[i], &reqs, &count);
            for (uint32_t k = 0; known && k < count; k++) {
                if (reqs[k].kind == GEN_CONFORMS && reqs[k].subject->kind == TY_PARAM) {
                    dl_add_once(dl_arena(cx), &all, reqs[k].proto);
                }
            }
        }
        dl_close(cx, c, known, all.list.items, all.list.count);
    }
    *out = (DclList){c->items, c->count};
    return c->state == DL_KNOWN;
}

/* ---- Requirements that repeat an inherited one ---- */

static bool is_requirement(const Dcl *d) {
    return d->kind == DCL_FUNC || d->kind == DCL_INIT || dl_is_storage(d);
}

/* It may throw less than the inherited one; nothing else may differ. *known false: cannot be told. */
static bool repeats(OneCx *cx, const Dcl *d, const Dcl *base, bool *known) {
    const uint32_t marks = DCL_F_MUTATING | DCL_F_FAILABLE | DCL_F_ASYNC | DCL_F_IUO;    /* consuming self is none */
    const GenSig *sig, *base_sig;
    if (!dl_same_name(cx, d, base, known) || ((d->flags ^ base->flags) & marks)) return false;
    if (!dcl_sig(cx, d, &sig) || !dcl_sig(cx, base, &base_sig) || !sig || !base_sig) return *known = false;
    if (sig->param_count > 1 || base_sig->param_count > 1) return false;
    const Ty *self = self_param(cx);
    const DlPut put = dl_put_into(cx, base_sig, &self, sig);
    const Ty *want = dl_put(&put, dcl_type(cx, base)), *have = dcl_type(cx, d);
    if (!want || !ty_known(have)) return *known = false;
    if (d->kind == DCL_VAR || want->kind != TY_FUNC || have->kind != TY_FUNC) return want == have;
    TyFunc f = have->as.func;
    f.thrown = want->as.func.thrown;
    return ty_func(cx, &f) == want;
}

static const Dcl *accessor_entry(OneCx *cx, const Dcl *storage, DclAcc acc, bool *known) {
    const Dcl *entries[DCL_ACC_COUNT];
    uint32_t count;
    if (!dl_entry_accessors(cx, storage, entries, &count)) *known = false;
    for (uint32_t i = 0; i < count; i++) {
        if (entries[i]->acc == acc) return entries[i];
    }
    return NULL;
}

/* Of several inherited ones with an entry of their own, a call takes that of the first protocol in signature order. */
bool dl_proto_overridden(OneCx *cx, const Dcl *d, const Dcl **out) {
    const Dcl *s = dl_storage_of(d);
    const bool is_assoc = s->kind == DCL_ASSOC;
    DclList closure;
    *out = NULL;
    if (!is_assoc && !is_requirement(s)) return true;
    if (dl_has_attr(s, "@_nonoverride")) return true;
    if (!dl_closure(cx, s->parent, &closure)) return dcl_unknown(cx, d, "an inherited protocol is not known");
    for (uint32_t i = 1; i < closure.count; i++) {
        DclList found;
        if (!dcl_lookup(cx, closure.items[i], s->name, &found)) return false;
        for (uint32_t k = 0; k < found.count; k++) {
            const Dcl *b = found.items[k], *further;
            bool known = true;
            if (b->parent != closure.items[i]) continue;            /* from an extension */
            const bool same = is_assoc ? b->kind == DCL_ASSOC : repeats(cx, s, b, &known);
            if (same && d != s) b = accessor_entry(cx, b, d->acc, &known);
            if (!known) return dcl_unknown(cx, d, "whether it repeats an inherited requirement is not known");
            if (!same || !b) continue;
            if (!dcl_overridden(cx, b, &further)) return false;
            if (!further && (!*out || dl_decl_compare(b->parent, *out) < 0)) *out = b;
        }
    }
    return true;
}

const Dcl *dl_assoc_named(OneCx *cx, const Dcl *proto, StrView name, bool *known) {
    DclList closure;
    if (!dl_closure(cx, proto, &closure)) {
        *known = false;
        return NULL;
    }
    for (uint32_t i = 0; i < closure.count; i++) {
        const Dcl *a = assoc_in(cx, closure.items[i], name), *first;
        if (!a) continue;
        return dcl_overridden(cx, a, &first) && first ? first : a;
    }
    return NULL;
}

/* ---- The entries ---- */

typedef ONE_VEC(DclReq) ReqVec;

static bool has_table(const Dcl *proto) {
    return !(proto->flags & (DCL_F_MARKER | DCL_F_OBJC));
}

static bool has_default_type(const Dcl *assoc) {
    return assoc->ast && assoc->ast->as.alias_decl.aliased_type;
}

static bool add_conformances(OneCx *cx, const Dcl *proto, const GenSig *sig, bool of_self, ReqVec *out) {
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS || (r->subject->kind == TY_PARAM) != of_self || !has_table(r->proto)) continue;
        if (of_self && r->proto == proto) continue;
        DclReq q = {.kind = of_self ? DCL_REQ_BASE : DCL_REQ_ASSOC_CONF, .subject = r->subject, .proto = r->proto};
        if (!of_self && r->subject->as.assoc.base->kind == TY_PARAM) {
            bool known = true;
            const Dcl *a = dl_assoc_named(cx, proto, r->subject->as.assoc.assoc->name, &known);
            if (!known) return false;
            q.has_default = a && has_default_type(a);
        }
        *ONE_PUSH(dl_arena(cx), out) = q;
    }
    return true;
}

/* Only the module of a resilient protocol makes a table of defaults; elsewhere an open question about them does not
 * matter. */
static bool add_members(OneCx *cx, const Dcl *proto, const DclList *members, bool assocs, ReqVec *out) {
    const bool matters = !proto->image && ((proto->flags & DCL_F_RESILIENT) ||
        (cx->options->evolution && !dcl_promises_layout(proto)));
    for (uint32_t i = 0; i < members->count; i++) {
        const Dcl *d = members->items[i], *entries[DCL_ACC_COUNT] = {d}, *base;
        uint32_t count = 1;
        bool has_default = false;
        if (assocs ? d->kind != DCL_ASSOC : !is_requirement(d)) continue;
        if (assocs) has_default = has_default_type(d);
        else if (!dl_has_default(cx, d, &has_default) && matters) return false;
        if (dl_is_storage(d) && !dl_entry_accessors(cx, d, entries, &count)) return false;
        for (uint32_t k = 0; k < count; k++) {
            if (!dcl_overridden(cx, entries[k], &base)) return false;
            if (base) continue;
            *ONE_PUSH(dl_arena(cx), out) = (DclReq){.kind = assocs ? DCL_REQ_ASSOC_TYPE : DCL_REQ_FUNC,
                                                    .decl = entries[k], .has_default = has_default};
        }
    }
    return true;
}

static bool collect_requirements(OneCx *cx, const Dcl *proto, ReqVec *out) {
    DclList members;
    if (proto->kind != DCL_PROTOCOL) return false;
    if (!has_table(proto)) return true;
    const GenSig *sig = dcl_req_sig(cx, proto);
    return sig && dcl_members(cx, proto, &members) && add_conformances(cx, proto, sig, true, out) &&
           add_conformances(cx, proto, sig, false, out) && add_members(cx, proto, &members, true, out) &&
           add_members(cx, proto, &members, false, out);
}

bool dcl_requirements(OneCx *cx, const Dcl *proto, const DclReq **out, uint32_t *count) {
    DlCell *c = dl_cell(cx, proto, DL_REQUIREMENTS);
    if (dl_open(cx, c)) {
        ReqVec reqs = {0};
        const bool known = collect_requirements(cx, proto, &reqs);
        if (!dl_close(cx, c, known, reqs.items, reqs.count)) {
            (void)dcl_unknown(cx, proto, "one of its entries is not known");
        }
    }
    *out = c->items;
    *count = c->count;
    return c->state == DL_KNOWN;
}
