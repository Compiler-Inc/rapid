/*
 * ir_sig.c: lowered signatures: interning and substitution. Their text is in ir_print.c and ir_parse.c.
 */
#include "ir_priv.h"
#include "one_abi.h"

/* An interned signature. The name is kept because ir_print_sig has no context to ask for it. */
typedef struct SigNode {
    IrSig sig;
    const char *proto_name;
} SigNode;

struct IrSigTable {                    /* OneModule.sigs, in the module's arena; made on first use */
    const IrSig **slots;               /* open addressing */
    uint64_t *hashes;
    uint32_t count, cap;
    IrMap substituted;                 /* (sig, subs, in) -> IrSig */
};

static struct IrSigTable *table_of(OneCx *cx) {
    OneModule *m = cx->module;
    if (!m->sigs) m->sigs = ONE_NEW(m->arena, struct IrSigTable);
    return m->sigs;
}

static uint64_t hash_slots(uint64_t h, const IrSlotTy *s, uint32_t count) {
    h = ir_hash_mix(h, count);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t bits = (uint64_t)s[i].conv << 2 | (uint64_t)s[i].isolated << 1 | (uint64_t)s[i].sending;
        h = ir_hash_mix(ir_hash_mix(h, (uint64_t)(uintptr_t)s[i].ty), bits);
    }
    return h;
}

static uint64_t sig_bits(const IrSig *s) {
    return (uint64_t)s->rep << 9 | (uint64_t)s->coro << 7 | (uint64_t)s->async << 6 | (uint64_t)s->sendable << 5 |
           (uint64_t)s->noescape << 4 | (uint64_t)s->pseudogeneric << 3 | (uint64_t)s->erased_iso << 2 |
           (uint64_t)s->caller_iso << 1 | (uint64_t)(s->error != NULL);
}

/* ---- What C adds: compared by content ---- */

static bool is_plain_slot(const AbiForeignSlot *s) { return s->kind == ABI_F_AUTO && !s->member_count; }
/* A record that says nothing is the same as none. */
static bool says_nothing(const AbiForeign *f, uint32_t params) {
    if (f->variadic || f->fixed_args || !is_plain_slot(&f->result)) return false;
    for (uint32_t i = 0; f->params && i < params; i++) if (!is_plain_slot(&f->params[i])) return false;
    return true;
}

static uint64_t hash_foreign_slot(uint64_t h, const AbiForeignSlot *s) {
    h = ir_hash_mix(h, (uint64_t)s->kind << 32 | s->member_count);
    for (uint32_t i = 0; i < s->member_count; i++) {
        const AbiPiece *p = &s->members[i];
        h = ir_hash_mix(h, (uint64_t)p->offset << 32 | (uint64_t)p->size << 24 | (uint64_t)p->width << 16 |
                               (uint64_t)p->bits << 8 | (uint64_t)p->cls << 2 | (uint64_t)p->sign_extend << 1 |
                               (uint64_t)p->zero_extend);
    }
    return h;
}
static uint64_t hash_foreign(uint64_t h, const AbiForeign *f, uint32_t params) {
    static const AbiForeignSlot plain;
    h = ir_hash_mix(h, (uint64_t)f->fixed_args << 1 | (uint64_t)f->variadic);
    for (uint32_t i = 0; i < params; i++) h = hash_foreign_slot(h, f->params ? &f->params[i] : &plain);
    return hash_foreign_slot(h, &f->result);
}

static bool same_foreign_slot(const AbiForeignSlot *a, const AbiForeignSlot *b) {
    if (a->kind != b->kind || a->member_count != b->member_count) return false;
    for (uint32_t i = 0; i < a->member_count; i++) {
        const AbiPiece *p = &a->members[i], *q = &b->members[i];
        if (p->offset != q->offset || p->size != q->size || p->width != q->width || p->bits != q->bits ||
            p->cls != q->cls || p->sign_extend != q->sign_extend || p->zero_extend != q->zero_extend) {
            return false;
        }
    }
    return true;
}
static bool same_foreign(const AbiForeign *a, const AbiForeign *b, uint32_t params) {
    static const AbiForeignSlot plain;
    if (a == b) return true;
    if (!a || !b || a->fixed_args != b->fixed_args || a->variadic != b->variadic) return false;
    for (uint32_t i = 0; i < params; i++) {
        if (!same_foreign_slot(a->params ? &a->params[i] : &plain, b->params ? &b->params[i] : &plain)) return false;
    }
    return same_foreign_slot(&a->result, &b->result);
}

