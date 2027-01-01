#include "em_internal.h"
#include "abi_internal.h"
#include "em_regalloc.h"
#include "rec_objc.h"

#include <limits.h>
#include <string.h>

const AbiCall *em_call_plan(EmFn *e, const IrInst *inst) {
    if (!inst->operand_count) return NULL;
    const Ty *ty = inst->operands[0]->ty;
    if (!ty_is(ty, TY_LFUNC) || !ty->as.lfunc) return NULL;
    const IrSig *sig = inst->at.sig ? inst->at.sig : ty->as.lfunc;
    const char *why;
    const IrSig *decl = ty->as.lfunc;
    const AbiCall *call = inst->at.sig && decl->foreign && decl->foreign->variadic
        ? abi_expanded_call(e->cx, decl, sig, &why)
        : abi_plan_checked(e->cx, sig, inst->at.subs, e->f->generics, &why);
    if (!call) em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, inst, "unknown callee layout for %s", why);
    return call;
}

bool em_op_function_ref(EmFn *e, const IrInst *i) {
    IrFunc *f = i->at.func;
    if (!f || !f->symbol || !*f->symbol)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "missing function reference");
    /* A direct call has no pointer home, but it still imports the
     * target. Only a genuinely unused reference needs no linkage. */
    if (!i->results[0]->uses) return true;
    /* A block is an object and a message value is a selector. Neither
     * can be formed by taking the address of an implementation. */
    if (!f->sig || f->sig->rep == IR_REP_OBJC_METHOD || f->sig->rep == IR_REP_BLOCK)
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_C_INTEROP, i, "invalid foreign function reference");
    if (e->homes[i->results[0]->id].kind == EM_HOME_NONE) return true;
    if (e->plan->fast_tail) return true;
    em_symbol(e, 9, f->sig && f->sig->async ? one_printf(e->cx->scratch, "%sTu", f->symbol) : f->symbol, !f->is_declaration);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

static bool pointer_arg(EmFn *e, const AbiArg *a, const IrValue *v, EmMem value) {
    const AbiSpot *s = a->spots;
    int reg = s->where == ABI_X ? s->reg : 9;
    if (v && v->is_addr) em_get_addr(e, reg, v);
    else em_lea(e, reg, value);
    if (s->where == ABI_STACK) em_store(e, reg, em_outgoing(e, s->offset), 8);
    return em_ok(e);
}

static bool is_direct_generic_arg(const EmFn *e, const AbiArg *a) {
    if (a->count != 1 || a->spots[0].where != ABI_X) return false;
    if (a->kind != ABI_ARG_METADATA && a->kind != ABI_ARG_WITNESS &&
        a->kind != ABI_ARG_SELF_METADATA && a->kind != ABI_ARG_SELF_WITNESS)
        return false;
    AbiArgKind kind = (a->kind == ABI_ARG_SELF_METADATA) ? ABI_ARG_METADATA
                    : (a->kind == ABI_ARG_SELF_WITNESS)  ? ABI_ARG_WITNESS
                    : a->kind;
    const Dcl *proto = a->conf ? a->conf->proto : NULL;
    for (uint32_t k = 0; k < e->abi->generic_count; ++k) {
        const AbiGeneric *key = e->abi->generics + k;
        if (key->type == a->type && key->proto == proto && key->kind == kind)
            return key->step_count == 0;
    }
    if (ty_is(a->type, TY_OPENED)) {
        if (kind == ABI_ARG_METADATA) return true;
        if (kind == ABI_ARG_WITNESS && a->conf && a->conf->kind == CONF_ABSTRACT) {
            for (uint32_t k = 0; k < e->plan->opened_count; ++k)
                if (e->plan->opened[k].type == a->type && e->plan->opened[k].tables > 0)
                    return true;
        }
    }
    return false;
}

static bool is_staged_direct_gen(const EmFn *e, const AbiCall *call, uint32_t j,
                                 uint32_t deferred_gen, bool allow_direct) {
    if (!allow_direct || deferred_gen != UINT32_MAX) return false;
    return is_direct_generic_arg(e, call->args + j);
}

