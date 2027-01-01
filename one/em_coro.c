/*
 * em_coro.c: accessors that lend a value, `_read` and `_modify`, and the calls of them.
 *
 * The caller passes 32 bytes. The coroutine returns at its yield, with the address of the rest of itself in x0 and what
 * it yields behind that. The caller calls this address once more, with the same 32 bytes in x0 and bit 0 of w1 set if
 * the access ends early.
 *
 * All of it is one function. A value that is used behind a yield lives in the buffer, every other one in the frame of
 * x29, which is there twice: until the yield, and again with the same layout from the second entry to the end. So no
 * block needs to know from which entry it was reached.
 */
#include "em_internal.h"

enum { KEEP_BYTES = 208 };

/* ---- What outlives the yield ---- */

typedef struct Reach {
    const IrBlock **todo;
    uint32_t count;
    uint8_t *at;                     /* by block id: 1 before a yield, 2 behind one */
} Reach;

static void reach(Reach *r, const IrBlock *b, uint8_t side) {
    if (r->at[b->id] & side) return;
    r->at[b->id] |= side;
    r->todo[r->count++] = b;
}

static bool ends(const IrInst *i, const IrValue *v) {
    return (i->op == IR_DEALLOC_STACK_OP || i->op == IR_END_ACCESS_OP || i->op == IR_END_APPLY_OP ||
            i->op == IR_ABORT_APPLY_OP) && i->operand_count && i->operands[0] == v;
}

/* Storage, an access and a call of a coroutine are open until their end. If a way from here comes to the yield before
 * that, they last, even if nothing behind the yield names them: it may stop the program instead. */
static bool open_at_yield(Reach *r, uint32_t blocks, const IrInst *def, const IrValue *v) {
    memset(r->at, 0, blocks);
    r->count = 0;
    const IrInst *i = def->next;
    for (;;) {
        while (i && !ends(i, v) && i->op != IR_YIELD_OP && i->next) i = i->next;
        if (i && i->op == IR_YIELD_OP) return true;
        if (i && !ends(i, v))
            for (uint32_t n = 0; n < i->at.succ_count; ++n) reach(r, i->at.succs[n].block, 1);
        if (!r->count) return false;
        i = r->todo[--r->count]->first;
    }
}

/* Sees operands and generic arguments. What an instruction needs besides those has to be added here. */
bool em_coro_lasting(EmFn *e, EmPlan *p) {
    const IrFunc *f = e->f;
    Arena *a = e->cx->scratch;
    p->lasting = ONE_NEW_N(a, bool, f->value_count);
    /* Generic arguments are found again wherever one is needed, some of them by way of a parameter. */
    for (uint32_t n = 0; n < e->abi->generic_count; ++n) {
        uint32_t arg = e->abi->generics[n].arg;
        uint32_t from = arg < e->abi->arg_count ? e->abi->args[arg].ir_index : UINT32_MAX;
        if (from < f->blocks.items[0]->params.count) p->lasting[f->blocks.items[0]->params.items[from]->id] = true;
    }
    /* Self of a class, which types name without naming the object. */
    const uint32_t self = ir_sig_self(f->sig);
    if (self != UINT32_MAX && ir_sig_first_param(f->sig) + self < f->blocks.items[0]->params.count) {
        const IrValue *v = f->blocks.items[0]->params.items[ir_sig_first_param(f->sig) + self];
        if (ty_is(v->ty, TY_METATYPE) || ty_is_class(e->cx, v->ty, f->generics)) p->lasting[v->id] = true;
    }
    Reach r = {ONE_NEW_N(a, const IrBlock *, (size_t)f->block_count * 2), 0, ONE_NEW_N(a, uint8_t, f->block_count)};
    reach(&r, f->blocks.items[0], 1);
    while (r.count) {
        const IrBlock *b = r.todo[--r.count];
        const IrInst *end = b->last;
        if (!end) return false;
        for (uint32_t i = 0; i < end->at.succ_count; ++i)
            for (uint8_t side = 1; side < 4; side = (uint8_t)(side << 1))
                if (r.at[b->id] & side) reach(&r, end->at.succs[i].block, end->op == IR_YIELD_OP ? 2 : side);
    }
    for (uint32_t n = 0; n < f->blocks.count; ++n) {
        const IrBlock *b = f->blocks.items[n];
        for (const IrInst *i = b->first; i; i = i->next) {
            bool yield = i->op == IR_YIELD_OP;
            uint32_t own = ir_own_operands(i);
            for (uint32_t j = 0; j < i->operand_count; ++j) {
                const IrValue *v = i->operands[j];
                if (yield) {
                    /* What an edge carries is read behind the yield. A yielded value that goes by its address is lent. */
                    if (j >= own || (e->abi->resume->yields.indirect && !v->is_addr)) p->lasting[v->id] = true;
                } else if (v->block != b && (r.at[b->id] & 2)) {
                    p->lasting[v->id] = true;
                }
            }
            /* The error in the box can be the reference itself, so the address is that of the operand. */
            if (i->op == IR_PROJECT_ERROR_BOX_OP || i->op == IR_OPEN_ERROR_BOX_OP) p->lasting[i->operands[0]->id] = true;
        }
    }
    for (uint32_t n = 0; n < f->blocks.count; ++n)
        for (const IrInst *i = f->blocks.items[n]->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP && i->op != IR_BEGIN_ACCESS_OP && i->op != IR_BEGIN_APPLY_OP &&
                !(i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK))) continue;
            const IrValue *v = i->result_count ? i->results[i->result_count - 1] : NULL;
            if (v && !p->lasting[v->id] && open_at_yield(&r, f->block_count, i, v)) p->lasting[v->id] = true;
        }
    return true;
}

