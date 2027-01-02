#include "em_internal.h"
#include "em_regalloc.h"
#include "sym_rt.h"

static bool unsupported(EmFn *e, const char *why) {
    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE,
                      e->state->inst ? e->state->inst->loc : e->f->loc, "%s", why);
}

/* Transfer exactly the significant bytes. A three-byte piece at the end
 * of a record may be immediately adjacent to a different live home. */
static void integer_piece(EmFn *e, uint32_t reg, EmMem m, uint32_t n, bool outgoing) {
    for (uint32_t pos = 0; pos < n;) {
        uint32_t left = n - pos, width = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
        int r = pos ? 10 : (int)reg;
        if (outgoing) {
            em_load(e, r, em_at(m, pos), width);
            if (pos) em_word(e, 0xaa0a0000u | pos << 13 | reg << 5 | reg);
        } else {
            if (pos) em_word(e, 0xd340fc0au | pos << 19 | reg << 5);
            em_store(e, r, em_at(m, pos), width);
        }
        pos += width;
    }
}

/* An async callee takes its stack arguments away, so they are written when nothing else is left on the stack. */
EmMem em_outgoing(const EmFn *e, uint32_t offset) {
    return e->state->stack_args.base ? em_at(e->state->stack_args, offset) : (EmMem){31, offset};
}

/* An async function has moved its own to the context before anything else. */
EmMem em_incoming(EmFn *e, uint32_t offset) {
    if (e->frame != EM_ASYNC)
        return e->plan->frameless ? (EmMem){31, (int64_t)e->plan->frame_bytes + (int64_t)offset}
                                  : (EmMem){29, 16 + (int64_t)offset};
    AfMem m = af_incoming_slot(e->state->async, offset, 0);
    return (EmMem){m.base, m.off};
}

bool em_pass(EmFn *e, EmMem value, const AbiPiece *pieces, const AbiSpot *spots,
             uint32_t count, bool outgoing) {
    for (uint32_t j = 0; j < count; ++j) {
        AbiPiece p = pieces[j];
        AbiSpot s = spots[j];
        EmMem m = em_at(value, p.offset);
        if (s.where == ABI_STACK) {
            EmMem stack = outgoing ? em_outgoing(e, s.offset) : em_incoming(e, s.offset);
            if (outgoing) em_copy_bytes(e, stack, m, p.size);
            else em_copy_bytes(e, m, stack, p.size);
        } else if (s.where == ABI_MEMORY && !outgoing) {
            em_copy_bytes(e, m, (EmMem){s.reg, s.offset}, p.size);
        } else if (s.where == ABI_D) {
            if (outgoing) em_load_fp(e, s.reg, m, p.size);
            else em_store_fp(e, s.reg, m, p.size);
        } else if (s.where == ABI_X && p.cls == ABI_PAIR && p.size == 16) {
            integer_piece(e, s.reg, m, 8, outgoing);
            integer_piece(e, s.reg + 1, em_at(m, 8), 8, outgoing);
        } else if (s.where == ABI_X && p.size <= 8) {
            if (!outgoing && p.bits == 1) {
                em_word(e, 0x1200000au | (uint32_t)s.reg << 5);
                em_store(e, 10, m, 1);
            } else integer_piece(e, s.reg, m, p.size, outgoing);
            if (outgoing && p.bits == 1)
                em_word(e, 0x12000000u | (uint32_t)s.reg << 5 | s.reg);
            if (outgoing && p.sign_extend && p.size < 4)
                em_word(e, 0x13000000u | (p.size * 8u - 1) << 10 | (uint32_t)s.reg << 5 | s.reg);
        } else return unsupported(e, "invalid argument location");
    }
    return em_ok(e);
}

/* stp or ldp of x(r+1) and x(r), the lower one at the higher address */
static void save_or_restore(EmFn *e, uint32_t op) {
    uint32_t fpop = (op == 0xa9000000u) ? 0x6d000000u : 0x6d400000u;
    for (uint32_t r = 19; r < 28; r += 2) {
        if (!e->plan->saved[r]) continue;
        uint32_t words = 0u - e->plan->saved[r + 1] / 8;
        em_word(e, op | (words & 127u) << 15 | r << 10 | 29u << 5 | (r + 1));
    }
    for (uint32_t r = 8; r < 16; r += 2) {
        if (!e->plan->fp_saved[r]) continue;
        uint32_t words = 0u - e->plan->fp_saved[r + 1] / 8;
        em_word(e, fpop | (words & 127u) << 15 | r << 10 | 29u << 5 | (r + 1));
    }
}

