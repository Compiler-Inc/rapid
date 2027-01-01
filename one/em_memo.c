/* em_memo.c: see em_memo.h. */
#include "em_memo.h"

struct EmMemoEntry {
    const Ty *type;
    const Dcl *proto;               /* NULL: metadata */
    bool exists;                    /* metadata that may not be complete */
};

typedef struct EmMemoFull {
    EmMemo base;
    uint32_t *buckets;              /* 0 = empty, else entry index + 1 */
    uint32_t bucket_mask;
    uint32_t frame_pad;             /* outgoing-arg reservation below memo slots for block memos */
} EmMemoFull;

/* Room ceiling prevents runaway stack frames on pathological recursive types.
 * Block memos cap at 4094 words so every slot fits in one unsigned scaled ldr/str on ARM64. */
enum { SHALLOW = 2, MAX_UNIQUE = 4096, MAX_BLOCK_ROOM = 4094 };

typedef struct SeenSet {
    Arena *arena;
    const Ty **slots;
    uint32_t mask, count;
} SeenSet;

static uint64_t hash_ptr(const void *p) {
    uint64_t h = (uint64_t)(uintptr_t)p;
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}

static uint64_t hash_entry(const Ty *t, const Dcl *proto) {
    return hash_ptr(t) ^ (hash_ptr(proto) * 0x9e3779b97f4a7c15ull);
}

/* Returns true if newly inserted, false if already seen. */
static bool seen_add(SeenSet *s, const Ty *t) {
    if (!s->slots || s->count * 2u >= s->mask + 1u) {
        const uint32_t old_cap = s->slots ? s->mask + 1u : 0u;
        const uint32_t new_cap = old_cap ? old_cap * 2u : 64u;
        const Ty **old = s->slots;
        s->slots = ONE_NEW_N(s->arena, const Ty *, new_cap);
        s->mask = new_cap - 1u;
        for (uint32_t i = 0; i < old_cap; i++) {
            if (!old[i]) continue;
            uint32_t at = (uint32_t)hash_ptr(old[i]) & s->mask;
            while (s->slots[at]) at = (at + 1u) & s->mask;
            s->slots[at] = old[i];
        }
    }
    uint32_t at = (uint32_t)hash_ptr(t) & s->mask;
    while (s->slots[at]) {
        if (s->slots[at] == t) return false;
        at = (at + 1u) & s->mask;
    }
    s->slots[at] = t;
    s->count++;
    return true;
}

/* All else is one instruction or one call away. */
static bool is_composed(const Ty *t) {
    if (!ty_is_dependent(t) && !(t->flags & TY_HAS_OPAQUE)) return false;
    return t->kind == TY_OPAQUE || t->kind == TY_ASSOC || t->kind == TY_TUPLE || t->kind == TY_FUNC ||
           (t->kind == TY_NOMINAL && t->as.nominal.arg_count);
}

static uint32_t count_parts(SeenSet *seen, const Ty *t, uint32_t depth, uint32_t *deepest, bool *has_dup, uint32_t n) {
    if (!t || n >= MAX_UNIQUE) return n;
    if (depth > *deepest) *deepest = depth;
    if (is_composed(t) && !seen_add(seen, t)) {
        *has_dup = true;
        return n;
    }
    switch (t->kind) {
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++)
            n = count_parts(seen, t->as.nominal.args[i], depth + 1, deepest, has_dup, n);
        return n + (t->as.nominal.arg_count != 0);
    case TY_OPAQUE: {
        const Substs *subs = t->as.opaque.subs;
        for (uint32_t i = 0; subs && subs->sig && i < subs->sig->param_count; i++)
            n = count_parts(seen, subs->types[i], depth + 1, deepest, has_dup, n);
        return n + 1;
    }
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            n = count_parts(seen, t->as.tuple.elems[i].type, depth, deepest, has_dup, n);
        return n + 1;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++)
            n = count_parts(seen, t->as.func.params[i].type, depth + 1, deepest, has_dup, n);
        n = count_parts(seen, t->as.func.result, depth + 1, deepest, has_dup, n);
        n = count_parts(seen, t->as.func.thrown, depth + 1, deepest, has_dup, n);
        n = count_parts(seen, t->as.func.global_actor, depth + 1, deepest, has_dup, n);
        return n + 1;
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.req_count; i++)
            n = count_parts(seen, t->as.exist.reqs[i].type, depth + 1, deepest, has_dup, n);
        return count_parts(seen, t->as.exist.superclass, depth + 1, deepest, has_dup, n);
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++)
            n = count_parts(seen, t->as.pack.elems[i], depth, deepest, has_dup, n);
        return n;
    case TY_ASSOC: return count_parts(seen, t->as.assoc.base, depth + 1, deepest, has_dup, n) + 1;
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION:
        return count_parts(seen, t->as.inner, depth, deepest, has_dup, n);
    default: return n;
    }
}