static uint32_t single_generic_arg(const AbiCall *call, bool allow_direct) {
    if (!allow_direct) return UINT32_MAX;
    uint32_t found = UINT32_MAX;
    for (uint32_t j = 0; j < call->arg_count; ++j) {
        const AbiArg *a = call->args + j;
        if (a->ir_index != UINT32_MAX || a->kind == ABI_ARG_SELECTOR ||
            a->kind == ABI_ARG_RESULT_ADDRESS || a->kind == ABI_ARG_ERROR_ADDRESS ||
            a->kind == ABI_ARG_CORO_BUFFER || a->kind == ABI_ARG_ASYNC_CONTEXT ||
            a->kind == ABI_ARG_CONTEXT || a->kind == ABI_ARG_BLOCK)
            continue;
        if (a->kind == ABI_ARG_PACK_LENGTH || a->kind == ABI_ARG_METADATA_PACK ||
            a->kind == ABI_ARG_WITNESS_PACK)
            return UINT32_MAX;
        if (found != UINT32_MAX) return UINT32_MAX;
        if (a->count == 1 && a->spots[0].where == ABI_X) found = j;
        else return UINT32_MAX;
    }
    return found;
}

/* Materialize everything that can call the runtime first. Only the
 * second pass populates registers, so lookups can freely clobber them. */
static EmMem *prepare(EmFn *e, const IrInst *i, const AbiCall *call, uint32_t *packs,
                      uint32_t deferred_gen, bool allow_direct_gen) {
    EmMem *staged = ONE_NEW_N(e->cx->scratch, EmMem, call->arg_count + 1u);
    uint32_t lent = 0;
    for (uint32_t j = 0; j < call->arg_count; ++j) {
        const AbiArg *a = call->args + j;
        if (j == deferred_gen || is_staged_direct_gen(e, call, j, deferred_gen, allow_direct_gen)) {
            staged[j] = (EmMem){0};
            continue;
        }
        if (a->ir_index != UINT32_MAX) {
            if (a->ir_index >= ir_own_operands(i) - 1) {
                em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "missing call operand");
                return NULL;
            }
            const IrValue *v = i->operands[1 + a->ir_index];
            if (em_reg_of(e, v)) {
                staged[j] = (EmMem){0};
                continue;
            }
            staged[j] = em_home(e, v);
            if (a->temporary) {
                const EmHome *h = e->homes + v->id;
                if (i->op == IR_BEGIN_APPLY_OP) {
                    uint32_t at = e->plan->lent_arguments[i->results[i->result_count - 1]->id];
                    staged[j] = em_at(em_slot(e, at), lent);
                    lent += (h->size + 15u) & ~15u;
                } else staged[j] = em_scratch(e, h->size, h->align);
                em_copy_bytes(e, staged[j], em_home(e, v), h->size);
            }
        } else if (a->kind == ABI_ARG_SELECTOR) {
            staged[j] = em_home(e, i->operands[0]);
        } else if (a->kind != ABI_ARG_RESULT_ADDRESS && a->kind != ABI_ARG_ERROR_ADDRESS && a->kind != ABI_ARG_CORO_BUFFER &&
                   a->kind != ABI_ARG_ASYNC_CONTEXT && a->kind != ABI_ARG_CONTEXT && a->kind != ABI_ARG_BLOCK) {
            const bool pack = a->kind == ABI_ARG_PACK_LENGTH || a->kind == ABI_ARG_METADATA_PACK ||
                              a->kind == ABI_ARG_WITNESS_PACK;
            if (pack ? !em_pack_argument(e, 9, a, packs) : !em_generic_argument(e, 9, a)) return NULL;
            staged[j] = em_scratch(e, 8, 8);
            em_store(e, 9, staged[j], 8);
        }
    }
    return em_ok(e) ? staged : NULL;
}