void em_frame_open(EmFn *e) {
    if (e->plan->frameless) {
        em_adjust_sp(e, e->plan->frame_bytes, true);
        return;
    }
    em_word(e, 0xa9bf7bfdu); /* stp x29, x30, [sp, #-16]! */
    em_word(e, 0x910003fdu); /* mov x29, sp */
    em_adjust_sp(e, e->plan->frame_bytes, true);
    save_or_restore(e, 0xa9000000u);
    /* A final page probe writes the same slot as a possible parameter spill.
     * Start scheduling at the spills so ordinary store invalidation sees the
     * overwrite instead of treating both stores as independent entry facts. */
    if (e->frame == EM_SYNC && e->plan->frame_bytes && e->plan->frame_bytes % 4096 == 0)
        em_place(e, em_label(e));
}

void em_frame_restore(EmFn *e) {
    if (e->plan->frameless) {
        em_adjust_sp(e, e->plan->frame_bytes, false);
        return;
    }
    save_or_restore(e, 0xa9400000u);
    if (e->plan->frame_bytes) em_word(e, 0x910003bfu); /* mov sp, x29 */
    em_word(e, 0xa8c17bfdu); /* ldp x29, x30, [sp], #16 */
}

void em_frame_close(EmFn *e) {
    em_frame_restore(e);
    em_word(e, 0xd65f03c0u); /* ret */
}

bool em_prologue(EmFn *e) {
    const AbiCall *abi = e->abi;
    IrBlock *entry = e->f->blocks.items[0];
    bool async = e->frame == EM_ASYNC;
    if ((abi->resume && !async && (e->frame != EM_CORO || abi->may_throw)) || (abi->is_c && async) ||
        (abi->is_c && abi->sig->rep != IR_REP_C && abi->sig->rep != IR_REP_OBJC_METHOD))
        return unsupported(e, "special entry convention");
    if (!async) em_frame_open(e);
    if (e->plan->fast_tail) return em_ok(e);
    if (e->frame == EM_CORO && !em_coro_buffer(e)) return false;
    uint32_t visible = 0;
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *a = abi->args + j;
        if (a->kind == ABI_ARG_CORO_BUFFER || a->kind == ABI_ARG_ASYNC_CONTEXT) continue;
        if (a->ir_index == UINT32_MAX) {
            uint32_t off = e->plan->arguments[j];
            if (a->kind == ABI_ARG_RESULT_ADDRESS) off = e->plan->result_address;
            if (a->kind == ABI_ARG_ERROR_ADDRESS) off = e->plan->error_address;
            if (!off || a->count != 1 || a->pieces->size != 8)
                return unsupported(e, "missing hidden argument home");
            if (!em_pass(e, em_slot(e, off), a->pieces, a->spots, 1, false)) return false;
            continue;
        }
        if (a->ir_index >= entry->params.count) return unsupported(e, "unbound entry argument");
        const IrValue *v = entry->params.items[a->ir_index];
        int reg_home = em_reg_of(e, v);
        if (reg_home) {
            if (a->temporary || a->count != 1 || a->spots->where != ABI_X)
                return unsupported(e, "invalid register-homed entry argument");
            em_regalloc_zext(e, reg_home, a->spots->reg, v, e->homes[v->id].size);
            ++visible;
            continue;
        }
        EmMem dst = em_home(e, v);
        if (a->temporary) {
            if (a->spots->where == ABI_STACK) em_load(e, 9, em_incoming(e, a->spots->offset), 8);
            else if (a->spots->where == ABI_X) em_word(e, 0xaa0003e9u | (uint32_t)a->spots->reg << 16);
            else return unsupported(e, "invalid indirect parameter");
            em_copy_bytes(e, dst, (EmMem){9, 0}, e->homes[v->id].size);
        } else if (!em_pass(e, dst, a->pieces, a->spots, a->count, false)) return false;
        ++visible;
    }
    if (visible != entry->params.count) return unsupported(e, "entry parameter count");
    bool *seen = ONE_NEW_N(e->cx->scratch, bool, abi->arg_count + 1u);
    for (uint32_t j = 0; j < abi->generic_count; ++j) {
        const AbiGeneric *key = &abi->generics[j];
        if (!key->of_instance || abi->args[key->arg].ir_index == UINT32_MAX || !e->plan->arguments[key->arg] || seen[key->arg]) continue;
        const RtDecl *cls = key->step_count && key->steps[0].owner ? sym_rt_decl(e->cx, key->steps[0].owner) : NULL;
        if (!cls) return unsupported(e, "generic arguments of an object without a class");
        em_get(e, 9, entry->params.items[abi->args[key->arg].ir_index]);
        em_object_class(e, 9, 9, cls);
        em_store(e, 9, em_slot(e, e->plan->arguments[key->arg]), 8);
        seen[key->arg] = true;
    }
    return em_ok(e);
}

