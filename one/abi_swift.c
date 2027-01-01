#include "abi_internal.h"

/* The two argument banks advance independently. Small spilled pieces
 * keep their physical width, even between floating-point arguments. */
bool abi_spill(AbiBuild *b, uint32_t size, uint32_t align, AbiSpot *spot) {
    uint32_t at;
    if (!abi_align_u32(b->stack, align, &at) || !abi_add_u32(at, size, &b->stack))
        return false;
    *spot = (AbiSpot){.where = ABI_STACK, .offset = at};
    return true;
}

bool abi_place(AbiBuild *b, AbiPiece p, AbiSpot *spot) {
    if (!p.size || p.size > p.width || p.width > 16 || (p.width & (p.width - 1)))
        return false;
    switch (p.cls) {
    case ABI_PAIR:
        if (p.width != 16) return false;
        if (b->next_x < 7) {
            *spot = abi_x(b->next_x);
            b->next_x += 2;
            return true;
        }
        b->next_x = 8;
        break;
    case ABI_WORD:
        if (p.width > 8) return false;
        if (b->next_x < 8) {
            *spot = abi_x(b->next_x++);
            return true;
        }
        break;
    case ABI_FLOAT:
    case ABI_VECTOR:
        if (b->next_d < 8) {
            *spot = abi_d(b->next_d++);
            return true;
        }
        break;
    default: return false;
    }
    return abi_spill(b, p.width, p.width, spot);
}

AbiArg *abi_add_word(AbiBuild *b, AbiArgKind kind, uint32_t index, uint32_t ir_index,
                     const Ty *type, int reg) {
    static const AbiPiece word = {.size = 8, .width = 8, .cls = ABI_WORD};
    AbiSpot *spot = ONE_NEW(b->arena, AbiSpot);
    if (reg >= 0) *spot = abi_x((unsigned)reg);
    else if (!abi_place(b, word, spot)) return NULL;
    AbiArg *arg = ONE_PUSH(b->arena, &b->args);
    *arg = (AbiArg){.kind = kind, .index = index, .ir_index = ir_index, .type = type,
                    .pieces = &word, .spots = spot, .count = 1};
    return arg;
}

static bool hidden(AbiBuild *b, AbiArgKind kind, int reg) {
    return abi_add_word(b, kind, UINT32_MAX, UINT32_MAX, NULL, reg) != NULL;
}

static bool dedicated_self(AbiBuild *b, const Ty *ty) {
    if (ty->kind == TY_METATYPE) return ty->meta == TY_META_THICK || ty->meta == TY_META_OBJC;
    if (ty->kind == TY_NOMINAL && ty->as.nominal.decl)
        return ty->as.nominal.decl->kind == DCL_CLASS || ty->as.nominal.decl->kind == DCL_ACTOR;
    return (ty->kind == TY_PARAM || ty->kind == TY_ASSOC || ty->kind == TY_SELF) &&
           ty_is_class(b->cx, ty, abi_scope(b));
}

static bool native_param(AbiBuild *b, uint32_t i, uint32_t ir_index) {
    const IrSig *sig = b->call->sig;
    const IrSlotTy *slot = sig->params + i;
    const Ty *type = slot->ty;
    if (!type || type->kind == TY_UNKNOWN || slot->conv > IR_PACK_INOUT) return false;
    bool self = ir_sig_self(sig) == i;
    bool isolation = sig->caller_iso && !i;
    if (ir_conv_is_addr(slot->conv))
        return !isolation && abi_add_word(b, ABI_ARG_ADDRESS, i, ir_index, type, self ? 20 : -1);

    const AbiPiece *pieces;
    uint32_t n;
    if (!abi_shape(b->cx, b->arena, type, abi_scope(b), &pieces, &n)) return false;
    if (isolation && (n != 2 || pieces[0].cls != ABI_WORD || pieces[1].cls != ABI_WORD))
        return false;
    if (abi_needs_memory(pieces, n)) {
        AbiArg *arg = abi_add_word(b, ABI_ARG_ADDRESS, i, ir_index, type, self ? 20 : -1);
        if (!arg) return false;
        arg->temporary = true;
        return true;
    }
    AbiSpot *spots = n ? ONE_NEW_N(b->arena, AbiSpot, n) : NULL;
    if (self && dedicated_self(b, type)) {
        if (n != 1 || pieces[0].cls != ABI_WORD || pieces[0].width != 8) return false;
        spots[0] = abi_x(20);
    } else {
        for (uint32_t j = 0; j < n; ++j)
            if (!abi_place(b, pieces[j], spots + j)) return false;
    }
    *ONE_PUSH(b->arena, &b->args) = (AbiArg){
        .kind = isolation ? ABI_ARG_ISOLATION : ABI_ARG_VALUE, .type = type,
        .index = i, .ir_index = ir_index, .pieces = pieces, .count = n, .spots = spots
    };
    return true;
}