static AbiForeignSlot copy_foreign_slot(Arena *arena, const AbiForeignSlot *s) {
    AbiForeignSlot copy = *s;
    if (!s->member_count) { copy.members = NULL; return copy; }
    AbiPiece *members = ONE_NEW_N(arena, AbiPiece, s->member_count);
    memcpy(members, s->members, s->member_count * sizeof *members);
    copy.members = members;
    return copy;
}
static const AbiForeign *copy_foreign(Arena *arena, const AbiForeign *f, uint32_t params) {
    AbiForeign *copy = ONE_NEW(arena, AbiForeign);
    *copy = *f;
    copy->result = copy_foreign_slot(arena, &f->result);
    if (f->params && params) {
        AbiForeignSlot *slots = ONE_NEW_N(arena, AbiForeignSlot, params);
        for (uint32_t i = 0; i < params; i++) slots[i] = copy_foreign_slot(arena, &f->params[i]);
        copy->params = slots;
    }
    return copy;
}

/* ---- Interning ---- */

static uint64_t hash_sig(const IrSig *s) {
    uint64_t h = ir_hash_mix(sig_bits(s), (uint64_t)(uintptr_t)s->generics);
    h = ir_hash_mix(h, (uint64_t)(uintptr_t)s->witness_proto);
    if (s->foreign) h = hash_foreign(h, s->foreign, s->param_count);
    h = hash_slots(h, s->params, s->param_count);
    h = hash_slots(h, s->results, s->result_count);
    h = hash_slots(h, s->yields, s->yield_count);
    return s->error ? hash_slots(h, s->error, 1) : h;
}

static bool same_slots(const IrSlotTy *a, const IrSlotTy *b, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (a[i].ty != b[i].ty || a[i].conv != b[i].conv || a[i].isolated != b[i].isolated ||
            a[i].sending != b[i].sending) {
            return false;
        }
    }
    return true;
}

static bool same_sig(const IrSig *a, const IrSig *b) {
    return sig_bits(a) == sig_bits(b) && a->generics == b->generics && a->param_count == b->param_count &&
           a->result_count == b->result_count && a->yield_count == b->yield_count &&
           a->witness_proto == b->witness_proto && same_foreign(a->foreign, b->foreign, a->param_count) &&
           same_slots(a->params, b->params, a->param_count) && same_slots(a->results, b->results, a->result_count) &&
           same_slots(a->yields, b->yields, a->yield_count) && (!a->error || same_slots(a->error, b->error, 1));
}

static uint32_t find_place(const struct IrSigTable *t, const IrSig *sig, uint64_t hash) {
    uint32_t at = (uint32_t)hash & (t->cap - 1);
    while (t->slots[at] && (t->hashes[at] != hash || !same_sig(t->slots[at], sig))) at = (at + 1) & (t->cap - 1);
    return at;
}

static void grow_table(Arena *arena, struct IrSigTable *t) {
    struct IrSigTable old = *t;
    t->cap = old.cap ? old.cap * 2 : 256;
    t->slots = ONE_NEW_N(arena, const IrSig *, t->cap);
    t->hashes = ONE_NEW_N(arena, uint64_t, t->cap);
    for (uint32_t i = 0; i < old.cap; i++) {
        if (!old.slots[i]) continue;
        uint32_t at = (uint32_t)old.hashes[i] & (t->cap - 1);
        while (t->slots[at]) at = (at + 1) & (t->cap - 1);
        t->slots[at] = old.slots[i];
        t->hashes[at] = old.hashes[i];
    }
}

static const IrSlotTy *copy_slots(Arena *arena, const IrSlotTy *s, uint32_t count) {
    if (!count) return NULL;
    IrSlotTy *copy = ONE_NEW_N(arena, IrSlotTy, count);
    memcpy(copy, s, count * sizeof *s);
    return copy;
}