static bool pass_args(EmFn *e, const IrInst *i, const AbiCall *abi, const EmMem *staged,
                      EmMem result, EmMem error, bool tail, uint32_t deferred_gen,
                      bool allow_direct_gen) {
    const IrValue *target = i->operands[0];
    uint32_t visible = 0;
    /* Emit the single deferred generic arg before any other x0..x7 arg so a
     * metadata accessor call cannot clobber already-loaded argument regs. */
    if (deferred_gen != UINT32_MAX) {
        const AbiArg *a = abi->args + deferred_gen;
        if (!em_generic_argument(e, a->spots[0].reg, a)) return false;
    } else if (allow_direct_gen) {
        /* Direct generic/opened-existential args emit pure loads, though helpers
         * may temporarily use x0. Populate non-x0 spots first, then x0. */
        for (int pass = 0; pass < 2; ++pass) {
            for (uint32_t j = 0; j < abi->arg_count; ++j) {
                if (!is_staged_direct_gen(e, abi, j, deferred_gen, allow_direct_gen)) continue;
                const AbiArg *a = abi->args + j;
                bool is_x0 = (a->spots[0].reg == 0);
                if (is_x0 != (pass == 1)) continue;
                if (!em_generic_argument(e, a->spots[0].reg, a)) return false;
            }
        }
    }
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *a = abi->args + j;
        if (j == deferred_gen || is_staged_direct_gen(e, abi, j, deferred_gen, allow_direct_gen)) continue;
        if (tail && a->count == 1 && a->spots[0].where == ABI_X && a->spots[0].reg == 20) {
            if (a->ir_index != UINT32_MAX) ++visible;
            continue;                  /* caller's exact incoming x20 stays untouched (or restored) */
        }
        if (a->ir_index != UINT32_MAX) {
            const IrValue *v = i->operands[a->ir_index + 1];
            int rh = em_reg_of(e, v);
            if (rh) {
                if (a->temporary || v->is_addr || a->count != 1 || a->spots->where != ABI_X)
                    return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid register-homed call arg");
                if (a->pieces->bits == 1)
                    em_word(e, 0x12000000u | ((uint32_t)rh << 5) | (uint32_t)a->spots->reg);
                else if (a->pieces->sign_extend && a->pieces->size < 4)
                    em_word(e, 0x13000000u | (a->pieces->size * 8u - 1) << 10 | ((uint32_t)rh << 5) | (uint32_t)a->spots->reg);
                else
                    em_regalloc_mov(e, a->spots->reg, rh);
            } else if (a->temporary || v->is_addr) {
                if (!pointer_arg(e, a, v, staged[j])) return false;
            } else if (!em_pass(e, staged[j], a->pieces, a->spots, a->count, true)) return false;
            ++visible;
        } else if (a->kind == ABI_ARG_RESULT_ADDRESS || a->kind == ABI_ARG_ERROR_ADDRESS) {
            if (tail && a->kind == ABI_ARG_RESULT_ADDRESS)
                em_load(e, a->spots->reg, em_slot(e, e->plan->result_address), 8);
            else if (!pointer_arg(e, a, NULL, a->kind == ABI_ARG_RESULT_ADDRESS ? result : error)) return false;
        } else if (a->kind == ABI_ARG_CORO_BUFFER) {
            em_lea(e, a->spots->reg, em_home(e, i->results[i->result_count - 1]));
        } else if (a->kind == ABI_ARG_ASYNC_CONTEXT) {
            continue;                  /* em_async_call_end */
        } else if (a->kind == ABI_ARG_CONTEXT) {
            if (e->homes[target->id].size != 16)
                return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, i, "missing closure context");
            em_load(e, 20, em_at(em_home(e, target), 8), 8);
        } else if (a->kind == ABI_ARG_BLOCK) {
            em_load(e, 0, em_home(e, target), 8);
        } else if (!em_pass(e, staged[j], a->pieces, a->spots, a->count, true)) return false;
    }
    if (visible != ir_own_operands(i) - 1)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "call operand count mismatch");
    return em_ok(e);
}

static bool receive(EmFn *e, const AbiResults *r, EmMem dst) {
    /* An indirect result was written to its place by the callee, an indirect yield is the callee's own memory. */
    return r->indirect || em_pass(e, dst, r->pieces, r->spots, r->piece_count, false);
}

static bool fast_tail_resolve_addr(EmFn *e, const IrBlock *entry, const IrValue *v,
                                   uint8_t *out_reg, uint32_t *out_off) {
    if (!v) return false;
    if (!v->def) {
        for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
            const AbiArg *ea = &e->abi->args[ej];
            if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == v) {
                *out_reg = ea->spots[0].reg;
                *out_off = 0;
                return true;
            }
        }
        return false;
    }
    if (v->def->op == IR_PROJECT_BOX_OP && v->def->operand_count == 1) {
        uint32_t box_off = 0;
        if (!em_fixed_box_offset(e, v->def->at.ty, &box_off)) return false;
        const IrValue *box = v->def->operands[0];
        for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
            const AbiArg *ea = &e->abi->args[ej];
            if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == box) {
                *out_reg = ea->spots[0].reg;
                *out_off = box_off;
                return true;
            }
        }
    }
    return false;
}