/* One set of lanes returns either of the two. The nth integer lane of the
 * results and the nth of the error start at the same register, and both
 * take as many as the wider one. Next to an i128 the words behind a
 * single word therefore move up by one, on success and on failure. */
static bool share_lanes(AbiBuild *b, AbiResults *result, AbiResults *error) {
    AbiSpot *normal = result->piece_count ? ONE_NEW_N(b->arena, AbiSpot, result->piece_count) : NULL;
    AbiSpot *thrown = error->piece_count ? ONE_NEW_N(b->arena, AbiSpot, error->piece_count) : NULL;
    uint32_t x = 0, i = 0, j = 0;
    while (i < result->piece_count || j < error->piece_count) {
        bool pair = false;
        if (i < result->piece_count) {
            normal[i] = result->spots[i];
            if (normal[i].where != ABI_X) { ++i; continue; }
            normal[i] = abi_x(x);
            pair = result->pieces[i++].cls == ABI_PAIR;
        }
        if (j < error->piece_count) {
            thrown[j] = abi_x(x);
            pair |= error->pieces[j++].cls == ABI_PAIR;
        }
        x += pair ? 2 : 1;
    }
    result->spots = normal;
    error->spots = thrown;
    return x <= 8;
}

/* The typed error buffer is last among physical arguments, even when
 * its entry block value precedes every ordinary input. Only the two
 * words about Self that end the call of a witness come after it. */
bool abi_add_error_buffer(AbiBuild *b) {
    const AbiCall *call = b->call;
    if (!call->error.indirect) return true;
    bool by_address = ir_sig_error_addr(call->sig);
    AbiArg *arg = abi_add_word(b, ABI_ARG_ERROR_ADDRESS, 0,
                               by_address ? call->sig->result_count - call->results.count : UINT32_MAX,
                               call->sig->error->ty, -1);
    if (!arg) return false;
    arg->temporary = !by_address;
    return true;
}

/* Small integral errors overlap the success registers, but only if
 * nothing at all is returned in memory: with an indirect result, formal
 * or because the direct ones are too large, even an empty error has a
 * buffer. */
static bool native_error(AbiBuild *b, uint32_t indirect) {
    AbiCall *call = b->call;
    const IrSlotTy *error = call->sig->error;
    if (!error) return true;
    call->may_throw = true;
    call->status_spot = abi_x(call->is_async ? 20 : 21);
    const Ty *ty = error->ty;
    if (!ty || ty->kind == TY_UNKNOWN) return false;
    /* In memory a box is an error as any other: a function that throws a type parameter is called so. */
    if (!ir_conv_is_addr(error->conv) && ty->kind == TY_EXIST && ty->as.exist.proto_count == 1 &&
        ty->as.exist.protos && dcl_is_known(b->cx, ty->as.exist.protos[0], DCL_K_ERROR)) {
        call->status = ABI_STATUS_ERROR_OBJECT;
        if (!abi_native_results(b, error, 1, &call->error) || call->error.piece_count != 1)
            return false;
        call->error.spots = &call->status_spot;
        return true;
    }
    call->status = ABI_STATUS_NONZERO;
    bool by_address = ir_sig_error_addr(call->sig);
    if (!by_address) {
        if (!abi_native_results(b, error, 1, &call->error)) return false;
        if (indirect || call->results.indirect) call->error.indirect = true;
        for (uint32_t i = 0; i < call->error.piece_count; ++i) {
            AbiClass k = call->error.pieces[i].cls;
            if (k == ABI_FLOAT || k == ABI_VECTOR) call->error.indirect = true;
        }
        if (!call->error.indirect) return share_lanes(b, &call->results, &call->error);
    } else if (error->conv != IR_INDIRECT_OUT) return false;
    call->error.indirect = true;
    call->error.spots = NULL;
    return true;
}