static const char *proto_name(OneCx *cx, const Dcl *proto) {
    const char *full = dcl_full_name(cx, proto);
    return one_printf(cx->module->arena, "%s", full ? full : "");
}

const IrSig *ir_sig(OneCx *cx, const IrSig *given) {
    IrSig said = *given;
    const IrSig *sig = &said;
    if (said.foreign && says_nothing(said.foreign, said.param_count)) said.foreign = NULL;
    struct IrSigTable *t = table_of(cx);
    Arena *arena = cx->module->arena;
    if (t->count * 2 >= t->cap) grow_table(arena, t);
    uint64_t hash = hash_sig(sig);
    uint32_t at = find_place(t, sig, hash);
    if (t->slots[at]) return t->slots[at];

    SigNode *node = ONE_NEW(arena, SigNode);
    IrSig *made = &node->sig;
    if (sig->witness_proto) node->proto_name = proto_name(cx, sig->witness_proto);
    *made = *sig;
    made->params = copy_slots(arena, sig->params, sig->param_count);
    made->results = copy_slots(arena, sig->results, sig->result_count);
    made->yields = copy_slots(arena, sig->yields, sig->yield_count);
    made->error = sig->error ? copy_slots(arena, sig->error, 1) : NULL;
    made->foreign = sig->foreign ? copy_foreign(arena, sig->foreign, sig->param_count) : NULL;
    made->id = t->count++;
    t->slots[at] = made;
    t->hashes[at] = hash;
    return made;
}

const char *ir_sig_proto_name(const IrSig *sig) {
    return sig->witness_proto ? ((const SigNode *)(const void *)sig)->proto_name : NULL;
}

static bool same_behind_each(OneCx *cx, const Ty *const *declared, const Ty *const *real, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) if (!ir_same_behind(cx, declared[i], real[i])) return false;
    return true;
}
bool ir_same_behind(OneCx *cx, const Ty *declared, const Ty *real) {
    if (declared == real) return true;
    if (!declared || !real || !(declared->flags & TY_HAS_OPAQUE)) return false;
    if (declared->kind == TY_OPAQUE) {
        const Ty *behind = dcl_opaque_underlying(cx, declared->as.opaque.owner, declared->as.opaque.index);
        const Substs *subs = declared->as.opaque.subs;
        return behind && ir_same_behind(cx, subs ? ty_subst(cx, behind, subs, NULL) : behind, real);
    }
    if (declared->kind != real->kind) return false;
    if (declared->kind == TY_NOMINAL) {
        return declared->as.nominal.decl == real->as.nominal.decl &&
               declared->as.nominal.arg_count == real->as.nominal.arg_count &&
               same_behind_each(cx, declared->as.nominal.args, real->as.nominal.args, real->as.nominal.arg_count);
    }
    if (declared->kind != TY_TUPLE || declared->as.tuple.count != real->as.tuple.count) return false;
    for (uint32_t i = 0; i < real->as.tuple.count; i++) {
        const TyElem *a = &declared->as.tuple.elems[i], *b = &real->as.tuple.elems[i];
        if (!sv_eq(a->label, b->label) || !ir_same_behind(cx, a->type, b->type)) return false;
    }
    return true;
}

uint32_t ir_sig_indirect_results(const IrSig *sig) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < sig->result_count; i++) n += ir_conv_is_addr(sig->results[i].conv) ? 1 : 0;
    return n;
}

/* ---- Substitution ---- */

typedef struct Sub {
    OneCx *cx;
    const Substs *subs;
    const GenSig *in;
} Sub;

/* The caller sees a T as something abstract, so what takes the place of T is lowered for the most general pattern. */
static const Ty *lower_replaced(const Sub *s, const Ty *t) {
    if (!t || (t->flags & TY_HAS_LOWERED)) return t;
    return tl_lower(s->cx, t, tl_opaque());
}

