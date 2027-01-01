/*
 * lw_value.c: owned and borrowed values, in registers or memory, and how a value is laid over the slots of a signature.
 *
 * A value whose type may be held as an object is loaded as soon as somebody wants it, always as a copy: memory that was
 * only borrowed could be written before the scope ends.
 */
#include "lw_flow.h"

/* lw_ownership.c */
bool lw_can_copy(LwFn *f, const Ty *lowered);
bool lw_may_take(LwFn *f, const IrValue *addr);
IrValue *lw_take(LwFn *f, IrValue *v);
LwVal lw_lend(LwFn *f, IrValue *addr);

/* Proposed for lw.h (REVIEW_BUILDERS.md, P44); these lines go when they are there. */
uint32_t lw_pack_takes(const Ty *tuple, uint32_t from, const Ty *slot);
bool lw_pack_is(const Ty *whole, const Ty *slot);
IrValue *lw_tuple_elem(LwFn *f, IrValue *tuple, uint32_t index);
IrValue *lw_pack_of_tuple(LwFn *f, IrValue *tuple, uint32_t first, const Ty *pack);
LwVal lw_own_pack(LwFn *f, IrValue *pack);
bool lw_put_pack(LwFn *f, LwVal pack, IrValue *whole, uint32_t first);

static bool address_only(LwFn *f, const Ty *lowered) {
    TlClass c = lw_class(f, lowered);
    if (!c.known) lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "it is not known how a type is held");
    return c.address_only;
}

/* Types are held as the signature around them says: a T that is a class is an object. */
const Ty *lw_lowered(LwFn *f, const Ty *formal, TlPattern pattern) {
    if (!pattern.orig && !pattern.opaque && !pattern.sig) pattern.sig = f->sig;
    return tl_lower(f->cx, formal, pattern);
}

/* ---- One value ---- */

LwVal lw_plain(IrValue *v) { return (LwVal){v, {0}}; }

LwVal lw_own(LwFn *f, IrValue *owned) {
    if (!owned) return lw_plain(NULL);
    return (LwVal){owned, owned->is_addr ? lw_push_destroy_addr(f, owned) : lw_push_destroy(f, owned)};
}

IrValue *lw_temp(LwFn *f, const Ty *lowered) {
    IrValue *addr = irb_alloc_stack(&f->b, lowered, NULL);
    lw_push_dealloc(f, addr);
    return addr;
}

IrValue *lw_forward(LwFn *f, LwVal v) {
    if (!v.v) return NULL;
    bool ours = v.cleanup.index != 0;
    if (ours) lw_cleanup_off(f, v.cleanup);
    else if (!lw_can_copy(f, v.v->ty)) return lw_take(f, v.v);
    if (!v.v->is_addr) return ours ? v.v : irb_copy(&f->b, v.v);
    if (!address_only(f, v.v->ty)) return irb_load(&f->b, v.v, ours ? IR_F_TAKE : IR_F_COPY);
    if (ours) return v.v;
    IrValue *copy = lw_temp(f, v.v->ty);
    irb_copy_addr(&f->b, v.v, copy, IR_F_INIT);
    return copy;
}

LwVal lw_copy(LwFn *f, LwVal v) {
    if (v.v && v.v->own != IR_NONE && !lw_can_copy(f, v.v->ty)) {
        lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OWNERSHIP, f->b.loc, "a value that cannot be copied is needed twice");
        return v;
    }
    v.cleanup.index = 0;                                     /* the original stays what it is */
    return lw_own(f, lw_forward(f, v));
}

static IrValue *cast_value(LwFn *f, IrOp op, IrValue *v, const Ty *to) {
    if (op != IR_CONVERT_FUNCTION_OP) return irb_cast(&f->b, op, v, to);
    return irb_inst(&f->b, op, &v, 1, &(IrAttrs){.sig = to->as.lfunc}, NULL, 0)->results[0];
}

/* The same reference, metatype, or function under another type. A cast gives on what it takes, so a value that stays
 * where it is is borrowed first. */
LwVal lw_recast(LwFn *f, LwVal v, IrOp op, const Ty *to) {
    if (!v.v || v.v->ty == to) return v;
    if (v.v->is_addr) v = lw_finish(f, v, lw_want(LW_BORROWED));
    if (v.cleanup.index) return lw_own(f, cast_value(f, op, lw_forward(f, v), to));
    IrValue *held = v.v;
    if (held->own == IR_OWNED) {
        held = irb_borrow(&f->b, held);
        lw_push_end_borrow(f, held);
    }
    return lw_plain(cast_value(f, op, held, to));
}

static const Ty *without_self(LwFn *f, const Ty *t);