static EmMemoFull *usable(const EmFn *e) {
    EmMemo *memo = e->state->memo;
    return memo && !memo->outside.count ? (EmMemoFull *)memo : NULL;
}

static EmMem place(const EmMemo *memo, uint32_t entry) { return (EmMem){31, (int64_t)memo->depth + 8 * (int64_t)entry}; }

static EmMemo *alloc_memo(EmFn *e, uint32_t room, uint32_t frame_pad) {
    EmMemoFull *full = ONE_NEW(e->cx->arena, EmMemoFull);
    EmMemo *memo = &full->base;
    memo->room = room;
    memo->depth = frame_pad;
    full->frame_pad = frame_pad;
    memo->entries = ONE_NEW_N(e->cx->arena, EmMemoEntry, memo->room);
    uint32_t bcap = 16;
    while (bcap < memo->room * 2u) bcap *= 2u;
    full->buckets = ONE_NEW_N(e->cx->arena, uint32_t, bcap);
    full->bucket_mask = bcap - 1u;
    em_adjust_sp(e, frame_pad + 8u * memo->room, true);
    e->state->memo = memo;
    return memo;
}

EmMemo *em_memo_open(EmFn *e, const Ty *t) {
    uint32_t deepest = 0;
    bool has_dup = false;
    if (e->state->memo || !is_composed(t)) return NULL;
    SeenSet seen = {.arena = e->cx->scratch};
    uint32_t parts = count_parts(&seen, t, 0, &deepest, &has_dup, 0);
    if (!parts || (deepest <= SHALLOW && !has_dup)) return NULL;
    if (parts > MAX_UNIQUE) parts = MAX_UNIQUE;
    return alloc_memo(e, 2u * parts, 0u);                   /* metadata and a table of each; even, as sp wants it */
}

void em_memo_close(EmFn *e, EmMemo *memo) {
    if (!memo) return;
    e->state->memo = NULL;
    em_adjust_sp(e, ((const EmMemoFull *)memo)->frame_pad + 8u * memo->room, false);
}

/* True if em_value_op's count_enum could branch around a noncopyable deinit calling em_metadata. */
static bool may_branch_deinit(EmFn *e, const Ty *t, bool in_enum, uint32_t depth) {
    if (!t) return false;
    if (depth > 16u) return true;
    const TlInfo *info = tl_info(e->cx, t, e->f->generics);
    if (!info || !info->is.known) return true;
    if (info->is.trivial || info->is.address_only) return false;
    if (t->kind == TY_EXIST) return false;
    if (t->kind == TY_NOMINAL) {
        const Dcl *d = ty_decl(t);
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) return false;
        if (in_enum && (d->flags & DCL_F_NONCOPYABLE)) return true;
        if (d->kind == DCL_ENUM) {
            const TlEnum *en = tl_enum(e->cx, t, e->f->generics);
            if (!en) return true;
            for (uint32_t k = 0; k < en->case_count; k++)
                if (may_branch_deinit(e, en->cases[k].payload, true, depth + 1u)) return true;
            return false;
        }
    }
    if (t->kind == TY_NOMINAL || t->kind == TY_TUPLE) {
        const Ty *const *types;
        uint32_t count;
        if (!tl_parts(e->cx, t, e->f->generics, &types, &count)) return true;
        for (uint32_t k = 0; k < count; k++)
            if (may_branch_deinit(e, types[k], in_enum, depth + 1u)) return true;
    }
    return false;
}