static bool emit_fast_tail(EmFn *e, const IrInst *i, const AbiCall *abi, const IrFunc *direct) {
    const IrBlock *entry = e->f->blocks.items[0];
    /* Phase 1: register-to-register pass-through moves (and indirect target move to x9). */
    if (!direct) {
        const IrValue *target = i->operands[0];
        for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
            const AbiArg *ea = &e->abi->args[ej];
            if (ea->ir_index < entry->params.count && entry->params.items[ea->ir_index] == target) {
                uint32_t r = ea->spots[0].reg;
                if (r != 9) em_word(e, 0xaa0003e9u | (r << 16)); /* mov x9, x<r> */
                break;
            }
        }
    }
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *ca = &abi->args[j];
        if (ca->kind == ABI_ARG_RESULT_ADDRESS || ca->ir_index == UINT32_MAX) continue;
        const IrValue *v = i->operands[1 + ca->ir_index];
        if (v->def && (v->def->op == IR_PROJECT_BOX_OP || v->def->op == IR_LOAD_OP)) continue;
        const AbiArg *ea = NULL;
        for (uint32_t ej = 0; ej < e->abi->arg_count; ++ej) {
            const AbiArg *cand = &e->abi->args[ej];
            if (cand->ir_index < entry->params.count && entry->params.items[cand->ir_index] == v) {
                ea = cand;
                break;
            }
        }
        if (!ea) return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "fast tail argument missing");
        for (uint32_t k = 0; k < ca->count; ++k) {
            if (ea->spots[k].reg == ca->spots[k].reg) continue;
            em_word(e, 0xaa0003e0u | ((uint32_t)ea->spots[k].reg << 16) | (uint32_t)ca->spots[k].reg);
        }
    }
    /* Phase 2: fused project_box adds and trivial/takable fixed loads. */
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *ca = &abi->args[j];
        if (ca->kind == ABI_ARG_RESULT_ADDRESS || ca->ir_index == UINT32_MAX) continue;
        const IrValue *v = i->operands[1 + ca->ir_index];
        if (!v->def) continue;
        if (v->def->op == IR_PROJECT_BOX_OP) {
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_resolve_addr(e, entry, v, &br, &bo))
                return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "fast tail project_box missing");
            em_lea(e, ca->spots[0].reg, (EmMem){br, (int64_t)bo});
        } else if (v->def->op == IR_LOAD_OP) {
            uint8_t br = 0; uint32_t bo = 0;
            if (!fast_tail_resolve_addr(e, entry, v->def->operands[0], &br, &bo))
                return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "fast tail load base missing");
            for (uint32_t k = 0; k < ca->count; ++k) {
                AbiSpot cs = ca->spots[k];
                AbiPiece cp = ca->pieces[k];
                EmMem m = (EmMem){br, (int64_t)(bo + cp.offset)};
                if (cs.where == ABI_D) {
                    em_load_fp(e, cs.reg, m, cp.size);
                } else if (cp.cls == ABI_PAIR && cp.size == 16) {
                    em_word(e, em_pair_word(0xa9400000u, cs.reg, cs.reg + 1, m));
                } else {
                    em_load(e, cs.reg, m, cp.size);
                    if (cp.bits == 1)
                        em_word(e, 0x12000000u | (uint32_t)cs.reg << 5 | cs.reg);
                    if (cp.sign_extend && cp.size < 4)
                        em_word(e, 0x13000000u | (cp.size * 8u - 1) << 10 | (uint32_t)cs.reg << 5 | cs.reg);
                }
            }
        }
    }
    if (direct) me_emit_b(e->em->me, e->em->cg->secs.text, one_printf(e->cx->scratch, "_%s", direct->symbol));
    else em_word(e, 0xd61f0120u); /* br x9 */
    e->state->tail_returned = true;
    return em_ok(e);
}