static const IrSlotTy *without_self_slots(LwFn *f, const IrSlotTy *slots, uint32_t count) {
    if (!count) return NULL;
    IrSlotTy *out = ONE_NEW_N(f->cx->arena, IrSlotTy, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = slots[i];
        out[i].ty = without_self(f, slots[i].ty);
    }
    return out;
}

/* Signatures do not know dynamic Self: where code has it, they have the class. */
static const Ty *without_self(LwFn *f, const Ty *t) {
    if (!(t->flags & TY_HAS_SELF)) return t;
    if (ty_is(t, TY_SELF)) return without_self(f, t->as.inner);
    const Ty *wrapped = ty_wrapped(f->cx, t);
    if (wrapped) return ty_optional(f->cx, without_self(f, wrapped));
    if (ty_is(t, TY_LFUNC)) {
        IrSig sig = *t->as.lfunc;
        sig.params = without_self_slots(f, sig.params, sig.param_count);
        sig.results = without_self_slots(f, sig.results, sig.result_count);
        sig.yields = without_self_slots(f, sig.yields, sig.yield_count);
        sig.error = sig.error ? without_self_slots(f, sig.error, 1) : NULL;
        return ty_lfunc(f->cx, ir_sig(f->cx, &sig));
    }
    if (!ty_is(t, TY_METATYPE)) return t;
    const Ty *made = ty_metatype(f->cx, without_self(f, t->as.inner));
    return t->meta == TY_META_NONE ? made : ty_metatype_as(f->cx, made, t->meta);
}

/* Gives `v` the type `to` if they differ only in that. */
bool lw_as_self(LwFn *f, LwVal *v, const Ty *to) {
    if (!v->v || v->v->ty == to) return true;
    if (!((v->v->ty->flags | to->flags) & TY_HAS_SELF) || without_self(f, v->v->ty) != without_self(f, to)) return false;
    if (ty_is(to, TY_LFUNC)) {
        *v = lw_recast(f, *v, IR_CONVERT_FUNCTION_OP, to);
        return true;
    }
    const Ty *inner = to;
    for (const Ty *wrapped; (wrapped = ty_wrapped(f->cx, inner)) != NULL;) inner = wrapped;
    if (ty_is(inner, TY_LFUNC)) return false;
    *v = lw_recast(f, *v, ty_is(to, TY_METATYPE) ? IR_UNCHECKED_BITCAST_OP : IR_UNCHECKED_REF_CAST_OP, to);
    return true;
}

bool lw_held_as(LwFn *f, IrValue *held, const Ty *ty, LwVal *out) {
    *out = lw_plain(held);
    if (!held || held->ty == ty) return true;
    if (held->is_addr) *out = lw_own(f, lw_forward(f, *out));
    return lw_as_self(f, out, ty);
}

IrValue *lw_borrowed(LwFn *f, LwVal v) {
    if (!v.v || !v.v->is_addr || address_only(f, v.v->ty)) return v.v;
    if (!lw_can_copy(f, v.v->ty)) return lw_lend(f, v.v).v;
    return lw_own(f, lw_forward(f, v)).v;
}

void lw_put(LwFn *f, LwVal v, IrValue *into) {
    if (!v.v || v.v == into) return;
    if (!v.v->is_addr) { irb_store(&f->b, lw_forward(f, v), into, IR_F_INIT); return; }
    bool taken = v.cleanup.index != 0;
    if (!taken && !lw_can_copy(f, v.v->ty)) {
        if (!lw_may_take(f, v.v)) return;
        taken = true;
    }
    uint32_t how = IR_F_INIT | (taken ? IR_F_TAKE : 0u);
    lw_cleanup_off(f, v.cleanup);
    irb_copy_addr(&f->b, v.v, into, how);
}

LwVal lw_finish(LwFn *f, LwVal v, LwWant want) {
    switch (want.use) {
    case LW_IGNORE: lw_loosen(f, v); return lw_plain(NULL);  /* its cleanup stays and does the rest */
    case LW_INTO:
        if (v.v && v.v != want.into && v.v->ty != want.into->ty) {
            if (!lw_as_self(f, &v, want.into->ty) && (v.v->ty->flags | want.into->ty->flags) & TY_HAS_LOWERED) {
                v = lw_to_lowered(f, v, want.into->ty);      /* `[f, g]`: the array holds functions in another way */
                if (!v.v) return v;
            }
        }
        lw_put(f, v, want.into);
        return lw_plain(NULL);
    case LW_OWNED: case LW_ANY: case LW_BORROWED: break;
    }
    if (!v.v) return v;
    if (v.v->is_addr && !address_only(f, v.v->ty)) {
        if (want.use != LW_OWNED && !lw_can_copy(f, v.v->ty)) return lw_lend(f, v.v);
        return lw_own(f, lw_forward(f, v));
    }
    if (want.use == LW_OWNED && !v.cleanup.index && (v.v->is_addr || v.v->own != IR_NONE)) return lw_own(f, lw_forward(f, v));
    return v;
}