/* ---- Entries and exits ---- */

static uint32_t mov(int to, int from) { return 0xaa0003e0u | (uint32_t)from << 16 | (uint32_t)to; }

/* x0 is the caller's memory, the other argument registers are live. */
bool em_coro_buffer(EmFn *e) {
    const EmPlan *p = e->plan;
    if (!p->buffer_owned) {
        em_word(e, mov(p->base, 0));
        return em_ok(e);
    }
    EmMem keep = em_scratch(e, KEEP_BYTES, 16);
    for (int load = 0; load < 2; ++load) {
        for (uint32_t i = 0; i < e->abi->arg_count; ++i) {
            const AbiArg *a = &e->abi->args[i];
            for (uint32_t j = 0; j < a->count; ++j) {
                AbiSpot s = a->spots[j];
                int last = s.reg + (a->pieces[j].cls == ABI_PAIR);
                if (s.where == ABI_D) {
                    (load ? em_load_fp : em_store_fp)(e, s.reg, em_at(keep, 72 + 8 + 16u * s.reg), 16);
                } else if (s.where == ABI_X && s.reg != 20) {
                    for (int r = s.reg; r <= last; ++r) (load ? em_load : em_store)(e, r, em_at(keep, 8u * (uint32_t)r), 8);
                }
            }
        }
        if (load) break;
        em_const(e, 0, p->buffer_bytes);
        em_runtime(e, "malloc");
        em_word(e, 0xb5000040u);     /* cbnz x0, +8 */
        em_word(e, 0xd4200020u);     /* brk #1 */
        em_word(e, mov(p->base, 0));
        em_load(e, 9, keep, 8);
        em_store(e, p->base, (EmMem){9, 0}, 8);
    }
    return em_ok(e);
}

void em_coro_free(EmFn *e) {
    if (!e->plan->buffer_owned) return;
    em_word(e, mov(0, e->plan->base));
    em_runtime(e, "free");
}