bool em_epilogue(EmFn *e, const IrInst *i) {
    bool failure = i->op == IR_THROW_OP;
    const AbiResults *r = failure ? &e->abi->error : &e->abi->results;
    bool leaves = i->op == IR_RETURN_OP || (i->op == IR_UNWIND_OP && e->frame == EM_CORO);
    if ((failure ? !e->abi->may_throw : !leaves) || i->operand_count != r->count)
        return unsupported(e, "return convention");
    if (e->frame == EM_CORO) em_coro_free(e);
    if (r->size) {
        int single_reg = (!r->indirect && r->count == 1) ? em_reg_of(e, i->operands[0]) : 0;
        if (!r->indirect && r->count == 1 && i->operands[0]->is_addr) {
            if (r->piece_count != 1 || r->spots->where != ABI_X || r->pieces->size != 8)
                return unsupported(e, "invalid address return");
            em_get(e, r->spots->reg, i->operands[0]);
        } else if (single_reg) {
            if (r->piece_count != 1 || r->spots->where != ABI_X || r->pieces->size > 8)
                return unsupported(e, "invalid register-homed return");
            if (r->pieces->bits == 1)
                em_word(e, 0x12000000u | ((uint32_t)single_reg << 5) | (uint32_t)r->spots->reg);
            else if (r->pieces->sign_extend && r->pieces->size < 4)
                em_word(e, 0x13000000u | (r->pieces->size * 8u - 1) << 10 | ((uint32_t)single_reg << 5) | (uint32_t)r->spots->reg);
            else
                em_regalloc_mov(e, r->spots->reg, single_reg);
        } else {
            EmMem value;
            if (r->indirect) {
                uint32_t off = failure ? e->plan->error_address : e->plan->result_address;
                if (!off) return unsupported(e, "missing indirect result home");
                em_load(e, 9, em_slot(e, off), 8);
                value = (EmMem){9, 0};
            } else if (r->count == 1) value = em_home(e, i->operands[0]);
            else value = em_scratch(e, r->size, r->align);
            if (r->indirect || r->count != 1) {
                for (uint32_t j = 0; j < r->count; ++j) {
                    const AbiResult *slot = r->slots + j;
                    int jr = em_reg_of(e, i->operands[j]);
                    if (jr) em_store(e, jr, em_at(value, slot->offset), slot->size);
                    else em_copy_bytes(e, em_at(value, slot->offset), em_home(e, i->operands[j]), slot->size);
                }
            }
            if (!r->indirect && !em_pass(e, value, r->pieces, r->spots, r->piece_count, true)) return false;
        }
    }
    /* A direct untyped throw put the error object in x21 above. */
    if (e->abi->may_throw && (failure ? e->abi->status == ABI_STATUS_NONZERO : e->frame != EM_ASYNC))
        em_const(e, e->abi->status_spot.reg, failure ? 1 : 0);
    if (e->frame == EM_ASYNC) return em_async_leave(e, failure);
    if (e->abi->is_c && e->f->sig->result_count && e->f->sig->results[0].conv == IR_OUT_AUTORELEASED) {
        em_frame_restore(e);
        me_emit_b(e->em->me, e->em->cg->secs.text, "_objc_autoreleaseReturnValue");
    } else em_frame_close(e);
    return em_ok(e);
}

bool em_op_return(EmFn *e, const IrInst *i) {
    if (e->state->tail_returned) {
        e->state->tail_returned = false;
        return em_ok(e);
    }
    return em_epilogue(e, i);
}
bool em_op_throw(EmFn *e, const IrInst *i) { return em_epilogue(e, i); }