/* ---- A value and the slots of a signature ----
 * A tuple takes one slot for each element, at any depth, `()` none; but where the declaration has a T, one slot holds
 * the whole tuple, and where it has a pack, one slot holds a pack of several elements, of none, or of the only one, which is
 * no tuple then. The type of the slot tells which. */

static bool is_empty_pack(const IrSlotTy *slots, uint32_t count, uint32_t at) {
    return at < count && ty_is(slots[at].ty, TY_PACK) && !slots[at].ty->as.pack.count;
}

/* Whether slot `at` holds a pack of `*taken` elements of the tuple, from `i` on. */
static bool in_pack(const Ty *tuple, uint32_t i, const IrSlotTy *slots, uint32_t count, uint32_t at, uint32_t *taken) {
    *taken = at < count ? lw_pack_takes(tuple, i, slots[at].ty) : UINT32_MAX;
    return *taken && *taken != UINT32_MAX;
}

uint32_t lw_slot_count(const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t at) {
    if (at < count && (slots[at].ty == lowered || lw_pack_is(lowered, slots[at].ty))) return 1;
    if (!ty_is(lowered, TY_TUPLE)) return 1;
    uint32_t n = 0, taken;
    for (uint32_t i = 0; i < lowered->as.tuple.count; i++) {
        if (in_pack(lowered, i, slots, count, at + n, &taken)) { n++; i += taken - 1; continue; }
        n += lw_slot_count(lowered->as.tuple.elems[i].type, slots, count, at + n);
    }
    return n;
}

static bool misfit(LwFn *f) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "a value does not fit the parameters or results");
}

/* The address of a value whose elements packs will point to. *ours: they may be given away. With `give` they are always, so
 * that what others still have is copied. */
static IrValue *to_be_spread(LwFn *f, LwVal v, const Ty *lowered, bool give, bool *ours) {
    *ours = v.cleanup.index != 0;
    if (v.v && v.v->is_addr && (*ours || !give)) {
        if (*ours) lw_cleanup_off(f, v.cleanup);
        return v.v;
    }
    IrValue *memory = lw_temp(f, lowered);
    if (v.v) lw_put(f, v, memory);
    *ours = true;
    return memory;
}

/* A value as the only element of a pack. */
static void spread_alone(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slot, LwVal *out) {
    bool ours;
    IrValue *whole = to_be_spread(f, v, lowered, slot->conv == IR_PACK_OWNED, &ours);
    IrValue *pack = lw_pack_of_tuple(f, whole, 0, slot->ty);
    *out = ours ? lw_own_pack(f, pack) : lw_plain(pack);
}

/* A tuple of which one or more slots hold packs. It is spread from memory. */
static bool spread_packs(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
                         LwVal *out) {
    bool give = false, ours;
    for (uint32_t i = 0, n = lw_slot_count(lowered, slots, count, *at); i < n && *at + i < count; i++) {
        give |= slots[*at + i].conv == IR_PACK_OWNED;
    }
    IrValue *whole = to_be_spread(f, v, lowered, give, &ours);
    for (uint32_t i = 0, taken; i < lowered->as.tuple.count; i++) {
        if (in_pack(lowered, i, slots, count, *at, &taken)) {
            IrValue *pack = lw_pack_of_tuple(f, whole, i, slots[*at].ty);
            out[(*at)++] = ours ? lw_own_pack(f, pack) : lw_plain(pack);
            i += taken - 1;
            continue;
        }
        IrValue *part = lw_tuple_elem(f, whole, i);
        if (!lw_spread(f, ours ? lw_own(f, part) : lw_plain(part), part->ty, slots, count, at, out)) return false;
    }
    return true;
}

static bool has_pack(const Ty *tuple, const IrSlotTy *slots, uint32_t count, uint32_t at) {
    for (uint32_t i = 0; i < tuple->as.tuple.count; i++) {
        if (at < count && ty_is(slots[at].ty, TY_PACK)) return true;
        at += lw_slot_count(tuple->as.tuple.elems[i].type, slots, count, at);
    }
    return is_empty_pack(slots, count, at);
}

/* The elements take over the ownership of the tuple. */
static void split(LwFn *f, LwVal v, LwVal *elems, uint32_t count) {
    bool ours = v.cleanup.index != 0;
    if (ours) lw_cleanup_off(f, v.cleanup);
    if (ours && !v.v->is_addr) {
        IrValue *const *parts = irb_destructure(&f->b, v.v, &count);
        for (uint32_t i = 0; i < count; i++) elems[i] = lw_own(f, parts[i]);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        IrValue *part = irb_elem(&f->b, v.v, i);
        elems[i] = ours ? lw_own(f, part) : lw_plain(part);
    }
}