bool em_call(EmFn *e, const IrInst *i, const AbiCall *abi) {
    bool attempt = i->op == IR_TRY_APPLY_OP, coro = i->op == IR_BEGIN_APPLY_OP;
    bool async = abi && abi->is_async;
    if (!abi || (async && (coro || abi->is_c || e->frame != EM_ASYNC)) || (abi->resume != NULL) != (coro || async) ||
        (coro && (abi->may_throw || !i->result_count)) ||
        (!attempt && !coro && i->op != IR_APPLY_OP) || !ir_own_operands(i) ||
        (attempt && (!abi->may_throw || i->at.succ_count != 2)) ||
        (!attempt && abi->may_throw && !(i->at.flags & IR_F_NOTHROW)) ||
        (!async && abi->stack_size > e->plan->outgoing_bytes))
        return em_refuse(e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, i, "unsupported call convention");
    const IrValue *target = i->operands[0];
    const IrFunc *direct = target->def && target->def->op == IR_FUNCTION_REF_OP ? target->def->at.func : NULL;
    if (e->plan->fast_tail) return emit_fast_tail(e, i, abi, direct);
    const AbiResults *r = coro ? &abi->resume->yields : &abi->results, *failure = &abi->error;
    if (!attempt && r->count + coro != i->result_count)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "call result count mismatch");
    int single_reg = (!attempt && r->count == 1) ? em_reg_of(e, i->results[0]) : 0;
    EmMem result = single_reg ? (EmMem){0} : (!attempt && r->count == 1 ? em_home(e, i->results[0]) : em_scratch(e, r->size, r->align));
    EmMem error = {0};
    if (failure->size) error = em_scratch(e, failure->size, failure->align);
    bool message = abi->sig->rep == IR_REP_OBJC_METHOD;
    bool super = message && target->def && target->def->op == IR_OBJC_SUPER_METHOD_OP;
    bool tail = !e->state->memo && em_call_can_tail(e, i, abi);
    bool allow_direct_gen = !async && !coro && !tail && !super && !message;
    uint32_t deferred_gen = single_generic_arg(abi, allow_direct_gen);
    uint32_t packs = 0;
    const EmMem *staged = prepare(e, i, abi, &packs, deferred_gen, allow_direct_gen);
    if (!staged) return false;
    /* What yields may use the array until it is resumed for the last time. */
    if (coro && packs) return em_refuse(e, ONE_WHY_TODO, ONE_CAP_PACKS, i, "a parameter pack for a function that yields");
    EmMem record = {0};
    if (super) {
        record = em_scratch(e, 16, 8);
        if (!em_super_record(e, target->def, record)) return false;
    }
    AfCall call;
    if ((async && !em_async_call_begin(e, i, abi, direct, &call)) ||
        !pass_args(e, i, abi, staged, result, error, tail, deferred_gen, allow_direct_gen) ||
        (async && !em_async_call_end(e, abi, &call))) return false;
    if (tail) {
        if (!direct) em_load(e, 9, em_home(e, target), 8);
        em_frame_restore(e);
        if (direct) me_emit_b(e->em->me, e->em->cg->secs.text, one_printf(e->cx->scratch, "_%s", direct->symbol));
        else em_word(e, 0xd61f0120u); /* br x9 */
        e->state->tail_returned = true;
        return em_ok(e);
    }
    if (abi->may_throw && !async) em_const(e, abi->status_spot.reg, 0);
    if (async) {
        /* It has run: the results are in their registers. */
    } else if (message) {
        if (super) {
            em_store(e, 0, record, 8);
            em_lea(e, 0, record);
        }
        em_runtime(e, super ? "objc_msgSendSuper2" : "objc_msgSend");
    } else if (abi->sig->rep == IR_REP_BLOCK) {
        em_load(e, 9, (EmMem){0, 16}, 8);
        em_word(e, 0xd63f0120u);
    } else if (direct) em_runtime(e, direct->symbol);
    else {
        em_load(e, 9, em_home(e, target), 8);
        em_word(e, 0xd63f0120u); /* blr x9 */
    }
    if (abi->is_c && abi->sig->result_count && abi->sig->results[0].conv == IR_OUT_AUTORELEASED) {
        /* The return-value handshake requires this marker immediately
         * after the call, before saving or moving the returned object. */
        em_word(e, 0xaa1d03fdu); /* mov x29, x29 */
        em_runtime(e, "objc_retainAutoreleasedReturnValue");
    }
    em_pack_close(e, packs);
    if (attempt) {
        int failed = em_label(e);
        em_jump_zero(e, abi->status_spot.reg, true, false, failed);
        if (r->count == 1 && !r->indirect && r->piece_count == 1 && r->spots->where == ABI_X &&
            r->pieces->size <= 8 && !r->pieces->sign_extend && r->pieces->bits != 1 &&
            i->at.succs[0].count == 0 && i->at.succs[0].block && i->at.succs[0].block->params.count == 1 &&
            e->labels && i->at.succs[0].block->id < e->f->block_count &&
            !i->at.succs[0].block->params.items[0]->is_addr) {
            const IrValue *dst = i->at.succs[0].block->params.items[0];
            int rh = em_reg_of(e, dst);
            if (rh && e->homes[dst->id].size == r->pieces->size) {
                em_regalloc_zext(e, rh, r->spots->reg, dst, r->pieces->size);
                em_jump(e, e->labels[i->at.succs[0].block->id]);
            } else if (e->homes[dst->id].kind == EM_HOME_SLOT &&
                       e->homes[dst->id].size == r->pieces->size) {
                em_put(e, r->spots->reg, dst);
                em_jump(e, e->labels[i->at.succs[0].block->id]);
            } else {
                if (!receive(e, r, result) || !em_result_edge(e, i, 0, r, result)) return false;
            }
        } else {
            if (!receive(e, r, result) || !em_result_edge(e, i, 0, r, result)) return false;
        }
        em_place(e, failed);
        if (failure->count == 1 && !failure->indirect && failure->piece_count == 1 && failure->spots->where == ABI_X &&
            failure->pieces->size <= 8 && !failure->pieces->sign_extend && failure->pieces->bits != 1 &&
            i->at.succs[1].count == 0 && i->at.succs[1].block && i->at.succs[1].block->params.count == 1 &&
            e->labels && i->at.succs[1].block->id < e->f->block_count &&
            !i->at.succs[1].block->params.items[0]->is_addr) {
            const IrValue *dst = i->at.succs[1].block->params.items[0];
            int rh = em_reg_of(e, dst);
            if (rh && e->homes[dst->id].size == failure->pieces->size) {
                em_regalloc_zext(e, rh, failure->spots->reg, dst, failure->pieces->size);
                em_jump(e, e->labels[i->at.succs[1].block->id]);
                return em_ok(e);
            }
            if (e->homes[dst->id].kind == EM_HOME_SLOT &&
                e->homes[dst->id].size == failure->pieces->size) {
                em_put(e, failure->spots->reg, dst);
                em_jump(e, e->labels[i->at.succs[1].block->id]);
                return em_ok(e);
            }
        }
        if (!receive(e, failure, error)) return false;
        return em_result_edge(e, i, 1, failure, error);
    }
    if (coro) {
        em_store(e, 0, em_at(em_home(e, i->results[r->count]), EM_CALLER_BYTES), 8);
        if (r->indirect) em_copy_bytes(e, result, (EmMem){r->spots->reg, 0}, e->homes[i->results[0]->id].size);
    }
    if (single_reg) {
        if (r->indirect || r->piece_count != 1 || r->spots->where != ABI_X)
            return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "invalid register-homed call result");
        em_regalloc_zext(e, single_reg, r->spots->reg, i->results[0], e->homes[i->results[0]->id].size);
    } else if (!receive(e, r, result)) return false;
    if (r->count > 1)
        for (uint32_t j = 0; j < r->count; ++j)
            em_copy_bytes(e, em_home(e, i->results[j]), em_at(result, r->slots[j].offset), r->slots[j].size);
    return em_ok(e);
}