/* The supported yield-once convention has a 32-byte caller buffer,
 * a continuation in x0 and the first integer yield in x1. */
static bool native_resume(AbiBuild *b) {
    AbiCall *call = b->call;
    const IrSig *sig = call->sig;
    if (!sig->async && !sig->coro) return sig->yield_count == 0;
    AbiResume *r = ONE_NEW(b->arena, AbiResume);
    call->resume = r;
    if (sig->async) {
        if (sig->coro || sig->yield_count) return false;
        r->context = abi_x(22);
        r->continuation = (AbiSpot){.where = ABI_CONTEXT, .offset = 8};
        r->size_source = ABI_SIZE_ASYNC_DESCRIPTOR;
        r->align = 16;
        return hidden(b, ABI_ARG_ASYNC_CONTEXT, 22);
    }
    if (sig->coro != IR_CORO_YIELD_ONCE || sig->error || sig->result_count ||
        !sig->yield_count || !sig->yields) return false;
    for (uint32_t k = 0; k < sig->yield_count; ++k)
        if (!sig->yields[k].ty) return false;
    r->context = abi_x(0);
    r->continuation = abi_x(0);
    r->size_source = ABI_SIZE_FIXED;
    r->size = 32;
    r->align = 8;
    if (!hidden(b, ABI_ARG_CORO_BUFFER, -1)) return false;
    AbiResults *y = &r->yields;
    if (sig->yield_count == 1) {
        IrSlotTy yield = sig->yields[0];
        if (ir_conv_is_addr(yield.conv)) {
            AbiResult *slot = ONE_NEW(b->arena, AbiResult);
            *slot = (AbiResult){.count = 1, .size = 8, .align = 8};
            AbiPiece *p = ONE_NEW(b->arena, AbiPiece);
            *p = abi_word();
            *y = (AbiResults){.slots = slot, .count = 1, .pieces = p, .piece_count = 1,
                              .size = 8, .align = 8};
        } else {
            yield.conv = IR_OUT_TRIVIAL;
            if (!abi_native_results(b, &yield, 1, y)) return false;
        }
    } else {
        AbiResult *slots = ONE_NEW_N(b->arena, AbiResult, sig->yield_count);
        ONE_VEC(AbiPiece) all = {0};
        AbiPiece addr_word = abi_word();
        uint32_t out_size = 0, out_align = 1;
        for (uint32_t k = 0; k < sig->yield_count; ++k) {
            IrSlotTy yield = sig->yields[k];
            AbiResults one = {0};
            if (ir_conv_is_addr(yield.conv)) {
                one = (AbiResults){.pieces = &addr_word, .piece_count = 1, .size = 8, .align = 8};
            } else {
                yield.conv = IR_OUT_TRIVIAL;
                if (!abi_native_results(b, &yield, 1, &one)) return false;
            }
            if (!abi_align_u32(out_size, one.align, &out_size)) return false;
            if (one.align > out_align) out_align = one.align;
            slots[k] = (AbiResult){.index = k, .offset = out_size, .size = one.size,
                                   .align = one.align, .first = all.count, .count = one.piece_count};
            for (uint32_t j = 0; j < one.piece_count; ++j) {
                AbiPiece p = one.pieces[j];
                if (!abi_add_u32(out_size, p.offset, &p.offset)) return false;
                *ONE_PUSH(b->arena, &all) = p;
            }
            if (!abi_add_u32(out_size, one.size, &out_size)) return false;
        }
        *y = (AbiResults){.slots = slots, .count = sig->yield_count, .pieces = all.items,
                          .piece_count = all.count, .size = out_size, .align = out_align};
    }
    if (!y->piece_count) return true;
    uint32_t words = 0, prefix = 0;
    for (uint32_t i = 0; i < y->piece_count && words <= 4; ++i) {
        words += y->pieces[i].cls == ABI_PAIR ? 2 : 1;
        if (words <= 2) prefix = i + 1;
    }
    const bool split = words >= 4 && y->size <= 32 && prefix < y->piece_count &&
                       (words == 4 || sig->yield_count > 1);
    if (words > 4 && !split) {
        if (sig->yield_count > 1) return false;
        AbiResult *slot = ONE_NEW(b->arena, AbiResult);
        *slot = (AbiResult){.count = 1, .size = y->size, .align = y->align};
        AbiPiece *p = ONE_NEW(b->arena, AbiPiece);
        *p = abi_word();
        y->slots = slot;
        y->pieces = p;
        y->piece_count = 1;
        y->indirect = true;
    }
    AbiSpot *spots = ONE_NEW_N(b->arena, AbiSpot, y->piece_count);
    y->spots = spots;
    AbiBuild returns = {.next_x = 1}; /* x0 is the continuation. */
    uint32_t direct = split ? prefix : y->piece_count;
    for (uint32_t i = 0; i < direct; ++i)
        if (!abi_place(&returns, y->pieces[i], &spots[i])) return false;
    /* A split yield uses a separately laid out tail. A pair that would
     * straddle the prefix remains intact in the tail. */
    uint32_t offset = 0;
    for (uint32_t i = direct; i < y->piece_count; ++i) {
        uint32_t width = y->pieces[i].width;
        if (!abi_align_u32(offset, width, &offset)) return false;
        spots[i] = (AbiSpot){.where = ABI_MEMORY, .reg = (uint8_t)returns.next_x, .offset = offset};
        if (!abi_add_u32(offset, width, &offset)) return false;
    }
    return true;
}