static void spread_nothing(LwFn *f, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out) {
    for (; is_empty_pack(slots, count, *at); ++*at) out[*at] = lw_own_pack(f, lw_pack_of_tuple(f, NULL, 0, slots[*at].ty));
}

static bool spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out) {
    if (*at < count && slots[*at].ty == lowered) { out[(*at)++] = v; return true; }
    if (*at < count && lw_pack_is(lowered, slots[*at].ty)) {
        spread_alone(f, v, lowered, &slots[*at], &out[*at]);
        ++*at;
        return true;
    }
    if (!ty_is(lowered, TY_TUPLE)) {
        if (*at >= count || !v.v || !lw_as_self(f, &v, slots[*at].ty)) return misfit(f);
        out[(*at)++] = v;
        return true;
    }
    uint32_t n = lowered->as.tuple.count;
    if (!n) return true;
    if (!v.v) return misfit(f);
    if (has_pack(lowered, slots, count, *at)) return spread_packs(f, v, lowered, slots, count, at, out);
    LwVal *elems = ONE_NEW_N(f->cx->arena, LwVal, n);
    split(f, v, elems, n);
    for (uint32_t i = 0; i < n; i++) {
        if (!lw_spread(f, elems[i], lowered->as.tuple.elems[i].type, slots, count, at, out)) return false;
    }
    return true;
}

/* All slots up to `count` belong to the value, or to values behind it. */
bool lw_spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out) {
    spread_nothing(f, slots, count, at, out);
    if (!spread(f, v, lowered, slots, count, at, out)) return false;
    spread_nothing(f, slots, count, at, out);
    return true;
}

static LwVal join(LwFn *f, const LwVal *elems, const Ty *lowered) {
    uint32_t n = lowered->as.tuple.count;
    if (address_only(f, lowered)) {
        IrValue *whole = lw_temp(f, lowered);
        for (uint32_t i = 0; i < n; i++) lw_put(f, elems[i], irb_elem(&f->b, whole, i));
        return lw_own(f, whole);
    }
    IrValue **parts = ONE_NEW_N(f->cx->arena, IrValue *, n + 1);
    for (uint32_t i = 0; i < n; i++) {
        parts[i] = lw_forward(f, elems[i]);
        if (!parts[i]) parts[i] = irb_tuple(&f->b, lowered->as.tuple.elems[i].type, NULL, 0);
    }
    return lw_own(f, irb_tuple(&f->b, lowered, parts, n));
}

/* The way back of spread_packs. */
static bool gather_packs(LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
                         LwVal *out) {
    IrValue *whole = lw_temp(f, lowered);
    for (uint32_t i = 0, taken; i < lowered->as.tuple.count; i++) {
        LwVal part;
        while (is_empty_pack(slots, count, *at)) ++*at;
        if (in_pack(lowered, i, slots, count, *at, &taken)) {
            if (!lw_put_pack(f, parts[(*at)++], whole, i)) return false;
            i += taken - 1;
            continue;
        }
        if (!lw_gather(f, parts, lowered->as.tuple.elems[i].type, slots, count, at, &part)) return false;
        lw_put(f, part, lw_tuple_elem(f, whole, i));
    }
    while (is_empty_pack(slots, count, *at)) ++*at;
    *out = lw_own(f, whole);
    return true;
}

/* The way back: one value out of the parts in the slots. `()` that takes no slot stays empty. */
bool lw_gather(LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
               LwVal *out) {
    *out = lw_plain(NULL);
    if (*at < count && slots[*at].ty == lowered) { *out = parts[(*at)++]; return true; }
    if (*at < count && lw_pack_is(lowered, slots[*at].ty)) {
        IrValue *memory = lw_temp(f, lowered);
        if (!lw_put_pack(f, parts[(*at)++], memory, 0)) return false;
        *out = lw_own(f, memory);
        return true;
    }
    if (!ty_is(lowered, TY_TUPLE)) {
        if (*at >= count || !parts[*at].v) return misfit(f);
        *out = parts[(*at)++];
        return lw_as_self(f, out, lowered) || misfit(f);
    }
    uint32_t n = lowered->as.tuple.count;
    if (!n) return true;
    if (has_pack(lowered, slots, count, *at)) return gather_packs(f, parts, lowered, slots, count, at, out);
    LwVal *elems = ONE_NEW_N(f->cx->arena, LwVal, n);
    for (uint32_t i = 0; i < n; i++) {
        if (!lw_gather(f, parts, lowered->as.tuple.elems[i].type, slots, count, at, &elems[i])) return false;
    }
    *out = join(f, elems, lowered);
    return true;
}