static bool frame_word(const EmFn *e, const IrValue *v) {
    return v->is_addr && e->homes[v->id].kind == EM_HOME_FRAME_ADDR && e->homes[v->id].size == 8 &&
           !em_slot_reg_of(e, v);
}

/* The standard pointer optionals have one word of storage. Zero is
 * nil and every other bit pattern denotes the pointer itself. Only
 * use this representation for direct calls on these concrete types.
 * The pointee may depend on an enclosing type parameter. */
static bool pointer_optional(EmFn *e, const IrValue *v) {
    const Dcl *d = ty_decl(ty_wrapped(e->cx, v->ty));
    return dcl_is_known(e->cx, d, DCL_K_UNSAFE_POINTER) ||
           dcl_is_known(e->cx, d, DCL_K_UNSAFE_MUTABLE_POINTER) ||
           dcl_is_known(e->cx, d, DCL_K_UNSAFE_RAW_POINTER) ||
           dcl_is_known(e->cx, d, DCL_K_UNSAFE_MUTABLE_RAW_POINTER) ||
           dcl_is_known(e->cx, d, DCL_K_OPAQUE_POINTER);
}

static bool fold_pointer_apply(EmFn *e, const IrInst *i, const char *name) {
    if (!pointer_optional(e, i->operands[1])) return false;
    const IrValue *first = i->operands[1];
    if (i->operand_count == 3 && i->result_count == 1) {
        const bool signed_word = strcmp(name, "$sSi10bitPatternSixSg_tcs8_PointerRzlufC") == 0;
        if (!signed_word && strcmp(name, "$sSu10bitPatternSuxSg_tcs8_PointerRzlufC")) return false;
        if (!dcl_is_known(e->cx, ty_decl(i->results[0]->ty), signed_word ? DCL_K_INT : DCL_K_UINT)) return false;
        em_load(e, 9, em_home(e, first), 8);
        em_put(e, 9, i->results[0]);
        return true;
    }
    if (i->operand_count != 4) return false;
    const IrValue *second = i->operands[2];
    if (i->result_count == 0) {
        const bool signed_word = strcmp(name, "$ss8_PointerPsE10bitPatternxSgSi_tcfC") == 0;
        if (!signed_word && strcmp(name, "$ss8_PointerPsE10bitPatternxSgSu_tcfC")) return false;
        if (second->is_addr || !dcl_is_known(e->cx, ty_decl(second->ty), signed_word ? DCL_K_INT : DCL_K_UINT)) return false;
        em_get(e, 9, second);
        em_store(e, 9, em_home(e, first), 8);
        return true;
    }
    if (first->ty != second->ty || !frame_word(e, second) ||
        !dcl_is_known(e->cx, ty_decl(i->results[0]->ty), DCL_K_BOOL)) return false;
    const bool eq = strcmp(name, "$sSqsSQRzlE2eeoiySbxSg_ABtFZ") == 0;
    if (!eq && strcmp(name, "$sSQsE2neoiySbx_xtFZ")) return false;
    em_load(e, 9, em_home(e, first), 8);
    em_load(e, 10, em_home(e, second), 8);
    em_word(e, 0xEB0A013Fu);                           /* cmp x9, x10 */
    em_word(e, eq ? 0x9A9F17E9u : 0x9A9F07E9u);       /* cset x9, eq/ne */
    em_put(e, 9, i->results[0]);
    return true;
}