/* Tuples and packs with expansions can get any number of elements. Those that were lowered before stay as they are. */
static const Ty *subst_expansions(const Sub *s, const Ty *t, Arena *scratch) {
    const Ty *whole = ty_subst(s->cx, t, s->subs, s->in);
    if (ty_is(whole, TY_TUPLE)) {
        uint32_t count = whole->as.tuple.count;
        TyElem *elems = ONE_NEW_N(scratch, TyElem, count ? count : 1);
        for (uint32_t i = 0; i < count; i++) {
            elems[i] = whole->as.tuple.elems[i];
            elems[i].type = lower_replaced(s, elems[i].type);
        }
        return ty_tuple(s->cx, elems, count);
    }
    if (ty_is(whole, TY_PACK)) {
        uint32_t count = whole->as.pack.count;
        const Ty **elems = ONE_NEW_N(scratch, const Ty *, count ? count : 1);
        for (uint32_t i = 0; i < count; i++) elems[i] = lower_replaced(s, whole->as.pack.elems[i]);
        return ty_pack(s->cx, elems, count);
    }
    return lower_replaced(s, whole);
}

/* Function types and representations are changed by lowering at the top and inside tuples and Optional, nowhere else
 * (ty.h). So only there does a replaced parameter have to be lowered; other arguments stay formal. */
static const Ty *subst_lowered(const Sub *s, const Ty *t) {
    OneCx *cx = s->cx;
    if (!t || !(t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK))) return t;
    switch (t->kind) {
    case TY_PARAM:
    case TY_ASSOC:
        return lower_replaced(s, ty_subst(cx, t, s->subs, s->in));
    case TY_LFUNC: {
        const IrSig *inner = ir_sig_subst(cx, t->as.lfunc, s->subs, s->in);
        return inner ? ty_lfunc(cx, inner) : NULL;
    }
    case TY_PACK:
        return subst_expansions(s, t, cx->arena);
    case TY_TUPLE: {
        if (t->flags & TY_HAS_PACK) return subst_expansions(s, t, cx->arena);
        TyElem *elems = ONE_NEW_N(cx->arena, TyElem, t->as.tuple.count);
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            elems[i] = t->as.tuple.elems[i];
            elems[i].type = subst_lowered(s, elems[i].type);
            if (!elems[i].type) return NULL;
        }
        return ty_tuple(cx, elems, t->as.tuple.count);
    }
    default: {
        const Ty *wrapped = ty_wrapped(cx, t);
        if (!wrapped) return ty_subst(cx, t, s->subs, s->in);
        wrapped = subst_lowered(s, wrapped);
        return wrapped ? ty_optional(cx, wrapped) : NULL;
    }
    }
}

const Ty *ir_subst_lowered(OneCx *cx, const Ty *ty, const Substs *subs, const GenSig *in) {
    return subs ? subst_lowered(&(Sub){cx, subs, in}, ty) : ty;
}

static const IrSlotTy *subst_slots(const Sub *s, const IrSlotTy *slots, uint32_t count, bool *known) {
    if (!count) return NULL;
    IrSlotTy *out = ONE_NEW_N(s->cx->arena, IrSlotTy, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = slots[i];
        out[i].ty = subst_lowered(s, slots[i].ty);
        if (!ty_known(out[i].ty)) *known = false;
    }
    return out;
}

const IrSig *ir_sig_subst(OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in) {
    if (!subs) {
        if (!sig->generics) return sig;
        one_refuse(cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_GENERIC_FUNCS, one_no_loc(),
                   "a generic function is called without substitutions");
        return NULL;
    }
    struct IrSigTable *t = table_of(cx);
    const uint64_t *known = ir_map_at(cx->module->arena, &t->substituted, sig, subs, in);
    if (*known) return (const IrSig *)(uintptr_t)*known;

    const Sub s = {cx, subs, in};
    bool all_known = true;
    IrSig out = *sig;
    out.generics = NULL;
    out.params = subst_slots(&s, sig->params, sig->param_count, &all_known);
    out.results = subst_slots(&s, sig->results, sig->result_count, &all_known);
    out.yields = subst_slots(&s, sig->yields, sig->yield_count, &all_known);
    out.error = sig->error ? subst_slots(&s, sig->error, 1, &all_known) : NULL;
    if (!all_known) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_GENERIC_FUNCS, one_no_loc(),
                   "a type in the signature of a called function is not known");
        return NULL;
    }
    const IrSig *made = ir_sig(cx, &out);
    *ir_map_at(cx->module->arena, &t->substituted, sig, subs, in) = (uint64_t)(uintptr_t)made;
    return made;
}