static bool native_call(AbiBuild *b) {
    AbiCall *call = b->call;
    const IrSig *sig = call->sig;
    if (sig->rep > IR_REP_CLOSURE || sig->foreign ||
        (sig->caller_iso && (!sig->async || !sig->param_count)) ||
        ((sig->rep == IR_REP_WITNESS) != (sig->witness_proto != NULL)) ||
        ((sig->rep == IR_REP_METHOD || sig->rep == IR_REP_WITNESS) && !sig->param_count))
        return false;
    call->swift_tail = call->is_async = sig->async;
    if (!abi_native_results(b, sig->results, sig->result_count, &call->results))
        return abi_fail(b, "result placement", NULL, 0);
    uint32_t indirect = sig->result_count - call->results.count;
    /* x8 serves one address. Beside two formal ones the buffer comes in
     * front of them in the ordinary registers. */
    bool ordinary = sig->async || indirect > 1;
    if (call->results.indirect && !hidden(b, ABI_ARG_RESULT_ADDRESS, ordinary ? -1 : 8))
        return false;
    uint32_t ir = 0;
    for (uint32_t i = 0; i < sig->result_count; ++i) {
        const IrSlotTy *slot = sig->results + i;
        if (!ir_conv_is_addr(slot->conv)) continue;
        bool sret = !ordinary && !call->results.piece_count;
        if (!abi_add_word(b, ABI_ARG_ADDRESS, i, ir++, slot->ty, sret ? 8 : -1)) return false;
    }
    if (ir_sig_error_addr(sig)) ++ir;
    if (!native_resume(b)) return abi_fail(b, "continuation", NULL, 0);
    for (uint32_t i = 0; i < sig->param_count; ++i)
        if (!native_param(b, i, ir++)) return abi_fail(b, "parameter", &sig->params[i], i);
    if (sig->rep == IR_REP_THICK && !hidden(b, ABI_ARG_CONTEXT, 20)) return false;
    if (!native_error(b, indirect)) return abi_fail(b, "error", sig->error, 0);
    bool witness = sig->rep == IR_REP_WITNESS;
    if ((sig->generics || witness) && !abi_add_generics(b))
        return abi_fail(b, "generic arguments", NULL, 0);
    return witness || abi_add_error_buffer(b) || abi_fail(b, "error", sig->error, 0);
}