static bool integer_word(OneCx *cx, const Ty *t, bool *is_signed) {
    const Dcl *d = ty_decl(t);
    bool sign = dcl_is_known(cx, d, DCL_K_INT) || dcl_is_known(cx, d, DCL_K_INT64);
    if (is_signed) *is_signed = sign;
    return sign || dcl_is_known(cx, d, DCL_K_UINT) || dcl_is_known(cx, d, DCL_K_UINT64);
}

/* Masking shifts use the low six bits of the count for a full word,
 * including negative and oversized counts. Preserve the distinction
 * between arithmetic and logical right shift. */
static bool fold_word_shift(EmFn *e, const IrInst *i, const char *name) {
    const bool left = strcmp(name, "$ss17FixedWidthIntegerPsE3alloiyxx_qd__tSzRd__lFZ") == 0;
    if (!left && strcmp(name, "$ss17FixedWidthIntegerPsE3aggoiyxx_qd__tSzRd__lFZ")) return false;
    const IrValue *out = i->operands[1], *value = i->operands[2], *count = i->operands[3];
    bool sign;
    if (i->result_count || out->ty != value->ty || !frame_word(e, value) || !frame_word(e, count) ||
        !integer_word(e->cx, value->ty, &sign) || !integer_word(e->cx, count->ty, NULL)) return false;
    em_load(e, 9, em_home(e, value), 8);
    em_load(e, 10, em_home(e, count), 8);
    /* lslv, asrv or lsrv x9, x9, x10 */
    em_word(e, left ? 0x9ACA2129u : sign ? 0x9ACA2929u : 0x9ACA2529u);
    em_store(e, 9, em_home(e, out), 8);
    return true;
}

static bool fold_word_apply(EmFn *e, const IrInst *i) {
    if (e->plan->fast_tail || i->operand_count < 3 || i->operand_count > 5 ||
        i->result_count > 1 || (i->result_count && i->results[0]->is_addr)) return false;
    const IrInst *ref = i->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || !fn->symbol || !fn->decl || !frame_word(e, i->operands[1])) return false;
    const Dcl *word = dcl_known(e->cx, DCL_K_INT);
    if (!word || dcl_module_of(fn->decl) != dcl_module_of(word)) return false;
    return i->operand_count == 5 ? fold_word_shift(e, i, fn->symbol) : fold_pointer_apply(e, i, fn->symbol);
}