bool em_memo_is_barrier(EmFn *e, const IrInst *i) {
    if (!i) return true;
    if ((ir_op_info[i->op].flags & IR_OPF_TERM) != 0) return true;
    if (i->op == IR_APPLY_OP) {
        const IrInst *ret = i->next;
        while (ret && em_tail_noop_op(ret->op)) ret = ret->next;
        if (ret && ret->op == IR_RETURN_OP && !ret->next) return true;
    }
    switch (i->op) {
    case IR_OPEN_PACK_ELEMENT_OP:
    case IR_ALLOC_PACK_OP:
    case IR_DEALLOC_PACK_OP:
    case IR_PACK_ELEMENT_GET_OP:
    case IR_PACK_ELEMENT_SET_OP:
    case IR_TUPLE_PACK_ELEMENT_ADDR_OP:
    case IR_PACK_LENGTH_OP:
        return true;
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
        return i->operand_count && may_branch_deinit(e, i->operands[0]->ty, false, 0u);
    case IR_LOAD_OP:
        return !(i->at.flags & IR_F_TRIVIAL) && i->result_count && may_branch_deinit(e, i->results[0]->ty, false, 0u);
    case IR_STORE_OP:
        return !(i->at.flags & IR_F_TRIVIAL) && i->operand_count && may_branch_deinit(e, i->operands[0]->ty, false, 0u);
    default:
        return false;
    }
}

typedef struct BlockScan {
    EmFn *e;
    SeenSet seen;
    uint32_t parts;
    uint32_t confs;
    uint32_t lookups;
    uint32_t deepest;
    bool has_dup;
    bool has_call;
} BlockScan;

static void scan_ty(BlockScan *s, const Ty *t) {
    if (!t) return;
    if (t->flags & TY_HAS_LOWERED) {
        t = tl_layout_type(s->e->cx, t);
        if (!ty_known(t)) return;
    }
    t = ty_reduce(s->e->cx, t, s->e->f->generics);
    if (!ty_known(t) || !is_composed(t)) return;
    s->lookups++;
    s->parts = count_parts(&s->seen, t, 0, &s->deepest, &s->has_dup, s->parts);
}

static void scan_subs(BlockScan *s, const Substs *subs) {
    for (uint32_t k = 0; subs && subs->sig && k < subs->sig->param_count; k++)
        scan_ty(s, subs->types[k]);
}

static void scan_confs(BlockScan *s, const Conf *const *confs, uint32_t count) {
    for (uint32_t k = 0; k < count; k++) {
        if (!confs[k]) continue;
        const Ty *t = confs[k]->type;
        if (!t || (t->flags & TY_HAS_LOWERED)) continue;
        t = ty_reduce(s->e->cx, t, s->e->f->generics);
        if (!ty_known(t) || !is_composed(t)) continue;
        s->confs++;
        s->lookups++;
        s->parts = count_parts(&s->seen, t, 0, &s->deepest, &s->has_dup, s->parts);
    }
}

static void scan_inst(BlockScan *s, const IrInst *i) {
    switch (i->op) {
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
        if (i->operand_count) scan_ty(s, i->operands[0]->ty);
        break;
    case IR_STORE_OP:
        if (!(i->at.flags & IR_F_TRIVIAL) && i->operand_count) scan_ty(s, i->operands[0]->ty);
        break;
    case IR_LOAD_OP:
        if (!(i->at.flags & IR_F_TRIVIAL) && i->result_count) scan_ty(s, i->results[0]->ty);
        break;
    case IR_APPLY_OP:
    case IR_BEGIN_APPLY_OP:
        s->has_call = true;
        scan_subs(s, i->at.subs);
        scan_confs(s, i->at.confs, i->at.conf_count);
        break;
    case IR_PARTIAL_APPLY_OP:
        scan_subs(s, i->at.subs);
        scan_confs(s, i->at.confs, i->at.conf_count);
        break;
    case IR_BUILTIN_OP:
        scan_subs(s, i->at.subs);
        break;
    case IR_INIT_EXISTENTIAL_ADDR_OP:
    case IR_INIT_EXISTENTIAL_REF_OP:
    case IR_INIT_EXISTENTIAL_META_OP:
    case IR_ALLOC_ERROR_BOX_OP:
    case IR_WITNESS_METHOD_OP:
    case IR_METATYPE_OP:
    case IR_VALUE_METATYPE_OP:
    case IR_EXISTENTIAL_METATYPE_OP:
    case IR_UNCONDITIONAL_CAST_OP:
    case IR_UNCONDITIONAL_CAST_REF_OP:
    case IR_ALLOC_STACK_OP:
    case IR_ALLOC_REF_OP:
    case IR_ALLOC_REF_DYNAMIC_OP:
    case IR_INDEX_ADDR_OP:
    case IR_KEYPATH_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_ALLOC_BOX_OP:
    case IR_DEALLOC_BOX_OP:
    case IR_REF_TAIL_ADDR_OP:
        scan_ty(s, i->at.ty);
        scan_ty(s, i->at.ty2);
        scan_subs(s, i->at.subs);
        scan_confs(s, i->at.confs, i->at.conf_count);
        break;
    default:
        break;
    }
}