typedef struct Entry {
    const IrSig *sig;
    const Substs *subs;
    const GenSig *in;
    const IrSig *variadic_decl;
    const AbiCall *plan;
    uint32_t fixed;
    bool variadic;
} Entry;

struct AbiTable {
    Entry *items;
    uint32_t used, capacity;
};

static Entry *find(AbiTable *t, Entry k) {
    uintptr_t key = ((uintptr_t)k.sig >> 3) ^ ((uintptr_t)k.subs << 9) ^
                    ((uintptr_t)k.in << 3) ^ ((uintptr_t)k.variadic_decl >> 2) ^ k.fixed;
    key = (key ^ (key >> 17)) * UINT64_C(0x9e3779b97f4a7c15);
    uint32_t i = (uint32_t)(key ^ (key >> 32)) & (t->capacity - 1);
    for (;;) {
        Entry *p = t->items + i;
        if (!p->sig || (p->sig == k.sig && p->subs == k.subs && p->in == k.in &&
                        p->variadic_decl == k.variadic_decl && p->variadic == k.variadic && p->fixed == k.fixed)) return p;
        i = (i + 1) & (t->capacity - 1);
    }
}

static void remember(AbiTable *t, Arena *arena, Entry k) {
    if (t->used >= t->capacity / 2) {
        AbiTable old = *t;
        if (old.capacity > UINT32_MAX / 2) return;
        t->capacity = old.capacity ? old.capacity * 2 : 32;
        t->items = ONE_NEW_N(arena, Entry, t->capacity);
        for (uint32_t i = 0; i < old.capacity; ++i)
            if (old.items[i].sig) *find(t, old.items[i]) = old.items[i];
    }
    *find(t, k) = k;
    ++t->used;
}

static bool local_slots(const IrSlotTy *slots, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (!slots[i].ty || (slots[i].ty->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)))
            return true;
    return false;
}