bool em_op_apply(EmFn *e, const IrInst *i) {
    if (em_try_fold_literal_apply(e, i) || fold_word_apply(e, i)) return em_ok(e);
    const AbiCall *call = em_call_plan(e, i);
    if (call && call->is_c) return em_foreign_call(e, i, call);
    if (call && call->is_async && em_waits_in_runtime(i)) return em_runtime_wait(e, i);
    return em_call(e, i, call);
}

bool em_op_try_apply(EmFn *e, const IrInst *i) {
    const AbiCall *call = em_call_plan(e, i);
    if (call && call->is_async && em_waits_in_runtime(i)) return em_runtime_wait(e, i);
    return em_call(e, i, call);
}

/* References point at slots registered when the image loads. Loading
 * the slot supplies the canonical selector or protocol object. */
static bool reference_slot(EmFn *e, int reg, const char *name) {
    if (!name) return false;
    em_symbol(e, reg, name, true);
    em_load(e, reg, (EmMem){(uint8_t)reg, 0}, 8);
    return em_ok(e);
}

static bool selector(EmFn *e, const IrInst *i, int reg) {
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_OBJC_CALLS, i->loc)) return false;
    StrView text = i->at.text;
    if (!text.len && i->at.decl) {
        const char *name = objc_selector(e->cx, i->at.decl);
        if (name) text = sv_from_cstr(name);
    }
    if (!text.ptr || !text.len || text.len > INT_MAX || memchr(text.ptr, 0, text.len))
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CALLS, i, "missing or invalid selector");
    return reference_slot(e, reg, rq_objc_selector(e->cx, text, i->loc));
}

bool em_op_objc_selector(EmFn *e, const IrInst *i) {
    if (!selector(e, i, 9)) return false;
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_objc_protocol(EmFn *e, const IrInst *i) {
    if (!one_use(e->cx, ONE_EMIT, ONE_CAP_OBJC_CALLS, i->loc)) return false;
    const Dcl *proto = i->at.decl;
    if (!proto || proto->kind != DCL_PROTOCOL || !(proto->flags & DCL_F_OBJC))
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CALLS, i, "missing foreign protocol");
    if (!reference_slot(e, 9, rq_objc_protocol(e->cx, proto, i->loc))) return false;
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

static bool message_lookup(EmFn *e, const IrInst *i) {
    if (!i->at.sig || i->at.sig->rep != IR_REP_OBJC_METHOD || i->operand_count != 1 ||
        i->result_count != 1 || i->operands[0]->is_addr)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_OBJC_CALLS, i, "invalid message lookup");
    return em_op_objc_selector(e, i);
}

bool em_op_objc_method(EmFn *e, const IrInst *i) { return message_lookup(e, i); }
bool em_op_objc_super_method(EmFn *e, const IrInst *i) { return message_lookup(e, i); }

bool em_op_dynamic_method_br(EmFn *e, const IrInst *i) {
    if (!i->at.sig || i->at.sig->rep != IR_REP_OBJC_METHOD || i->at.succ_count != 2 ||
        ir_own_operands(i) != 1 || i->operands[0]->is_addr)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_OBJC_CALLS, i, "invalid optional message");
    /* The test can run arbitrary code. Keep the selector in the frame
     * until the edge installs both implicit and explicit arguments. */
    EmMem method = em_scratch(e, 8, 8);
    if (!selector(e, i, 2)) return false;
    em_store(e, 2, method, 8);
    const char *query = rq_objc_selector(e->cx, sv_from_cstr("respondsToSelector:"), i->loc);
    if (!reference_slot(e, 1, query)) return false;
    em_get(e, 0, i->operands[0]);
    em_runtime(e, "objc_msgSend");
    em_word(e, 0x12000000u); /* and w0, w0, #1 */
    int missing = em_label(e);
    em_jump_zero(e, 0, false, true, missing);
    AbiResult word = {.size = 8, .align = 8};
    AbiResults result = {.slots = &word, .count = 1, .size = 8, .align = 8};
    if (!em_result_edge(e, i, 0, &result, method)) return false;
    em_place(e, missing);
    return em_edge(e, i, 1);
}