static bool lend_all(EmFn *e, const IrInst *inst) {
    const AbiResults *y = &e->abi->resume->yields;
    if (y->count == 1) {
        const IrValue *v = inst->operands[0];
        if (v->is_addr) {
            if (y->piece_count != 1 || y->spots->where != ABI_X) return false;
            em_get_addr(e, y->spots->reg, v);
            return em_ok(e);
        }
        EmMem home = em_home(e, v);
        if (y->indirect) {
            em_lea(e, y->spots->reg, home);
            return em_ok(e);
        }
        int rest = -1;
        for (uint32_t i = 0; i < y->piece_count; ++i) {
            AbiSpot s = y->spots[i];
            if (s.where != ABI_MEMORY) continue;
            em_copy_bytes(e, em_at(em_slot(e, e->plan->yielded), s.offset), em_at(home, y->pieces[i].offset), y->pieces[i].size);
            rest = s.reg;
        }
        for (uint32_t i = 0; i < y->piece_count; ++i)
            if (y->spots[i].where != ABI_MEMORY && !em_pass(e, home, y->pieces + i, y->spots + i, 1, true)) return false;
        if (rest >= 0) em_lea(e, rest, em_slot(e, e->plan->yielded));
        return em_ok(e);
    }
    if (y->indirect) return false;
    int rest = -1;
    for (uint32_t k = 0; k < y->count; ++k) {
        const IrValue *v = inst->operands[k];
        const AbiResult *slot = &y->slots[k];
        if (v->is_addr) {
            if (slot->count != 1) return false;
            AbiSpot s = y->spots[slot->first];
            if (s.where != ABI_MEMORY) continue;
            em_get_addr(e, 9, v);
            em_store(e, 9, em_at(em_slot(e, e->plan->yielded), s.offset), 8);
            rest = s.reg;
            continue;
        }
        EmMem home = em_home(e, v);
        for (uint32_t i = 0; i < slot->count; ++i) {
            uint32_t j = slot->first + i;
            AbiSpot s = y->spots[j];
            if (s.where != ABI_MEMORY) continue;
            em_copy_bytes(e, em_at(em_slot(e, e->plan->yielded), s.offset),
                          em_at(home, y->pieces[j].offset - slot->offset), y->pieces[j].size);
            rest = s.reg;
        }
    }
    for (uint32_t k = 0; k < y->count; ++k) {
        const IrValue *v = inst->operands[k];
        const AbiResult *slot = &y->slots[k];
        if (v->is_addr) {
            AbiSpot s = y->spots[slot->first];
            if (s.where == ABI_MEMORY) continue;
            if (s.where != ABI_X) return false;
            em_get_addr(e, s.reg, v);
            continue;
        }
        EmMem home = em_home(e, v);
        for (uint32_t i = 0; i < slot->count; ++i) {
            uint32_t j = slot->first + i;
            if (y->spots[j].where == ABI_MEMORY) continue;
            AbiPiece local = y->pieces[j];
            local.offset -= slot->offset;
            if (!em_pass(e, home, &local, y->spots + j, 1, true)) return false;
        }
    }
    if (rest >= 0) em_lea(e, rest, em_slot(e, e->plan->yielded));
    return em_ok(e);
}

bool em_op_yield(EmFn *e, const IrInst *i) {
    if (e->frame != EM_CORO || ir_own_operands(i) != e->abi->resume->yields.count || i->at.succ_count != 2)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "yield outside a coroutine");
    if (!lend_all(e, i))
        return !em_ok(e) ? false : em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, i, "unsupported yield");
    uint32_t from = em_pc(e);
    em_word(e, 0x10000000u);         /* adr x0, the second entry */
    em_frame_close(e);
    if (!em_ok(e)) return false;
    me_patch_cb(e->em->me, e->em->cg->secs.text, from, em_pc(e));    /* the distance has the same place as in cbz */

    em_frame_open(e);
    if (!e->plan->buffer_owned) em_word(e, mov(e->plan->base, 0));
    else em_load(e, e->plan->base, (EmMem){0, 0}, 8);
    int resume = em_label(e);
    em_jump_bit(e, 1, 0, true, resume);
    if (!em_edge(e, i, 1)) return false;
    em_place(e, resume);
    return em_edge(e, i, 0);
}

bool em_op_unwind(EmFn *e, const IrInst *i) { return em_epilogue(e, i); }

bool em_coro_function(EmModule *em, IrFunc *f) {
    em->body_open = true;
    bool ok = em_stack_function(em, f, EM_CORO);
    em->body_open = false;
    return ok;
}

/* ---- The caller. The home of the token holds the 32 bytes and then the address to go on at ---- */

bool em_op_begin_apply(EmFn *e, const IrInst *i) { return em_call(e, i, em_call_plan(e, i)); }

static bool finish(EmFn *e, const IrInst *i, uint32_t early) {
    const IrValue *token = i->operands[0];
    if (!token->def || token->def->op != IR_BEGIN_APPLY_OP)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "unknown coroutine call");
    EmMem home = em_home(e, token);
    em_load(e, 9, em_at(home, EM_CALLER_BYTES), 8);
    em_lea(e, 0, home);
    em_const(e, 1, early);
    em_word(e, 0xd63f0120u);         /* blr x9 */
    return em_ok(e);
}

bool em_op_end_apply(EmFn *e, const IrInst *i) { return finish(e, i, 0); }
bool em_op_abort_apply(EmFn *e, const IrInst *i) { return finish(e, i, 1); }