static bool local_plan(Entry k) {
    const IrSig *sig = k.sig;
    if (local_slots(sig->params, sig->param_count) || local_slots(sig->results, sig->result_count) ||
        local_slots(sig->yields, sig->yield_count) || (sig->error && local_slots(sig->error, 1)))
        return true;
    if (k.subs && k.subs->sig) {
        for (uint32_t i = 0; i < k.subs->sig->param_count; ++i)
            if (!k.subs->types || !k.subs->types[i] ||
                (k.subs->types[i]->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) return true;
        for (uint32_t i = 0; i < k.subs->sig->conf_count; ++i)
            if (!k.subs->confs || !k.subs->confs[i] ||
                (k.subs->confs[i]->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) return true;
    }
    return false;
}

static bool is_foreign(IrRep rep) {
    return rep == IR_REP_C || rep == IR_REP_BLOCK || rep == IR_REP_OBJC_METHOD;
}

static bool dependent_slots(const IrSlotTy *slots, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (slots[i].ty && ty_is_dependent(slots[i].ty)) return true;
    return false;
}

static const AbiCall *plan(OneCx *cx, Entry k, const char **why) {
    if (why) *why = "invalid signature or substitutions";
    const IrSig *sig = k.sig;
    if (!cx || !cx->arena || !cx->scratch || !sig || (sig->param_count && !sig->params) ||
        (sig->result_count && !sig->results) || (sig->yield_count && !sig->yields) ||
        (k.subs && (!sig->generics || k.subs->sig != sig->generics))) return NULL;
    /* Retain the surrounding scope in the cache key only when a type
     * can depend on it. A generic callee supplies its own scope. */
    if (k.in && !k.subs && (sig->generics ||
        !(dependent_slots(sig->params, sig->param_count) || dependent_slots(sig->results, sig->result_count) ||
          dependent_slots(sig->yields, sig->yield_count) || (sig->error && dependent_slots(sig->error, 1)))))
        k.in = NULL;
    AbiTable *table = cx->module ? cx->module->abi : NULL;
    if (table && table->capacity) {
        Entry *item = find(table, k);
        if (item->sig) return item->plan;
    }
    Arena *shared = cx->module && !local_plan(k) ? cx->module->arena : NULL;
    Arena *arena = shared ? shared : cx->arena;
    const IrSig *applied = k.subs ? ir_sig_subst(cx, sig, k.subs, k.in) : sig;
    if (!applied) return NULL;
    AbiCall *call = ONE_NEW(arena, AbiCall);
    call->sig = sig;
    call->applied = applied;
    call->status_spot.where = ABI_NONE;
    AbiBuild b = {.cx = cx, .arena = arena, .call = call, .in = k.in, .subs = k.subs,
                  .variadic_decl = k.variadic_decl};
    bool ok = is_foreign(sig->rep) ? abi_build_foreign(&b, k.variadic, k.fixed) : native_call(&b);
    if (!ok || !abi_align_u32(b.stack, 16, &call->stack_size)) {
        if (why) *why = ok ? "stack area too large" : abi_problem(&b);
        return NULL;
    }
    call->args = b.args.items;
    call->arg_count = b.args.count;
    if (shared) {
        if (!cx->module->abi) cx->module->abi = ONE_NEW(shared, AbiTable);
        k.plan = call;
        remember(cx->module->abi, shared, k);
    }
    return call;
}

const AbiCall *abi_plan_checked(OneCx *cx, const IrSig *sig, const Substs *subs,
                                const GenSig *in, const char **why) {
    Entry k = {.sig = sig, .subs = subs, .in = in};
    if (sig && sig->foreign) {
        k.variadic = sig->foreign->variadic;
        k.fixed = sig->foreign->fixed_args;
    }
    const AbiCall *call = plan(cx, k, why);
    if (call && why) *why = NULL;
    return call;
}

const AbiCall *abi_call_with(OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in) {
    return abi_plan_checked(cx, sig, subs, in, NULL);
}

const AbiCall *abi_call(OneCx *cx, const IrSig *sig) {
    return abi_call_with(cx, sig, NULL, NULL);
}

const AbiCall *abi_expanded_call(OneCx *cx, const IrSig *decl, const IrSig *expanded, const char **why) {
    if (why) *why = "inconsistent variadic declaration";
    if (!decl || !expanded || !is_foreign(decl->rep) || decl->rep != expanded->rep ||
        !decl->foreign || !decl->foreign->variadic || decl->param_count != decl->foreign->fixed_args ||
        decl->param_count > expanded->param_count || (decl->param_count && !decl->params) ||
        decl->result_count != expanded->result_count || (decl->result_count && !decl->results)) return NULL;
    const AbiCall *call = plan(cx, (Entry){.sig = expanded, .variadic_decl = decl,
                                           .variadic = true, .fixed = decl->param_count}, why);
    if (call && why) *why = NULL;
    return call;
}

const AbiCall *abi_foreign_call(OneCx *cx, const IrSig *sig, bool variadic, uint32_t fixed_args) {
    if (!sig || !is_foreign(sig->rep)) return NULL;
    return plan(cx, (Entry){.sig = sig, .variadic = variadic, .fixed = fixed_args}, NULL);
}