EmMemo *em_memo_block_open(EmFn *e, const IrInst *first) {
    if (e->frame != EM_SYNC || (e->plan && e->plan->frameless) || e->state->memo || !first) return NULL;
    BlockScan s = {.e = e, .seen = {.arena = e->cx->scratch}};
    for (const IrInst *i = first; i && !em_memo_is_barrier(e, i); i = i->next)
        scan_inst(&s, i);
    if (!s.parts || s.lookups < 2u || !s.has_dup) return NULL;
    uint32_t room = 2u * s.parts + s.confs;
    if (room < 2u) room = 2u;
    room = (room + 1u) & ~1u;
    if (room > MAX_BLOCK_ROOM) room = MAX_BLOCK_ROOM;
    const uint32_t frame_pad = s.has_call ? ((e->plan->outgoing_bytes + 15u) & ~15u) : 0u;
    return alloc_memo(e, room, frame_pad);
}

void em_memo_block_close(EmFn *e, EmMemo *memo) {
    if (!memo) return;
    const EmMemoFull *full = (const EmMemoFull *)memo;
    if (memo->outside.count || memo->depth != full->frame_pad) {
        one_refuse(e->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->state->inst ? e->state->inst->loc : e->f->loc,
                   "unbalanced stack inside basic-block metadata memo");
        e->state->memo = NULL;
        return;
    }
    e->state->memo = NULL;
    em_adjust_sp(e, full->frame_pad + 8u * memo->room, false);
}

bool em_memo_take(EmFn *e, const Ty *t, const Dcl *proto, bool exists) {
    const EmMemoFull *full = usable(e);
    if (!full) return false;
    const EmMemo *memo = &full->base;
    uint32_t slot = (uint32_t)hash_entry(t, proto) & full->bucket_mask;
    while (full->buckets[slot]) {
        const uint32_t idx = full->buckets[slot] - 1u;
        const EmMemoEntry *at = &memo->entries[idx];
        if (at->type == t && at->proto == proto && (!at->exists || exists)) {
            em_load(e, 0, place(memo, idx), 8);
            return true;
        }
        slot = (slot + 1u) & full->bucket_mask;
    }
    return false;
}

void em_memo_keep(EmFn *e, const Ty *t, const Dcl *proto, bool exists) {
    EmMemoFull *full = usable(e);
    if (!full || !is_composed(t)) return;
    EmMemo *memo = &full->base;
    /* Upgrade an existing incomplete entry in place if we now have complete metadata. */
    uint32_t slot = (uint32_t)hash_entry(t, proto) & full->bucket_mask;
    while (full->buckets[slot]) {
        const uint32_t idx = full->buckets[slot] - 1u;
        EmMemoEntry *at = &memo->entries[idx];
        if (at->type == t && at->proto == proto) {
            if (at->exists && !exists) {
                em_store(e, 0, place(memo, idx), 8);
                at->exists = false;
            }
            return;
        }
        slot = (slot + 1u) & full->bucket_mask;
    }
    if (memo->count >= memo->room) return;
    const uint32_t idx = memo->count++;
    em_store(e, 0, place(memo, idx), 8);
    memo->entries[idx] = (EmMemoEntry){t, proto, exists};
    full->buckets[slot] = idx + 1u;
}
