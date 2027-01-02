/*
 * ir_opt_arc.c: general ownership-preserving OSSA / ARC & escape-promotion pass.
 *
 * All transforms are proven safe on canonical OSSA IR and re-verified by
 * ir_verify_func() after ir_opt_func():
 *   1. arc_inline_owned: inlines small acyclic callees that carry @owned
 *      values, alloc_ref, alloc_box, ref_element_addr, borrow pairs, and enum ops.
 *   2. arc_partial_apply_devirt: forwards direct apply calls on known
 *      non-escaping partial_apply closures straight to the underlying callee.
 *   3. arc_release_hoist: moves destroy_value of trivial-deinit values earlier
 *      to their last use without crossing calls, traps, is_unique, or destroys.
 *   4. arc_forward_copies: converts %c = copy_value %x ... destroy_value %x
 *      into a direct move of %x, and folds redundant store [init] of trivial
 *      enums unconditionally overwritten by store [assign] on the same field.
 *   5. arc_retain_sink: sinks copy_value into consuming branch arms and cancels
 *      copy_value + destroy_value on non-consuming arms.
 *   6. arc_capture_promotion: forwards immutable non-escaping alloc_box loads
 *      directly from their unique store [init] and removes dead boxes.
 *   7. arc_alloc_box_to_stack: promotes non-escaping single-owner alloc_box
 *      to LIFO-balanced alloc_stack (eliminating heap box alloc/release).
 *   8. arc_dead_object_elim: deletes dead non-escaping trivial-deinit alloc_ref
 *      instances and scalarizes live ones with known fixed fields to LIFO
 *      alloc_stack slots (eliminating heap object alloc/release/exclusivity).
 *   9. arc_take_forward / arc_slot_take_last / arc_unique_take_next: eliminates
 *      redundant retains on non-escaping slots and uniquely-owned links.
 *  10. arc_strip_local_dynamic_access / arc_access_enforcement_dom: strips
 *      IR_F_DYNAMIC on non-escaping allocations and dominated read accesses.
 *  11. arc_copy_to_borrow: converts strictly read-only COW-safe copy_value +
 *      destroy_value pairs into begin_borrow + end_borrow.
 *  12. arc_coro_elide: removes redundant consecutive hop_to_executor ops to
 *      the exact same executor with no intervening call/suspend/yield.
 */
#include "ir_opt_arc.h"
#include "ir_opt.h"
#include "ir_effects.h"
#include "ir_opt_utf8.h"
#include "ir_pass.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

static bool keep_dbg(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool has_scope_use(const IrFunc *f, const IrValue *v) {
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == v) return true;
    }
    return false;
}

static void replace_single_value(IrFunc *f, Arena *arena, const IrValue *from, IrValue *to) {
    if (!from || !to || from == to) return;
    uint32_t vc = f->value_count;
    if (from->id >= vc) return;
    IrValue **by = ONE_NEW_N(arena, IrValue *, vc);
    by[from->id] = to;
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        if (f->scopes.items[s]->value == from) f->scopes.items[s]->value = to;
    }
    ir_replace_uses(f, by);
}

/* Strip begin_access wrappers to find the underlying address root. */
static const IrValue *unwrap_addr(const IrValue *v) {
    for (int depth = 0; depth < 8 && v && v->def; depth++) {
        IrOp op = v->def->op;
        if (op == IR_BEGIN_ACCESS_OP && v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

/* Same underlying root alloc_stack slot? */
static const IrValue *slot_root_of(const IrValue *addr) {
    const IrValue *u = unwrap_addr(addr);
    if (u && u->def && u->def->op == IR_ALLOC_STACK_OP && u->is_addr) return u;
    return NULL;
}

/* Unwrap begin_access / static field projections to find an @inout entry parameter root. */
static const IrValue *inout_root_of(const IrFunc *f, const IrValue *addr) {
    if (!f || !f->sig || !f->blocks.count || !addr) return NULL;
    const IrValue *v = addr;
    for (int depth = 0; depth < 8 && v && v->def; depth++) {
        IrOp op = v->def->op;
        if ((op == IR_BEGIN_ACCESS_OP || op == IR_STRUCT_ELEMENT_ADDR_OP ||
             op == IR_TUPLE_ELEMENT_ADDR_OP) && v->def->operand_count >= 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    if (!v || v->def || !v->is_addr || v->block != f->blocks.items[0]) return NULL;
    const IrSig *sig = f->sig;
    uint32_t off = 0;
    for (uint32_t r = 0; r < sig->result_count; r++) {
        if (ir_conv_is_addr(sig->results[r].conv)) off++;
    }
    if (ir_sig_error_addr(sig)) off++;
    if (v->index < off || v->index - off >= sig->param_count) return NULL;
    return sig->params[v->index - off].conv == IR_INDIRECT_INOUT ? v : NULL;
}

/* Follow pure borrowing / forwarding on an object reference. */
static const IrValue *unwrap_obj(const IrValue *v) {
    for (int depth = 0; depth < 8 && v && v->def; depth++) {
        IrOp op = v->def->op;
        if ((op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP) &&
            v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

/* True if the instruction is purely local and cannot run arbitrary Swift code
 * (including deinits, throwing, yielding, or accessing unknown memory). */
static bool is_no_call_local_op(const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_MOVE_VALUE_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_COND_FAIL_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_END_ACCESS_OP:
        return true;
    case IR_BEGIN_ACCESS_OP:
        return !(i->at.flags & IR_F_DYNAMIC);
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STORE_OP:
        return (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) != 0;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id == IR_BI_NONE) return false;
        return (ir_builtins[id].flags & IR_BIF_CALL) == 0;
    }
    default:
        return false;
    }
}

/* True if instruction pushes or pops an IR LIFO stack slot. */
static int stack_depth_delta(const IrInst *i) {
    if (i->op == IR_ALLOC_STACK_OP || i->op == IR_ALLOC_PACK_OP ||
        (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)))
        return 1;
    if (i->op == IR_DEALLOC_STACK_OP || i->op == IR_DEALLOC_PACK_OP)
        return -1;
    return 0;
}

static bool inst_is_pure_no_trap(const IrInst *i) {
    if (i->op == IR_COND_FAIL_OP || i->op == IR_IS_UNIQUE_OP) return false;
    return is_no_call_local_op(i);
}

static bool inst_uses_value(const IrInst *i, const IrValue *v) {
    for (uint32_t k = 0; k < i->operand_count; k++) {
        if (i->operands[k] == v) return true;
    }
    return false;
}

/* True if the instruction can be safely executed between load [take] S and
 * store [init] S. */
static bool is_safe_between_take_init(const IrInst *i, const IrValue *slot) {
    if (i->op == IR_ALLOC_REF_OP && i->operand_count == 0) return true;
    if (i->op == IR_COPY_VALUE_OP && i->operand_count == 1) return true;
    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY) && i->operand_count == 1)
        return slot_root_of(i->operands[0]) != slot;
    if (i->op == IR_BEGIN_ACCESS_OP && (i->at.flags & IR_F_DYNAMIC) && i->operand_count == 1) {
        const IrValue *u = unwrap_addr(i->operands[0]);
        return u && u->def && u->def->op == IR_REF_ELEMENT_ADDR_OP;
    }
    if (i->op == IR_STORE_OP && i->operand_count == 2) {
        if (slot_root_of(i->operands[1]) == slot) return false;
        return (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) != 0;
    }
    if (!is_no_call_local_op(i)) return false;
    for (uint32_t k = 0; k < i->operand_count; k++) {
        if (i->operands[k] == slot || slot_root_of(i->operands[k]) == slot) return false;
    }
    return true;
}

/* True if an alloc_stack slot is strictly non-escaping inside f. */
static bool is_nonescaping_slot(const IrFunc *f, const IrValue *slot) {
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op) continue;
                const IrValue *r = slot_root_of(op);
                if (r != slot) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                    if (k != 0 || (i->at.flags & IR_F_DYNAMIC)) return false;
                    break;
                case IR_END_ACCESS_OP:
                    if (k != 0) return false;
                    break;
                case IR_LOAD_OP:
                case IR_LOAD_BORROW_OP:
                    if (k != 0) return false;
                    break;
                case IR_STORE_OP:
                    if (k != 1) return false;
                    break;
                case IR_DESTROY_ADDR_OP:
                case IR_DEALLOC_STACK_OP:
                    if (k != 0) return false;
                    break;
                case IR_DEBUG_VALUE_OP:
                case IR_FIX_LIFETIME_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool class_has_custom_deinit(OneCx *cx, const Ty *t) {
    if (!cx || !t) return true;
    const Ty *w = ty_wrapped(cx, t);
    if (w) t = w;
    for (int d = 0; d < 8 && t; d++) {
        if (!ty_is(t, TY_NOMINAL)) return true;
        const Dcl *decl = ty_decl(t);
        if (!decl || decl->kind != DCL_CLASS) return true;
        if (dcl_foreign(cx, decl) || dcl_reach(cx, decl) == DCL_OBJC) return true;
        DclList members = {0};
        if (!dcl_members(cx, decl, &members)) return true;
        for (uint32_t i = 0; i < members.count; i++) {
            if (members.items[i] && members.items[i]->kind == DCL_DEINIT &&
                !(members.items[i]->flags & DCL_F_IMPLICIT))
                return true;
        }
        t = ty_superclass(cx, t, NULL);
    }
    return false;
}

/* Verify that an allocation instruction `alloc_inst` whose lifetime ends at
 * every instruction marked in `is_end[id]` (or `is_end_inst`) obeys strict
 * LIFO stack discipline:
 *   - Every ending point has relative stack depth 0 (no inner alloc_stack /
 *     alloc_pack / partial_apply [on_stack] still open).
 *   - No pre-allocation stack slot is popped before the allocation ends.
 *   - No return / throw / unwind is reached while the allocation is still live.
 *   - No path loops back to `alloc_inst` while the allocation is still live.
 *   - Every block entry has a unique consistent (alive, rel_depth) state. */
static bool check_lifo_lifetime(IrFunc *f, Arena *arena, const IrInst *alloc_inst,
                                const bool *is_end_val, IrOp end_op1, IrOp end_op2) {
    uint32_t max_bid = f->block_count ? f->block_count : 1;
    uint32_t bc = f->blocks.count;
    IrBlock *start_bb = alloc_inst->block;
    if (!start_bb || start_bb->id >= max_bid) return false;

    /* 0 = unvisited, 1 = dead, 2 = alive */
    uint8_t *entry_state = ONE_NEW_N(arena, uint8_t, max_bid);
    int32_t *entry_depth = ONE_NEW_N(arena, int32_t, max_bid);
    IrBlock **work = ONE_NEW_N(arena, IrBlock *, bc + 4);
    uint32_t wp = 0;

    /* Simulate rest of alloc_inst's block. */
    bool alive = true;
    int32_t depth = 0;
    for (const IrInst *it = alloc_inst->next; it; it = it->next) {
        if ((it->op == end_op1 || it->op == end_op2) && it->operand_count == 1 &&
            is_end_val[it->operands[0]->id]) {
            if (!alive || depth != 0) return false;
            alive = false;
            continue;
        }
        if (alive) {
            depth += stack_depth_delta(it);
            if (depth < 0) return false;
        }
        if (it == start_bb->last) {
            if (it->op == IR_RETURN_OP || it->op == IR_THROW_OP || it->op == IR_UNWIND_OP) {
                if (alive) return false;
            }
            for (uint32_t s = 0; s < it->at.succ_count; s++) {
                IrBlock *sb = it->at.succs[s].block;
                if (!sb || sb->id >= max_bid) return false;
                if (sb == start_bb && alive) return false;
                uint8_t st = alive ? 2u : 1u;
                if (entry_state[sb->id] == 0) {
                    entry_state[sb->id] = st;
                    entry_depth[sb->id] = alive ? depth : 0;
                    work[wp++] = sb;
                } else if (entry_state[sb->id] != st || (alive && entry_depth[sb->id] != depth)) {
                    return false;
                }
            }
        }
    }

    while (wp > 0) {
        IrBlock *bb = work[--wp];
        if (!bb->last) return false;
        alive = (entry_state[bb->id] == 2u);
        depth = alive ? entry_depth[bb->id] : 0;
        for (const IrInst *it = bb->first; it; it = it->next) {
            if (it == alloc_inst && alive) return false;
            if ((it->op == end_op1 || it->op == end_op2) && it->operand_count == 1 &&
                is_end_val[it->operands[0]->id]) {
                if (!alive || depth != 0) return false;
                alive = false;
                continue;
            }
            if (alive) {
                depth += stack_depth_delta(it);
                if (depth < 0) return false;
            }
        }
        const IrInst *term = bb->last;
        if (term->op == IR_RETURN_OP || term->op == IR_THROW_OP || term->op == IR_UNWIND_OP) {
            if (alive) return false;
            continue;
        }
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            IrBlock *sb = term->at.succs[s].block;
            if (!sb || sb->id >= max_bid) return false;
            if (sb == start_bb && alive) return false;
            uint8_t st = alive ? 2u : 1u;
            if (entry_state[sb->id] == 0) {
                entry_state[sb->id] = st;
                entry_depth[sb->id] = alive ? depth : 0;
                work[wp++] = sb;
            } else if (entry_state[sb->id] != st || (alive && entry_depth[sb->id] != depth)) {
                return false;
            }
        }
    }
    return true;
}

/* ---- 1. Small acyclic @owned / box / initializer inliner ---- */

static bool is_arc_inline_std_read(const IrFunc *sub) {
    if (!sub || !sub->symbol) return false;
    return strcmp(sub->symbol, "$sSa5countSivg") == 0 ||
           strcmp(sub->symbol, "$sSayxSicig") == 0;
}

static bool is_arc_inline_op(const IrInst *ci, const IrFunc *cf, const IrFunc *caller,
                             uint32_t *calls_seen, bool is_size) {
    switch (ci->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_COND_FAIL_OP:
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_LOAD_BORROW_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_UPCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_LOAD_OP:
    case IR_STORE_OP:
    case IR_IS_UNIQUE_OP:
    case IR_ALLOC_BOX_OP:
    case IR_PROJECT_BOX_OP:
    case IR_DEALLOC_BOX_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_INDEX_ADDR_OP:
        return true;
    case IR_APPLY_OP: {
        uint32_t max_calls = is_size ? 1u : 2u;
        if (!calls_seen || *calls_seen >= max_calls) return false;
        if (ir_own_operands(ci) != ci->operand_count || ci->operand_count < 1 || ci->result_count > 1)
            return false;
        const IrValue *cv = ci->operands[0];
        if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func)
            return false;
        const IrFunc *sub = cv->def->at.func;
        if (sub == cf || sub == caller) return false;
        if (!is_size && is_arc_inline_std_read(sub) && !cf->generics &&
            sub->sig && !sub->sig->error && !sub->sig->async &&
            sub->sig->coro == IR_CORO_NONE) {
            (*calls_seen)++;
            return true;
        }
        if (sub->is_declaration || sub->refused ||
            sub->stage != IR_CANONICAL || sub->generics || sub->is_dynamic_replaceable ||
            sub->context || sub->defers.count || !sub->sig || sub->sig->error ||
            sub->sig->async || sub->sig->coro != IR_CORO_NONE || sub->sig->generics ||
            sub->sig->rep == IR_REP_C || sub->sig->rep == IR_REP_OBJC_METHOD ||
            sub->sig->rep == IR_REP_BLOCK || sub->sig->rep == IR_REP_WITNESS)
            return false;
        if (sub->blocks.count == 0 || sub->blocks.count > 4) return false;
        (*calls_seen)++;
        return true;
    }
    case IR_ALLOC_REF_OP:
        return ci->operand_count == 0 && !(ci->at.flags & IR_F_OBJC);
    case IR_ALLOC_STACK_OP:
        return ci->operand_count == 0 && ci->result_count == 1 &&
               ci->results[0]->is_addr && ci->results[0]->own == IR_NONE;
    case IR_DEALLOC_STACK_OP:
        return ci->operand_count == 1 && ci->result_count == 0 &&
               ci->operands[0]->is_addr && ci->operands[0]->own == IR_NONE;
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(ci->at.text);
        if (id == IR_BI_NONE) return false;
        return (ir_builtins[id].flags & IR_BIF_CALL) == 0;
    }
    default:
        return false;
    }
}

static bool arc_func_has_loop(const IrFunc *f, Arena *arena) {
    uint32_t nb = 0;
    IrBlock *const *topo = ir_order((IrFunc *)f, arena, &nb);
    if (!topo || nb < 2) return false;
    uint32_t *idx = ONE_NEW_N(arena, uint32_t, f->block_count ? f->block_count : 1);
    for (uint32_t b = 0; b < f->block_count; b++) idx[b] = nb;
    for (uint32_t b = 0; b < nb; b++) {
        if (topo[b]->id < f->block_count) idx[topo[b]->id] = b;
    }
    for (uint32_t b = 0; b < nb; b++) {
        const IrInst *term = topo[b]->last;
        if (!term) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *dst = term->at.succs[s].block;
            if (dst && dst->id < f->block_count && idx[dst->id] <= b)
                return true;
        }
    }
    return false;
}

static bool can_arc_inline_call(const IrModule *m, const IrFunc *caller, const IrInst *call,
                                Arena *arena, const IrFunc **callee_out, bool is_size) {
    if (!call || call->op != IR_APPLY_OP || call->result_count > 1) return false;
    bool keep_scopes = keep_dbg(m);
    if (!caller || (keep_scopes && caller->scopes.count != 0)) return false;
    uint32_t own = ir_own_operands(call);
    if (own != call->operand_count || own < 1) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) return false;
    const IrFunc *cf = cv->def->at.func;
    if (cf == caller || cf->is_declaration || cf->refused || cf->stage != IR_CANONICAL) return false;
    if (cf->generics || cf->is_dynamic_replaceable || cf->context || cf->defers.count ||
        (keep_scopes && cf->scopes.count))
        return false;
    if (!cf->sig || cf->sig->error || cf->sig->async || cf->sig->coro != IR_CORO_NONE ||
        cf->sig->generics || cf->sig->caller_iso || cf->sig->erased_iso ||
        cf->sig->rep == IR_REP_C || cf->sig->rep == IR_REP_OBJC_METHOD ||
        cf->sig->rep == IR_REP_BLOCK || cf->sig->rep == IR_REP_WITNESS)
        return false;
    if (caller->sig && caller->sig->async && !cf->sig->async &&
        arc_func_has_loop(cf, arena))
        return false;
    if (call->result_count == 1 && call->results[0]->is_addr) return false;

    uint32_t max_blocks = is_size ? 2u : 12u;
    uint32_t max_insts = is_size ? 16u : 96u;
    uint32_t max_allocs = 4u;
    if (!cf->blocks.count || cf->blocks.count > max_blocks || !cf->value_count) return false;
    if (caller->blocks.count + cf->blocks.count > 400u) return false;

    const IrBlock *entry = cf->blocks.items[0];
    if (cf->blocks.count == 1) {
        if (!entry->last || entry->last->op != IR_RETURN_OP) return false;
        if (call->result_count == 1 && entry->last->operand_count == 1 &&
            entry->last->operands[0]->own != call->results[0]->own)
            return false;
    }
    if (own - 1u != entry->params.count) return false;
    bool interesting = false;
    for (uint32_t k = 0; k < entry->params.count; k++) {
        const IrValue *p = entry->params.items[k];
        const IrValue *a = call->operands[1 + k];
        if (!p || !a || p->is_addr != a->is_addr || p->ty != a->ty || p->own != a->own) return false;
        if (p->own != IR_NONE) interesting = true;
    }
    if (call->result_count == 1 && call->results[0]->own != IR_NONE) interesting = true;

    uint32_t topo_n = 0;
    IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
    if (!topo || !topo_n || topo_n > max_blocks) return false;
    uint32_t *blk_pos = ONE_NEW_N(arena, uint32_t, cf->block_count ? cf->block_count : 1);
    for (uint32_t d = 0; d < cf->block_count; d++) blk_pos[d] = topo_n;
    for (uint32_t d = 0; d < topo_n; d++) {
        if (topo[d]->id < cf->block_count) blk_pos[topo[d]->id] = d;
    }

    const IrValue *blk_in[12][4];
    uint32_t blk_depth[12];
    bool blk_seen[12];
    memset(blk_depth, 0, sizeof blk_depth);
    memset(blk_seen, 0, sizeof blk_seen);
    blk_seen[0] = true;

    uint32_t inst_count = 0, alloc_count = 0, calls_seen = 0;
    for (uint32_t b = 0; b < topo_n; b++) {
        const IrBlock *bb = topo[b];
        if (!bb || !bb->last || !blk_seen[b]) return false;
        const IrValue *stk[4];
        uint32_t depth = blk_depth[b];
        for (uint32_t k = 0; k < depth; k++) stk[k] = blk_in[b][k];

        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (++inst_count > max_insts) return false;
            if (!is_arc_inline_op(ci, cf, caller, &calls_seen, is_size)) return false;
            if (ci->op == IR_APPLY_OP && ci->operands[0]->def &&
                is_arc_inline_std_read(ci->operands[0]->def->at.func))
                interesting = true;
            if (ci->op == IR_ALLOC_REF_OP || ci->op == IR_ALLOC_BOX_OP ||
                ci->op == IR_COPY_VALUE_OP || ci->op == IR_DESTROY_VALUE_OP ||
                ci->op == IR_REF_ELEMENT_ADDR_OP || ci->op == IR_IS_UNIQUE_OP)
                interesting = true;
            if (ci->op == IR_ALLOC_STACK_OP) {
                if (++alloc_count > max_allocs || depth >= max_allocs) return false;
                TlClass cls = tl_class(m->cx, ci->results[0]->ty, cf->generics);
                if (!cls.known || !cls.trivial) return false;
                stk[depth++] = ci->results[0];
            } else if (ci->op == IR_DEALLOC_STACK_OP) {
                if (!depth || stk[depth - 1] != ci->operands[0]) return false;
                depth--;
            }
            if (ci->op == IR_RETURN_OP) {
                if (depth != 0 || ci->operand_count != call->result_count) return false;
                if (call->result_count == 1) {
                    const IrValue *rv = ci->operands[0];
                    if (rv->is_addr || rv->ty != call->results[0]->ty)
                        return false;
                    if (rv->own != call->results[0]->own &&
                        !(rv->own == IR_NONE && call->results[0]->own == IR_OWNED))
                        return false;
                }
            }
            for (uint32_t s = 0; s < ci->at.succ_count; s++) {
                const IrBlock *dst = ci->at.succs[s].block;
                if (!dst || dst->id >= cf->block_count) return false;
                uint32_t dst_idx = blk_pos[dst->id];
                if (dst_idx <= b || dst_idx >= topo_n) return false;
                if (!blk_seen[dst_idx]) {
                    blk_seen[dst_idx] = true;
                    blk_depth[dst_idx] = depth;
                    for (uint32_t k = 0; k < depth; k++) blk_in[dst_idx][k] = stk[k];
                } else {
                    if (blk_depth[dst_idx] != depth) return false;
                    for (uint32_t k = 0; k < depth; k++) {
                        if (blk_in[dst_idx][k] != stk[k]) return false;
                    }
                }
            }
        }
    }
    if (!interesting) return false;
    if (is_size && inst_count > 10) return false;
    *callee_out = cf;
    return true;
}

static bool clone_arc_inst(IrB *cb, IrInst *before, const IrInst *ci,
                           IrValue *const *vmap, uint32_t vcap,
                           IrBlock *const *bmap, IrBlock *const *topo, uint32_t topo_n,
                           Arena *arena, IrValue **vmap_out) {
    IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
    for (uint32_t k = 0; k < ci->operand_count; k++) {
        uint32_t id = ci->operands[k]->id;
        if (id >= vcap || !vmap[id]) return false;
        ops[k] = vmap[id];
    }
    IrAttrs at = ci->at;
    if (ci->op == IR_ALLOC_STACK_OP || ci->op == IR_ALLOC_BOX_OP) at.decl = NULL;
    if (at.succ_count) {
        IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            ns[s] = at.succs[s];
            uint32_t idx = topo_n;
            for (uint32_t d = 0; d < topo_n; d++) {
                if (topo[d] == at.succs[s].block) { idx = d; break; }
            }
            if (idx >= topo_n || !bmap[idx]) return false;
            ns[s].block = bmap[idx];
        }
        at.succs = ns;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (ci->op == IR_BUILTIN_OP && ci->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
        for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
        rcount = ci->result_count;
    }
    IrInst *ni = before
        ? ir_insert_before(before, ci->op, ops, ci->operand_count, &at, rtypes, rcount)
        : irb_inst(cb, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
    if (!ni || ni->result_count != ci->result_count) return false;
    for (uint32_t r = 0; r < ci->result_count; r++) vmap_out[ci->results[r]->id] = ni->results[r];
    return true;
}

static bool arc_inline_owned(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused) return false;
    if (keep_dbg(m) && f->scopes.count != 0) return false;
    bool is_size = m->cx && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SIZE;
    bool any = false;

    for (uint32_t rounds = 0; rounds < 8; rounds++) {
        IrInst *target = NULL;
        const IrFunc *cf = NULL;
        uint32_t bc = 0;
        IrBlock *const *order = ir_order(f, arena, &bc);
        for (uint32_t b = 0; b < bc && !target; b++) {
            for (IrInst *i = order[b]->first; i; i = i->next) {
                if (can_arc_inline_call(m, f, i, arena, &cf, is_size)) {
                    target = i;
                    break;
                }
            }
        }
        if (!target || !cf) break;

        uint32_t vcap = cf->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap);
        const IrBlock *centry = cf->blocks.items[0];
        for (uint32_t k = 0; k < centry->params.count; k++)
            vmap[centry->params.items[k]->id] = target->operands[1 + k];

        IrB cb = {.m = m, .f = f, .block = target->block, .loc = target->loc};
        if (cf->blocks.count == 1) {
            IrValue *ret_val = NULL;
            bool ok = true;
            for (const IrInst *ci = centry->first; ci; ci = ci->next) {
                if (ci->op == IR_RETURN_OP) {
                    if (ci->operand_count == 1) ret_val = vmap[ci->operands[0]->id];
                    break;
                }
                if (ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP) continue;
                if (!clone_arc_inst(&cb, target, ci, vmap, vcap, NULL, NULL, 0, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
            if (target->result_count == 1) {
                if (!ret_val) break;
                replace_single_value(f, arena, target->results[0], ret_val);
            }
            ir_remove(target);
            any = true;
            continue;
        }

        IrBlock *call_bb = target->block;
        IrBlock *cont_bb = irb_block(&cb);
        IrInst *after = target->next;
        IrInst *orig_last = call_bb->last;
        cont_bb->first = after;
        cont_bb->last = after ? orig_last : NULL;
        if (after) after->prev = NULL;
        ir_opt_set_tail_block(after, cont_bb);
        call_bb->last = target->prev;
        if (target->prev) target->prev->next = NULL;
        else call_bb->first = NULL;

        if (target->result_count == 1) {
            IrValue *rp = irb_param(&cb, cont_bb, target->results[0]->ty, false, target->results[0]->own);
            replace_single_value(f, arena, target->results[0], rp);
        }
        for (uint32_t n = 0; n < target->operand_count; n++) target->operands[n]->uses--;
        target->block = NULL;
        target->prev = target->next = NULL;

        uint32_t topo_n = 0;
        IrBlock *const *topo = ir_order((IrFunc *)cf, arena, &topo_n);
        IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, topo_n);
        for (uint32_t b = 0; b < topo_n; b++) {
            bmap[b] = irb_block(&cb);
            if (b > 0) {
                const IrBlock *cbb = topo[b];
                for (uint32_t p = 0; p < cbb->params.count; p++) {
                    const IrValue *cp = cbb->params.items[p];
                    vmap[cp->id] = irb_param(&cb, bmap[b], cp->ty, cp->is_addr, cp->own);
                }
            }
        }
        irb_at(&cb, call_bb);
        IrSucc es = {.block = bmap[0], .first = 0, .count = 0};
        (void)irb_inst(&cb, IR_BR_OP, NULL, 0, &(IrAttrs){.succs = &es, .succ_count = 1}, NULL, 0);

        bool ok = true;
        for (uint32_t b = 0; b < topo_n && ok; b++) {
            const IrBlock *cbb = topo[b];
            irb_at(&cb, bmap[b]);
            for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
                if (ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP) continue;
                if (ci->op == IR_RETURN_OP) {
                    IrValue *rops[1] = {NULL};
                    uint32_t nrops = 0;
                    if (ci->operand_count == 1) {
                        rops[0] = vmap[ci->operands[0]->id];
                        if (!rops[0]) { ok = false; break; }
                        nrops = 1;
                    }
                    IrSucc rs = {.block = cont_bb, .first = 0, .count = nrops};
                    (void)irb_inst(&cb, IR_BR_OP, nrops ? rops : NULL, nrops,
                                   &(IrAttrs){.succs = &rs, .succ_count = 1}, NULL, 0);
                    break;
                }
                if (!clone_arc_inst(&cb, NULL, ci, vmap, vcap, bmap, topo, topo_n, arena, vmap)) {
                    ok = false;
                    break;
                }
            }
        }
        if (!ok) {
            f->refused = true;
            return false;
        }
        ir_preds(f);
        any = true;
    }
    return any;
}

static bool arc_merge_straight_lines(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (int iter = 0; iter < 8; iter++) {
        ir_preds(f);
        bool round = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            IrInst *term = bb->last;
            if (!term || term->op != IR_BR_OP || term->at.succ_count != 1)
                continue;
            const IrSucc *sc = &term->at.succs[0];
            IrBlock *next = sc->block;
            if (!next || next == bb || next == f->blocks.items[0] ||
                next->preds.count != 1 || next->params.count != sc->count)
                continue;
            if (sc->count > 0) {
                uint32_t vc = f->value_count;
                IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
                for (uint32_t p = 0; p < sc->count; p++) {
                    IrValue *pv = next->params.items[p];
                    IrValue *av = term->operands[sc->first + p];
                    if (pv && av && pv->id < vc && pv != av) {
                        by[pv->id] = av;
                        for (uint32_t s = 0; s < f->scopes.count; s++) {
                            if (f->scopes.items[s]->value == pv) f->scopes.items[s]->value = av;
                        }
                    }
                }
                ir_replace_uses(f, by);
                next->params.count = 0;
            }
            ir_remove(term);
            if (next->first) {
                ir_opt_set_tail_block(next->first, bb);
                if (bb->last) {
                    bb->last->next = next->first;
                    next->first->prev = bb->last;
                } else {
                    bb->first = next->first;
                }
                bb->last = next->last;
                next->first = next->last = NULL;
            }
            uint32_t w = 0;
            for (uint32_t k = 0; k < f->blocks.count; k++) {
                if (f->blocks.items[k] != next) f->blocks.items[w++] = f->blocks.items[k];
            }
            f->blocks.count = w;
            round = true;
            changed = true;
            break;
        }
        if (!round) break;
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- 2. Direct non-escaping partial_apply call devirtualization ---- */

static bool arc_partial_apply_devirt(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    uint32_t vc = f->value_count;
    if (!vc || vc > 8192) return false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *pa = bb->first; pa; ) {
            IrInst *pa_next = pa->next;
            if (pa->op != IR_PARTIAL_APPLY_OP || pa->result_count != 1 ||
                (pa->at.flags & IR_F_ISOLATED_ANY) || pa->operand_count < 1) {
                pa = pa_next;
                continue;
            }
            IrValue *callee_val = pa->operands[0];
            if (!callee_val || !callee_val->def || callee_val->def->op != IR_FUNCTION_REF_OP ||
                !callee_val->def->at.func) {
                pa = pa_next;
                continue;
            }
            const IrSig *csig = ir_call_sig(m->cx, pa, f->generics);
            if (!csig || csig->async || csig->error || csig->coro != IR_CORO_NONE) {
                pa = pa_next;
                continue;
            }
            bool on_stack = (pa->at.flags & IR_F_ON_STACK) != 0;
            uint32_t first_cap = ir_first_capture(pa);
            uint32_t cap_count = pa->operand_count - first_cap;
            /* Check capture conventions match what a direct call accepts. */
            bool caps_ok = true;
            for (uint32_t c = 0; c < cap_count; c++) {
                const IrSlotTy *slot = ir_capture_slot(csig, c, cap_count);
                IrValue *cv = pa->operands[first_cap + c];
                if (!slot || !cv) { caps_ok = false; break; }
                if (cv->is_addr) {
                    if (!ir_conv_is_addr(slot->conv)) { caps_ok = false; break; }
                    if (slot->conv == IR_INDIRECT_IN) { caps_ok = false; break; }
                } else {
                    if (ir_conv_is_addr(slot->conv)) { caps_ok = false; break; }
                    if (slot->conv == IR_IN_OWNED && (on_stack || cv->own != IR_OWNED)) {
                        caps_ok = false;
                        break;
                    }
                    if (slot->conv == IR_IN_GUARANTEED && cv->own != IR_GUARANTEED &&
                        cv->own != IR_OWNED && cv->own != IR_NONE) {
                        caps_ok = false;
                        break;
                    }
                    if (slot->conv == IR_IN_TRIVIAL && cv->own != IR_NONE) {
                        caps_ok = false;
                        break;
                    }
                }
            }
            if (!caps_ok) { pa = pa_next; continue; }

            /* Scan all uses of pa (and any convert_escape_to_noescape wrapper).
             * Only rewrite when ALL uses are in the same block, direct apply
             * calls, plus a single ending dealloc_stack / destroy_value. */
            IrValue *cls = pa->results[0];
            if (has_scope_use(f, cls)) { pa = pa_next; continue; }
            IrInst *calls[16];
            uint32_t ncalls = 0;
            IrInst *end_inst = NULL;
            bool ok = true;
            for (IrInst *it = pa->next; it && ok; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != cls) continue;
                    if (it->op == IR_APPLY_OP && k == 0 && !(it->at.flags & IR_F_AWAIT) &&
                        !it->at.subs && ncalls < 16) {
                        calls[ncalls++] = it;
                    } else if ((on_stack && it->op == IR_DEALLOC_STACK_OP && k == 0) ||
                               (!on_stack && it->op == IR_DESTROY_VALUE_OP && k == 0)) {
                        if (end_inst) { ok = false; break; }
                        end_inst = it;
                    } else {
                        ok = false;
                        break;
                    }
                }
                if (end_inst) break;
            }
            /* Require no other uses anywhere in the function. */
            uint32_t accounted = ncalls + (end_inst ? 1u : 0u);
            if (!ok || !end_inst || ncalls == 0 || cls->uses != accounted) {
                pa = pa_next;
                continue;
            }
            /* For heap partial_apply taking @owned captures into @owned params,
             * require single call so captures are moved once cleanly. */
            bool has_owned_cap = false;
            for (uint32_t c = 0; c < cap_count; c++) {
                const IrSlotTy *slot = ir_capture_slot(csig, c, cap_count);
                if (!on_stack && pa->operands[first_cap + c]->own == IR_OWNED &&
                    slot->conv == IR_IN_OWNED)
                    has_owned_cap = true;
            }
            if (has_owned_cap && ncalls != 1) { pa = pa_next; continue; }

            /* Verify captures remain live and unconsumed between pa and calls. */
            for (uint32_t c = 0; c < cap_count && ok; c++) {
                IrValue *cv = pa->operands[first_cap + c];
                if (cv->is_addr) {
                    const IrSlotTy *slot = ir_capture_slot(csig, c, cap_count);
                    const IrValue *croot = ir_effects_root(cv);
                    for (IrInst *it = pa->next; it && it != end_inst; it = it->next) {
                        if ((it->op == IR_DEALLOC_STACK_OP || it->op == IR_DESTROY_ADDR_OP ||
                             it->op == IR_DEALLOC_BOX_OP || it->op == IR_DEALLOC_REF_OP) &&
                            it->operand_count >= 1) {
                            const IrValue *t = it->operands[0];
                            if (t == cv || (croot && ir_effects_root(t) == croot)) {
                                ok = false;
                                break;
                            }
                        }
                        if (((it->op == IR_COPY_ADDR_OP && (it->at.flags & IR_F_TAKE)) ||
                             (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TAKE)) ||
                             it->op == IR_TAKE_ENUM_DATA_ADDR_OP) &&
                            it->operand_count >= 1) {
                            const IrValue *t = it->operands[0];
                            if (t == cv || (croot && ir_effects_root(t) == croot)) {
                                ok = false;
                                break;
                            }
                        }
                        if (slot && slot->conv == IR_INDIRECT_IN_GUARANTEED &&
                            ((it->op == IR_STORE_OP && it->operand_count == 2) ||
                             (it->op == IR_COPY_ADDR_OP && it->operand_count == 2))) {
                            const IrValue *d = it->operands[1];
                            if (d == cv || (croot && ir_effects_root(d) == croot)) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    continue;
                }
                if (cv->own == IR_NONE) continue;
                for (IrInst *it = pa->next; it && it != end_inst; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == cv) {
                        ok = false;
                        break;
                    }
                    if (it->op == IR_MOVE_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == cv) {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) { pa = pa_next; continue; }

            /* Rewrite each direct apply to call callee_val directly. */
            for (uint32_t ci = 0; ci < ncalls; ci++) {
                IrInst *ap = calls[ci];
                uint32_t nops = ap->operand_count + cap_count;
                IrValue **nargs = ONE_NEW_N(arena, IrValue *, nops);
                nargs[0] = callee_val;
                for (uint32_t k = 1; k < ap->operand_count; k++) nargs[k] = ap->operands[k];
                IrValue *borrows[16];
                uint32_t nborrows = 0;
                for (uint32_t c = 0; c < cap_count; c++) {
                    const IrSlotTy *slot = ir_capture_slot(csig, c, cap_count);
                    IrValue *cv = pa->operands[first_cap + c];
                    if (slot->conv == IR_IN_GUARANTEED && cv->own == IR_OWNED && nborrows < 16) {
                        IrInst *br = ir_insert_before(ap, IR_BEGIN_BORROW_OP, &cv, 1, NULL, NULL, 0);
                        nargs[ap->operand_count + c] = br->results[0];
                        borrows[nborrows++] = br->results[0];
                    } else {
                        nargs[ap->operand_count + c] = cv;
                    }
                }
                IrAttrs nat = {.subs = pa->at.subs, .flags = ap->at.flags};
                IrInst *nap = ir_insert_before(ap, IR_APPLY_OP, nargs, nops, &nat, NULL, 0);
                if (ap->next) {
                    for (uint32_t bi = 0; bi < nborrows; bi++) {
                        (void)ir_insert_before(ap->next, IR_END_BORROW_OP, &borrows[bi], 1, NULL, NULL, 0);
                    }
                }
                if (ap->result_count == 1)
                    replace_single_value(f, arena, ap->results[0], nap->results[0]);
                ir_remove(ap);
            }

            /* For heap partial_apply, destroy any captured @owned values that
             * were not consumed by the single call. */
            if (!on_stack) {
                for (uint32_t c = 0; c < cap_count; c++) {
                    const IrSlotTy *slot = ir_capture_slot(csig, c, cap_count);
                    IrValue *cv = pa->operands[first_cap + c];
                    if (!cv->is_addr && cv->own == IR_OWNED && slot->conv != IR_IN_OWNED) {
                        (void)ir_insert_before(end_inst, IR_DESTROY_VALUE_OP, &cv, 1, NULL, NULL, 0);
                    }
                }
            }
            if (pa_next == end_inst) pa_next = end_inst->next;
            ir_remove(end_inst);
            ir_remove(pa);
            changed = true;
            pa = pa_next;
        }
    }
    return changed;
}

/* ---- 3. Release hoisting (move destroy_value to last use) ---- */

static bool arc_release_hoist(IrModule *m, IrFunc *f, Arena *arena) {
    (void)arena;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *d = bb->first; d; ) {
            IrInst *d_next = d->next;
            if (d->op != IR_DESTROY_VALUE_OP || d->operand_count != 1) {
                d = d_next;
                continue;
            }
            IrValue *x = d->operands[0];
            if (!x || x->own != IR_OWNED || x->is_addr) {
                d = d_next;
                continue;
            }
            if (class_has_custom_deinit(m->cx, x->ty)) {
                d = d_next;
                continue;
            }
            /* Walk backward until we hit a use of x, a def of x, or a barrier
             * (call, trap, is_unique, another destroy/release, or memory op
             * that could observe or alias x). */
            IrInst *target_after = NULL;
            uint32_t skipped = 0;
            for (IrInst *it = d->prev; it; it = it->prev) {
                bool touches_x = inst_uses_value(it, x);
                if (!touches_x) {
                    for (uint32_t r = 0; r < it->result_count; r++) {
                        if (it->results[r] == x) { touches_x = true; break; }
                    }
                }
                if (!touches_x && it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0]->def && it->operands[0]->def->op == IR_BEGIN_BORROW_OP &&
                    it->operands[0]->def->operand_count == 1 &&
                    it->operands[0]->def->operands[0] == x) {
                    touches_x = true;
                }
                if (touches_x) { target_after = it; break; }
                if (!inst_is_pure_no_trap(it)) break;
                if (it->op == IR_LOAD_OP || it->op == IR_STORE_OP) {
                    if (it->operand_count >= 1) {
                        IrValue *addr = (it->op == IR_STORE_OP && it->operand_count == 2)
                            ? it->operands[1] : it->operands[0];
                        if (!slot_root_of(addr)) break;
                    }
                }
                skipped++;
            }
            if (target_after && skipped > 0 && target_after->next && target_after->next != d) {
                (void)ir_insert_before(target_after->next, IR_DESTROY_VALUE_OP, &x, 1, NULL, NULL, 0);
                ir_remove(d);
                changed = true;
            }
            d = d_next;
        }
    }
    return changed;
}

/* ---- 4. Copy-value + destroy-value elimination & redundant store [init] ---- */

static IrInst *find_exclusive_destroy(IrInst *copy_inst, const IrValue *x) {
    if (!copy_inst || !x || x->own != IR_OWNED) return NULL;
    IrBlock *bb = copy_inst->block;
    IrInst *cur = copy_inst->next;
    for (int hops = 0; hops < 8 && bb; hops++) {
        for (IrInst *i = cur; i; i = i->next) {
            if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 && i->operands[0] == x)
                return i;
            for (uint32_t k = 0; k < i->operand_count; k++) {
                if (i->operands[k] == x) return NULL;
            }
        }
        IrInst *term = bb->last;
        if (!term || term->op != IR_BR_OP || term->at.succ_count != 1 || term->operand_count != 0)
            return NULL;
        IrBlock *next = term->at.succs[0].block;
        if (!next || next == bb || next->preds.count != 1 || next->params.count != 0)
            return NULL;
        bb = next;
        cur = bb->first;
    }
    return NULL;
}

static bool arc_forward_copies(IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    for (int iter = 0; iter < 8; iter++) {
        bool round = false;
        uint32_t bc = 0;
        IrBlock *const *order = ir_order(f, arena, &bc);
        for (uint32_t b = 0; b < bc; b++) {
            for (IrInst *i = order[b]->first; i; ) {
                IrInst *next = i->next;
                if (i->op != IR_COPY_VALUE_OP || i->operand_count != 1 || i->result_count != 1) {
                    i = next;
                    continue;
                }
                IrValue *x = i->operands[0];
                IrValue *c = i->results[0];
                if (!x || !c || x->own != IR_OWNED || c->own != IR_OWNED ||
                    x->ty != c->ty || x->is_addr || c->is_addr) {
                    i = next;
                    continue;
                }
                IrInst *dest = find_exclusive_destroy(i, x);
                if (!dest) { i = next; continue; }
                bool safe_deinit = true;
                bool c_seen_after = false;
                bool call_between = false;
                IrBlock *cb = i->block;
                IrInst *ci = i->next;
                while (cb && safe_deinit) {
                    for (IrInst *it = ci; it; it = it->next) {
                        if (it == dest) { cb = NULL; break; }
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == c) {
                                if (it->op == IR_STORE_OP || it->op == IR_ENUM_OP ||
                                    it->op == IR_STRUCT_OP || it->op == IR_TUPLE_OP ||
                                    it->op == IR_MOVE_VALUE_OP || it->op == IR_RETURN_OP) {
                                    c_seen_after = true;
                                } else if (it->op == IR_APPLY_OP || !is_no_call_local_op(it)) {
                                    safe_deinit = false;
                                }
                            }
                        }
                        if (c_seen_after && !is_no_call_local_op(it) &&
                            it->op != IR_STORE_OP && it->op != IR_BR_OP)
                            call_between = true;
                    }
                    if (!cb) break;
                    IrInst *term = cb->last;
                    if (!term || term->op != IR_BR_OP || term->at.succ_count != 1) break;
                    cb = term->at.succs[0].block;
                    ci = cb ? cb->first : NULL;
                }
                if (!safe_deinit || call_between) { i = next; continue; }
                bool borrow_conflict = false;
                for (IrInst *it = i->next; it && it != dest; it = it->next) {
                    if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                        it->operands[0]->def && it->operands[0]->def->op == IR_BEGIN_BORROW_OP &&
                        it->operands[0]->def->operand_count == 1 &&
                        it->operands[0]->def->operands[0] == x) {
                        borrow_conflict = true;
                        break;
                    }
                }
                if (borrow_conflict) { i = next; continue; }
                if (next == dest) next = dest->next;
                replace_single_value(f, arena, c, x);
                ir_remove(dest);
                ir_remove(i);
                round = true;
                changed = true;
                i = next;
            }
        }
        if (!round) break;
    }

    uint32_t bc = 0;
    IrBlock *const *order = ir_order(f, arena, &bc);
    for (uint32_t b = 0; b < bc; b++) {
        for (IrInst *st1 = order[b]->first; st1; ) {
            IrInst *st1_next = st1->next;
            if (st1->op != IR_STORE_OP || !(st1->at.flags & IR_F_INIT) || st1->operand_count != 2) {
                st1 = st1_next;
                continue;
            }
            const IrValue *v1 = st1->operands[0];
            if (!v1 || !v1->def || v1->def->op != IR_ENUM_OP || v1->def->operand_count != 0) {
                st1 = st1_next;
                continue;
            }
            const IrValue *a1 = unwrap_addr(st1->operands[1]);
            if (!a1 || !a1->def || a1->def->op != IR_REF_ELEMENT_ADDR_OP) {
                st1 = st1_next;
                continue;
            }
            const IrValue *obj1 = unwrap_obj(a1->def->operands[0]);
            const Dcl *fld1 = a1->def->at.decl;
            if (!obj1 || !fld1) { st1 = st1_next; continue; }
            IrInst *st2 = NULL;
            for (IrInst *it = st1->next; it; it = it->next) {
                if (it->op == IR_STORE_OP && (it->at.flags & IR_F_ASSIGN) && it->operand_count == 2) {
                    const IrValue *a2 = unwrap_addr(it->operands[1]);
                    if (a2 && a2->def && a2->def->op == IR_REF_ELEMENT_ADDR_OP &&
                        unwrap_obj(a2->def->operands[0]) == obj1 && a2->def->at.decl == fld1) {
                        st2 = it;
                        break;
                    }
                }
                if (it->op == IR_BEGIN_ACCESS_OP && it->operand_count == 1) {
                    const IrValue *au = unwrap_addr(it->operands[0]);
                    if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                        unwrap_obj(au->def->operands[0]) == obj1 && au->def->at.decl == fld1)
                        continue;
                }
                if (it->op == IR_COPY_VALUE_OP) continue;
                if (!is_no_call_local_op(it)) break;
                if (it->op == IR_LOAD_OP && it->operand_count >= 1) {
                    const IrValue *au = unwrap_addr(it->operands[0]);
                    if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                        unwrap_obj(au->def->operands[0]) == obj1 && au->def->at.decl == fld1)
                        break;
                }
            }
            if (st2) {
                IrValue *ev = st1->operands[0];
                st2->at.flags = (st2->at.flags & ~IR_F_ASSIGN) | IR_F_INIT;
                ir_remove(st1);
                if (ev && ev->uses == 0 && ev->def && ev->def->op == IR_ENUM_OP &&
                    ev->def->operand_count == 0) {
                    ir_remove(ev->def);
                }
                changed = true;
            }
            st1 = st1_next;
        }
    }
    return changed;
}

/* ---- 5. Branch-aware retain sinking ---- */

static bool arc_retain_sink(IrFunc *f, Arena *arena) {
    (void)arena;
    bool changed = false;
    ir_preds(f);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        IrInst *term = bb->last;
        if (!term || (term->op != IR_COND_BR_OP && term->op != IR_SWITCH_ENUM_OP)) continue;
        if (term->at.succ_count < 2 || term->at.succ_count > 8) continue;

        /* Verify every successor has single predecessor bb and isn't bb itself. */
        bool succs_ok = true;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            IrBlock *sb = term->at.succs[s].block;
            if (!sb || sb == bb || sb->preds.count != 1 || !sb->first) {
                succs_ok = false;
                break;
            }
        }
        if (!succs_ok) continue;

        for (IrInst *ci = bb->first; ci && ci != term; ) {
            IrInst *ci_next = ci->next;
            if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 || ci->result_count != 1) {
                ci = ci_next;
                continue;
            }
            IrValue *x = ci->operands[0];
            IrValue *c = ci->results[0];
            if (!x || !c || x->own != IR_OWNED || c->own != IR_OWNED ||
                x->is_addr || c->is_addr || has_scope_use(f, c)) {
                ci = ci_next;
                continue;
            }
            /* c must not be used anywhere in bb (including term). */
            bool used_in_bb = false;
            bool x_consumed_in_bb = false;
            for (IrInst *it = ci->next; it; it = it->next) {
                if (inst_uses_value(it, c)) { used_in_bb = true; break; }
                if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
                    it->op == IR_END_LIFETIME_OP) {
                    if (inst_uses_value(it, x)) { x_consumed_in_bb = true; break; }
                }
                if (it == term) {
                    if (inst_uses_value(it, x)) { x_consumed_in_bb = true; break; }
                } else if (!inst_is_pure_no_trap(it) && it->op != IR_LOAD_OP) {
                    if (it->op == IR_APPLY_OP && inst_uses_value(it, x)) {
                        x_consumed_in_bb = true;
                        break;
                    }
                }
                /* Don't sink past a borrow end or lock conflict of x. */
                if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0]->def && it->operands[0]->def->op == IR_BEGIN_BORROW_OP &&
                    it->operands[0]->def->operands[0] == x) {
                    x_consumed_in_bb = true;
                    break;
                }
            }
            if (used_in_bb || x_consumed_in_bb) { ci = ci_next; continue; }

            /* Inspect each successor: classify as destroy_only vs needs_copy. */
            IrInst *destroy_only[8];
            bool is_destroy_only[8];
            uint32_t n_destroy = 0;
            bool all_ok = true;
            for (uint32_t s = 0; s < term->at.succ_count; s++) {
                IrBlock *sb = term->at.succs[s].block;
                destroy_only[s] = NULL;
                is_destroy_only[s] = false;
                for (IrInst *it = sb->first; it; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == c) {
                        destroy_only[s] = it;
                        is_destroy_only[s] = true;
                        n_destroy++;
                        break;
                    }
                    if (inst_uses_value(it, c)) break;
                    if (!inst_is_pure_no_trap(it)) {
                        /* Only stop before deciding destroy_only if something
                         * observable runs before destroy_value c. */
                        break;
                    }
                }
                /* Ensure a destroy_only block has no second use of c later. */
                if (is_destroy_only[s]) {
                    /* Guaranteed if c is IR_OWNED (single consume). */
                } else {
                    /* Reject if c is NOT used in this successor at all (might
                     * be destroyed further down a diamond — stay conservative). */
                    if (!sb->first) { all_ok = false; break; }
                }
            }
            if (!all_ok || n_destroy == 0) { ci = ci_next; continue; }

            if (n_destroy == term->at.succ_count) {
                /* Every arm immediately destroys c without using it! */
                if (c->uses == n_destroy) {
                    for (uint32_t s = 0; s < term->at.succ_count; s++) ir_remove(destroy_only[s]);
                    ir_remove(ci);
                    changed = true;
                }
                ci = ci_next;
                continue;
            }

            /* Partial sink: for simplicity and exactness, require 2-succ branch
             * where one arm is destroy_only and the other uses c strictly
             * inside blocks dominated by that arm (assured since preds == 1!). */
            if (term->at.succ_count == 2 && n_destroy == 1) {
                uint32_t d_idx = is_destroy_only[0] ? 0u : 1u;
                uint32_t u_idx = 1u - d_idx;
                IrBlock *ubb = term->at.succs[u_idx].block;
                /* Confirm ubb's copy runs before any call/consume of x and x is
                 * still valid at entry to ubb. */
                bool u_ok = true;
                for (uint32_t k = 0; k < ubb->params.count; k++) {
                    if (ubb->params.items[k] == c) { u_ok = false; break; }
                }
                if (u_ok && ubb->first && ubb->first->op != IR_OP_NONE) {
                    IrInst *nc = ir_insert_before(ubb->first, IR_COPY_VALUE_OP, &x, 1, NULL, NULL, 0);
                    if (nc && nc->result_count == 1) {
                        ir_remove(destroy_only[d_idx]);
                        replace_single_value(f, arena, c, nc->results[0]);
                        ir_remove(ci);
                        changed = true;
                    }
                }
            }
            ci = ci_next;
        }
    }
    return changed;
}

/* ---- 6. CapturePromotion (immutable non-escaping alloc_box forwarding) ---- */

static bool box_is_nonescaping_addr(const IrValue *proj, const IrFunc *f, bool *mutated_out,
                                    IrInst **unique_init_out, uint32_t *init_count_out) {
    *mutated_out = false;
    *unique_init_out = NULL;
    *init_count_out = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op) continue;
                const IrValue *u = unwrap_addr(op);
                if (u != proj) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                    if (k != 0) return false;
                    if (i->at.number == IR_ACCESS_MODIFY || i->at.number == IR_ACCESS_DEINIT)
                        *mutated_out = true;
                    break;
                case IR_END_ACCESS_OP:
                    if (k != 0) return false;
                    break;
                case IR_LOAD_OP:
                    if (k != 0) return false;
                    if (i->at.flags & IR_F_TAKE) *mutated_out = true;
                    break;
                case IR_STORE_OP:
                    if (k != 1) return false;
                    if (i->at.flags & IR_F_INIT) {
                        (*init_count_out)++;
                        *unique_init_out = i;
                    } else {
                        *mutated_out = true;
                    }
                    break;
                case IR_DESTROY_ADDR_OP:
                    if (k != 0) return false;
                    break;
                case IR_DEBUG_VALUE_OP:
                case IR_FIX_LIFETIME_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool arc_capture_promotion(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc || vc > 8192) return false;
    bool changed = false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ab = bb->first; ab; ) {
            IrInst *ab_next = ab->next;
            if (ab->op != IR_ALLOC_BOX_OP || ab->result_count != 1) {
                ab = ab_next;
                continue;
            }
            IrValue *box = ab->results[0];
            if (has_scope_use(f, box)) { ab = ab_next; continue; }
            TlClass cls = tl_class(m->cx, ab->at.ty, f->generics);
            if (!cls.known || !cls.trivial) { ab = ab_next; continue; }

            /* Require only project_box, destroy_value, dealloc_box, debug_value,
             * fix_lifetime uses on box (no copies or escapes). */
            IrInst *proj_inst = NULL;
            IrInst *ends[16];
            uint32_t nends = 0;
            bool ok = true;
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        if (i->operands[k] != box) continue;
                        if (i->op == IR_PROJECT_BOX_OP && k == 0 && !proj_inst) {
                            proj_inst = i;
                        } else if ((i->op == IR_DESTROY_VALUE_OP || i->op == IR_DEALLOC_BOX_OP) &&
                                   k == 0 && nends < 16) {
                            ends[nends++] = i;
                        } else if (i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) {
                            /* safe */
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || !proj_inst || proj_inst->result_count != 1 || nends == 0) {
                ab = ab_next;
                continue;
            }
            IrValue *proj = proj_inst->results[0];
            bool mutated = false;
            IrInst *init_st = NULL;
            uint32_t init_count = 0;
            if (!box_is_nonescaping_addr(proj, f, &mutated, &init_st, &init_count) ||
                mutated || init_count != 1 || !init_st) {
                ab = ab_next;
                continue;
            }
            IrValue *init_val = init_st->operands[0];
            if (!init_val || init_val->own != IR_NONE) { ab = ab_next; continue; }

            /* Verify every load of proj is dominated by init_st. */
            IrInst *loads[32];
            uint32_t nloads = 0;
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                IrBlock *lb = f->blocks.items[b2];
                bool seen_init = (lb != init_st->block);
                for (IrInst *i = lb->first; i; i = i->next) {
                    if (i == init_st) { seen_init = true; continue; }
                    if (i->op == IR_LOAD_OP && i->operand_count == 1 &&
                        unwrap_addr(i->operands[0]) == proj) {
                        if (!ir_dominates(dom, init_st->block, lb) || !seen_init || nloads >= 32) {
                            ok = false;
                            break;
                        }
                        loads[nloads++] = i;
                    }
                }
            }
            if (!ok) { ab = ab_next; continue; }

            /* Forward every load to init_val! */
            for (uint32_t li = 0; li < nloads; li++) {
                replace_single_value(f, arena, loads[li]->results[0], init_val);
                ir_remove(loads[li]);
            }
            /* Remove dead begin_access / end_access on proj. */
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                    IrInst *ni = i->next;
                    if (i->op == IR_END_ACCESS_OP && i->operand_count == 1 &&
                        i->operands[0]->def && i->operands[0]->def->op == IR_BEGIN_ACCESS_OP &&
                        unwrap_addr(i->operands[0]->def->operands[0]) == proj) {
                        ir_remove(i);
                    }
                    i = ni;
                }
                for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                    IrInst *ni = i->next;
                    if (i->op == IR_BEGIN_ACCESS_OP && i->operand_count == 1 &&
                        unwrap_addr(i->operands[0]) == proj && i->results[0]->uses == 0) {
                        ir_remove(i);
                    }
                    i = ni;
                }
            }
            /* Remove init_st, ends, proj_inst, alloc_box if no stray uses remain. */
            if (init_st->op == IR_STORE_OP) ir_remove(init_st);
            if (proj->uses == 0) {
                for (uint32_t ei = 0; ei < nends; ei++) {
                    if (ab_next == ends[ei]) ab_next = ends[ei]->next;
                    ir_remove(ends[ei]);
                }
                if (ab_next == proj_inst) ab_next = proj_inst->next;
                ir_remove(proj_inst);
                if (box->uses == 0) {
                    ir_remove(ab);
                    changed = true;
                }
            }
            ab = ab_next;
        }
    }
    return changed;
}

/* ---- 7. AllocBoxToStack (non-escaping single-owner alloc_box -> alloc_stack) ---- */

static bool arc_alloc_box_to_stack(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc || vc > 8192) return false;
    bool changed = false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ab = bb->first; ab; ) {
            IrInst *ab_next = ab->next;
            if (ab->op != IR_ALLOC_BOX_OP || ab->result_count != 1) {
                ab = ab_next;
                continue;
            }
            IrValue *box = ab->results[0];
            TlClass cls = tl_class(m->cx, ab->at.ty, f->generics);
            if (!cls.known) { ab = ab_next; continue; }

            /* Collect transitive alias set through move_value / begin_borrow /
             * unchecked_ownership_conversion (no copy_value!). */
            bool *in_box = ONE_NEW_N(arena, bool, vc);
            bool *is_end = ONE_NEW_N(arena, bool, vc);
            in_box[box->id] = true;
            is_end[box->id] = true;
            for (int iter = 0; iter < 8; iter++) {
                bool ch = false;
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                        if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                             i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                            i->operand_count == 1 && i->result_count == 1 &&
                            i->operands[0]->id < vc && in_box[i->operands[0]->id] &&
                            i->results[0]->id < vc && !in_box[i->results[0]->id]) {
                            in_box[i->results[0]->id] = true;
                            if (i->op != IR_BEGIN_BORROW_OP) is_end[i->results[0]->id] = true;
                            ch = true;
                        }
                    }
                }
                if (!ch) break;
            }

            /* Check every use of every value in in_box and every project_box. */
            bool ok = true;
            uint32_t end_count = 0;
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        const IrValue *op = i->operands[k];
                        if (!op || op->id >= vc || !in_box[op->id]) continue;
                        switch (i->op) {
                        case IR_PROJECT_BOX_OP:
                            if (k != 0) ok = false;
                            break;
                        case IR_MOVE_VALUE_OP:
                        case IR_BEGIN_BORROW_OP:
                        case IR_END_BORROW_OP:
                        case IR_UNCHECKED_OWNERSHIP_OP:
                        case IR_DEBUG_VALUE_OP:
                        case IR_FIX_LIFETIME_OP:
                            if (k != 0) ok = false;
                            break;
                        case IR_DESTROY_VALUE_OP:
                        case IR_DEALLOC_BOX_OP:
                            if (k != 0 || !is_end[op->id]) ok = false;
                            else end_count++;
                            break;
                        default:
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || end_count == 0) { ab = ab_next; continue; }

            /* Verify LIFO stack ordering with respect to all existing stack ops. */
            if (!check_lifo_lifetime(f, arena, ab, is_end, IR_DESTROY_VALUE_OP, IR_DEALLOC_BOX_OP)) {
                ab = ab_next;
                continue;
            }

            /* Check project_box addresses don't escape (allow partial_apply
             * [on_stack] as @inout_aliasable, since check_lifo_lifetime ensures
             * the closure is dealloc_stack'd before the box ends!). */
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    if (i->op != IR_PROJECT_BOX_OP || i->result_count != 1) continue;
                    if (!in_box[i->operands[0]->id]) continue;
                    const IrValue *proj = i->results[0];
                    for (uint32_t b3 = 0; b3 < f->blocks.count && ok; b3++) {
                        for (const IrInst *u = f->blocks.items[b3]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != proj) continue;
                                if (u->op == IR_PARTIAL_APPLY_OP && !(u->at.flags & IR_F_ON_STACK)) {
                                    ok = false;
                                    break;
                                }
                                if (u->op == IR_ADDRESS_TO_POINTER_OP || u->op == IR_RETURN_OP ||
                                    u->op == IR_THROW_OP) {
                                    ok = false;
                                    break;
                                }
                                if (u->op == IR_STORE_OP && k == 0) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (!ok) { ab = ab_next; continue; }

            /* Perform rewrite:
             *   %box = alloc_box $T  ->  %slot = alloc_stack $T */
            IrInst *stk = ir_insert_before(ab, IR_ALLOC_STACK_OP, NULL, 0,
                                           &(IrAttrs){.ty = ab->at.ty, .decl = ab->at.decl},
                                           NULL, 0);
            if (!stk || stk->result_count != 1) { ab = ab_next; continue; }
            IrValue *slot = stk->results[0];

            /* Replace every project_box result with slot; remove project_box,
             * move_value, begin_borrow, end_borrow, unchecked_ownership. */
            IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    if (i->op == IR_PROJECT_BOX_OP && i->result_count == 1 &&
                        i->operands[0]->id < vc && in_box[i->operands[0]->id]) {
                        by[i->results[0]->id] = slot;
                    }
                }
            }
            ir_replace_uses(f, by);

            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                    IrInst *ni = i->next;
                    if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                        i->operands[0]->id < vc && is_end[i->operands[0]->id]) {
                        if (!cls.trivial) {
                            (void)ir_insert_before(i, IR_DESTROY_ADDR_OP, &slot, 1, NULL, NULL, 0);
                        }
                        (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
                        if (ab_next == i) ab_next = ni;
                        ir_remove(i);
                    } else if (i->op == IR_DEALLOC_BOX_OP && i->operand_count == 1 &&
                               i->operands[0]->id < vc && is_end[i->operands[0]->id]) {
                        (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
                        if (ab_next == i) ab_next = ni;
                        ir_remove(i);
                    } else if ((i->op == IR_PROJECT_BOX_OP || i->op == IR_END_BORROW_OP ||
                                i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                               i->operand_count == 1 && i->operands[0]->id < vc &&
                               in_box[i->operands[0]->id]) {
                        if (i->result_count == 0 || i->results[0]->uses == 0) {
                            if (ab_next == i) ab_next = ni;
                            ir_remove(i);
                        }
                    }
                    i = ni;
                }
            }
            /* Remove dead borrow / move / unchecked_ownership wrappers in reverse order. */
            for (int pass = 0; pass < 4; pass++) {
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                             i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                            i->result_count == 1 && i->results[0]->id < vc &&
                            in_box[i->results[0]->id] && i->results[0]->uses == 0) {
                            if (ab_next == i) ab_next = ni;
                            ir_remove(i);
                        }
                        i = ni;
                    }
                }
            }
            if (box->uses == 0) {
                for (uint32_t s = 0; s < f->scopes.count; s++) {
                    if (f->scopes.items[s]->value == box) f->scopes.items[s]->value = slot;
                }
                ir_remove(ab);
                changed = true;
            }
            ab = ab_next;
        }
    }
    return changed;
}

/* ---- 8. DeadObjectElimination & StackPromotion (non-escaping alloc_ref) ---- */

enum { MAX_SCALAR_FIELDS = 8 };

static bool arc_dead_object_elim(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc || vc > 8192) return false;
    bool changed = false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ar = bb->first; ar; ) {
            IrInst *ar_next = ar->next;
            if (ar->op != IR_ALLOC_REF_OP || ar->operand_count != 0 ||
                (ar->at.flags & IR_F_OBJC) || ar->result_count != 1) {
                ar = ar_next;
                continue;
            }
            IrValue *obj = ar->results[0];
            if (has_scope_use(f, obj) || class_has_custom_deinit(m->cx, obj->ty)) {
                ar = ar_next;
                continue;
            }

            /* Build transitive alias set (no copy_value!). */
            bool *in_obj = ONE_NEW_N(arena, bool, vc);
            bool *is_end = ONE_NEW_N(arena, bool, vc);
            in_obj[obj->id] = true;
            is_end[obj->id] = true;
            for (int iter = 0; iter < 8; iter++) {
                bool ch = false;
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                        if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                             i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                            i->operand_count == 1 && i->result_count == 1 &&
                            i->operands[0]->id < vc && in_obj[i->operands[0]->id] &&
                            i->results[0]->id < vc && !in_obj[i->results[0]->id]) {
                            in_obj[i->results[0]->id] = true;
                            if (i->op != IR_BEGIN_BORROW_OP) is_end[i->results[0]->id] = true;
                            ch = true;
                        }
                    }
                }
                if (!ch) break;
            }

            /* Strict non-escape check on object and collect referenced fields. */
            const Dcl *f_decls[MAX_SCALAR_FIELDS];
            const Ty *f_tys[MAX_SCALAR_FIELDS];
            bool f_trivial[MAX_SCALAR_FIELDS];
            bool f_init_in_bb[MAX_SCALAR_FIELDS];
            uint32_t nf = 0;
            bool ok = true;
            bool any_load = false;
            bool any_nontrivial_store = false;
            uint32_t end_count = 0;

            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    for (uint32_t k = 0; k < i->operand_count; k++) {
                        const IrValue *op = i->operands[k];
                        if (!op || op->id >= vc || !in_obj[op->id]) continue;
                        switch (i->op) {
                        case IR_REF_ELEMENT_ADDR_OP: {
                            if (k != 0 || !i->at.decl || i->result_count != 1) { ok = false; break; }
                            uint32_t idx = nf;
                            for (uint32_t j = 0; j < nf; j++) {
                                if (f_decls[j] == i->at.decl) { idx = j; break; }
                            }
                            if (idx == nf) {
                                if (nf >= MAX_SCALAR_FIELDS) { ok = false; break; }
                                const Ty *fty = i->results[0]->ty;
                                TlClass fcls = tl_class(m->cx, fty, f->generics);
                                if (!fcls.known) { ok = false; break; }
                                f_decls[nf] = i->at.decl;
                                f_tys[nf] = fty;
                                f_trivial[nf] = fcls.trivial;
                                f_init_in_bb[nf] = false;
                                nf++;
                            }
                            break;
                        }
                        case IR_MOVE_VALUE_OP:
                        case IR_BEGIN_BORROW_OP:
                        case IR_END_BORROW_OP:
                        case IR_UNCHECKED_OWNERSHIP_OP:
                        case IR_DEBUG_VALUE_OP:
                        case IR_FIX_LIFETIME_OP:
                            if (k != 0) ok = false;
                            break;
                        case IR_DESTROY_VALUE_OP:
                        case IR_DEALLOC_REF_OP:
                            if (k != 0 || !is_end[op->id]) ok = false;
                            else end_count++;
                            break;
                        default:
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || end_count == 0) { ar = ar_next; continue; }

            /* Inspect every use of every ref_element_addr on in_obj. */
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                for (const IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    if (i->op != IR_REF_ELEMENT_ADDR_OP || !in_obj[i->operands[0]->id]) continue;
                    const IrValue *rea = i->results[0];
                    for (uint32_t b3 = 0; b3 < f->blocks.count && ok; b3++) {
                        for (const IrInst *u = f->blocks.items[b3]->first; u; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (!u->operands[k] || unwrap_addr(u->operands[k]) != rea) continue;
                                if (u->op == IR_LOAD_OP && k == 0) {
                                    any_load = true;
                                } else if (u->op == IR_STORE_OP && k == 1) {
                                    if (!(u->at.flags & IR_F_TRIVIAL) && u->operands[0]->own != IR_NONE)
                                        any_nontrivial_store = true;
                                    if (u->block == bb && (u->at.flags & IR_F_INIT)) {
                                        for (uint32_t j = 0; j < nf; j++) {
                                            if (f_decls[j] == i->at.decl) f_init_in_bb[j] = true;
                                        }
                                    }
                                } else if (u->op == IR_BEGIN_ACCESS_OP && k == 0) {
                                    /* ok */
                                } else if (u->op == IR_END_ACCESS_OP && k == 0) {
                                    /* ok */
                                } else if (u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP) {
                                    /* ok */
                                } else {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (!ok) { ar = ar_next; continue; }

            /* Case A: Pure Dead Object (no loads, only trivial stores). */
            if (!any_load && !any_nontrivial_store) {
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if (i->op == IR_STORE_OP && i->operand_count == 2) {
                            const IrValue *au = unwrap_addr(i->operands[1]);
                            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                au->def->operands[0]->id < vc && in_obj[au->def->operands[0]->id]) {
                                if (ar_next == i) ar_next = ni;
                                ir_remove(i);
                            }
                        }
                        i = ni;
                    }
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if (i->op == IR_END_ACCESS_OP && i->operand_count == 1 &&
                            i->operands[0]->def && i->operands[0]->def->op == IR_BEGIN_ACCESS_OP) {
                            const IrValue *au = unwrap_addr(i->operands[0]->def->operands[0]);
                            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                au->def->operands[0]->id < vc && in_obj[au->def->operands[0]->id]) {
                                if (ar_next == i) ar_next = ni;
                                ir_remove(i);
                            }
                        }
                        i = ni;
                    }
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if (i->op == IR_BEGIN_ACCESS_OP && i->operand_count == 1) {
                            const IrValue *au = unwrap_addr(i->operands[0]);
                            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                au->def->operands[0]->id < vc && in_obj[au->def->operands[0]->id] &&
                                i->results[0]->uses == 0) {
                                if (ar_next == i) ar_next = ni;
                                ir_remove(i);
                            }
                        }
                        i = ni;
                    }
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if (i->op == IR_REF_ELEMENT_ADDR_OP && i->operand_count == 1 &&
                            i->operands[0]->id < vc && in_obj[i->operands[0]->id] &&
                            i->results[0]->uses == 0) {
                            if (ar_next == i) ar_next = ni;
                            ir_remove(i);
                        }
                        i = ni;
                    }
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if ((i->op == IR_DESTROY_VALUE_OP || i->op == IR_DEALLOC_REF_OP ||
                             i->op == IR_END_BORROW_OP || i->op == IR_DEBUG_VALUE_OP ||
                             i->op == IR_FIX_LIFETIME_OP) &&
                            i->operand_count == 1 && i->operands[0]->id < vc &&
                            in_obj[i->operands[0]->id]) {
                            if (ar_next == i) ar_next = ni;
                            ir_remove(i);
                        }
                        i = ni;
                    }
                }
                for (int pass = 0; pass < 4; pass++) {
                    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                        for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                            IrInst *ni = i->next;
                            if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                                 i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                                i->result_count == 1 && i->results[0]->id < vc &&
                                in_obj[i->results[0]->id] && i->results[0]->uses == 0) {
                                if (ar_next == i) ar_next = ni;
                                ir_remove(i);
                            }
                            i = ni;
                        }
                    }
                }
                if (obj->uses == 0) {
                    ir_remove(ar);
                    changed = true;
                }
                ar = ar_next;
                continue;
            }

            /* Case B: StackPromotion / field scalarization to LIFO alloc_stack. */
            if (nf == 0) { ar = ar_next; continue; }
            for (uint32_t j = 0; j < nf; j++) {
                if (!f_trivial[j] && !f_init_in_bb[j]) { ok = false; break; }
            }
            if (!ok) { ar = ar_next; continue; }
            if (!check_lifo_lifetime(f, arena, ar, is_end, IR_DESTROY_VALUE_OP, IR_DEALLOC_REF_OP)) {
                ar = ar_next;
                continue;
            }

            /* Check non-trivial fields are not destroyed/overwritten by an exit
             * inside bb before all fields finish init. */
            bool has_term_exit = false;
            if (any_nontrivial_store) {
                for (const IrInst *it = ar->next; it; it = it->next) {
                    if ((it->op == IR_DESTROY_VALUE_OP || it->op == IR_DEALLOC_REF_OP) &&
                        it->operand_count == 1 && it->operands[0]->id < vc &&
                        is_end[it->operands[0]->id]) {
                        has_term_exit = true;
                        break;
                    }
                }
            }
            if (has_term_exit) {
                /* Ensure every non-trivial field's store [init] is BEFORE that destroy. */
                bool all_before = true;
                for (uint32_t j = 0; j < nf && all_before; j++) {
                    if (f_trivial[j]) continue;
                    bool seen_st = false;
                    for (const IrInst *it = ar->next; it; it = it->next) {
                        if ((it->op == IR_DESTROY_VALUE_OP || it->op == IR_DEALLOC_REF_OP) &&
                            it->operand_count == 1 && it->operands[0]->id < vc &&
                            is_end[it->operands[0]->id])
                            break;
                        if (it->op == IR_STORE_OP && (it->at.flags & IR_F_INIT) && it->operand_count == 2) {
                            const IrValue *au = unwrap_addr(it->operands[1]);
                            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                au->def->at.decl == f_decls[j] &&
                                au->def->operands[0]->id < vc && in_obj[au->def->operands[0]->id]) {
                                seen_st = true;
                                break;
                            }
                        }
                    }
                    if (!seen_st) all_before = false;
                }
                if (!all_before) { ar = ar_next; continue; }
            }

            /* Allocate LIFO stack slots for each referenced field. */
            IrValue *slots[MAX_SCALAR_FIELDS];
            for (uint32_t j = 0; j < nf; j++) {
                IrInst *si = ir_insert_before(ar, IR_ALLOC_STACK_OP, NULL, 0,
                                              &(IrAttrs){.ty = f_tys[j]}, NULL, 0);
                if (!si || si->result_count != 1) { ok = false; break; }
                slots[j] = si->results[0];
            }
            if (!ok) { ar = ar_next; continue; }

            /* Redirect ref_element_addr -> slot and strip IR_F_DYNAMIC on its accesses. */
            IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; i = i->next) {
                    if (i->op == IR_REF_ELEMENT_ADDR_OP && i->operand_count == 1 &&
                        i->operands[0]->id < vc && in_obj[i->operands[0]->id]) {
                        for (uint32_t j = 0; j < nf; j++) {
                            if (f_decls[j] == i->at.decl) {
                                by[i->results[0]->id] = slots[j];
                                break;
                            }
                        }
                    }
                }
            }
            ir_replace_uses(f, by);

            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                    IrInst *ni = i->next;
                    if (i->op == IR_BEGIN_ACCESS_OP && (i->at.flags & IR_F_DYNAMIC) &&
                        i->operand_count == 1) {
                        const IrValue *au = unwrap_addr(i->operands[0]);
                        for (uint32_t j = 0; j < nf; j++) {
                            if (au == slots[j]) { i->at.flags &= ~IR_F_DYNAMIC; break; }
                        }
                    } else if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                               i->operands[0]->id < vc && is_end[i->operands[0]->id]) {
                        for (uint32_t j = nf; j > 0; j--) {
                            if (!f_trivial[j - 1]) {
                                (void)ir_insert_before(i, IR_DESTROY_ADDR_OP, &slots[j - 1], 1, NULL, NULL, 0);
                            }
                        }
                        for (uint32_t j = nf; j > 0; j--) {
                            (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &slots[j - 1], 1, NULL, NULL, 0);
                        }
                        if (ar_next == i) ar_next = ni;
                        ir_remove(i);
                    } else if (i->op == IR_DEALLOC_REF_OP && i->operand_count == 1 &&
                               i->operands[0]->id < vc && is_end[i->operands[0]->id]) {
                        for (uint32_t j = nf; j > 0; j--) {
                            (void)ir_insert_before(i, IR_DEALLOC_STACK_OP, &slots[j - 1], 1, NULL, NULL, 0);
                        }
                        if (ar_next == i) ar_next = ni;
                        ir_remove(i);
                    } else if ((i->op == IR_REF_ELEMENT_ADDR_OP || i->op == IR_END_BORROW_OP ||
                                i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) &&
                               i->operand_count == 1 && i->operands[0]->id < vc &&
                               in_obj[i->operands[0]->id]) {
                        if (i->result_count == 0 || i->results[0]->uses == 0) {
                            if (ar_next == i) ar_next = ni;
                            ir_remove(i);
                        }
                    }
                    i = ni;
                }
            }
            for (int pass = 0; pass < 4; pass++) {
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    for (IrInst *i = f->blocks.items[b2]->first; i; ) {
                        IrInst *ni = i->next;
                        if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                             i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                            i->result_count == 1 && i->results[0]->id < vc &&
                            in_obj[i->results[0]->id] && i->results[0]->uses == 0) {
                            if (ar_next == i) ar_next = ni;
                            ir_remove(i);
                        }
                        i = ni;
                    }
                }
            }
            if (obj->uses == 0) {
                ir_remove(ar);
                changed = true;
            }
            ar = ar_next;
        }
    }
    return changed;
}

/* ---- 9. Non-escaping alloc_stack load [copy] + store [assign] -> take/init ---- */

static bool enum_case_has_no_payload(OneCx *cx, const GenSig *gen, const Ty *ty, const Dcl *case_decl) {
    if (!cx || !ty || !case_decl) return false;
    const TlEnum *en = tl_enum(cx, ty, gen);
    if (!en) return false;
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (en->cases[i].decl == case_decl) return en->cases[i].payload == NULL;
    }
    return false;
}

static bool arc_take_forward(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    uint32_t bc = 0;
    IrBlock *const *order = ir_order(f, arena, &bc);
    for (uint32_t b = 0; b < bc; b++) {
        for (IrInst *ld = order[b]->first; ld; ld = ld->next) {
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1)
                continue;
            const IrValue *slot = slot_root_of(ld->operands[0]);
            if (!slot || !is_nonescaping_slot(f, slot)) continue;
            IrValue *lv = ld->results[0];
            if (!lv || lv->own != IR_OWNED) continue;

            IrInst *st = NULL;
            bool ok = true;
            for (IrInst *it = ld->next; it; it = it->next) {
                if (it->op == IR_STORE_OP && (it->at.flags & IR_F_ASSIGN) &&
                    it->operand_count == 2 && slot_root_of(it->operands[1]) == slot) {
                    st = it;
                    break;
                }
                if ((it->op == IR_BEGIN_ACCESS_OP || it->op == IR_END_ACCESS_OP) &&
                    it->operand_count == 1 && slot_root_of(it->operands[0]) == slot)
                    continue;
                if (!is_safe_between_take_init(it, slot)) { ok = false; break; }
            }
            if (ok && st) {
                ld->at.flags = (ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
                st->at.flags = (st->at.flags & ~IR_F_ASSIGN) | IR_F_INIT;
                changed = true;
                continue;
            }

            IrInst *term = order[b]->last;
            if (!term || term->op != IR_SWITCH_ENUM_OP || term->operand_count != 1 ||
                term->operands[0] != lv || term->at.succ_count != 2 || term->at.case_count != 2)
                continue;
            bool gap_ok = true;
            for (IrInst *it = ld->next; it && it != term; it = it->next) {
                if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                    slot_root_of(it->operands[0]) == slot)
                    continue;
                if (!is_no_call_local_op(it)) { gap_ok = false; break; }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (slot_root_of(it->operands[k]) == slot) { gap_ok = false; break; }
                }
                if (!gap_ok) break;
            }
            if (!gap_ok) continue;

            int payload_idx = -1, empty_idx = -1;
            for (int si = 0; si < 2; si++) {
                const IrCase *cs = &term->at.cases[si];
                const IrBlock *sb = term->at.succs[si].block;
                if (!cs->decl || cs->is_default || !sb || sb->preds.count != 1 || sb == order[b])
                    continue;
                if (enum_case_has_no_payload(m->cx, f->generics, lv->ty, cs->decl) && sb->params.count == 0)
                    empty_idx = si;
                else if (sb->params.count == 1 && sb->params.items[0]->own == IR_OWNED)
                    payload_idx = si;
            }
            if (payload_idx < 0 || empty_idx < 0) continue;

            IrBlock *pbb = term->at.succs[payload_idx].block;
            IrBlock *ebb = term->at.succs[empty_idx].block;
            const IrValue *payload_val = pbb->params.items[0];

            IrInst *p_store = NULL;
            bool p_ok = true;
            bool p_destroyed = false;
            for (IrInst *it = pbb->first; it; it = it->next) {
                if (it->op == IR_STORE_OP && (it->at.flags & IR_F_ASSIGN) &&
                    it->operand_count == 2 && slot_root_of(it->operands[1]) == slot) {
                    p_store = it;
                    continue;
                }
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == payload_val) {
                    p_destroyed = true;
                    continue;
                }
                if ((it->op == IR_BEGIN_ACCESS_OP || it->op == IR_END_ACCESS_OP) &&
                    it->operand_count == 1 && slot_root_of(it->operands[0]) == slot)
                    continue;
                if (!p_store) {
                    if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC) &&
                        it->operand_count == 1) {
                        const IrValue *u = unwrap_addr(it->operands[0]);
                        if (u && u->def && u->def->op == IR_REF_ELEMENT_ADDR_OP &&
                            unwrap_obj(u->def->operands[0]) == payload_val)
                            continue;
                        p_ok = false;
                        break;
                    }
                    if (it->op == IR_LOAD_OP && it->operand_count == 1) {
                        if (slot_root_of(it->operands[0]) == slot) { p_ok = false; break; }
                        const IrValue *u = unwrap_addr(it->operands[0]);
                        if ((it->at.flags & IR_F_TRIVIAL) ||
                            ((it->at.flags & IR_F_COPY) && u && u->def &&
                             u->def->op == IR_REF_ELEMENT_ADDR_OP &&
                             unwrap_obj(u->def->operands[0]) == payload_val))
                            continue;
                        p_ok = false;
                        break;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count == 2) {
                        if (slot_root_of(it->operands[1]) == slot) { p_ok = false; break; }
                        if (!(it->at.flags & IR_F_TRIVIAL)) { p_ok = false; break; }
                        continue;
                    }
                    if (!is_no_call_local_op(it)) { p_ok = false; break; }
                } else {
                    if (it->op == IR_BR_OP) continue;
                    if (!is_no_call_local_op(it)) { p_ok = false; break; }
                }
            }
            if (!p_ok || !p_store || !p_destroyed) continue;

            IrInst *e_destroy = NULL;
            bool e_ok = true;
            for (IrInst *it = ebb->first; it; it = it->next) {
                if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                    slot_root_of(it->operands[0]) == slot) {
                    e_destroy = it;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (slot_root_of(it->operands[k]) == slot) { e_ok = false; break; }
                }
                if (!e_ok) break;
            }
            if (!e_ok || !e_destroy) continue;

            ld->at.flags = (ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
            p_store->at.flags = (p_store->at.flags & ~IR_F_ASSIGN) | IR_F_INIT;
            ir_remove(e_destroy);
            changed = true;
        }
    }
    return changed;
}

static bool arc_ty_has_no_custom_deinit(OneCx *cx, const GenSig *gens, const Ty *t, int depth) {
    if (!cx || !t || depth > 6) return false;
    TlClass tc = tl_class(cx, t, gens);
    if (tc.known && tc.trivial) return true;
    if (!ty_is(t, TY_NOMINAL)) {
        if (t->kind == TY_TUPLE) {
            for (uint32_t k = 0; k < t->as.tuple.count; k++) {
                if (!arc_ty_has_no_custom_deinit(cx, gens, t->as.tuple.elems[k].type, depth + 1))
                    return false;
            }
            return true;
        }
        return false;
    }
    const Dcl *decl = ty_decl(t);
    if (!decl) return false;
    if (decl->kind == DCL_CLASS) return !class_has_custom_deinit(cx, t);
    if (decl->kind == DCL_STRUCT) {
        if (sv_eq_cstr(decl->name, "Array") && t->as.nominal.arg_count == 1) {
            TlClass ec = tl_class(cx, t->as.nominal.args[0], gens);
            if (ec.known && ec.trivial) return true;
        }
        if (dcl_foreign(cx, decl)) return false;
        DclList fields = {0};
        if (!dcl_fields(cx, decl, &fields)) return false;
        for (uint32_t k = 0; k < fields.count; k++) {
            const Ty *ft = ty_of_member(cx, t, fields.items[k], gens);
            if (!ft || !arc_ty_has_no_custom_deinit(cx, gens, ft, depth + 1)) return false;
        }
        return true;
    }
    return false;
}

static bool arc_slot_take_last(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    uint32_t bc = f->blocks.count;
    uint32_t max_bid = f->block_count ? f->block_count : 1;

    for (uint32_t b = 0; b < bc; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ld = ld->next) {
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1)
                continue;
            const IrValue *slot = slot_root_of(ld->operands[0]);
            if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP)
                continue;
            /* Fast, unconditionally sound same-block check:
             *   %v = load [copy] %addr; [end_access %addr;] destroy_addr %slot
             * with no intervening instructions touching anything else. */
            {
                IrInst *it = ld->next;
                const IrValue *la = ld->operands[0];
                if (it && it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                    it->operands[0] == la)
                    it = it->next;
                /* Also skip pure value-construction/extraction ops that do not touch
                 * memory, call, trap, or reference slot before destroy_addr %slot. */
                while (it && it->op != IR_DESTROY_ADDR_OP) {
                    bool pure_ok = false;
                    switch (it->op) {
                    case IR_STRUCT_OP:
                    case IR_TUPLE_OP:
                    case IR_ENUM_OP:
                    case IR_STRUCT_EXTRACT_OP:
                    case IR_TUPLE_EXTRACT_OP:
                    case IR_DESTRUCTURE_STRUCT_OP:
                    case IR_DESTRUCTURE_TUPLE_OP:
                    case IR_SELECT_ENUM_OP:
                    case IR_INTEGER_LITERAL_OP:
                    case IR_FLOAT_LITERAL_OP:
                    case IR_STRING_LITERAL_OP:
                    case IR_METATYPE_OP:
                    case IR_FUNCTION_REF_OP:
                    case IR_MOVE_VALUE_OP:
                    case IR_UNCHECKED_BITCAST_OP:
                    case IR_DEBUG_VALUE_OP:
                        pure_ok = true;
                        break;
                    default:
                        break;
                    }
                    if (!pure_ok) break;
                    bool touches_slot = false;
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (slot_root_of(it->operands[k]) == slot) { touches_slot = true; break; }
                    }
                    if (touches_slot) break;
                    it = it->next;
                }
                bool is_no_deinit =
                    !class_has_custom_deinit(m->cx, ld->results[0]->ty) ||
                    arc_ty_has_no_custom_deinit(m->cx, f->generics, ld->results[0]->ty, 0) ||
                    (ld->results[0]->ty && ty_is(ld->results[0]->ty, TY_NOMINAL) &&
                     ty_decl(ld->results[0]->ty) &&
                     sv_eq_cstr(ty_decl(ld->results[0]->ty)->name, "Array"));
                if (it && it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                    it->operands[0] == slot && ld->results[0]->own == IR_OWNED &&
                    is_no_deinit) {
                    if (la == slot || (la->def && la->def->op == IR_BEGIN_ACCESS_OP &&
                                       la->def->operand_count == 1 &&
                                       la->def->operands[0] == slot &&
                                       !(la->def->at.flags & IR_F_DYNAMIC))) {
                        ld->at.flags = (ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
                        ir_remove(it);
                        changed = true;
                        continue;
                    }
                }
            }
            if (!is_nonescaping_slot(f, slot)) continue;
            if (class_has_custom_deinit(m->cx, ld->results[0]->ty)) continue;

            bool ok = true;
            IrInst *same_blk_destroy = NULL;
            for (IrInst *it = ld->next; it; it = it->next) {
                if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                    slot_root_of(it->operands[0]) == slot)
                    continue;
                if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                    slot_root_of(it->operands[0]) == slot && !same_blk_destroy) {
                    same_blk_destroy = it;
                    break;
                }
                if (it != bb->last && !is_safe_between_take_init(it, slot)) { ok = false; break; }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (slot_root_of(it->operands[k]) == slot) { ok = false; break; }
                }
                if (!ok) break;
            }
            if (!ok) continue;
            if (same_blk_destroy) {
                ld->at.flags = (ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
                ir_remove(same_blk_destroy);
                changed = true;
                continue;
            }

            bool *visited = ONE_NEW_N(arena, bool, max_bid);
            IrBlock **stack = ONE_NEW_N(arena, IrBlock *, bc + 1);
            uint32_t sp = 0;
            ONE_VEC(IrInst *) kills = {0};
            ONE_VEC(uint8_t) kill_is_store = {0};
            IrInst *term = bb->last;
            if (!term || !term->at.succ_count) continue;
            for (uint32_t s = 0; s < term->at.succ_count; s++) {
                IrBlock *sb = term->at.succs[s].block;
                if (!sb || sb == bb || sb->id >= max_bid) { ok = false; break; }
                if (!visited[sb->id]) { visited[sb->id] = true; stack[sp++] = sb; }
            }
            while (ok && sp > 0) {
                IrBlock *cur = stack[--sp];
                bool hit_kill = false;
                const IrValue *cur_ba = NULL;
                for (IrInst *it = cur->first; it; it = it->next) {
                    if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                        slot_root_of(it->operands[0]) == slot) {
                        *ONE_PUSH(arena, &kills) = it;
                        *ONE_PUSH(arena, &kill_is_store) = 0;
                        hit_kill = true;
                        break;
                    }
                    if (it->op == IR_BEGIN_ACCESS_OP && !(it->at.flags & IR_F_DYNAMIC) &&
                        it->operand_count == 1 && it->result_count == 1 &&
                        it->at.number == IR_ACCESS_MODIFY &&
                        slot_root_of(it->operands[0]) == slot && !cur_ba) {
                        cur_ba = it->results[0];
                        continue;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        (it->at.flags & IR_F_ASSIGN) &&
                        (it->operands[1] == slot || (cur_ba && it->operands[1] == cur_ba)) &&
                        slot_root_of(it->operands[0]) != slot) {
                        *ONE_PUSH(arena, &kills) = it;
                        *ONE_PUSH(arena, &kill_is_store) = 1;
                        hit_kill = true;
                        break;
                    }
                    if (it != cur->last && !is_safe_between_take_init(it, slot)) { ok = false; break; }
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (slot_root_of(it->operands[k]) == slot) { ok = false; break; }
                    }
                    if (!ok) break;
                }
                if (!ok) break;
                if (hit_kill) continue;
                IrInst *ct = cur->last;
                if (!ct || !ct->at.succ_count) { ok = false; break; }
                for (uint32_t s = 0; s < ct->at.succ_count; s++) {
                    IrBlock *sb = ct->at.succs[s].block;
                    if (!sb || sb == bb || sb->id >= max_bid) { ok = false; break; }
                    if (!visited[sb->id]) { visited[sb->id] = true; stack[sp++] = sb; }
                }
            }
            if (ok && kills.count) {
                for (uint32_t ki = 0; ki < kills.count && ok; ki++) {
                    IrBlock *kbb = kills.items[ki]->block;
                    if (!kbb) { ok = false; break; }
                    for (uint32_t p = 0; p < kbb->preds.count; p++) {
                        IrBlock *pr = kbb->preds.items[p];
                        if (!pr || (pr != bb && (pr->id >= max_bid || !visited[pr->id]))) {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (ok && kills.count) {
                ld->at.flags = (ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
                for (uint32_t ki = 0; ki < kills.count; ki++) {
                    if (kill_is_store.items[ki]) {
                        kills.items[ki]->at.flags =
                            (kills.items[ki]->at.flags & ~IR_F_ASSIGN) | IR_F_INIT;
                    } else {
                        ir_remove(kills.items[ki]);
                    }
                }
                changed = true;
            }
        }
    }
    return changed;
}

static const IrValue *base_slot_of(const IrValue *v);

static void compute_nonescaping_slots(const IrFunc *f, uint32_t vc,
                                      bool *local_slot, bool *local_slot_dyn) {
    bool any = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 &&
                i->results[0]->is_addr && i->results[0]->id < vc) {
                if (local_slot) local_slot[i->results[0]->id] = true;
                if (local_slot_dyn) local_slot_dyn[i->results[0]->id] = true;
                any = true;
            }
        }
    }
    if (!any) return;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op) continue;
                if (local_slot) {
                    const IrValue *r = slot_root_of(op);
                    if (r && r->id < vc && local_slot[r->id]) {
                        bool ok = false;
                        switch (i->op) {
                        case IR_BEGIN_ACCESS_OP:
                            ok = (k == 0 && !(i->at.flags & IR_F_DYNAMIC));
                            break;
                        case IR_END_ACCESS_OP:
                        case IR_LOAD_OP:
                        case IR_LOAD_BORROW_OP:
                        case IR_DESTROY_ADDR_OP:
                        case IR_DEALLOC_STACK_OP:
                            ok = (k == 0);
                            break;
                        case IR_STORE_OP:
                            ok = (k == 1);
                            break;
                        case IR_DEBUG_VALUE_OP:
                        case IR_FIX_LIFETIME_OP:
                            ok = true;
                            break;
                        default:
                            break;
                        }
                        if (!ok) local_slot[r->id] = false;
                    }
                }
                if (local_slot_dyn) {
                    const IrValue *rb = base_slot_of(op);
                    if (rb && rb->id < vc && local_slot_dyn[rb->id]) {
                        bool ok = false;
                        switch (i->op) {
                        case IR_BEGIN_ACCESS_OP:
                        case IR_END_ACCESS_OP:
                        case IR_STRUCT_ELEMENT_ADDR_OP:
                        case IR_TUPLE_ELEMENT_ADDR_OP:
                        case IR_INDEX_ADDR_OP:
                        case IR_LOAD_OP:
                        case IR_LOAD_BORROW_OP:
                        case IR_DESTROY_ADDR_OP:
                        case IR_DEALLOC_STACK_OP:
                            ok = (k == 0);
                            break;
                        case IR_STORE_OP:
                            ok = (k == 1);
                            break;
                        case IR_DEBUG_VALUE_OP:
                        case IR_FIX_LIFETIME_OP:
                            ok = true;
                            break;
                        default:
                            break;
                        }
                        if (!ok) local_slot_dyn[rb->id] = false;
                    }
                }
            }
        }
    }
}

static bool arc_unique_take_next(IrModule *m, IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc || vc > 4096) return false;
    bool *local_obj = ONE_NEW_N(arena, bool, vc);
    bool *local_slot = ONE_NEW_N(arena, bool, vc);
    bool any_seed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_REF_OP && i->result_count == 1 && i->results[0]->id < vc) {
                local_obj[i->results[0]->id] = true;
                any_seed = true;
            }
        }
    }
    if (!any_seed) return false;
    compute_nonescaping_slots(f, vc, local_slot, NULL);

    bool *slot_tainted = ONE_NEW_N(arena, bool, vc);
    for (uint32_t iter = 0; iter < 16; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if ((i->op == IR_ENUM_OP || i->op == IR_MOVE_VALUE_OP ||
                     i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                    i->result_count == 1 && i->results[0]->id < vc) {
                    bool src_ok = (i->operand_count == 0 && i->op == IR_ENUM_OP) ||
                                  (i->operand_count == 1 && i->operands[0]->id < vc &&
                                   local_obj[i->operands[0]->id]);
                    if (src_ok && !local_obj[i->results[0]->id]) {
                        local_obj[i->results[0]->id] = true;
                        ch = true;
                    }
                }
                if (i->op == IR_SWITCH_ENUM_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vc && local_obj[i->operands[0]->id]) {
                    for (uint32_t s = 0; s < i->at.succ_count; s++) {
                        const IrBlock *sb = i->at.succs[s].block;
                        for (uint32_t p = 0; p < sb->params.count; p++) {
                            uint32_t pid = sb->params.items[p]->id;
                            if (pid < vc && !local_obj[pid]) {
                                local_obj[pid] = true;
                                ch = true;
                            }
                        }
                    }
                }
                if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                    !(i->at.flags & IR_F_TRIVIAL)) {
                    const IrValue *sr = slot_root_of(i->operands[0]);
                    const IrValue *au = unwrap_addr(i->operands[0]);
                    bool src_ok = (sr && sr->id < vc && local_slot[sr->id] && !slot_tainted[sr->id]) ||
                                  (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                   au->def->operands[0]->id < vc && local_obj[au->def->operands[0]->id]);
                    if (src_ok && !local_obj[i->results[0]->id]) {
                        local_obj[i->results[0]->id] = true;
                        ch = true;
                    }
                }
                if (i->op == IR_STORE_OP && i->operand_count == 2 && !(i->at.flags & IR_F_TRIVIAL)) {
                    const IrValue *sr = slot_root_of(i->operands[1]);
                    if (sr && sr->id < vc && local_slot[sr->id] &&
                        !(i->operands[0]->id < vc && local_obj[i->operands[0]->id]) &&
                        !slot_tainted[sr->id]) {
                        slot_tainted[sr->id] = true;
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }

    IrInst *cand_ld = NULL;
    uint32_t copy_count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_COPY_VALUE_OP && i->operand_count == 1 &&
                i->operands[0]->id < vc && local_obj[i->operands[0]->id])
                return false;
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY) && i->operand_count == 1) {
                const IrValue *sr = slot_root_of(i->operands[0]);
                const IrValue *au = unwrap_addr(i->operands[0]);
                bool in_set = (sr && sr->id < vc && local_slot[sr->id] && !slot_tainted[sr->id]) ||
                              (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                               au->def->operands[0]->id < vc && local_obj[au->def->operands[0]->id]);
                if (in_set) {
                    copy_count++;
                    if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP) cand_ld = i;
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2 && !(i->at.flags & IR_F_TRIVIAL)) {
                const IrValue *sr = slot_root_of(i->operands[1]);
                const IrValue *au = unwrap_addr(i->operands[1]);
                bool src_in = i->operands[0]->id < vc && local_obj[i->operands[0]->id];
                bool dst_in = (sr && sr->id < vc && local_slot[sr->id] && !slot_tainted[sr->id]) ||
                              (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                               au->def->operands[0]->id < vc && local_obj[au->def->operands[0]->id]);
                if (src_in != dst_in) return false;
            }
        }
    }
    if (copy_count != 1 || !cand_ld || cand_ld->result_count != 1) return false;

    const IrValue *addr = cand_ld->operands[0];
    const IrValue *au = unwrap_addr(addr);
    if (!au || !au->def || au->def->op != IR_REF_ELEMENT_ADDR_OP) return false;
    const IrValue *obj = unwrap_obj(au->def->operands[0]);
    if (!obj || obj->id >= vc || !local_obj[obj->id] || obj->own != IR_OWNED) return false;
    if (class_has_custom_deinit(m->cx, obj->ty)) return false;

    const Ty *fty = cand_ld->results[0]->ty;
    if (!ty_wrapped(m->cx, fty)) return false;
    const TlEnum *en = tl_enum(m->cx, fty, f->generics);
    if (!en || en->case_count != 2) return false;
    const Dcl *none_decl = NULL;
    for (uint32_t k = 0; k < en->case_count; k++) {
        if (!en->cases[k].payload && en->cases[k].decl) none_decl = en->cases[k].decl;
    }
    if (!none_decl) return false;

    bool destroyed = false;
    for (const IrInst *it = cand_ld->next; it; it = it->next) {
        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && it->operands[0] == obj) {
            destroyed = true;
            break;
        }
        if (it->op == IR_END_ACCESS_OP) continue;
        if (it->op == IR_BEGIN_ACCESS_OP && !(it->at.flags & IR_F_DYNAMIC)) continue;
        if (it->op == IR_STORE_OP && it->operand_count == 2 &&
            it->operands[1] != addr && slot_root_of(it->operands[1]) != NULL)
            continue;
        if (!is_no_call_local_op(it)) return false;
        for (uint32_t k = 0; k < it->operand_count; k++) {
            if (it->operands[k] == obj || it->operands[k] == addr) return false;
        }
    }
    if (!destroyed) return false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool safe_op =
                i->op == IR_REF_ELEMENT_ADDR_OP || i->op == IR_BEGIN_BORROW_OP ||
                i->op == IR_END_BORROW_OP || i->op == IR_MOVE_VALUE_OP ||
                i->op == IR_DESTROY_VALUE_OP || i->op == IR_ENUM_OP ||
                i->op == IR_SWITCH_ENUM_OP || i->op == IR_STORE_OP ||
                i->op == IR_LOAD_OP || i->op == IR_BEGIN_ACCESS_OP ||
                i->op == IR_END_ACCESS_OP || i->op == IR_DESTROY_ADDR_OP ||
                i->op == IR_DEALLOC_STACK_OP || i->op == IR_DEBUG_VALUE_OP ||
                i->op == IR_FIX_LIFETIME_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP;
            if (!safe_op) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    if (i->operands[k]->id < vc && local_obj[i->operands[k]->id]) return false;
                }
            }
        }
    }

    IrInst *place = cand_ld->next;
    if (!place) return false;
    cand_ld->at.flags = (cand_ld->at.flags & ~IR_F_COPY) | IR_F_TAKE;
    IrInst *ev = ir_insert_before(place, IR_ENUM_OP, NULL, 0,
                                  &(IrAttrs){.ty = fty, .decl = none_decl}, NULL, 0);
    if (!ev || ev->result_count != 1) return false;
    IrValue *sops[2] = {ev->results[0], (IrValue *)addr};
    (void)ir_insert_before(place, IR_STORE_OP, sops, 2,
                           &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    return true;
}

/* ---- 10. Escape- and dominator-based AccessEnforcement removal ---- */

static bool same_access_root(const IrValue *a, const IrValue *b) {
    const IrValue *ua = unwrap_addr(a);
    const IrValue *ub = unwrap_addr(b);
    if (!ua || !ub) return false;
    if (ua == ub) return true;
    if (ua->def && ub->def && ua->def->op == IR_REF_ELEMENT_ADDR_OP &&
        ub->def->op == IR_REF_ELEMENT_ADDR_OP) {
        return unwrap_obj(ua->def->operands[0]) == unwrap_obj(ub->def->operands[0]) &&
               ua->def->at.decl == ub->def->at.decl;
    }
    if (ua->def && ub->def && ua->def->op == IR_GLOBAL_ADDR_OP &&
        ub->def->op == IR_GLOBAL_ADDR_OP) {
        return ua->def->at.global == ub->def->at.global;
    }
    return false;
}

static bool is_fresh_alloc_access_safe(const IrFunc *f, const IrInst *ba,
                                        const IrValue *alloc) {
    if (!ba || !ba->block || !alloc || !alloc->def || alloc->def->op != IR_ALLOC_REF_OP ||
        alloc->def->block != ba->block)
        return false;
    const IrValue *tok = ba->results[0];
    const IrValue *aliases[16];
    uint32_t nalias = 0;
    aliases[nalias++] = alloc;

    bool seen_ba = false;
    bool closed = false;
    for (const IrInst *it = alloc->def->next; it; it = it->next) {
        if (it == ba) { seen_ba = true; continue; }
        if (seen_ba && it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
            it->operands[0] == tok) {
            closed = true;
            break;
        }
        /* Reject nested begin_access inside [ba .. end_access]. */
        if (seen_ba && it->op == IR_BEGIN_ACCESS_OP) return false;

        bool is_alias_op = false;
        if ((it->op == IR_COPY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
             it->op == IR_BEGIN_BORROW_OP || it->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            it->operand_count == 1 && it->result_count == 1) {
            for (uint32_t a = 0; a < nalias; a++) {
                if (it->operands[0] == aliases[a]) {
                    if (nalias >= 16) return false;
                    aliases[nalias++] = it->results[0];
                    is_alias_op = true;
                    break;
                }
            }
            if (is_alias_op) continue;
        }
        if (it->op == IR_END_BORROW_OP || it->op == IR_DEBUG_VALUE_OP ||
            it->op == IR_FIX_LIFETIME_OP)
            continue;
        if (it->op == IR_REF_ELEMENT_ADDR_OP && it->operand_count == 1) continue;
        if (it->op == IR_BEGIN_ACCESS_OP && it->operand_count == 1) {
            const IrValue *au = unwrap_addr(it->operands[0]);
            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP) {
                bool on_self = false;
                for (uint32_t a = 0; a < nalias; a++) {
                    if (au->def->operands[0] == aliases[a]) { on_self = true; break; }
                }
                if (on_self) continue;
            }
            return false;
        }
        if (it->op == IR_END_ACCESS_OP && it->operand_count == 1) continue;
        if (it->op == IR_STORE_OP && it->operand_count == 2) {
            /* Stored value must not escape alloc or any alias. */
            for (uint32_t a = 0; a < nalias; a++) {
                if (it->operands[0] == aliases[a]) return false;
            }
            const IrValue *au = unwrap_addr(it->operands[1]);
            const IrValue *sr = slot_root_of(it->operands[1]);
            bool dst_self = false;
            if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP) {
                for (uint32_t a = 0; a < nalias; a++) {
                    if (au->def->operands[0] == aliases[a]) { dst_self = true; break; }
                }
            }
            bool dst_local_slot = sr && is_nonescaping_slot(f, sr);
            if ((dst_self || dst_local_slot) &&
                (it->at.flags & (IR_F_TRIVIAL | IR_F_INIT)))
                continue;
            return false;
        }
        if (it->op == IR_LOAD_OP && (it->at.flags & (IR_F_TRIVIAL | IR_F_COPY))) continue;
        if (it->op == IR_COPY_VALUE_OP) continue;
        if (!is_no_call_local_op(it)) return false;
        for (uint32_t k = 0; k < it->operand_count; k++) {
            for (uint32_t a = 0; a < nalias; a++) {
                if (it->operands[k] == aliases[a]) return false;
            }
        }
    }
    return seen_ba && closed;
}

static const IrValue *base_slot_of(const IrValue *addr) {
    const IrValue *v = addr;
    for (int depth = 0; depth < 8 && v && v->def; depth++) {
        IrOp op = v->def->op;
        if ((op == IR_BEGIN_ACCESS_OP || op == IR_STRUCT_ELEMENT_ADDR_OP ||
             op == IR_TUPLE_ELEMENT_ADDR_OP || op == IR_INDEX_ADDR_OP) &&
            v->def->operand_count >= 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    if (v && v->def && v->def->op == IR_ALLOC_STACK_OP && v->is_addr) return v;
    return NULL;
}

/* Like is_nonescaping_slot, but permits IR_F_DYNAMIC on begin_access and
 * direct field/tuple/index address projections so arc_strip_local_dynamic_access
 * can prove a stack local's dynamic accesses are unreachable by any alias. */
static bool is_nonescaping_slot_allow_dyn(const IrFunc *f, const IrValue *slot) {
    if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op) continue;
                if (base_slot_of(op) != slot) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                case IR_END_ACCESS_OP:
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_TUPLE_ELEMENT_ADDR_OP:
                case IR_INDEX_ADDR_OP:
                case IR_LOAD_OP:
                case IR_LOAD_BORROW_OP:
                case IR_DESTROY_ADDR_OP:
                case IR_DEALLOC_STACK_OP:
                    if (k != 0) return false;
                    break;
                case IR_STORE_OP:
                    if (k != 1) return false;
                    break;
                case IR_DEBUG_VALUE_OP:
                case IR_FIX_LIFETIME_OP:
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool arc_strip_local_dynamic_access(IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    if (!vc || vc > 16384) return false;
    bool *local_obj = ONE_NEW_N(arena, bool, vc);
    bool *local_slot = ONE_NEW_N(arena, bool, vc);
    bool *local_slot_dyn = ONE_NEW_N(arena, bool, vc);

    bool any_obj_seed = false;
    bool any_slot_seed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_REF_OP && i->result_count == 1 && i->results[0]->id < vc) {
                local_obj[i->results[0]->id] = true;
                any_obj_seed = true;
            } else if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 &&
                       i->results[0]->is_addr && i->results[0]->id < vc) {
                local_slot[i->results[0]->id] = true;
                local_slot_dyn[i->results[0]->id] = true;
                any_slot_seed = true;
            }
        }
    }
    if (!any_obj_seed && !any_slot_seed) return false;
    if (any_slot_seed) {
        compute_nonescaping_slots(f, vc, local_slot, local_slot_dyn);
        any_slot_seed = false;
        for (uint32_t id = 0; id < vc; id++) {
            if (local_slot_dyn[id]) { any_slot_seed = true; break; }
        }
        if (!any_obj_seed && !any_slot_seed) return false;
    }

    bool changed = false;
    if (any_slot_seed) {
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op != IR_BEGIN_ACCESS_OP || !(i->at.flags & IR_F_DYNAMIC) ||
                    i->operand_count != 1 || i->result_count != 1)
                    continue;
                const IrValue *sr = base_slot_of(i->operands[0]);
                if (!sr || sr->id >= vc || !local_slot_dyn[sr->id]) continue;
                /* Strip if the scope closes in the same block without a conflicting
                 * nested begin_access targeting the same non-escaping stack slot. */
                const IrValue *tok = i->results[0];
                bool closed = false;
                bool ok = true;
                for (const IrInst *it = i->next; it; it = it->next) {
                    if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                        it->operands[0] == tok) {
                        closed = true;
                        break;
                    }
                    if (it->op == IR_BEGIN_ACCESS_OP && it->operand_count == 1) {
                        const IrValue *osr = base_slot_of(it->operands[0]);
                        if (osr == sr &&
                            !(i->at.number == IR_ACCESS_READ && it->at.number == IR_ACCESS_READ)) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (closed && ok) {
                    i->at.flags &= ~IR_F_DYNAMIC;
                    changed = true;
                }
            }
        }
    }
    if (!any_obj_seed) return changed;

    bool *slot_tainted = ONE_NEW_N(arena, bool, vc);
    for (uint32_t iter = 0; iter < 16; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if ((i->op == IR_ENUM_OP || i->op == IR_COPY_VALUE_OP ||
                     i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                     i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                    i->result_count == 1 && i->results[0]->id < vc) {
                    bool src_ok = (i->operand_count == 0 && i->op == IR_ENUM_OP) ||
                                  (i->operand_count == 1 && i->operands[0]->id < vc &&
                                   local_obj[i->operands[0]->id]);
                    if (src_ok && !local_obj[i->results[0]->id]) {
                        local_obj[i->results[0]->id] = true;
                        ch = true;
                    }
                }
                if (i->op == IR_SWITCH_ENUM_OP && i->operand_count == 1 &&
                    i->operands[0]->id < vc && local_obj[i->operands[0]->id]) {
                    for (uint32_t s = 0; s < i->at.succ_count; s++) {
                        const IrBlock *sb = i->at.succs[s].block;
                        for (uint32_t p = 0; p < sb->params.count; p++) {
                            uint32_t pid = sb->params.items[p]->id;
                            if (pid < vc && !local_obj[pid]) {
                                local_obj[pid] = true;
                                ch = true;
                            }
                        }
                    }
                }
                if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    const IrValue *sr = slot_root_of(i->operands[0]);
                    const IrValue *au = unwrap_addr(i->operands[0]);
                    bool src_ok = (sr && sr->id < vc && local_slot[sr->id] && !slot_tainted[sr->id]) ||
                                  (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                   au->def->operands[0]->id < vc && local_obj[au->def->operands[0]->id]);
                    if (src_ok && !local_obj[i->results[0]->id]) {
                        local_obj[i->results[0]->id] = true;
                        ch = true;
                    }
                }
                if (i->op == IR_STORE_OP && i->operand_count == 2) {
                    const IrValue *val = i->operands[0];
                    const IrValue *sr = slot_root_of(i->operands[1]);
                    if (sr && sr->id < vc && local_slot[sr->id]) {
                        if (!(val->id < vc && local_obj[val->id]) && !slot_tainted[sr->id]) {
                            slot_tainted[sr->id] = true;
                            ch = true;
                        }
                    }
                }
            }
        }
        if (!ch) break;
    }

    bool *escaped = ONE_NEW_N(arena, bool, vc);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                const IrValue *val = i->operands[0];
                const IrValue *sr = slot_root_of(i->operands[1]);
                const IrValue *au = unwrap_addr(i->operands[1]);
                bool dst_local = (sr && sr->id < vc && local_slot[sr->id] && !slot_tainted[sr->id]) ||
                                 (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                                  au->def->operands[0]->id < vc && local_obj[au->def->operands[0]->id]);
                if (!dst_local && val->id < vc) escaped[val->id] = true;
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool is_safe_use =
                i->op == IR_REF_ELEMENT_ADDR_OP || i->op == IR_BEGIN_BORROW_OP ||
                i->op == IR_END_BORROW_OP || i->op == IR_COPY_VALUE_OP ||
                i->op == IR_MOVE_VALUE_OP || i->op == IR_DESTROY_VALUE_OP ||
                i->op == IR_ENUM_OP || i->op == IR_SWITCH_ENUM_OP ||
                i->op == IR_STORE_OP || i->op == IR_LOAD_OP ||
                i->op == IR_LOAD_BORROW_OP ||
                i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
                i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP ||
                i->op == IR_UNCHECKED_OWNERSHIP_OP;
            if (!is_safe_use) {
                for (uint32_t k = 0; k < i->operand_count; k++) {
                    const IrValue *op = i->operands[k];
                    if (op && op->id < vc) escaped[op->id] = true;
                }
            }
        }
    }
    for (uint32_t iter = 0; iter < 16; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if ((i->op == IR_ENUM_OP || i->op == IR_COPY_VALUE_OP ||
                     i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                     i->op == IR_UNCHECKED_OWNERSHIP_OP || i->op == IR_REF_ELEMENT_ADDR_OP ||
                     i->op == IR_BEGIN_ACCESS_OP) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    uint32_t s = i->operands[0]->id, d = i->results[0]->id;
                    if (s < vc && d < vc && escaped[d] && !escaped[s]) { escaped[s] = true; ch = true; }
                }
                if (i->op == IR_SWITCH_ENUM_OP && i->operand_count == 1) {
                    uint32_t s = i->operands[0]->id;
                    for (uint32_t si = 0; si < i->at.succ_count; si++) {
                        const IrBlock *sb = i->at.succs[si].block;
                        for (uint32_t p = 0; p < sb->params.count; p++) {
                            uint32_t pid = sb->params.items[p]->id;
                            if (s < vc && pid < vc && escaped[pid] && !escaped[s]) {
                                escaped[s] = true;
                                ch = true;
                            }
                        }
                    }
                }
                if (i->op == IR_STORE_OP && i->operand_count == 2) {
                    uint32_t val = i->operands[0]->id;
                    const IrValue *sr = slot_root_of(i->operands[1]);
                    if (sr && sr->id < vc && val < vc && slot_tainted[sr->id] && !escaped[val]) {
                        escaped[val] = true;
                        ch = true;
                    }
                    const IrValue *au = unwrap_addr(i->operands[1]);
                    if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                        au->def->operands[0]->id < vc && val < vc &&
                        escaped[au->def->operands[0]->id] && !escaped[val]) {
                        escaped[val] = true;
                        ch = true;
                    }
                }
                if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    if (i->at.flags & IR_F_TRIVIAL) continue;
                    uint32_t d = i->results[0]->id;
                    const IrValue *sr = slot_root_of(i->operands[0]);
                    if (sr && sr->id < vc && d < vc && escaped[d] && !slot_tainted[sr->id]) {
                        slot_tainted[sr->id] = true;
                        ch = true;
                    }
                    const IrValue *au = unwrap_addr(i->operands[0]);
                    if (au && au->def && au->def->op == IR_REF_ELEMENT_ADDR_OP &&
                        au->def->operands[0]->id < vc && d < vc && escaped[d] &&
                        !escaped[au->def->operands[0]->id]) {
                        escaped[au->def->operands[0]->id] = true;
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BEGIN_ACCESS_OP || !(i->at.flags & IR_F_DYNAMIC) ||
                i->operand_count != 1 || i->result_count != 1)
                continue;
            const IrValue *u = unwrap_addr(i->operands[0]);
            if (!u || !u->def || u->def->op != IR_REF_ELEMENT_ADDR_OP) continue;
            const IrValue *obj = unwrap_obj(u->def->operands[0]);
            if (!obj || obj->id >= vc) continue;
            if (!local_obj[obj->id] || escaped[obj->id]) {
                /* Even if an alloc_ref eventually escapes (e.g. returned from init),
                 * accesses before any call or escaping use in its defining block
                 * cannot conflict with any outer access. */
                const IrValue *aobj = obj;
                for (int d = 0; d < 8 && aobj && aobj->def &&
                     (aobj->def->op == IR_COPY_VALUE_OP || aobj->def->op == IR_MOVE_VALUE_OP ||
                      aobj->def->op == IR_BEGIN_BORROW_OP ||
                      aobj->def->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                     aobj->def->operand_count == 1; d++)
                    aobj = aobj->def->operands[0];
                if (aobj && aobj->def && aobj->def->op == IR_ALLOC_REF_OP &&
                    is_fresh_alloc_access_safe(f, i, aobj)) {
                    i->at.flags &= ~IR_F_DYNAMIC;
                    changed = true;
                }
                continue;
            }

            const IrValue *tok = i->results[0];
            bool closed = false;
            bool nested_ok = true;
            for (const IrInst *it = i->next; it; it = it->next) {
                if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 && it->operands[0] == tok) {
                    closed = true;
                    break;
                }
                if (it->op == IR_BEGIN_ACCESS_OP) {
                    bool safe_nested = false;
                    if (it->operand_count == 1) {
                        const IrValue *nu = unwrap_addr(it->operands[0]);
                        if (nu && nu->def && nu->def->op == IR_REF_ELEMENT_ADDR_OP) {
                            const IrValue *nobj = unwrap_obj(nu->def->operands[0]);
                            if (nobj && nobj->id < vc && local_obj[nobj->id] && !escaped[nobj->id]) {
                                bool same_obj = (nobj == obj);
                                bool both_read = (i->at.number == IR_ACCESS_READ &&
                                                  it->at.number == IR_ACCESS_READ);
                                bool diff_field = (nu->def->at.decl && u->def->at.decl &&
                                                   nu->def->at.decl != u->def->at.decl);
                                if (!same_obj || both_read || diff_field) safe_nested = true;
                            }
                        }
                    }
                    if (!safe_nested) { nested_ok = false; break; }
                    continue;
                }
                if (it->op == IR_LOAD_OP || it->op == IR_LOAD_BORROW_OP ||
                    it->op == IR_STORE_OP || it->op == IR_COPY_VALUE_OP)
                    continue;
                if (!is_no_call_local_op(it)) { nested_ok = false; break; }
            }
            if (closed && nested_ok) {
                i->at.flags &= ~IR_F_DYNAMIC;
                changed = true;
            }
        }
    }
    return changed;
}

/* True if instruction `i` cannot start a conflicting dynamic access, run a
 * deinit, or mutate any address tracked in `checked_reads`. */
static bool op_preserves_checked_reads(const IrInst *i) {
    switch (i->op) {
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_COPY_VALUE_OP:
    case IR_END_ACCESS_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
        return true;
    case IR_BEGIN_ACCESS_OP:
        return i->at.number == IR_ACCESS_READ;
    case IR_STORE_OP:
        return i->operand_count == 2 && slot_root_of(i->operands[1]) != NULL &&
               (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) != 0;
    default:
        return is_no_call_local_op(i);
    }
}

static bool same_checked_read_root(const IrFunc *f, const IrValue *a, const IrValue *b) {
    if (same_access_root(a, b)) return true;
    const IrValue *ua = unwrap_addr(a);
    const IrValue *ub = unwrap_addr(b);
    if (!ua || !ub || !ua->def || !ub->def ||
        ua->def->op != IR_REF_ELEMENT_ADDR_OP || ub->def->op != IR_REF_ELEMENT_ADDR_OP ||
        ua->def->at.decl != ub->def->at.decl)
        return false;
    const IrValue *oa = unwrap_obj(ua->def->operands[0]);
    const IrValue *ob = unwrap_obj(ub->def->operands[0]);
    if (!oa || !ob || !oa->def || !ob->def ||
        oa->def->op != IR_LOAD_BORROW_OP || ob->def->op != IR_LOAD_BORROW_OP)
        return false;
    const IrValue *sa = slot_root_of(oa->def->operands[0]);
    const IrValue *sb = slot_root_of(ob->def->operands[0]);
    return sa && sb && sa == sb && is_nonescaping_slot(f, sa);
}

static bool checked_read_depends_on_slot(const IrValue *addr, const IrValue *slot) {
    if (!addr || !slot) return false;
    if (slot_root_of(addr) == slot) return true;
    const IrValue *u = unwrap_addr(addr);
    if (u && u->def && u->def->op == IR_REF_ELEMENT_ADDR_OP) {
        const IrValue *o = unwrap_obj(u->def->operands[0]);
        if (o && o->def && o->def->op == IR_LOAD_BORROW_OP)
            return slot_root_of(o->def->operands[0]) == slot;
    }
    return false;
}

/* Strip IR_F_DYNAMIC on nested or dominated begin_access [read] scopes whose
 * root address was already dynamically read-checked on every path from entry
 * with no intervening call, release/deinit, conflicting access, or heap write. */
static bool arc_access_enforcement_dom(IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    uint32_t bc = 0;
    IrBlock *const *order = ir_order(f, arena, &bc);
    if (!order || !bc) return false;
    uint32_t max_bid = f->block_count ? f->block_count : 1;
    enum { MAX_CHK = 16 };
    typedef struct { const IrValue *addrs[MAX_CHK]; uint32_t count; bool visited; } AvailSet;
    AvailSet *out = ONE_NEW_N(arena, AvailSet, max_bid);

    for (uint32_t b = 0; b < bc; b++) {
        IrBlock *bb = order[b];
        if (bb->id >= max_bid) continue;
        AvailSet cur = {0};
        if (b > 0 && bb->preds.count > 0) {
            bool all_vis = true;
            for (uint32_t p = 0; p < bb->preds.count; p++) {
                IrBlock *pr = bb->preds.items[p];
                if (!pr || pr->id >= max_bid || !out[pr->id].visited) {
                    all_vis = false;
                    break;
                }
            }
            if (all_vis) {
                const AvailSet *first = &out[bb->preds.items[0]->id];
                for (uint32_t k = 0; k < first->count; k++) {
                    bool in_all = true;
                    for (uint32_t p = 1; p < bb->preds.count && in_all; p++) {
                        const AvailSet *ps = &out[bb->preds.items[p]->id];
                        bool found = false;
                        for (uint32_t j = 0; j < ps->count; j++) {
                            if (same_checked_read_root(f, first->addrs[k], ps->addrs[j])) {
                                found = true;
                                break;
                            }
                        }
                        if (!found) in_all = false;
                    }
                    if (in_all && cur.count < MAX_CHK) cur.addrs[cur.count++] = first->addrs[k];
                }
            }
        }

        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_BEGIN_ACCESS_OP && i->operand_count == 1 && i->result_count == 1) {
                if (i->at.number == IR_ACCESS_READ) {
                    bool covered = false;
                    for (uint32_t r = 0; r < cur.count; r++) {
                        if (same_checked_read_root(f, cur.addrs[r], i->operands[0])) {
                            covered = true;
                            break;
                        }
                    }
                    if (covered && (i->at.flags & IR_F_DYNAMIC)) {
                        i->at.flags &= ~IR_F_DYNAMIC;
                        changed = true;
                    } else if (!covered && cur.count < MAX_CHK) {
                        cur.addrs[cur.count++] = i->operands[0];
                    }
                } else {
                    const IrValue *sr = slot_root_of(i->operands[0]);
                    if (sr) {
                        uint32_t w = 0;
                        for (uint32_t r = 0; r < cur.count; r++) {
                            if (!checked_read_depends_on_slot(cur.addrs[r], sr))
                                cur.addrs[w++] = cur.addrs[r];
                        }
                        cur.count = w;
                    } else {
                        cur.count = 0;
                    }
                }
            } else if (i->op == IR_STORE_OP && i->operand_count == 2 &&
                       slot_root_of(i->operands[1]) != NULL &&
                       (i->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) != 0) {
                const IrValue *sr = slot_root_of(i->operands[1]);
                uint32_t w = 0;
                for (uint32_t r = 0; r < cur.count; r++) {
                    if (!checked_read_depends_on_slot(cur.addrs[r], sr))
                        cur.addrs[w++] = cur.addrs[r];
                }
                cur.count = w;
            } else if (!op_preserves_checked_reads(i)) {
                cur.count = 0;
            }
        }
        cur.visited = true;
        out[bb->id] = cur;
    }
    return changed;
}

/* ---- 11. CopyToBorrow (COW-safe read-only copy_value -> begin_borrow) ---- */

/* The native buffer exposes its count and capacity by value. The backing
 * header is private to that buffer and mutations require unique storage.
 * Limit this to leaf accesses from the defining library's stored fields.
 * In particular, no callback can observe an open access to the header. */
static IrInst *arc_buffer_header(IrInst *access) {
    const IrInst *field = access->operands[0]->def;
    if (!field || field->op != IR_REF_ELEMENT_ADDR_OP) return NULL;
    const Dcl *d = field->at.decl;
    if (!d || !d->image || !d->parent || !sv_eq_cstr(d->name, "countAndCapacity") ||
        !sv_eq_cstr(d->parent->name, "__ContiguousArrayStorageBase")) return NULL;
    const IrValue *owner = field->operands[0];
    while (owner->def && (owner->def->op == IR_BEGIN_BORROW_OP ||
                          owner->def->op == IR_COPY_VALUE_OP))
        owner = owner->def->operands[0];
    if (!owner->def || owner->def->op != IR_STRUCT_EXTRACT_OP) return NULL;
    const Dcl *storage = owner->def->at.decl;
    if (!storage || !storage->image || !storage->parent ||
        !sv_eq_cstr(storage->name, "_storage") ||
        !sv_eq_cstr(storage->parent->name, "_ContiguousArrayBuffer")) return NULL;
    const Dcl *array = dcl_known(access->block->func->module->cx, DCL_K_ARRAY);
    if (!array || dcl_module_of(d) != dcl_module_of(array) ||
        dcl_module_of(storage) != dcl_module_of(array)) return NULL;
    const IrValue *addr = access->results[0], *inner = NULL;
    IrInst *i = access->next;
    if (i && i->op == IR_BEGIN_ACCESS_OP && i->operands[0] == addr &&
        !(i->at.flags & IR_F_DYNAMIC) && i->at.number == access->at.number) {
        addr = inner = i->results[0];
        i = i->next;
    }
    if (addr->uses != 2 || access->results[0]->uses != 2) return NULL;
    while (i && i->op == IR_STRUCT_ELEMENT_ADDR_OP && i->operands[0] == addr &&
           i->results[0]->uses == 1) {
        addr = i->results[0];
        i = i->next;
    }
    if (!i || !(i->at.flags & IR_F_TRIVIAL)) return NULL;
    if (access->at.number == IR_ACCESS_READ) {
        if (i->op != IR_LOAD_OP || i->operands[0] != addr) return NULL;
    } else if (access->at.number != IR_ACCESS_MODIFY || i->op != IR_STORE_OP ||
               i->operands[1] != addr) return NULL;
    i = i->next;
    if (inner) {
        if (!i || i->op != IR_END_ACCESS_OP || i->operands[0] != inner) return NULL;
        i = i->next;
    }
    return i && i->op == IR_END_ACCESS_OP && i->operands[0] == access->results[0] ? i : NULL;
}

static bool arc_simplify_buffer_access(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op == IR_BEGIN_ACCESS_OP) {
                IrInst *end = arc_buffer_header(i);
                if (!end) continue;
                if (i->at.flags & IR_F_DYNAMIC) {
                    i->at.flags &= ~IR_F_DYNAMIC;
                    changed = true;
                }
                IrInst *field = i->operands[0]->def;
                IrValue *obj = field->operands[0];
                IrInst *copy = obj->def;
                if (copy && copy->op == IR_COPY_VALUE_OP && copy->next == field &&
                    field->next == i && obj->uses == 2 && !has_scope_use(f, obj) &&
                    end->next && end->next->op == IR_DESTROY_VALUE_OP &&
                    end->next->operands[0] == obj) {
                    field->operands[0] = copy->operands[0];
                    ++field->operands[0]->uses;
                    --obj->uses;
                    ir_remove(end->next);
                    ir_remove(copy);
                    changed = true;
                }
                continue;
            }
            if ((i->op != IR_LOAD_BORROW_OP && i->op != IR_BEGIN_BORROW_OP) ||
                i->results[0]->uses != 1 || has_scope_use(f, i->results[0])) continue;
            /* A dead projection may have left only the lifetime markers. */
            IrInst *end = next;
            for (unsigned n = 0; end && n < 32; ++n, end = end->next) {
                if (end->op != IR_END_BORROW_OP || end->operands[0] != i->results[0]) continue;
                if (next == end) next = end->next;
                ir_remove(end);
                ir_remove(i);
                changed = true;
                break;
            }
        }
    }
    return changed;
}

static bool is_borrow_compatible_use(const IrInst *u, uint32_t k) {
    switch (u->op) {
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_SELECT_ENUM_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
        return k == 0;
    default:
        return false;
    }
}

static bool arc_may_call_non_access(const IrInst *i) {
    if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
        i->op == IR_REF_ELEMENT_ADDR_OP || i->op == IR_REF_TAIL_ADDR_OP)
        return false;
    return ir_may_call(i);
}

/* The marker consumes and returns the same object. Once memory
 * optimizations have identified a read, expose the owner to ARC. */
static bool arc_forward_cow_reads(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op != IR_BUILTIN_OP || i->operand_count != 1 || i->result_count != 1 ||
                ir_find_builtin(i->at.text) != IR_BI_COW_READ) continue;
            IrValue *arg = i->operands[0], *result = i->results[0];
            if (arg->ty != result->ty || arg->own != IR_OWNED || result->own != IR_OWNED ||
                arg->is_addr || result->is_addr || has_scope_use(f, result)) continue;
            replace_single_value(f, arena, result, arg);
            ir_remove(i);
            changed = true;
        }
    }
    return changed;
}

/* Unwrap `enum Optional.some(x)` when it is only inspected by ref_to_raw_pointer
 * (and optionally destroyed / debug-referenced) so surrounding retain/release
 * pairs become visible to copy-to-borrow elimination. */
static bool arc_unwrap_enum_ref_to_raw(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ev = bb->first, *nx; ev; ev = nx) {
            nx = ev->next;
            if (ev->op != IR_ENUM_OP || ev->operand_count != 1 || ev->result_count != 1)
                continue;
            IrValue *x = ev->operands[0];
            IrValue *rv = ev->results[0];
            if (!x || !rv || x->is_addr || rv->is_addr || rv->uses == 0) continue;
            if (x->own != IR_OWNED && x->own != IR_GUARANTEED) continue;
            if (rv->own != x->own) continue;
            const Dcl *opt_d = dcl_known(m->cx, DCL_K_OPTIONAL);
            if (!opt_d || !ty_is(rv->ty, TY_NOMINAL) || ty_decl(rv->ty) != opt_d) continue;
            const TlInfo *ti = tl_info(m->cx, rv->ty, f->generics);
            const TlInfo *xi = tl_info(m->cx, x->ty, f->generics);
            if (!ti || !xi || !ti->fixed || !xi->fixed || ti->size != 8 || xi->size != 8)
                continue;
            uint32_t seen = 0, rtr_cnt = 0, dest_cnt = 0;
            bool ok = true;
            for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                for (IrInst *u = f->blocks.items[ub]->first; u && ok; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] != rv) continue;
                        seen++;
                        if (u->op == IR_REF_TO_RAW_POINTER_OP && k == 0) rtr_cnt++;
                        else if (u->op == IR_DESTROY_VALUE_OP && u->operand_count == 1 &&
                                 rv->own == IR_OWNED) dest_cnt++;
                        else if (u->op == IR_DEBUG_VALUE_OP) { }
                        else { ok = false; break; }
                    }
                }
            }
            if (!ok || seen != rv->uses || rtr_cnt == 0) continue;
            if (rv->own == IR_OWNED && dest_cnt != 1) continue;
            replace_single_value(f, arena, rv, x);
            ir_remove(ev);
            changed = true;
        }
    }
    return changed;
}

static bool arc_copy_to_borrow(IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ci = bb->first; ci; ) {
            IrInst *ci_next = ci->next;
            if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 || ci->result_count != 1) {
                ci = ci_next;
                continue;
            }
            IrValue *x = ci->operands[0];
            IrValue *c = ci->results[0];
            if (!x || !c || (x->own != IR_OWNED && x->own != IR_GUARANTEED) ||
                c->own != IR_OWNED || x->is_addr || c->is_addr) {
                ci = ci_next;
                continue;
            }

            /* Scan forward in the same block until destroy_value %c.
             * Require zero calls, zero is_unique, zero consumes of %x, and
             * every use of %c strictly read-only / borrow-compatible. */
            IrInst *dest = NULL;
            uint32_t use_count = 0;
            bool ok = true;
            for (IrInst *it = ci->next; it; it = it->next) {
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == c) {
                    dest = it;
                    use_count++;
                    break;
                }
                if (it->op == IR_IS_UNIQUE_OP || arc_may_call_non_access(it) ||
                    it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP ||
                    it->op == IR_DEALLOC_BOX_OP || it->op == IR_DEALLOC_REF_OP ||
                    it->op == IR_COND_FAIL_OP) { ok = false; break; }
                if (it->op == IR_BEGIN_ACCESS_OP && it->at.number != IR_ACCESS_READ) {
                    ok = false;
                    break;
                }
                if (it->op == IR_LOAD_OP && !(it->at.flags & (IR_F_TRIVIAL | IR_F_COPY))) {
                    ok = false;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == c) {
                        if (!is_borrow_compatible_use(it, k) &&
                            !(it->op == IR_REF_TAIL_ADDR_OP && k == 0)) { ok = false; break; }
                        if (it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_TUPLE_EXTRACT_OP) {
                            if (it->result_count != 1 || it->results[0]->own != IR_NONE) {
                                ok = false;
                                break;
                            }
                        } else if ((it->op == IR_REF_ELEMENT_ADDR_OP || it->op == IR_REF_TAIL_ADDR_OP) &&
                                   it->result_count == 1) {
                            /* Ensure projected address is not used after destroy. */
                            const IrValue *rea = it->results[0];
                            uint32_t before_uses = 0;
                            for (const IrInst *it2 = it->next; it2; it2 = it2->next) {
                                if (it2->op == IR_DESTROY_VALUE_OP && it2->operands[0] == c) break;
                                for (uint32_t m2 = 0; m2 < it2->operand_count; m2++) {
                                    if (it2->operands[m2] == rea) before_uses++;
                                }
                            }
                            if (rea->uses != before_uses) { ok = false; break; }
                        }
                        use_count++;
                    }
                    if (it->operands[k] == x &&
                        (it->op == IR_DESTROY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
                         it->op == IR_END_LIFETIME_OP || it->op == IR_STORE_OP)) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                if (it->op == IR_END_BORROW_OP && it->operand_count == 1) {
                    const IrValue *eb = it->operands[0];
                    if (eb->def && eb->def->op == IR_BEGIN_BORROW_OP &&
                        eb->def->operands[0] == x) {
                        ok = false;
                        break;
                    }
                    for (const IrValue *cur = x; cur && cur->def && cur->def->operand_count >= 1; ) {
                        if (cur == eb) { ok = false; break; }
                        IrOp dop = cur->def->op;
                        if (dop == IR_STRUCT_EXTRACT_OP || dop == IR_TUPLE_EXTRACT_OP ||
                            dop == IR_UPCAST_OP || dop == IR_UNCHECKED_REF_CAST_OP ||
                            dop == IR_UNCHECKED_ENUM_DATA_OP || dop == IR_UNCHECKED_OWNERSHIP_OP ||
                            dop == IR_MOVE_VALUE_OP || dop == IR_BEGIN_BORROW_OP)
                            cur = cur->def->operands[0];
                        else break;
                    }
                    if (!ok) break;
                }
            }
            if (!ok || !dest || c->uses != use_count) { ci = ci_next; continue; }

            /* Rewrite copy_value %x -> begin_borrow %x, destroy_value %c -> end_borrow %b. */
            IrInst *br = ir_insert_before(ci, IR_BEGIN_BORROW_OP, &x, 1, NULL, NULL, 0);
            if (!br || br->result_count != 1) { ci = ci_next; continue; }
            IrValue *bv = br->results[0];
            (void)ir_insert_before(dest, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            if (ci_next == dest) ci_next = dest->next;
            ir_remove(dest);
            replace_single_value(f, arena, c, bv);
            ir_remove(ci);
            changed = true;
            ci = ci_next;
        }
    }
    return changed;
}

/* A guaranteed value can be kept alive directly. Lowering through an
 * indirect parameter often leaves a temporary just for this marker. */
static bool arc_fold_lifetime_slot(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *fix = f->blocks.items[b]->first; fix; fix = fix->next) {
            if (fix->op != IR_FIX_LIFETIME_OP || fix->operand_count != 1) continue;
            IrValue *addr = fix->operands[0];
            IrInst *store = addr->def, *end = fix->next;
            if (store && store->op == IR_ALLOC_STACK_OP && addr->uses == 4 &&
                store->next && store->next->op == IR_STORE_OP && store->next->next == fix &&
                store->next->operands[1] == addr && store->next->at.flags == IR_F_INIT &&
                store->next->operands[0]->own == IR_OWNED && !has_scope_use(f, addr) &&
                end && end->op == IR_DESTROY_ADDR_OP && end->operands[0] == addr &&
                end->next && end->next->op == IR_DEALLOC_STACK_OP && end->next->operands[0] == addr) {
                IrValue *value = store->next->operands[0];
                fix->operands[0] = end->operands[0] = value;
                end->op = IR_DESTROY_VALUE_OP;
                value->uses += 2;
                addr->uses -= 2;
                ir_remove(end->next);
                ir_remove(store->next);
                ir_remove(store);
                changed = true;
                continue;
            }
            if (!store || store->op != IR_STORE_BORROW_OP || store != fix->prev ||
                addr->uses != 2 || !end || end->op != IR_END_BORROW_OP ||
                end->operands[0] != addr || has_scope_use(f, addr)) continue;
            IrValue *slot = store->operands[1], *value = store->operands[0];
            IrInst *alloc = slot->def, *pop = end->next;
            if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc != store->prev ||
                slot->uses != 2 || !pop || pop->op != IR_DEALLOC_STACK_OP ||
                pop->operands[0] != slot || has_scope_use(f, slot)) continue;
            fix->operands[0] = value;
            ++value->uses;
            --addr->uses;
            ir_remove(pop);
            ir_remove(end);
            ir_remove(store);
            ir_remove(alloc);
            changed = true;
        }
    }
    return changed;
}

/* The original owner remains alive for this whole read. Do not cross
 * modifying accesses, uniqueness tests, takes, calls or writes, even
 * through a raw pointer that could alias the original address. */
static bool arc_projected_read(const IrInst *i) {
    switch (i->op) {
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) && !(i->at.flags & IR_F_TAKE);
    case IR_FIX_LIFETIME_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_MARK_DEPENDENCE_OP:
        return true;
    case IR_BUILTIN_OP:
        return ir_effects_builtin(i) == IR_EFF_NONE;
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_INDEX_ADDR_OP:
    case IR_REF_TAIL_ADDR_OP:
        return true;
    default:
        return is_no_call_local_op(i) && ir_effects_inst(NULL, i) == IR_EFF_NONE;
    }
}

static bool arc_plain_copy(IrFunc *f, const Ty *ty) {
    if (ty_is_dependent(ty)) return false;
    const TlInfo *t = tl_info(f->module->cx, ty, f->generics);
    return t && t->is.known && t->is.copyable && t->fixed && t->takable &&
           !t->addressable && !t->raw_layout;
}

/* An indirect getter can copy an entire aggregate just to initialize a
 * second temporary from one field. Copy that field at the original read,
 * before its access closes. Both temporaries must be independent locals. */
static bool arc_narrow_address_copy(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *cp = bb->first, *next; cp; cp = next) {
            next = cp->next;
            if (cp->op != IR_COPY_ADDR_OP || cp->at.flags != IR_F_INIT) continue;
            IrValue *from = cp->operands[0], *tmp = cp->operands[1];
            IrInst *alloc = tmp->def, *field = next;
            if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->block != bb ||
                tmp->uses != 4 || has_scope_use(f, tmp)) continue;
            if (field && field->op == IR_END_ACCESS_OP && field->operands[0] == from)
                field = field->next;
            if (!field || (field->op != IR_STRUCT_ELEMENT_ADDR_OP &&
                field->op != IR_TUPLE_ELEMENT_ADDR_OP) || field->operands[0] != tmp ||
                field->results[0]->uses != 1 || has_scope_use(f, field->results[0])) continue;
            IrInst *copy = field->next;
            if (!copy || copy->op != IR_COPY_ADDR_OP || copy->at.flags != IR_F_INIT ||
                copy->operands[0] != field->results[0]) continue;
            IrValue *dest = copy->operands[1];
            IrInst *end = copy->next;
            if (!dest->def || dest->def->op != IR_ALLOC_STACK_OP || dest == tmp || !base_slot_of(from) ||
                dest == base_slot_of(from) || !end || end->op != IR_DESTROY_ADDR_OP ||
                end->operands[0] != tmp || !end->next || end->next->op != IR_DEALLOC_STACK_OP ||
                end->next->operands[0] != tmp || !arc_plain_copy(f, tmp->ty)) continue;
            IrInst *project = ir_insert_before(cp, field->op, &from, 1, &field->at, NULL, 0);
            ir_insert_before(cp, IR_COPY_ADDR_OP, (IrValue *[]){project->results[0], dest},
                             2, &copy->at, NULL, 0);
            next = end->next->next;
            ir_remove(end->next);
            ir_remove(end);
            ir_remove(copy);
            ir_remove(field);
            ir_remove(cp);
            ir_remove(alloc);
            changed = true;
        }
    }
    return changed;
}

/* An indirect argument that never leaves its slot can be held as a value.
 * Preserve every borrow and the point at which ownership is consumed.
 * Requiring all uses allows us to discard the entire stack lifetime. */
static bool arc_promote_borrow_slot(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *alloc = f->blocks.items[b]->first, *next; alloc; alloc = next) {
            next = alloc->next;
            if (alloc->op != IR_ALLOC_STACK_OP || !next || next->op != IR_STORE_OP ||
                !(next->at.flags & IR_F_INIT)) continue;
            IrInst *store = next;
            IrValue *slot = alloc->results[0], *value = store->operands[0];
            if (slot != store->operands[1] || value->own != IR_OWNED || value->is_addr ||
                value->ty != slot->ty || has_scope_use(f, slot)) continue;
            IrInst *end = store->next;
            uint32_t loads = 0, limit = 96;
            for (; end && limit; end = end->next, --limit) {
                if (end->op == IR_DESTROY_ADDR_OP && end->operands[0] == slot) break;
                if (end->op == IR_LOAD_BORROW_OP && end->operands[0] == slot) ++loads;
            }
            if (!limit || !end || !loads || loads + 3 != slot->uses || !end->next ||
                end->next->op != IR_DEALLOC_STACK_OP || end->next->operands[0] != slot) continue;
            for (IrInst *i = store->next; i != end; i = i->next) {
                if (i->op != IR_LOAD_BORROW_OP || i->operands[0] != slot) continue;
                i->op = IR_BEGIN_BORROW_OP;
                i->operands[0] = value;
                ++value->uses;
                --slot->uses;
            }
            end->op = IR_DESTROY_VALUE_OP;
            end->operands[0] = value;
            ++value->uses;
            --slot->uses;
            ir_remove(end->next);
            next = store->next;
            ir_remove(store);
            ir_remove(alloc);
            changed = true;
        }
    }
    return changed;
}

/* Projected stores into a referenced object are disjoint from the
 * stack variable holding that reference. A raw pointer of unknown origin
 * does not establish this, even for a trivial store. */
static bool arc_disjoint_destination(const IrValue *slot, const IrValue *addr) {
    for (uint32_t n = 0; addr && addr->def && n < 16; ++n) {
        const IrInst *d = addr->def;
        switch (d->op) {
        case IR_ALLOC_STACK_OP:
            return addr != slot;
        case IR_REF_ELEMENT_ADDR_OP:
        case IR_REF_TO_RAW_POINTER_OP:
        case IR_REF_TAIL_ADDR_OP:
            return true;
        case IR_BEGIN_ACCESS_OP:
        case IR_ADDRESS_TO_POINTER_OP:
        case IR_POINTER_TO_ADDRESS_OP:
        case IR_INDEX_ADDR_OP:
        case IR_INDEX_RAW_POINTER_OP:
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
            addr = d->operands[0];
            break;
        default:
            return false;
        }
    }
    return false;
}

static bool arc_separate_local(const IrValue *v, const IrValue *addr) {
    for (unsigned depth = 0; depth < 12 && addr->def; ++depth) {
        switch (addr->def->op) {
        case IR_ALLOC_STACK_OP: return addr != v;
        case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
            addr = addr->def->operands[0];
            break;
        default: return false;
        }
    }
    return false;
}

/* A run of fixed-layout initializations may carry a reference from a
 * temporary to a field through several copies. Walk back from each
 * destroy, stopping at any operation that can observe a count, access
 * the source, release a value or leave the block. */
static bool arc_transfer_last_copy(IrFunc *f, IrInst *end) {
    bool addr = end->op == IR_DESTROY_ADDR_OP;
    IrValue *v = end->operands[0];
    if (addr) {
        if (!v->def || v->def->op != IR_ALLOC_STACK_OP) return false;
    } else if (v->own != IR_OWNED || v->uses != 2) return false;
    if (has_scope_use(f, v)) return false;
    IrInst *store = NULL;
    IrInst *hoist[12];
    uint32_t nhoist = 0;
    unsigned left = 24;
    for (IrInst *i = end->prev; i && left--; i = i->prev) {
        if (addr && i->op == IR_COPY_ADDR_OP && i->at.flags == IR_F_INIT &&
            i->operands[0] == v && arc_separate_local(v, i->operands[1]) &&
            arc_plain_copy(f, v->ty)) {
            /* Hoist any pure field-address + trivial loads of `v` before taking `v`. */
            for (uint32_t h = nhoist; h; --h) {
                IrInst *mv = hoist[h - 1];
                if (mv->prev) mv->prev->next = mv->next;
                else end->block->first = mv->next;
                if (mv->next) mv->next->prev = mv->prev;
                else end->block->last = mv->prev;
                mv->prev = i->prev;
                mv->next = i;
                if (i->prev) i->prev->next = mv;
                else end->block->first = mv;
                i->prev = mv;
            }
            i->at.flags |= IR_F_TAKE;
            ir_remove(end);
            return true;
        }
        if (addr && i->op == IR_LOAD_OP && i->at.flags == IR_F_COPY && i->operands[0] == v &&
            i->results[0]->own == IR_OWNED && arc_plain_copy(f, v->ty) && !nhoist) {
            i->at.flags = IR_F_TAKE;
            ir_remove(end);
            return true;
        }
        if (!addr && i->op == IR_COPY_VALUE_OP && i->operands[0] == v && store &&
            i->results[0] == store->operands[0] && i->results[0]->uses == 1 &&
            arc_plain_copy(f, v->ty) && !has_scope_use(f, i->results[0]) && !nhoist) {
            --i->results[0]->uses;
            store->operands[0] = v;
            ++v->uses;
            ir_remove(i);
            ir_remove(end);
            return true;
        }
        if (addr && i->op == IR_COPY_ADDR_OP && i->at.flags == IR_F_INIT) {
            IrValue *source = i->operands[0], *dest = i->operands[1];
            IrInst *field = source->def;
            if (nhoist || !field || field->op != IR_ENUM_DATA_ADDR_OP || source->uses != 1 ||
                has_scope_use(f, source) || field->operands[0] != v || field->block != end->block ||
                !dest->def || dest->def->op != IR_ALLOC_STACK_OP || dest == v ||
                !arc_plain_copy(f, v->ty) || !arc_plain_copy(f, source->ty) ||
                !tl_enum(f->module->cx, v->ty, f->generics)) return false;
            for (IrInst *p = field->next; p != i; p = p->next)
                if (p->op != IR_ALLOC_STACK_OP) return false;
            field->op = IR_TAKE_ENUM_DATA_ADDR_OP;
            i->at.flags |= IR_F_TAKE;
            ir_remove(end);
            return true;
        }
        switch (i->op) {
        case IR_ALLOC_STACK_OP:
            if (i->results[0] == v || !arc_plain_copy(f, i->results[0]->ty)) return false;
            break;
        case IR_DEALLOC_STACK_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP: case IR_INJECT_ENUM_ADDR_OP:
            if (!arc_separate_local(v, i->operands[0]) ||
                !arc_plain_copy(f, i->operands[0]->ty)) return false;
            break;
        case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
            if (arc_separate_local(v, i->operands[0])) {
                if (!arc_plain_copy(f, i->operands[0]->ty)) return false;
            } else if (addr && !arc_separate_local(v, i->operands[0])) {
                const IrValue *r = i->operands[0];
                for (unsigned d = 0; d < 12 && r && r != v && r->def &&
                     (r->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                      r->def->op == IR_TUPLE_ELEMENT_ADDR_OP); ++d)
                    r = r->def->operands[0];
                if (r != v || nhoist >= 12) return false;
                hoist[nhoist++] = i;
            } else {
                return false;
            }
            break;
        case IR_COPY_ADDR_OP:
            if (!((i->at.flags & IR_F_TAKE) && (i->at.flags & IR_F_INIT)) ||
                !arc_separate_local(v, i->operands[0]) ||
                !arc_separate_local(v, i->operands[1]) ||
                !arc_plain_copy(f, i->operands[0]->ty)) return false;
            break;
        case IR_LOAD_OP:
            if (i->at.flags == IR_F_TAKE) {
                if (!arc_separate_local(v, i->operands[0]) ||
                    !arc_plain_copy(f, i->operands[0]->ty)) return false;
            } else if (i->at.flags == IR_F_TRIVIAL) {
                if (arc_separate_local(v, i->operands[0])) {
                    break;
                }
                const IrValue *r = i->operands[0];
                for (unsigned d = 0; d < 12 && r && r != v && r->def &&
                     (r->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                      r->def->op == IR_TUPLE_ELEMENT_ADDR_OP); ++d)
                    r = r->def->operands[0];
                if (!addr || r != v || nhoist >= 12) return false;
                hoist[nhoist++] = i;
            } else {
                return false;
            }
            break;
        case IR_STORE_OP:
            if ((i->at.flags != IR_F_INIT && i->at.flags != IR_F_TRIVIAL) ||
                !arc_separate_local(v, i->operands[1]) ||
                !arc_plain_copy(f, i->operands[0]->ty)) return false;
            if (i->at.flags == IR_F_INIT) store = i;
            break;
        default:
            return false;
        }
    }
    return false;
}

static IrInst *arc_scalar_loan_end(IrFunc *f, IrInst *load);

/* A range accessor borrows the base and returns an independently owned
 * view. Its result can initialize a fresh local or an enum payload there. */
static bool arc_slice_result_store(IrInst *store, IrValue *value, const IrValue *src) {
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_INIT ||
        store->operands[0] != value) return false;
    const IrValue *addr = store->operands[1];
    if (addr->def && addr->def->op == IR_INIT_ENUM_DATA_ADDR_OP) addr = addr->def->operands[0];
    const IrValue *dest = base_slot_of(addr);
    return dest && dest != src;
}

/* An empty check may guard the element read. Require both arms to
 * rejoin at the destroy with only trivial values on the edges. */
static IrInst *arc_slice_diamond(IrFunc *f, IrInst *branch, IrValue *tmp,
                                 IrInst **loads, uint32_t *count) {
    if (branch->operand_count != 1 || branch->at.succ_count != 2 ||
        branch->at.succs[0].block == branch->at.succs[1].block) return NULL;
    IrBlock *join = NULL;
    for (uint32_t s = 0; s < 2; ++s) {
        IrBlock *arm = branch->at.succs[s].block;
        IrInst *term = arm->last;
        if (arm->preds.count != 1 || arm->preds.items[0] != branch->block ||
            term->op != IR_BR_OP || term->at.succ_count != 1) return NULL;
        for (uint32_t j = 0; j < term->operand_count; ++j)
            if (term->operands[j]->own != IR_NONE || term->operands[j]->is_addr) return NULL;
        if (!s) join = term->at.succs[0].block;
        if (join != term->at.succs[0].block || join == branch->block || join->preds.count != 2)
            return NULL;
        for (IrInst *i = arm->first; i != term; i = i->next) {
            if (i->op == IR_FUNCTION_REF_OP || i->op == IR_INTEGER_LITERAL_OP) continue;
            if (i->op != IR_LOAD_BORROW_OP || i->operands[0] != tmp || *count == 8 ||
                i->results[0]->uses != 2 || has_scope_use(f, i->results[0])) return NULL;
            IrInst *call = i->next;
            IrUtf8SliceOp op = ir_opt_utf8_slice_op(call);
            if ((op != IR_UTF8_SLICE_READ && op != IR_UTF8_SLICE_NEXT) ||
                call->operands[2] != i->results[0] || !call->next ||
                call->next->op != IR_END_BORROW_OP || call->next->operands[0] != i->results[0])
                return NULL;
            loads[(*count)++] = i;
            i = call->next;
        }
    }
    IrInst *destroy = join->first;
    return destroy->op == IR_DESTROY_ADDR_OP && destroy->operands[0] == tmp ? destroy : NULL;
}

/* Bounds checks may borrow the same slice several times before an index
 * or range operation. Account for each loan and its complete lifetime.
 * Only a disjoint local may change while the base is borrowed. */
static bool arc_borrow_slice_for_index(IrFunc *f, IrInst *cp) {
    if (cp->at.flags != IR_F_INIT) return false;
    IrValue *from = cp->operands[0], *tmp = cp->operands[1];
    IrInst *alloc = tmp->def;
    if (!alloc || alloc->op != IR_ALLOC_STACK_OP || alloc->block != cp->block ||
        tmp->uses < 4 || tmp->uses > 11 || has_scope_use(f, tmp) ||
        !ty_is(tmp->ty, TY_NOMINAL) || !sv_eq_cstr(ty_decl(tmp->ty)->name, "UTF8View")) return false;
    OneCx *cx = f->module->cx;
    if (!dcl_is_known(cx, dcl_nominal(cx, ty_decl(tmp->ty)), DCL_K_SUBSTRING)) return false;
    const IrValue *src = base_slot_of(from);
    if (src == tmp || (!src && !inout_root_of(f, from))) return false;
    IrInst *loads[8], *destroy = NULL;
    uint32_t count = 0, budget = 48;
    for (IrInst *i = cp->next; i && budget--; i = i->next) {
        if (i->op == IR_COND_BR_OP) {
            destroy = arc_slice_diamond(f, i, tmp, loads, &count);
            break;
        }
        if (i->op == IR_DESTROY_ADDR_OP && i->operands[0] == tmp) {
            destroy = i;
            break;
        }
        if (i->op == IR_COND_FAIL_OP || i->op == IR_FUNCTION_REF_OP ||
            i->op == IR_INTEGER_LITERAL_OP || i->op == IR_STRUCT_OP ||
            i->op == IR_STRUCT_EXTRACT_OP ||
            ((i->op == IR_LOAD_OP || i->op == IR_BUILTIN_OP) && arc_projected_read(i))) continue;
        if (i->op != IR_LOAD_BORROW_OP || i->operands[0]->ty != tmp->ty ||
            i->results[0]->uses != 2 || has_scope_use(f, i->results[0])) return false;
        if (i->operands[0] == tmp) {
            if (count == 8) return false;
            loads[count++] = i;
        }
        IrInst *call = i->next;
        IrUtf8SliceOp op = ir_opt_utf8_slice_op(call);
        if (!op) {
            i = arc_scalar_loan_end(f, i);
            if (!i) return false;
            continue;
        }
        if (call->operands[2] != i->results[0]) return false;
        if (op == IR_UTF8_SLICE_STEP) {
            const IrValue *dest = base_slot_of(call->operands[1]);
            if (!dest || dest == src) return false;
        }
        IrInst *end = call->next;
        if (!end || end->op != IR_END_BORROW_OP || end->operands[0] != i->results[0]) return false;
        i = end;
        if (op == IR_UTF8_SLICE_RANGE) {
            if (!arc_slice_result_store(i->next, call->results[0], src)) return false;
            i = i->next;
        }
    }
    if (!destroy || tmp->uses != count + 3) return false;
    IrInst *pop = destroy->next;
    while (pop && (pop->op == IR_STRUCT_EXTRACT_OP ||
           (pop->op == IR_BUILTIN_OP && arc_projected_read(pop)))) pop = pop->next;
    if (!pop || pop->op != IR_DEALLOC_STACK_OP || pop->operands[0] != tmp) return false;
    for (uint32_t j = 0; j < count; ++j) loads[j]->operands[0] = from;
    from->uses += count;
    tmp->uses -= count;
    ir_remove(pop);
    ir_remove(destroy);
    ir_remove(cp);
    ir_remove(alloc);
    return true;
}

/* Read a leaf at the original address when only that trivial value
 * survives the loan. This avoids staging the entire owner in a slot. */
static bool arc_read_scalar_field(IrFunc *f, IrInst *load, IrInst **next) {
    if (!load->next || (load->next->op != IR_STRUCT_EXTRACT_OP &&
        load->next->op != IR_TUPLE_EXTRACT_OP)) return false;
    IrInst *end = arc_scalar_loan_end(f, load);
    if (!end) return false;
    IrInst *leaf = end->prev;
    for (IrInst *i = load->next; i != end; i = i->next) {
        uint32_t off;
        if (!tl_field_offset(f->module->cx, i->operands[0]->ty, i->at.decl,
                             i->at.index, f->generics, &off)) return false;
    }
    IrValue *addr = load->operands[0];
    for (IrInst *i = load->next; i != end; i = i->next) {
        IrOp op = i->op == IR_STRUCT_EXTRACT_OP ? IR_STRUCT_ELEMENT_ADDR_OP : IR_TUPLE_ELEMENT_ADDR_OP;
        addr = ir_insert_before(load, op, &addr, 1,
                                &(IrAttrs){.decl = i->at.decl, .index = i->at.index}, NULL, 0)->results[0];
    }
    *next = end->next;
    --leaf->operands[0]->uses;
    leaf->operands[0] = addr;
    ++addr->uses;
    leaf->op = IR_LOAD_OP;
    leaf->at = (IrAttrs){.flags = IR_F_TRIVIAL};
    ir_remove(end);
    while (leaf->prev != load) ir_remove(leaf->prev);
    ir_remove(load);
    return true;
}

bool ir_opt_arc_transfer(IrFunc *f) {
    if (keep_dbg(f->module) || f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        /* Fold nested snapshots from the innermost copy out. */
        for (IrInst *i = f->blocks.items[b]->last, *prev; i; i = prev) {
            prev = i->prev;
            if (i->op != IR_COPY_ADDR_OP) continue;
            if (prev && prev == i->operands[1]->def && prev->op == IR_ALLOC_STACK_OP) prev = prev->prev;
            changed |= arc_borrow_slice_for_index(f, i);
        }
        for (unsigned iter = 0; iter < 6; ++iter) {
            bool round = false;
            for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
                next = i->next;
                if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DESTROY_VALUE_OP)
                    round |= arc_transfer_last_copy(f, i);
                else if (i->op == IR_LOAD_BORROW_OP) round |= arc_read_scalar_field(f, i, &next);
            }
            changed |= round;
            if (!round) break;
        }
    }
    return changed;
}

/* Follow small regions with a single consuming exit. The original value
 * must already be borrowed and the verifier therefore requires every path
 * to end those borrows before the destroy. Keep that control flow intact. */
static IrInst *arc_projection_end(IrInst *start, IrValue *owned, const IrValue *slot) {
    IrBlock *work[24] = {start->block};
    IrInst *destroy = NULL;
    const IrOp finish = owned->is_addr ? IR_DESTROY_ADDR_OP : IR_DESTROY_VALUE_OP;
    const uint32_t fixed = owned->is_addr ? 3u : 1u;
    const bool unused = owned->is_addr && owned->uses == fixed;
    uint32_t count = 1, uses = fixed, budget = 256;
    for (uint32_t n = 0; n < count; ++n) {
        const IrValue *scopes[8], *loans[8];
        uint32_t depth = 0, borrowed = 0;
        for (IrInst *i = n ? work[n]->first : start; i; i = i->next) {
            if (!budget--) return NULL;
            if (i->op == finish && i->operands[0] == owned) {
                if (destroy || depth || borrowed) return NULL;
                destroy = i;
                break;
            }
            if (i->op == IR_BR_OP || i->op == IR_COND_BR_OP) {
                if (!slot || depth) return NULL;
                for (uint32_t p = 0; p < i->operand_count; ++p)
                    if (i->operands[p]->own != IR_NONE || i->operands[p]->is_addr) return NULL;
                for (uint32_t s = 0; s < i->at.succ_count; ++s) {
                    IrBlock *succ = i->at.succs[s].block;
                    uint32_t j = 0;
                    while (j < count && work[j] != succ) ++j;
                    if (!j || (j == count && count == 24)) return NULL;
                    if (j == count) work[count++] = succ;
                }
                break;
            }
            if (i->op == IR_FIX_LIFETIME_OP && i->operands[0] == owned) {
                ++uses;
            } else if (i->op == IR_BEGIN_BORROW_OP ||
                (i->op == IR_LOAD_BORROW_OP && (unused || i->operands[0] == owned))) {
                if (i->operands[0] == owned) ++uses;
                if (!slot) {
                    if (borrowed == 8) return NULL;
                    loans[borrowed++] = i->results[0];
                }
            } else if (i->op == IR_END_BORROW_OP) {
                const IrInst *loan = i->operands[0]->def;
                if (!loan || (loan->op != IR_BEGIN_BORROW_OP && loan->op != IR_LOAD_BORROW_OP) ||
                    (!slot && (!borrowed || loans[--borrowed] != i->operands[0]))) return NULL;
            } else if (i->op == IR_BEGIN_ACCESS_OP) {
                if (!slot && !unused && i->at.number == IR_ACCESS_MODIFY) {
                    IrInst *end = arc_buffer_header(i);
                    if (!end || (i->at.flags & IR_F_DYNAMIC)) return NULL;
                    i = end;
                    continue;
                }
                if (depth == 8 || (!unused && i->at.number != IR_ACCESS_READ &&
                    (!slot || i->at.number != IR_ACCESS_MODIFY ||
                     !arc_disjoint_destination(slot, i->operands[0])))) return NULL;
                scopes[depth++] = i->results[0];
            } else if (i->op == IR_END_ACCESS_OP) {
                if (!depth || scopes[--depth] != i->operands[0]) return NULL;
            } else if (i->op == IR_STORE_OP) {
                if (!slot || !(i->at.flags & IR_F_TRIVIAL) ||
                    !arc_disjoint_destination(slot, i->operands[1])) return NULL;
            } else if (i->op == IR_DEALLOC_STACK_OP) {
                if (!slot || i->operands[0] == slot) return NULL;
            } else if (i->op != IR_COND_FAIL_OP && i->op != IR_ALLOC_STACK_OP &&
                       !arc_projected_read(i)) return NULL;
        }
    }
    return uses == owned->uses && (unused || uses > fixed) ? destroy : NULL;
}

/* An addressable aggregate can still lend its storage for a chain of
 * field reads if only an independent, trivial field outlives the loan.
 * No intermediate projection may carry a dependency past end_borrow. */
static IrInst *arc_scalar_loan_end(IrFunc *f, IrInst *load) {
    IrValue *tmp = load->operands[0];
    if (ty_is_dependent(tmp->ty)) return NULL;
    OneCx *cx = f->module->cx;
    const TlInfo *t = tl_info(cx, tmp->ty, f->generics);
    if (!t || !t->is.known || !t->is.copyable || !t->fixed || !t->takable ||
        t->raw_layout || t->is.address_only || !t->addressable) return NULL;
    IrValue *loan = load->results[0], *value = loan;
    IrInst *i = load->next;
    while (i && (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP)) {
        if (i->operands[0] != value || value->uses != (value == loan ? 2u : 1u) ||
            has_scope_use(f, value)) return NULL;
        value = i->results[0];
        i = i->next;
    }
    if (value == loan || value->own != IR_NONE || value->is_addr ||
        !i || i->op != IR_END_BORROW_OP || i->operands[0] != loan) return NULL;
    t = tl_info(cx, value->ty, f->generics);
    if (!t || !t->is.known || !t->is.trivial || t->addressable ||
        tl_may_not_escape(cx, value->ty, f->generics)) return NULL;
    return i;
}

static IrInst *arc_scalar_projection(IrFunc *f, IrInst *load, IrValue *tmp, IrValue *from) {
    IrInst *i = arc_scalar_loan_end(f, load);
    if (!i) return NULL;
    IrValue *value = i->prev->results[0];
    i = i->next;
    if (i && i->op == IR_STORE_OP && i->at.flags == IR_F_TRIVIAL && i->operands[0] == value) {
        const IrValue *dest = base_slot_of(i->operands[1]), *src = base_slot_of(from);
        if (!dest || dest == src || (!src && !inout_root_of(f, from))) return NULL;
        i = i->next;
    }
    return i && i->op == IR_DESTROY_ADDR_OP && i->operands[0] == tmp ? i : NULL;
}

/* A temporary used only for a single borrow can instead borrow the
 * original field, including across the bounds checks of an accessor. */
static bool arc_borrow_address_copy(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *cp = f->blocks.items[b]->first, *next; cp; cp = next) {
            next = cp->next;
            if (cp->op != IR_COPY_ADDR_OP || cp->at.flags != IR_F_INIT) continue;
            IrValue *from = cp->operands[0], *tmp = cp->operands[1];
            IrInst *alloc = tmp->def;
            const IrValue *slot = base_slot_of(from);
            if (slot == tmp || !alloc || alloc->op != IR_ALLOC_STACK_OP ||
                (tmp->uses != 4 && tmp->uses != 3) || has_scope_use(f, tmp)) continue;
            IrValue *root = from;
            while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                 root->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
                root = root->def->operands[0];
            IrInst *close = NULL, *load = next;
            if (root != slot) {
                if (!root->def || root->def->op != IR_BEGIN_ACCESS_OP ||
                    root->def->at.number != IR_ACCESS_READ || (root->def->at.flags & IR_F_DYNAMIC) ||
                    !load || load->op != IR_END_ACCESS_OP || load->operands[0] != root) continue;
                close = load;
                load = close->next;
            }
            while (load && load->op == IR_BEGIN_ACCESS_OP && load->at.number == IR_ACCESS_READ &&
                   load->next && load->next->op == IR_END_ACCESS_OP &&
                   load->next->operands[0] == load->results[0]) load = load->next->next;
            bool unused = tmp->uses == 3;
            if (!load || (!unused && (load->op != IR_LOAD_BORROW_OP || load->operands[0] != tmp))) continue;
            IrInst *end = arc_plain_copy(f, tmp->ty) ? arc_projection_end(load, tmp, slot) :
                          unused ? NULL : arc_scalar_projection(f, load, tmp, from);
            if (!end || !end->next || end->next->op != IR_DEALLOC_STACK_OP ||
                end->next->operands[0] != tmp) continue;
            if (!unused) {
                load->operands[0] = from;
                ++from->uses;
                --tmp->uses;
            }
            if (close && !unused) {
                ir_insert_before(end, IR_END_ACCESS_OP, &root, 1, &close->at, NULL, 0);
                ir_remove(close);
            }
            ir_remove(end->next);
            ir_remove(end);
            next = cp->next;
            ir_remove(cp);
            ir_remove(alloc);
            changed = true;
        }
    }
    return changed;
}

/* Borrow a copied aggregate in place when all uses are nested reads.
 * Keep the original read access open until the last borrow ends. */
static bool arc_borrow_local_projection(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *ld = f->blocks.items[b]->first, *next; ld; ld = next) {
            next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY)) continue;
            IrValue *owned = ld->results[0], *addr = ld->operands[0];
            if (owned->own != IR_OWNED || has_scope_use(f, owned)) continue;
            IrInst *start = ld->next, *access_end = NULL;
            IrValue *access = NULL;
            if (start && start->op == IR_END_ACCESS_OP) {
                access_end = start;
                access = start->operands[0];
                if (!access->def || access->def->op != IR_BEGIN_ACCESS_OP ||
                    access->def->at.number != IR_ACCESS_READ ||
                    (access->def->at.flags & IR_F_DYNAMIC)) continue;
                IrValue *root = addr;
                while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                     root->def->op == IR_TUPLE_ELEMENT_ADDR_OP))
                    root = root->def->operands[0];
                if (root != access) continue;
                start = start->next;
            } else if (!base_slot_of(addr)) continue;
            if (!start) continue;
            if (!arc_plain_copy(f, owned->ty)) continue;
            if (start->op == IR_DESTROY_VALUE_OP && start->operands[0] == owned && owned->uses == 1) {
                next = start->next;
                ir_remove(start);
                ir_remove(ld);
                changed = true;
                continue;
            }
            IrInst *it = arc_projection_end(start, owned, base_slot_of(addr));
            if (!it || !it->next) continue;
            ld->op = IR_LOAD_BORROW_OP;
            ld->at.flags &= ~IR_F_COPY;
            owned->own = IR_GUARANTEED;
            it->op = IR_END_BORROW_OP;
            if (access) {
                ir_insert_before(it->next, IR_END_ACCESS_OP, &access, 1, &access_end->at, NULL, 0);
                ir_remove(access_end);
                next = ld->next;
            }
            changed = true;
        }
    }
    return changed;
}

/* Eliminate redundant `load [copy]` + `begin_borrow` + `end_borrow` + `destroy_value`
 * from a `store_borrow` address when the copy is only borrowed and destroyed
 * inside the same basic block before `end_borrow` closes the `store_borrow`. */
static bool arc_forward_load_copy_of_store_borrow(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *sb_val = ld->operands[0];
            if (!sb_val || !sb_val->def || sb_val->def->op != IR_STORE_BORROW_OP ||
                sb_val->def->operand_count != 2 || !sb_val->def->operands[0]) {
                ld = ld_next;
                continue;
            }
            IrValue *src = sb_val->def->operands[0];
            if (src->is_addr || src->own != IR_GUARANTEED) {
                ld = ld_next;
                continue;
            }
            IrValue *c = ld->results[0];
            if (!c || c->is_addr || c->own != IR_OWNED || c->ty != src->ty || c->uses != 2u) {
                ld = ld_next;
                continue;
            }
            IrInst *bbr = NULL, *ebr = NULL, *dst = NULL;
            bool ok = true;
            for (IrInst *it = ld->next; it; it = it->next) {
                if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0] == sb_val) {
                    ok = false;
                    break;
                }
                if (it->op == IR_BEGIN_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0] == c && it->result_count == 1) {
                    if (bbr) { ok = false; break; }
                    bbr = it;
                    continue;
                }
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == c) {
                    dst = it;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == c) { ok = false; break; }
                }
                if (!ok) break;
            }
            if (!ok || !bbr || !dst) { ld = ld_next; continue; }
            IrValue *bv = bbr->results[0];
            for (IrInst *it = bbr->next; it && it != dst; it = it->next) {
                if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0] == bv) {
                    if (ebr) { ok = false; break; }
                    ebr = it;
                }
            }
            if (!ok || !ebr) { ld = ld_next; continue; }
            uint32_t bv_seen = 0;
            for (IrInst *it = bbr->next; it && it != ebr->next; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == bv) bv_seen++;
                }
            }
            if (bv_seen != bv->uses) { ld = ld_next; continue; }
            replace_single_value(f, arena, bv, src);
            if (ld_next == bbr) ld_next = bbr->next;
            if (ld_next == ebr) ld_next = ebr->next;
            if (ld_next == dst) ld_next = dst->next;
            ir_remove(ebr);
            ir_remove(bbr);
            ir_remove(dst);
            ir_remove(ld);
            changed = true;
            ld = ld_next;
        }
    }
    return changed;
}

/* Convert same-block `load [copy]` from a non-escaping alloc_stack slot into
 * `load_borrow` + `end_borrow` when the slot cannot be overwritten, destroyed,
 * or escaped during the read-only borrow window. */
static bool arc_slot_load_copy_to_borrow(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    bool keep = keep_dbg(m);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *addr = ld->operands[0];
            IrValue *c = ld->results[0];
            const IrValue *root_slot = slot_root_of(addr);
            const IrValue *slot = base_slot_of(addr);
            bool slot_is_inout = false;
            if (!c || c->is_addr || c->own != IR_OWNED) {
                ld = ld_next;
                continue;
            }
            if (!root_slot || !is_nonescaping_slot(f, root_slot)) {
                const IrValue *io = inout_root_of(f, addr);
                if (io) {
                    slot = io;
                    slot_is_inout = true;
                } else if (slot && slot->def && slot->def->op == IR_ALLOC_STACK_OP) {
                    bool addr_ok = true;
                    for (uint32_t ub = 0; ub < f->blocks.count && addr_ok; ub++) {
                        for (const IrInst *ui = f->blocks.items[ub]->first; ui && addr_ok; ui = ui->next) {
                            for (uint32_t k = 0; k < ui->operand_count; k++) {
                                if (base_slot_of(ui->operands[k]) != slot) continue;
                                if (ui->op == IR_PARTIAL_APPLY_OP ||
                                    (ui->op == IR_STORE_OP && k == 0) ||
                                    ui->op == IR_RETURN_OP || ui->op == IR_STORE_REF_OP ||
                                    (ui->op == IR_STORE_BORROW_OP && k == 0)) {
                                    addr_ok = false;
                                    break;
                                }
                                if (ui->op == IR_ADDRESS_TO_POINTER_OP && ui->result_count == 1) {
                                    const IrValue *pv = ui->results[0];
                                    for (uint32_t pb = 0; pb < f->blocks.count && addr_ok; pb++) {
                                        for (const IrInst *pi = f->blocks.items[pb]->first; pi; pi = pi->next) {
                                            for (uint32_t pk = 0; pk < pi->operand_count; pk++) {
                                                if (pi->operands[pk] == pv &&
                                                    pi->op != IR_POINTER_TO_ADDRESS_OP) {
                                                    addr_ok = false;
                                                    break;
                                                }
                                            }
                                            if (!addr_ok) break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (!addr_ok) { ld = ld_next; continue; }
                    slot_is_inout = true;
                } else {
                    ld = ld_next;
                    continue;
                }
            } else {
                slot = root_slot;
            }
            if (keep && has_scope_use(f, c)) { ld = ld_next; continue; }

            /* Scan forward to destroy_value %c in the same block.
             * Track optional nested `begin_borrow %c` .. `end_borrow` pairs and
             * transitive guaranteed `struct_extract`/`tuple_extract` chains. */
            IrInst *dest = NULL;
            uint32_t use_count = 0;
            bool ok = true;
            const IrValue *derived_addrs[8];
            uint32_t nderived = 0;
            const IrValue *derived_guar[16];
            uint32_t nderived_guar = 0;
            IrInst *nested_bb = NULL, *nested_eb = NULL;
            for (IrInst *it = ld->next; it; it = it->next) {
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == c) {
                    dest = it;
                    use_count++;
                    break;
                }
                if (nested_bb && !nested_eb && it->op == IR_END_BORROW_OP &&
                    it->operand_count == 1 && it->operands[0] == nested_bb->results[0]) {
                    nested_eb = it;
                    continue;
                }
                if (!nested_bb && it->op == IR_BEGIN_BORROW_OP && it->operand_count == 1 &&
                    it->operands[0] == c && it->result_count == 1 &&
                    it->results[0] && it->results[0]->own == IR_GUARANTEED &&
                    !(keep && has_scope_use(f, it->results[0]))) {
                    nested_bb = it;
                    use_count++;
                    continue;
                }
                if (it->op == IR_IS_UNIQUE_OP || arc_may_call_non_access(it) ||
                    ir_may_suspend(it) || ir_may_yield(it) ||
                    it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP ||
                    it->op == IR_DEALLOC_BOX_OP || it->op == IR_DEALLOC_REF_OP ||
                    it->op == IR_DEALLOC_STACK_OP) {
                    ok = false;
                    break;
                }
                if (it->op == IR_BEGIN_ACCESS_OP && it->at.number != IR_ACCESS_READ) {
                    ok = false;
                    break;
                }
                if (it->op == IR_STORE_OP && it->operand_count == 2) {
                    const IrValue *dst_root = base_slot_of(it->operands[1]);
                    if (dst_root == slot) { ok = false; break; }
                    if (slot_is_inout &&
                        (!dst_root || !dst_root->def || dst_root->def->op != IR_ALLOC_STACK_OP)) {
                        ok = false;
                        break;
                    }
                }
                if (slot_is_inout &&
                    (it->op == IR_STORE_REF_OP || it->op == IR_COPY_ADDR_OP ||
                     it->op == IR_STORE_BORROW_OP)) {
                    if (it->op != IR_STORE_BORROW_OP ||
                        !slot_root_of(it->operands[1]) ||
                        !slot_root_of(it->operands[1])->def ||
                        slot_root_of(it->operands[1])->def->op != IR_ALLOC_STACK_OP) {
                        ok = false;
                        break;
                    }
                }
                if (it->op == IR_LOAD_OP && !(it->at.flags & (IR_F_TRIVIAL | IR_F_COPY))) {
                    ok = false;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    const IrValue *op = it->operands[k];
                    bool is_cur_borrow = (op == c || (nested_bb && !nested_eb && op == nested_bb->results[0]));
                    bool is_guar_d = false;
                    if (!is_cur_borrow && op) {
                        for (uint32_t gi = 0; gi < nderived_guar; gi++) {
                            if (derived_guar[gi] == op) { is_guar_d = true; break; }
                        }
                    }
                    if (is_cur_borrow || is_guar_d) {
                        bool compat = is_borrow_compatible_use(it, k) ||
                                      (is_guar_d && it->op == IR_BUILTIN_OP &&
                                       sv_eq_cstr(it->at.text, "castBitPatternFromBridgeObject"));
                        if (!compat) { ok = false; break; }
                        if ((it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_TUPLE_EXTRACT_OP) &&
                            it->result_count == 1 && it->results[0]->own == IR_GUARANTEED) {
                            if (nderived_guar >= 16u) { ok = false; break; }
                            derived_guar[nderived_guar++] = it->results[0];
                        } else if ((it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_TUPLE_EXTRACT_OP) &&
                                   (it->result_count != 1 || it->results[0]->own != IR_NONE)) {
                            ok = false;
                            break;
                        }
                        if (it->op == IR_REF_ELEMENT_ADDR_OP && it->result_count == 1) {
                            if (nderived >= 8) { ok = false; break; }
                            derived_addrs[nderived++] = it->results[0];
                        }
                        if (op == c) use_count++;
                    }
                    if (op && (base_slot_of(op) == slot || (slot_is_inout && inout_root_of(f, op) == slot)) &&
                        it->op != IR_END_ACCESS_OP &&
                        it->op != IR_DEBUG_VALUE_OP && it->op != IR_FIX_LIFETIME_OP) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                if (it->op == IR_BEGIN_ACCESS_OP && it->result_count == 1) {
                    const IrValue *u = unwrap_addr(it->operands[0]);
                    for (uint32_t da = 0; da < nderived; da++) {
                        if (u == derived_addrs[da] && nderived < 8) {
                            derived_addrs[nderived++] = it->results[0];
                            break;
                        }
                    }
                }
            }
            if (!ok || !dest || c->uses != use_count) { ld = ld_next; continue; }
            if (nested_bb) {
                if (!nested_eb) { ld = ld_next; continue; }
                uint32_t nb_seen = 0;
                IrValue *nbv = nested_bb->results[0];
                for (IrInst *it2 = nested_bb->next; it2 && it2 != nested_eb->next; it2 = it2->next) {
                    for (uint32_t k = 0; k < it2->operand_count; k++) {
                        if (it2->operands[k] == nbv) nb_seen++;
                    }
                }
                if (nb_seen != nbv->uses) { ld = ld_next; continue; }
            }

            /* Ensure no derived address or guaranteed extract escapes past destroy_value %c. */
            for (uint32_t da = 0; da < nderived && ok; da++) {
                uint32_t before_uses = 0;
                for (const IrInst *it2 = ld->next; it2 && it2 != dest; it2 = it2->next) {
                    for (uint32_t k = 0; k < it2->operand_count; k++) {
                        if (it2->operands[k] == derived_addrs[da]) before_uses++;
                    }
                }
                if (derived_addrs[da]->uses != before_uses) ok = false;
            }
            for (uint32_t gi = 0; gi < nderived_guar && ok; gi++) {
                uint32_t before_uses = 0;
                for (const IrInst *it2 = ld->next; it2 && it2 != dest; it2 = it2->next) {
                    for (uint32_t k = 0; k < it2->operand_count; k++) {
                        if (it2->operands[k] == derived_guar[gi]) before_uses++;
                    }
                }
                if (derived_guar[gi]->uses != before_uses) ok = false;
            }
            if (!ok) { ld = ld_next; continue; }

            IrValue *lb_addr = addr;
            if (!slot_is_inout && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
                !(addr->def->at.flags & IR_F_DYNAMIC) &&
                addr->def->at.number == IR_ACCESS_READ &&
                addr->def->operand_count == 1) {
                lb_addr = (IrValue *)slot;
            }
            IrInst *lb = ir_insert_before(ld, IR_LOAD_BORROW_OP, &lb_addr, 1, NULL, NULL, 0);
            if (!lb || lb->result_count != 1) { ld = ld_next; continue; }
            IrValue *bv = lb->results[0];
            (void)ir_insert_before(dest, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            if (nested_bb) {
                replace_single_value(f, arena, nested_bb->results[0], bv);
                if (ld_next == nested_bb) ld_next = nested_bb->next;
                if (ld_next == nested_eb) ld_next = nested_eb->next;
                ir_remove(nested_eb);
                ir_remove(nested_bb);
            }
            if (ld_next == dest) ld_next = dest->next;
            ir_remove(dest);
            replace_single_value(f, arena, c, bv);
            ir_remove(ld);
            changed = true;
            ld = ld_next;
        }
    }
    return changed;
}

/* ---- 11b. Eliminate redundant copy_value of @guaranteed values ---- */

static bool arc_is_immutable_enum_box_addr(const IrValue *addr) {
    const IrValue *cur = addr;
    for (int depth = 0; depth < 6 && cur && cur->def; depth++) {
        IrOp op = cur->def->op;
        if (op == IR_TUPLE_ELEMENT_ADDR_OP || op == IR_STRUCT_ELEMENT_ADDR_OP ||
            op == IR_BEGIN_ACCESS_OP) {
            if (op == IR_BEGIN_ACCESS_OP && cur->def->at.number != IR_ACCESS_READ)
                return false;
            if (cur->def->operand_count != 1) return false;
            cur = cur->def->operands[0];
            continue;
        }
        if (op == IR_PROJECT_BOX_OP && cur->def->operand_count == 1) {
            const IrValue *box = cur->def->operands[0];
            if (box && box->def && box->def->op == IR_UNCHECKED_ENUM_DATA_OP) return true;
            if (box && !box->def && box->block && box->block->preds.count > 0) {
                bool all_sw = true;
                for (uint32_t p = 0; p < box->block->preds.count; p++) {
                    const IrInst *pt = box->block->preds.items[p]->last;
                    if (!pt || pt->op != IR_SWITCH_ENUM_OP) { all_sw = false; break; }
                }
                if (all_sw) return true;
            }
            return false;
        }
        return false;
    }
    return false;
}

static bool arc_use_ok_for_guaranteed_fwd(IrModule *m, IrFunc *f, const IrInst *u, uint32_t k,
                                          bool allow_call_on_load_borrow) {
    switch (u->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_COPY_VALUE_OP:
        return k == 0;
    case IR_BEGIN_BORROW_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_PROJECT_BOX_OP:
    case IR_CLASS_METHOD_OP:
    case IR_SUPER_METHOD_OP:
    case IR_STORE_BORROW_OP:
        return k == 0;
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
        return k == 0 && u->result_count == 1 && u->results[0]->own != IR_OWNED;
    case IR_APPLY_OP: {
        if (!allow_call_on_load_borrow) return false;
        uint32_t own = ir_own_operands(u);
        if (own != u->operand_count || k < 1 || k >= own) return false;
        const IrSig *sig = ir_call_sig(m->cx, u, f->generics);
        if (!sig) return false;
        uint32_t first_p = ir_sig_first_param(sig);
        uint32_t arg_idx = k - 1u;
        if (arg_idx < first_p) return false;
        uint32_t pi = arg_idx - first_p;
        if (pi >= sig->param_count) return false;
        return sig->params[pi].conv == IR_IN_GUARANTEED;
    }
    default:
        return false;
    }
}

static bool arc_elim_copy_of_guaranteed(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count) return false;
    bool changed = false;
    ir_preds(f);
    IrBlock *entry = f->blocks.items[0];
    bool keep = keep_dbg(m);

    for (int iter = 0; iter < 4; iter++) {
        bool round = false;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *bb = f->blocks.items[bi];
            for (IrInst *ci = bb->first; ci; ) {
                IrInst *ci_next = ci->next;
                if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 || ci->result_count != 1) {
                    ci = ci_next;
                    continue;
                }
                IrValue *g = ci->operands[0];
                IrValue *c = ci->results[0];
                if (!g || !c || g->own != IR_GUARANTEED || c->own != IR_OWNED ||
                    g->ty != c->ty || g->is_addr || c->is_addr) {
                    ci = ci_next;
                    continue;
                }
                if (keep && has_scope_use(f, c)) { ci = ci_next; continue; }

                /* Case A: g is an entry @guaranteed param (lives entire function). */
                bool is_entry_param = false;
                if (!g->def && g->block == entry) {
                    for (uint32_t p = 0; p < entry->params.count; p++) {
                        if (entry->params.items[p] == g) { is_entry_param = true; break; }
                    }
                }
                /* Case B: g is a local begin_borrow or load_borrow in bb. */
                bool is_local_borrow = false;
                bool allow_call = true;
                if (!is_entry_param && g->def && g->def->block == bb &&
                    (g->def->op == IR_BEGIN_BORROW_OP || g->def->op == IR_LOAD_BORROW_OP)) {
                    is_local_borrow = true;
                    if (g->def->op == IR_LOAD_BORROW_OP) {
                        allow_call = (g->def->operand_count == 1 &&
                                      arc_is_immutable_enum_box_addr(g->def->operands[0]));
                    }
                }
                if (!is_entry_param && !is_local_borrow) { ci = ci_next; continue; }

                ONE_VEC(IrInst *) destroys = {0};
                uint32_t found = 0;
                bool ok = true;

                if (is_entry_param) {
                    for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                        for (IrInst *u = f->blocks.items[b2]->first; u && ok; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != c) continue;
                                found++;
                                if ((u->op == IR_DESTROY_VALUE_OP || u->op == IR_END_LIFETIME_OP) &&
                                    u->operand_count == 1 && k == 0) {
                                    *ONE_PUSH(arena, &destroys) = u;
                                } else if (!arc_use_ok_for_guaranteed_fwd(m, f, u, k, true)) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                } else {
                    /* Multi-block safe check: g is live across every use of c iff
                     * (1) no block containing end_borrow g has a use of c after it, and
                     * (2) no block reachable strictly after end_borrow g contains a use of c. */
                    uint32_t mb = f->block_count ? f->block_count : 1;
                    bool *use_bb = ONE_NEW_N(arena, bool, mb);
                    bool *after_end = ONE_NEW_N(arena, bool, mb);
                    IrBlock **stk = ONE_NEW_N(arena, IrBlock *, f->blocks.count + 1);
                    uint32_t sp = 0;

                    for (uint32_t b2 = 0; b2 < f->blocks.count && ok; b2++) {
                        IrBlock *cb = f->blocks.items[b2];
                        bool seen_end_g = false;
                        for (IrInst *u = cb->first; u && ok; u = u->next) {
                            if (u->op == IR_END_BORROW_OP && u->operand_count == 1 &&
                                u->operands[0] == g) {
                                seen_end_g = true;
                                IrInst *term = cb->last;
                                if (term) {
                                    for (uint32_t s = 0; s < term->at.succ_count; s++) {
                                        IrBlock *sb = term->at.succs[s].block;
                                        if (sb && sb->id < mb && !after_end[sb->id]) {
                                            after_end[sb->id] = true;
                                            stk[sp++] = sb;
                                        }
                                    }
                                }
                            }
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != c) continue;
                                if (seen_end_g) { ok = false; break; }
                                if (cb->id < mb) use_bb[cb->id] = true;
                                found++;
                                if ((u->op == IR_DESTROY_VALUE_OP || u->op == IR_END_LIFETIME_OP) &&
                                    u->operand_count == 1 && k == 0) {
                                    *ONE_PUSH(arena, &destroys) = u;
                                } else if (!arc_use_ok_for_guaranteed_fwd(m, f, u, k, allow_call)) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                    while (ok && sp > 0) {
                        IrBlock *cur = stk[--sp];
                        if (cur->id < mb && use_bb[cur->id]) { ok = false; break; }
                        IrInst *term = cur->last;
                        if (!term) continue;
                        for (uint32_t s = 0; s < term->at.succ_count; s++) {
                            IrBlock *sb = term->at.succs[s].block;
                            if (sb && sb->id < mb && !after_end[sb->id]) {
                                after_end[sb->id] = true;
                                stk[sp++] = sb;
                            }
                        }
                    }
                    /* Also reject if any use of c occurs in a block NOT containing end_borrow g
                     * that can reach exit without passing through end_borrow g (handled by
                     * checking g->uses: every path through c's uses has g open). */
                }

                if (!ok || found != c->uses || !destroys.count) { ci = ci_next; continue; }

                /* Ensure ci_next doesn't point at a removed destroy. */
                for (uint32_t d = 0; d < destroys.count; d++) {
                    if (ci_next == destroys.items[d]) ci_next = destroys.items[d]->next;
                }
                for (uint32_t d = 0; d < destroys.count; d++) ir_remove(destroys.items[d]);
                replace_single_value(f, arena, c, g);
                ir_remove(ci);
                round = true;
                changed = true;
                ci = ci_next;
            }
        }
        if (!round) break;
    }
    return changed;
}

/* ---- 11c. Borrow switch_enum on copy_value of @owned value ---- */

static bool arc_borrow_switch_enum_copy(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    bool changed = false;
    ir_preds(f);
    bool keep = keep_dbg(m);

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        IrInst *sw = bb->last;
        if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
            sw->at.succ_count < 2 || sw->at.succ_count > 16)
            continue;
        IrValue *c = sw->operands[0];
        if (!c || c->own != IR_OWNED || c->uses != 1u || !c->def ||
            c->def->op != IR_COPY_VALUE_OP || c->def->block != bb ||
            c->def->operand_count != 1)
            continue;
        IrValue *x = c->def->operands[0];
        if (!x || x->own != IR_OWNED || x->is_addr || x->ty != c->ty) continue;
        if (keep && has_scope_use(f, c)) continue;

        /* Ensure x is not consumed/destroyed between c->def and sw. */
        bool x_ok = true;
        for (IrInst *it = c->def->next; it && it != sw; it = it->next) {
            if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
                it->op == IR_END_LIFETIME_OP || it->op == IR_STORE_OP ||
                it->op == IR_RETURN_OP || it->op == IR_APPLY_OP) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == x) { x_ok = false; break; }
                }
            }
            if (!x_ok) break;
        }
        if (!x_ok) continue;

        /* Verify every successor arm has single pred bb, isn't bb, and if it has
         * an @owned payload param p, p is solely read via trivial project_box/load
         * and destroyed in that arm (or immediately in both arms of a trailing
         * single-pred cond_br) before any call or use of x. */
        IrInst *arm_destroy[16];
        IrInst *arm_destroy2[16][2];
        bool arm_ok = true;
        for (uint32_t s = 0; s < sw->at.succ_count && arm_ok; s++) {
            IrBlock *sb = sw->at.succs[s].block;
            arm_destroy[s] = NULL;
            arm_destroy2[s][0] = arm_destroy2[s][1] = NULL;
            if (!sb || sb == bb || sb->preds.count != 1 || !sb->first) {
                arm_ok = false;
                break;
            }
            if (sb->params.count == 0) continue;
            if (sb->params.count != 1) { arm_ok = false; break; }
            IrValue *p = sb->params.items[0];
            if (p->own == IR_NONE) continue;
            if (p->own != IR_OWNED) { arm_ok = false; break; }

            /* Track p and derived addresses (project_box, struct/tuple_element_addr). */
            IrValue *addr_set[16];
            uint32_t naddr = 0;
            uint32_t p_uses = 0;
            IrInst *p_dest = NULL;
            for (IrInst *it = sb->first; it && arm_ok; it = it->next) {
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == p) {
                    p_dest = it;
                    p_uses++;
                    break;
                }
                /* Reject touching x or calling before p_dest. */
                if (ir_may_call(it) || it->op == IR_COND_FAIL_OP || it->op == IR_IS_UNIQUE_OP) {
                    arm_ok = false;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == x) { arm_ok = false; break; }
                    if (it->operands[k] == p) {
                        if (it->op == IR_PROJECT_BOX_OP && k == 0 && it->result_count == 1 &&
                            naddr < 16u) {
                            addr_set[naddr++] = it->results[0];
                            p_uses++;
                        } else if ((it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) &&
                                   k == 0) {
                            p_uses++;
                        } else {
                            arm_ok = false;
                            break;
                        }
                    } else {
                        for (uint32_t a = 0; a < naddr; a++) {
                            if (it->operands[k] != addr_set[a]) continue;
                            if ((it->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                                 it->op == IR_STRUCT_ELEMENT_ADDR_OP) &&
                                k == 0 && it->result_count == 1 && naddr < 16u) {
                                addr_set[naddr++] = it->results[0];
                            } else if (it->op == IR_LOAD_OP && k == 0 &&
                                       (it->at.flags & IR_F_TRIVIAL)) {
                                /* OK */
                            } else {
                                arm_ok = false;
                                break;
                            }
                        }
                    }
                }
            }
            if (!arm_ok) break;
            if (p_dest && p_uses == p->uses) {
                /* Ensure no derived address escapes past p_dest. */
                for (uint32_t a = 0; a < naddr && arm_ok; a++) {
                    for (IrInst *it = p_dest->next; it; it = it->next) {
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == addr_set[a]) { arm_ok = false; break; }
                        }
                        if (!arm_ok) break;
                    }
                }
                arm_destroy[s] = p_dest;
            } else if (!p_dest && sb->last && sb->last->op == IR_COND_BR_OP &&
                       sb->last->at.succ_count == 2 && p_uses + 2u == p->uses) {
                /* Allow destroy_value %p in both successors of a trailing cond_br,
                 * provided neither successor uses %p or derived addresses before destroying it. */
                IrInst *d2[2] = {NULL, NULL};
                bool sub_ok = true;
                for (uint32_t t = 0; t < 2 && sub_ok; t++) {
                    IrBlock *tb = sb->last->at.succs[t].block;
                    if (!tb || tb == sb || tb == bb || tb->preds.count != 1 ||
                        tb->params.count != 0 || !tb->first) {
                        sub_ok = false;
                        break;
                    }
                    if (t == 1 && tb == sb->last->at.succs[0].block) {
                        sub_ok = false;
                        break;
                    }
                    for (IrInst *it = tb->first; it; it = it->next) {
                        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                            it->operands[0] == p) {
                            d2[t] = it;
                            break;
                        }
                        if (ir_may_call(it) || it->op == IR_COND_FAIL_OP ||
                            it->op == IR_IS_UNIQUE_OP) {
                            sub_ok = false;
                            break;
                        }
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == p || it->operands[k] == x) {
                                sub_ok = false;
                                break;
                            }
                            for (uint32_t a = 0; a < naddr; a++) {
                                if (it->operands[k] == addr_set[a]) {
                                    sub_ok = false;
                                    break;
                                }
                            }
                            if (!sub_ok) break;
                        }
                        if (!sub_ok) break;
                    }
                    if (!d2[t]) sub_ok = false;
                    /* Ensure derived addresses are not used in tb after d2[t]. */
                    for (uint32_t a = 0; a < naddr && sub_ok; a++) {
                        for (IrInst *it = d2[t]->next; it; it = it->next) {
                            for (uint32_t k = 0; k < it->operand_count; k++) {
                                if (it->operands[k] == addr_set[a]) { sub_ok = false; break; }
                            }
                            if (!sub_ok) break;
                        }
                    }
                }
                if (!sub_ok) { arm_ok = false; break; }
                arm_destroy2[s][0] = d2[0];
                arm_destroy2[s][1] = d2[1];
            } else {
                arm_ok = false;
                break;
            }
        }
        if (!arm_ok) continue;

        /* Rewrite: copy_value x -> begin_borrow x, switch_enum %b,
         * each arm param becomes IR_GUARANTEED, destroy_value %p -> end_borrow %b. */
        IrInst *br = ir_insert_before(sw, IR_BEGIN_BORROW_OP, &x, 1, NULL, NULL, 0);
        if (!br || br->result_count != 1) continue;
        IrValue *bv = br->results[0];
        IrInst *old_copy = c->def;
        for (uint32_t s = 0; s < sw->at.succ_count; s++) {
            IrBlock *sb = sw->at.succs[s].block;
            if (arm_destroy[s]) {
                sb->params.items[0]->own = IR_GUARANTEED;
                (void)ir_insert_before(arm_destroy[s], IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
                ir_remove(arm_destroy[s]);
            } else if (arm_destroy2[s][0] && arm_destroy2[s][1]) {
                sb->params.items[0]->own = IR_GUARANTEED;
                (void)ir_insert_before(sb->last, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
                ir_remove(arm_destroy2[s][0]);
                ir_remove(arm_destroy2[s][1]);
            } else {
                (void)ir_insert_before(sb->first, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            }
        }
        replace_single_value(f, arena, c, bv);
        ir_remove(old_copy);
        changed = true;
    }
    return changed;
}

/* ---- 11d. Forward copy_value into store [init] of a fresh alloc_box ---- */

/* Eliminates `%c = copy_value %x; store %c to [init] %slot_addr; ...; destroy_value %x`
 * when `%slot_addr` belongs to a fresh local alloc_box in the same block and neither
 * `%x` nor the box escapes or is destroyed/read between `store` and `destroy_value %x`. */
static bool arc_take_store_into_new_box(IrFunc *f) {
    if (!f || !f->blocks.count) return false;
    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *st = bb->first; st; ) {
            IrInst *nx = st->next;
            if (st->op != IR_STORE_OP || !(st->at.flags & IR_F_INIT) ||
                st->operand_count != 2) {
                st = nx;
                continue;
            }
            IrValue *cv = st->operands[0];
            if (!cv || cv->own != IR_OWNED || cv->uses != 1u || !cv->def ||
                cv->def->op != IR_COPY_VALUE_OP || cv->def->block != bb ||
                cv->def->operand_count != 1) {
                st = nx;
                continue;
            }
            IrValue *x = cv->def->operands[0];
            if (!x || x->own != IR_OWNED || x->is_addr || x->ty != cv->ty) {
                st = nx;
                continue;
            }
            /* Trace store destination back to a local alloc_box in bb. */
            const IrValue *box = st->operands[1];
            bool saw_proj = false;
            for (int d = 0; d < 4 && box && box->def; d++) {
                if (box->def->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                    box->def->op == IR_STRUCT_ELEMENT_ADDR_OP) {
                    if (box->def->operand_count != 1) { box = NULL; break; }
                    box = box->def->operands[0];
                } else if (box->def->op == IR_PROJECT_BOX_OP) {
                    if (box->def->operand_count != 1) { box = NULL; break; }
                    box = box->def->operands[0];
                    saw_proj = true;
                    break;
                } else {
                    box = NULL;
                    break;
                }
            }
            if (!saw_proj || !box || !box->def || box->def->op != IR_ALLOC_BOX_OP ||
                box->def->block != bb) {
                st = nx;
                continue;
            }
            /* Ensure box is only ever initialized/wrapped into an enum before dest,
             * and x is never used between st and destroy_value %x. */
            IrValue *enum_v = NULL;
            IrInst *dest = NULL;
            bool ok = true;
            for (IrInst *it = st->next; it; it = it->next) {
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == x) {
                    dest = it;
                    break;
                }
                if (it->op == IR_COND_FAIL_OP || ir_may_suspend(it) || ir_may_yield(it)) {
                    ok = false;
                    break;
                }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == x) { ok = false; break; }
                    if (it->operands[k] == box) {
                        if (it->op == IR_ENUM_OP && k == 0 && it->result_count == 1 && !enum_v) {
                            enum_v = it->results[0];
                        } else {
                            ok = false;
                            break;
                        }
                    } else if (enum_v && it->operands[k] == enum_v) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
            }
            if (!ok || !dest) {
                st = nx;
                continue;
            }
            /* Rewrite: store %x to [init] %addr; remove copy_value and destroy_value. */
            IrInst *old_copy = cv->def;
            cv->uses--;
            x->uses++;
            st->operands[0] = x;
            ir_remove(old_copy);
            if (nx == dest) nx = dest->next;
            ir_remove(dest);
            changed = true;
            st = nx;
        }
    }
    return changed;
}

/* ---- 11e. Strip dynamic exclusivity on single-owner leaf-closure boxes ---- */

static bool arc_box_scope_is_leaf(const IrInst *ba, const IrValue *box) {
    const IrValue *tok = ba->results[0];
    bool closed = false;
    for (const IrInst *it = ba->next; it; it = it->next) {
        if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 && it->operands[0] == tok) {
            closed = true;
            break;
        }
        if (it->op == IR_BEGIN_ACCESS_OP || it->op == IR_COND_FAIL_OP ||
            it->op == IR_IS_UNIQUE_OP || ir_may_call(it) || ir_may_suspend(it) ||
            ir_may_yield(it))
            return false;
        if (it->op == IR_LOAD_OP || it->op == IR_STORE_OP || it->op == IR_STRUCT_OP ||
            it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_TUPLE_OP ||
            it->op == IR_TUPLE_EXTRACT_OP || it->op == IR_INTEGER_LITERAL_OP ||
            it->op == IR_FLOAT_LITERAL_OP || it->op == IR_DEBUG_VALUE_OP ||
            it->op == IR_FIX_LIFETIME_OP) {
            if (it->op == IR_LOAD_OP && !(it->at.flags & IR_F_TRIVIAL)) return false;
            if (it->op == IR_STORE_OP && !(it->at.flags & (IR_F_TRIVIAL | IR_F_INIT))) return false;
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == box) return false;
            }
            continue;
        }
        if (it->op == IR_BUILTIN_OP && inst_is_pure_no_trap(it)) continue;
        return false;
    }
    if (!closed) return false;
    /* Ensure access result is not used outside [ba .. end_access]. */
    for (const IrInst *it = ba->next; it; it = it->next) {
        if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 && it->operands[0] == tok) {
            for (const IrInst *af = it->next; af; af = af->next) {
                for (uint32_t k = 0; k < af->operand_count; k++) {
                    if (af->operands[k] == tok) return false;
                }
            }
            break;
        }
    }
    return true;
}

static bool arc_box_init_only_and_single_pa(const IrFunc *cf, const IrValue *ab,
                                            const IrInst *target_pa, uint32_t target_k) {
    /* Trace ab and any direct copy/move values of ab. */
    const IrValue *set[8];
    uint32_t nset = 0;
    set[nset++] = ab;
    bool seen_pa = false;
    for (uint32_t si = 0; si < nset; si++) {
        const IrValue *cur = set[si];
        for (uint32_t bi = 0; bi < cf->blocks.count; bi++) {
            for (const IrInst *it = cf->blocks.items[bi]->first; it; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != cur) continue;
                    if (it == target_pa && k == target_k) {
                        if (seen_pa) return false;
                        seen_pa = true;
                        continue;
                    }
                    if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_DEALLOC_BOX_OP ||
                        it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {
                        continue;
                    }
                    if ((it->op == IR_COPY_VALUE_OP || it->op == IR_MOVE_VALUE_OP) &&
                        k == 0 && it->result_count == 1 && nset < 8u) {
                        bool dup = false;
                        for (uint32_t j = 0; j < nset; j++) if (set[j] == it->results[0]) dup = true;
                        if (!dup) set[nset++] = it->results[0];
                        continue;
                    }
                    if (it->op == IR_PROJECT_BOX_OP && k == 0 && it->result_count == 1) {
                        /* Only allow store [init] or store [trivial] (no reads or begin_access). */
                        const IrValue *pj = it->results[0];
                        for (uint32_t b2 = 0; b2 < cf->blocks.count; b2++) {
                            for (const IrInst *pu = cf->blocks.items[b2]->first; pu; pu = pu->next) {
                                for (uint32_t pk = 0; pk < pu->operand_count; pk++) {
                                    if (pu->operands[pk] != pj) continue;
                                    if (pu->op == IR_STORE_OP && pk == 1 &&
                                        (pu->at.flags & (IR_F_INIT | IR_F_TRIVIAL)))
                                        continue;
                                    return false;
                                }
                            }
                        }
                        continue;
                    }
                    return false;
                }
            }
        }
    }
    return seen_pa;
}

static bool arc_all_module_pa_boxes_single_owner(const IrModule *m, const IrFunc *orig,
                                                 const IrFunc *self_thunk, uint32_t arg_idx) {
    uint32_t pa_count = 0;
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        const IrFunc *cf = m->funcs.items[fi];
        if (!cf || cf->is_declaration || cf == self_thunk) continue;
        for (uint32_t bi = 0; bi < cf->blocks.count; bi++) {
            for (const IrInst *it = cf->blocks.items[bi]->first; it; it = it->next) {
                if (it->op != IR_FUNCTION_REF_OP || it->at.func != orig ||
                    it->result_count != 1)
                    continue;
                const IrValue *fr = it->results[0];
                /* Ignore dead function_ref left behind inside an inlined partial-apply thunk. */
                if (cf->is_thunk && fr->uses == 0) continue;
                for (uint32_t b2 = 0; b2 < cf->blocks.count; b2++) {
                    for (const IrInst *u = cf->blocks.items[b2]->first; u; u = u->next) {
                        for (uint32_t uk = 0; uk < u->operand_count; uk++) {
                            if (u->operands[uk] != fr) continue;
                            if (u->op != IR_PARTIAL_APPLY_OP || uk != 0) return false;
                            uint32_t box_op_k = 1u + arg_idx;
                            if (box_op_k >= u->operand_count) return false;
                            const IrValue *bv = u->operands[box_op_k];
                            for (int d = 0; d < 4 && bv && bv->def &&
                                 (bv->def->op == IR_COPY_VALUE_OP ||
                                  bv->def->op == IR_MOVE_VALUE_OP) &&
                                 bv->def->operand_count == 1; d++)
                                bv = bv->def->operands[0];
                            if (!bv || !bv->def || bv->def->op != IR_ALLOC_BOX_OP) return false;
                            if (!arc_box_init_only_and_single_pa(cf, bv, u, box_op_k)) return false;
                            pa_count++;
                        }
                    }
                }
            }
        }
    }
    return pa_count > 0;
}

static bool arc_strip_single_owner_box_access(IrModule *m, IrFunc *f) {
    if (!m || !f || f->linkage != IR_PRIVATE || !f->blocks.count) return false;
    bool has_dyn_box = false;
    for (uint32_t bi = 0; bi < f->blocks.count && !has_dyn_box; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC) &&
                it->operand_count == 1 && it->result_count == 1 &&
                it->operands[0]->def && it->operands[0]->def->op == IR_PROJECT_BOX_OP) {
                has_dyn_box = true;
                break;
            }
        }
    }
    if (!has_dyn_box) return false;

    IrBlock *entry = f->blocks.items[0];
    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (IrInst *ba = f->blocks.items[bi]->first; ba; ba = ba->next) {
            if (ba->op != IR_BEGIN_ACCESS_OP || !(ba->at.flags & IR_F_DYNAMIC) ||
                ba->operand_count != 1 || ba->result_count != 1)
                continue;
            const IrValue *pj = ba->operands[0];
            if (!pj->def || pj->def->op != IR_PROJECT_BOX_OP || pj->def->operand_count != 1)
                continue;
            const IrValue *box = pj->def->operands[0];
            if (!arc_box_scope_is_leaf(ba, box)) continue;

            const IrFunc *orig = NULL;
            const IrFunc *self_thunk = NULL;
            uint32_t arg_idx = 0;

            if (!box->def && box->block == entry) {
                /* Direct closure body: box is param arg_idx. */
                orig = f;
                arg_idx = box->index;
            } else if (f->is_thunk && box->def && box->def->op == IR_LOAD_BORROW_OP &&
                       box->def->operand_count == 1) {
                /* Partial-apply thunk: trace box from context offset (16 + 8 * arg_idx). */
                const IrValue *addr = box->def->operands[0];
                if (!addr->def || addr->def->op != IR_POINTER_TO_ADDRESS_OP ||
                    addr->def->operand_count != 1)
                    continue;
                const IrValue *irp = addr->def->operands[0];
                if (!irp->def || irp->def->op != IR_INDEX_RAW_POINTER_OP ||
                    irp->def->operand_count != 2)
                    continue;
                const IrValue *off_v = irp->def->operands[1];
                if (!off_v->def || off_v->def->op != IR_INTEGER_LITERAL_OP) continue;
                int64_t off = 0;
                bool ok_off = off_v->def->at.text.len > 0;
                for (size_t c = 0; c < off_v->def->at.text.len && ok_off; c++) {
                    char ch = off_v->def->at.text.ptr[c];
                    if (ch < '0' || ch > '9' || off > (INT64_MAX - 9) / 10) { ok_off = false; break; }
                    off = off * 10 + (ch - '0');
                }
                if (!ok_off || off < 16 || ((off - 16) & 7) != 0) continue;
                arg_idx = (uint32_t)((off - 16) / 8);
                /* Find the single private function_ref inside this thunk. */
                const IrFunc *found = NULL;
                bool unique_ref = true;
                for (uint32_t b2 = 0; b2 < f->blocks.count && unique_ref; b2++) {
                    for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                        if (u->op == IR_FUNCTION_REF_OP && u->at.func) {
                            if (found && found != u->at.func) { unique_ref = false; break; }
                            found = u->at.func;
                        }
                    }
                }
                if (!unique_ref || !found || found->is_declaration ||
                    found->linkage != IR_PRIVATE)
                    continue;
                orig = found;
                self_thunk = f;
            } else {
                continue;
            }

            if (!arc_all_module_pa_boxes_single_owner(m, orig, self_thunk, arg_idx))
                continue;
            ba->at.flags &= ~IR_F_DYNAMIC;
            changed = true;
        }
    }
    return changed;
}

/* ---- 12. CoroElide (redundant consecutive hop_to_executor elimination) ---- */

static bool arc_coro_elide(IrFunc *f, Arena *arena) {
    (void)arena;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        const IrValue *cur_exec = NULL;
        for (IrInst *i = bb->first; i; ) {
            IrInst *ni = i->next;
            if (i->op == IR_HOP_TO_EXECUTOR_OP && i->operand_count == 1) {
                if (cur_exec && i->operands[0] == cur_exec) {
                    ir_remove(i);
                    changed = true;
                    i = ni;
                    continue;
                }
                cur_exec = i->operands[0];
            } else if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) {
                cur_exec = NULL;
            }
            i = ni;
        }
    }
    return changed;
}

/* ---- 13. Thread checked_cast_br -> Optional enum -> switch_enum ---- */

static bool is_single_enum_br(const IrBlock *bb, const IrBlock **join_out,
                              const Dcl **case_out, IrValue **payload_out,
                              IrInst **destroy_before_out, const IrValue *allowed_destroy) {
    if (!bb || !bb->first || !bb->last || bb->preds.count != 1) return false;
    IrInst *term = bb->last;
    if (term->op != IR_BR_OP || term->at.succ_count != 1 || term->at.succs[0].count != 1)
        return false;
    const IrValue *arg = term->operands[term->at.succs[0].first];
    if (!arg || !arg->def || arg->def->op != IR_ENUM_OP || arg->def->block != bb)
        return false;
    IrInst *ev = arg->def;
    if (ev->operand_count > 1) return false;
    IrInst *dest = NULL;
    for (IrInst *it = bb->first; it && it != term; it = it->next) {
        if (it == ev) continue;
        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
            it->operands[0] == allowed_destroy && !dest) {
            dest = it;
            continue;
        }
        return false;
    }
    if (ev->operand_count == 1 && !ev->operands[0]) return false;
    *join_out = term->at.succs[0].block;
    *case_out = ev->at.decl;
    *payload_out = ev->operand_count == 1 ? ev->operands[0] : NULL;
    *destroy_before_out = dest;
    return true;
}

static bool arc_thread_optional_cast(IrModule *m, IrFunc *f, Arena *arena) {
    (void)arena;
    bool changed = false;
    ir_preds(f);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        IrInst *cc = bb->last;
        if (!cc || cc->op != IR_CHECKED_CAST_BR_OP || cc->at.succ_count != 2) continue;
        IrBlock *yes = cc->at.succs[0].block;
        IrBlock *no = cc->at.succs[1].block;
        if (!yes || !no || yes == no || yes->params.count != 1 || no->params.count != 1) continue;
        if (cc->at.succs[0].count != 0 || cc->at.succs[1].count != 0) continue;

        const IrBlock *jy = NULL, *jn = NULL;
        const Dcl *cy = NULL, *cn = NULL;
        IrValue *py = NULL, *pn = NULL;
        IrInst *dy = NULL, *dn = NULL;
        if (!is_single_enum_br(yes, &jy, &cy, &py, &dy, yes->params.items[0])) continue;
        if (!is_single_enum_br(no, &jn, &cn, &pn, &dn, no->params.items[0])) continue;
        if (jy != jn || !jy || jy->preds.count != 2 || jy->params.count != 1) continue;
        if (!cy || !cn || cy == cn || !py || pn != NULL || dy != NULL) continue;
        if (py != yes->params.items[0]) continue;

        IrBlock *join = (IrBlock *)jy;
        IrInst *sw = join->first;
        if (!sw || sw != join->last || sw->op != IR_SWITCH_ENUM_OP ||
            sw->operand_count != 1 || sw->operands[0] != join->params.items[0] ||
            sw->at.succ_count != 2 || sw->at.case_count != 2)
            continue;
        int some_idx = -1, none_idx = -1;
        for (int s = 0; s < 2; s++) {
            const IrCase *cs = &sw->at.cases[s];
            const IrBlock *sb = sw->at.succs[s].block;
            if (!sb) continue;
            if (cs->decl == cy && !cs->is_default && sb->preds.count == 1 &&
                sw->at.succs[s].count == 0 && sb->params.count == 1 &&
                sb->params.items[0]->ty == py->ty && sb->params.items[0]->own == py->own)
                some_idx = s;
            else if (cs->decl == cn && !cs->is_default &&
                     sw->at.succs[s].count == sb->params.count)
                none_idx = s;
        }
        if (some_idx < 0 || none_idx < 0) continue;

        IrBlock *some_bb = sw->at.succs[some_idx].block;
        IrBlock *none_bb = sw->at.succs[none_idx].block;
        IrSucc n_orig_succ = sw->at.succs[none_idx];
        uint32_t n_argc = n_orig_succ.count;
        IrValue **n_args = n_argc ? ONE_NEW_N(arena, IrValue *, n_argc) : NULL;
        for (uint32_t k = 0; k < n_argc; k++)
            n_args[k] = sw->operands[n_orig_succ.first + k];

        IrInst *y_term = yes->last;
        IrInst *y_ev = y_term->operands[y_term->at.succs[0].first]->def;
        SrcLoc y_loc = y_term->loc;
        ir_remove(y_term);
        if (y_ev && y_ev->result_count == 1 && y_ev->results[0]->uses == 0) ir_remove(y_ev);
        IrB yb = {.m = m, .f = f, .block = yes, .loc = y_loc};
        IrSucc y_succ = {.block = some_bb, .first = 0, .count = 1};
        (void)irb_inst(&yb, IR_BR_OP, &py, 1,
                       &(IrAttrs){.succs = &y_succ, .succ_count = 1}, NULL, 0);

        IrInst *n_term = no->last;
        IrInst *n_ev = n_term->operands[n_term->at.succs[0].first]->def;
        SrcLoc n_loc = n_term->loc;
        ir_remove(n_term);
        if (n_ev && n_ev->result_count == 1 && n_ev->results[0]->uses == 0) ir_remove(n_ev);
        IrB nb = {.m = m, .f = f, .block = no, .loc = n_loc};
        IrSucc n_succ = {.block = none_bb, .first = 0, .count = n_argc};
        (void)irb_inst(&nb, IR_BR_OP, n_args, n_argc,
                       &(IrAttrs){.succs = &n_succ, .succ_count = 1}, NULL, 0);

        ir_remove(sw);
        ir_preds(f);
        /* Remove orphaned join block. */
        uint32_t w = 0;
        for (uint32_t k = 0; k < f->blocks.count; k++) {
            if (f->blocks.items[k] != join) f->blocks.items[w++] = f->blocks.items[k];
        }
        f->blocks.count = w;
        changed = true;
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool is_subclass_or_same(OneCx *cx, const GenSig *gen, const Ty *sub, const Ty *base) {
    for (int d = 0; d < 32 && sub && ty_known(sub); d++) {
        if (sub == base) return true;
        sub = ty_superclass(cx, sub, gen);
    }
    return false;
}

static IrBlock *find_destroying_join(IrBlock *start, const IrValue *val, const IrValue *forbidden,
                                     IrInst **destroy_out) {
    if (!start || start->preds.count != 1) return NULL;
    IrInst *dest = NULL;
    for (IrInst *it = start->first; it; it = it->next) {
        if (forbidden) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == forbidden) return NULL;
            }
        }
        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && it->operands[0] == val) {
            if (dest) return NULL;
            dest = it;
            continue;
        }
        if (it == start->last) {
            if (it->op != IR_BR_OP || it->at.succ_count != 1) return NULL;
            if (!dest) return NULL;
            /* Ensure val is not used in terminator operands. */
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == val) return NULL;
            }
            *destroy_out = dest;
            return it->at.succs[0].block;
        }
    }
    return NULL;
}

static IrBlock *follow_trivial_br(IrBlock *bb, const IrValue *val, const IrValue *forbidden,
                                  IrInst **destroy_out) {
    if (!bb || bb->preds.count != 1 || !bb->last) return NULL;
    if (bb->last->op == IR_BR_OP && bb->last->at.succ_count == 1 &&
        bb->first == bb->last && bb->params.count == 1 && bb->params.items[0] == val) {
        IrBlock *next = bb->last->at.succs[0].block;
        if (bb->last->at.succs[0].count == 1 && bb->last->operands[bb->last->at.succs[0].first] == val &&
            next && next->preds.count == 1 && next->params.count == 1) {
            return find_destroying_join(next, next->params.items[0], forbidden, destroy_out);
        }
    }
    return find_destroying_join(bb, val, forbidden, destroy_out);
}

static bool arc_append_br_arg(IrModule *m, IrFunc *f, IrBlock *blk, IrBlock *target,
                              IrValue *arg, Arena *arena) {
    IrInst *term = blk->last;
    if (!term || term->op != IR_BR_OP || term->at.succ_count != 1 ||
        term->at.succs[0].block != target ||
        term->at.succs[0].first != 0 || term->at.succs[0].count != term->operand_count)
        return false;
    uint32_t nops = term->operand_count + 1;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, nops);
    for (uint32_t k = 0; k < term->operand_count; k++) ops[k] = term->operands[k];
    ops[nops - 1] = arg;
    SrcLoc loc = term->loc;
    ir_remove(term);
    IrB b = {.m = m, .f = f, .block = blk, .loc = loc};
    IrSucc s = {.block = target, .first = 0, .count = nops};
    (void)irb_inst(&b, IR_BR_OP, ops, nops, &(IrAttrs){.succs = &s, .succ_count = 1}, NULL, 0);
    return true;
}

static bool arc_append_cond_br_arg(IrModule *m, IrFunc *f, IrBlock *blk, uint32_t target_side,
                                   IrBlock *target, IrValue *arg, Arena *arena) {
    IrInst *term = blk->last;
    if (!term || term->op != IR_COND_BR_OP || term->at.succ_count != 2 || target_side > 1u ||
        term->at.succs[target_side].block != target)
        return false;
    IrSucc s0 = term->at.succs[0], s1 = term->at.succs[1];
    uint32_t n0 = s0.count + (target_side == 0 ? 1u : 0u);
    uint32_t n1 = s1.count + (target_side == 1 ? 1u : 0u);
    IrValue **ops = ONE_NEW_N(arena, IrValue *, 1u + n0 + n1);
    ops[0] = term->operands[0];
    for (uint32_t k = 0; k < s0.count; k++) ops[1u + k] = term->operands[s0.first + k];
    if (target_side == 0) ops[1u + s0.count] = arg;
    for (uint32_t k = 0; k < s1.count; k++) ops[1u + n0 + k] = term->operands[s1.first + k];
    if (target_side == 1) ops[1u + n0 + s1.count] = arg;
    IrBlock *d0 = s0.block, *d1 = s1.block;
    SrcLoc loc = term->loc;
    ir_remove(term);
    IrB b = {.m = m, .f = f, .block = blk, .loc = loc};
    IrSucc scs[2] = {
        {.block = d0, .first = 1u, .count = n0},
        {.block = d1, .first = 1u + n0, .count = n1},
    };
    (void)irb_inst(&b, IR_COND_BR_OP, ops, 1u + n0 + n1,
                   &(IrAttrs){.succs = scs, .succ_count = 2}, NULL, 0);
    return true;
}

static bool block_uses_val(const IrBlock *bb, const IrValue *val) {
    if (!bb || !val) return false;
    for (const IrInst *it = bb->first; it; it = it->next) {
        for (uint32_t k = 0; k < it->operand_count; k++) {
            if (it->operands[k] == val) return true;
        }
    }
    return false;
}

static bool is_valid_cast_val(OneCx *cx, const GenSig *gen, const IrInst *cc, const IrValue *x) {
    return x && !x->is_addr && x->own == IR_OWNED &&
           cc->at.ty && cc->at.ty2 &&
           ty_is(cc->at.ty, TY_NOMINAL) && ty_decl(cc->at.ty) && ty_decl(cc->at.ty)->kind == DCL_CLASS &&
           ty_is(cc->at.ty2, TY_NOMINAL) && ty_decl(cc->at.ty2) && ty_decl(cc->at.ty2)->kind == DCL_CLASS &&
           x->ty == cc->at.ty && is_subclass_or_same(cx, gen, cc->at.ty2, cc->at.ty);
}

static bool gap_clean_of_val(const IrInst *from, const IrInst *to, const IrValue *x) {
    for (const IrInst *it = from->next; it && it != to; it = it->next) {
        for (uint32_t k = 0; k < it->operand_count; k++) {
            if (it->operands[k] == x &&
                (it->op == IR_DESTROY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
                 it->op == IR_END_LIFETIME_OP)) {
                return false;
            }
        }
    }
    return true;
}

/* Match a cast-branch arm that ends either in a single destroying br->join or
 * a cond_br diamond whose two single-pred arms both destroy val and br->join. */
static bool match_cast_arm_destroys(IrBlock *arm, IrValue *val, const IrValue *forbidden,
                                    IrBlock **join_out, IrInst *dest_out[2], uint32_t *ndest_out) {
    if (!arm || arm->preds.count != 1 || !arm->last) return false;
    /* Follow one trivial single-arg forwarding block if present. */
    if (arm->last->op == IR_BR_OP && arm->last->at.succ_count == 1 &&
        arm->first == arm->last && arm->params.count == 1 && arm->params.items[0] == val &&
        arm->last->at.succs[0].count == 1 &&
        arm->last->operands[arm->last->at.succs[0].first] == val) {
        IrBlock *next = arm->last->at.succs[0].block;
        if (!next || next->preds.count != 1 || next->params.count != 1) return false;
        arm = next;
        val = next->params.items[0];
    }
    IrInst *d0 = NULL;
    IrBlock *j0 = find_destroying_join(arm, val, forbidden, &d0);
    if (j0 && d0) {
        *join_out = j0;
        dest_out[0] = d0;
        *ndest_out = 1;
        return true;
    }
    /* Guarded arm: cond_br into two single-pred blocks both destroying val -> join. */
    if (!arm->last || arm->last->op != IR_COND_BR_OP || arm->last->at.succ_count != 2)
        return false;
    for (const IrInst *it = arm->first; it; it = it->next) {
        if (forbidden) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == forbidden) return false;
            }
        }
        if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_MOVE_VALUE_OP ||
            it->op == IR_END_LIFETIME_OP) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == val) return false;
            }
        }
        if (it == arm->last) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == val) return false;
            }
        }
    }
    IrInst *da = NULL, *db = NULL;
    IrBlock *ja = find_destroying_join(arm->last->at.succs[0].block, val, forbidden, &da);
    IrBlock *jb = find_destroying_join(arm->last->at.succs[1].block, val, forbidden, &db);
    if (!ja || !jb || ja != jb || !da || !db) return false;
    *join_out = ja;
    dest_out[0] = da;
    dest_out[1] = db;
    *ndest_out = 2;
    return true;
}

/* Reuse the failed-cast @owned parameter when the no-branch destroys it and
 * immediately copies the original value into a chained checked_cast_br. */
static bool arc_checked_cast_chain_reuse(IrModule *m, IrFunc *f) {
    bool changed = false;
    ir_preds(f);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        IrInst *cc = bb->last;
        if (!cc || cc->op != IR_CHECKED_CAST_BR_OP || cc->at.succ_count != 2 ||
            cc->operand_count != 1)
            continue;
        IrValue *c = cc->operands[0];
        if (!c || !c->def || c->def->op != IR_COPY_VALUE_OP ||
            c->def->operand_count != 1 || c->uses != 1 || has_scope_use(f, c))
            continue;
        IrInst *copy1 = c->def;
        if (copy1->block != bb) continue;
        IrValue *x = copy1->operands[0];
        if (!x || x->ty != c->ty || !is_valid_cast_val(m->cx, f->generics, cc, x)) continue;
        if (!gap_clean_of_val(copy1, cc, x)) continue;

        IrBlock *no = cc->at.succs[1].block;
        if (!no || no->preds.count != 1 || no->params.count != 1 ||
            cc->at.succs[1].count != 0)
            continue;
        IrValue *no_p = no->params.items[0];
        if (!no_p || no_p->own != IR_OWNED || no_p->ty != x->ty || no_p->uses != 1 ||
            has_scope_use(f, no_p))
            continue;
        IrInst *cc2 = no->last;
        if (!cc2 || cc2->op != IR_CHECKED_CAST_BR_OP || cc2->at.succ_count != 2 ||
            cc2->operand_count != 1)
            continue;
        IrValue *c2 = cc2->operands[0];
        if (!c2 || !c2->def || c2->def->op != IR_COPY_VALUE_OP ||
            c2->def->operand_count != 1 || c2->def->block != no ||
            c2->uses != 1 || has_scope_use(f, c2) || c2->def->operands[0] != x)
            continue;
        if (!is_valid_cast_val(m->cx, f->generics, cc2, x)) continue;
        if (!gap_clean_of_val(c2->def, cc2, x)) continue;

        IrInst *dp = NULL;
        for (IrInst *it = no->first; it && it != cc2; it = it->next) {
            if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                it->operands[0] == no_p) {
                dp = it;
                break;
            }
        }
        if (!dp) continue;
        cc2->operands[0] = no_p;
        no_p->uses++;
        c2->uses--;
        ir_remove(c2->def);
        ir_remove(dp);
        changed = true;
    }
    return changed;
}

static bool arc_checked_cast_elim_copy(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = arc_checked_cast_chain_reuse(m, f);
    ir_preds(f);
    for (int iter = 0; iter < 8; iter++) {
        bool round = false;
        IrDom *dom = ir_dom(f, arena);
        if (!dom) break;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            IrInst *cc = bb->last;
            if (!cc || cc->op != IR_CHECKED_CAST_BR_OP || cc->at.succ_count != 2 ||
                cc->operand_count != 1)
                continue;
            IrValue *c = cc->operands[0];
            if (!c || !c->def || c->def->op != IR_COPY_VALUE_OP ||
                c->def->operand_count != 1 || c->uses != 1 || has_scope_use(f, c))
                continue;
            IrInst *copy_inst = c->def;
            if (copy_inst->block != bb) continue;
            IrValue *x = copy_inst->operands[0];
            if (!x || x->ty != c->ty || !is_valid_cast_val(m->cx, f->generics, cc, x))
                continue;
            if (!gap_clean_of_val(copy_inst, cc, x)) continue;

            IrBlock *yes = cc->at.succs[0].block;
            IrBlock *no = cc->at.succs[1].block;
            if (!yes || !no || yes == no || yes->params.count != 1 || no->params.count != 1) continue;
            if (cc->at.succs[0].count != 0 || cc->at.succs[1].count != 0) continue;

            IrBlock *jy = NULL, *jn = NULL;
            IrInst *y_dests[2] = {0}, *n_dests[2] = {0};
            uint32_t ny = 0, nn = 0;
            bool ok_direct = match_cast_arm_destroys(yes, yes->params.items[0], x,
                                                     &jy, y_dests, &ny);
            bool ok_no_direct = ok_direct &&
                                match_cast_arm_destroys(no, no->params.items[0], x,
                                                        &jn, n_dests, &nn);

            /* Also support chained else-if cast: no-branch runs a second checked_cast_br
             * on no_param whose arms merge at mid and then branch to jy directly or via
             * a single-pred then block. */
            bool is_chained = false;
            IrBlock *mid = NULL, *mid_then = NULL;
            uint32_t mid_exit_side = 0, mid_then_side = 1;
            IrInst *cy2 = NULL, *cn2 = NULL;
            if (ok_direct && !ok_no_direct &&
                no->preds.count == 1 && !block_uses_val(no, x) &&
                no->last && no->last->op == IR_CHECKED_CAST_BR_OP &&
                no->last->at.succ_count == 2 && no->last->operand_count == 1 &&
                no->last->operands[0] == no->params.items[0] &&
                no->last->at.succs[0].count == 0 && no->last->at.succs[1].count == 0 &&
                is_valid_cast_val(m->cx, f->generics, no->last, no->params.items[0])) {
                IrBlock *y2 = no->last->at.succs[0].block;
                IrBlock *n2 = no->last->at.succs[1].block;
                if (y2 && n2 && y2 != n2 && y2->params.count == 1 && n2->params.count == 1) {
                    IrBlock *my = follow_trivial_br(y2, y2->params.items[0], x, &cy2);
                    IrBlock *mn = follow_trivial_br(n2, n2->params.items[0], x, &cn2);
                    if (my && mn && my == mn && cy2 && cn2 && my->preds.count == 2 &&
                        !block_uses_val(my, x) && my->last) {
                        if (my->last->op == IR_BR_OP && my->last->at.succ_count == 1 &&
                            my->last->at.succs[0].block == jy &&
                            jy->preds.count == ny + 1u) {
                            mid = my;
                            is_chained = true;
                        } else if (my->last->op == IR_COND_BR_OP && my->last->at.succ_count == 2) {
                            for (uint32_t side = 0; side < 2u; side++) {
                                IrBlock *direct = my->last->at.succs[side].block;
                                IrBlock *other = my->last->at.succs[1u - side].block;
                                if (direct == jy && other && other->preds.count == 1 &&
                                    !block_uses_val(other, x) && other->last &&
                                    other->last->op == IR_BR_OP &&
                                    other->last->at.succ_count == 1 &&
                                    other->last->at.succs[0].block == jy &&
                                    jy->preds.count == ny + 2u) {
                                    mid = my;
                                    mid_then = other;
                                    mid_exit_side = side;
                                    mid_then_side = 1u - side;
                                    is_chained = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }

            if (!is_chained && (!ok_direct || !ok_no_direct || !jy || !jn || jy != jn ||
                                jy->preds.count != ny + nn))
                continue;

            /* Compute blocks reachable from yes/no without crossing x's def block. */
            uint32_t bc = f->block_count ? f->block_count : 1;
            IrBlock *x_def_bb = x->def ? x->def->block : x->block;
            bool *reach_after = ONE_NEW_N(arena, bool, bc);
            IrBlock **wl = ONE_NEW_N(arena, IrBlock *, bc);
            uint32_t wh = 0, wt = 0;
            if (yes->id < bc && yes != x_def_bb && !reach_after[yes->id]) {
                reach_after[yes->id] = true; wl[wt++] = yes;
            }
            if (no->id < bc && no != x_def_bb && !reach_after[no->id]) {
                reach_after[no->id] = true; wl[wt++] = no;
            }
            bool reaches_bb = false;
            while (wh < wt) {
                IrBlock *cur = wl[wh++];
                if (cur == bb) { reaches_bb = true; break; }
                if (!cur->last) continue;
                for (uint32_t s = 0; s < cur->last->at.succ_count; s++) {
                    IrBlock *d = cur->last->at.succs[s].block;
                    if (!d || d->id >= bc || d == x_def_bb || reach_after[d->id]) continue;
                    reach_after[d->id] = true;
                    wl[wt++] = d;
                }
            }
            if (reaches_bb) continue;

            /* Every use of x reachable after cc must be in a block dominated by join;
             * no use may follow copy_inst inside bb. */
            bool uses_ok = true;
            for (uint32_t b2 = 0; b2 < f->blocks.count && uses_ok; b2++) {
                IrBlock *ub = f->blocks.items[b2];
                if (ub == bb) {
                    bool seen_copy = false;
                    for (IrInst *it = ub->first; it; it = it->next) {
                        if (it == copy_inst) { seen_copy = true; continue; }
                        if (!seen_copy) continue;
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == x) { uses_ok = false; break; }
                        }
                        if (!uses_ok) break;
                    }
                    continue;
                }
                if (ub->id >= bc || !reach_after[ub->id]) continue;
                if (ir_dominates(dom, jy, ub)) continue;
                if (block_uses_val(ub, x)) uses_ok = false;
            }
            if (!uses_ok) continue;

            /* Verify terminator shapes before mutating anything. */
            bool terms_ok = true;
            for (uint32_t k = 0; k < ny && terms_ok; k++) {
                IrInst *t = y_dests[k]->block->last;
                if (!t || t->op != IR_BR_OP || t->at.succ_count != 1 ||
                    t->at.succs[0].first != 0 || t->at.succs[0].count != t->operand_count ||
                    t->operand_count >= 15u)
                    terms_ok = false;
            }
            if (is_chained) {
                IrInst *t1 = cy2->block->last, *t2 = cn2->block->last;
                if (!t1 || t1->op != IR_BR_OP || t1->at.succ_count != 1 ||
                    t1->at.succs[0].first != 0 || t1->at.succs[0].count != t1->operand_count ||
                    t1->operand_count >= 15u ||
                    !t2 || t2->op != IR_BR_OP || t2->at.succ_count != 1 ||
                    t2->at.succs[0].first != 0 || t2->at.succs[0].count != t2->operand_count ||
                    t2->operand_count >= 15u)
                    terms_ok = false;
            } else {
                for (uint32_t k = 0; k < nn && terms_ok; k++) {
                    IrInst *t = n_dests[k]->block->last;
                    if (!t || t->op != IR_BR_OP || t->at.succ_count != 1 ||
                        t->at.succs[0].first != 0 || t->at.succs[0].count != t->operand_count ||
                        t->operand_count >= 15u)
                        terms_ok = false;
                }
            }
            if (!terms_ok) continue;

            IrB jb = {.m = m, .f = f, .block = jy, .loc = cc->loc};
            IrValue *x_after = irb_param(&jb, jy, x->ty, false, IR_OWNED);
            if (!x_after) continue;

            /* Replace x -> x_after in blocks dominated by join. */
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                IrBlock *ub = f->blocks.items[b2];
                if (!ir_dominates(dom, jy, ub)) continue;
                for (IrInst *it = ub->first; it; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == x) {
                            it->operands[k] = x_after;
                            x->uses--;
                            x_after->uses++;
                        }
                    }
                }
            }
            for (uint32_t s = 0; s < f->scopes.count; s++) {
                if (f->scopes.items[s]->value == x) f->scopes.items[s]->value = x_after;
            }

            /* Thread yes exit(s) upcasted to Base into jy. */
            for (uint32_t k = 0; k < ny; k++) {
                IrInst *dy = y_dests[k];
                IrValue *y_val = dy->operands[0];
                IrBlock *y_blk = dy->block;
                IrInst *y_term = y_blk->last;
                SrcLoc y_loc = y_term->loc;
                ir_remove(y_term);
                ir_remove(dy);
                IrB yb = {.m = m, .f = f, .block = y_blk, .loc = y_loc};
                IrValue *y_up = y_val;
                if (y_val->ty != x->ty) {
                    IrInst *up = irb_inst(&yb, IR_UPCAST_OP, &y_val, 1,
                                          &(IrAttrs){.ty = x->ty}, NULL, 0);
                    y_up = up->results[0];
                }
                IrValue *orig_ops_y[16];
                uint32_t yn = y_term->operand_count;
                for (uint32_t a = 0; a < yn; a++) orig_ops_y[a] = y_term->operands[a];
                orig_ops_y[yn] = y_up;
                IrSucc y_s = {.block = jy, .first = 0, .count = yn + 1u};
                (void)irb_inst(&yb, IR_BR_OP, orig_ops_y, yn + 1u,
                               &(IrAttrs){.succs = &y_s, .succ_count = 1}, NULL, 0);
            }

            if (is_chained) {
                IrB mb = {.m = m, .f = f, .block = mid, .loc = cc->loc};
                IrValue *mid_x = irb_param(&mb, mid, x->ty, false, IR_OWNED);
                IrInst *cis[2] = {cy2, cn2};
                for (int ci = 0; ci < 2; ci++) {
                    IrInst *dc = cis[ci];
                    IrValue *v = dc->operands[0];
                    IrBlock *blk = dc->block;
                    IrInst *term = blk->last;
                    SrcLoc loc = term->loc;
                    uint32_t tn = term->operand_count;
                    IrValue *ops[16];
                    for (uint32_t a = 0; a < tn; a++) ops[a] = term->operands[a];
                    ir_remove(term);
                    ir_remove(dc);
                    IrB cb = {.m = m, .f = f, .block = blk, .loc = loc};
                    IrValue *vu = v;
                    if (v->ty != x->ty) {
                        IrInst *up = irb_inst(&cb, IR_UPCAST_OP, &v, 1,
                                              &(IrAttrs){.ty = x->ty}, NULL, 0);
                        vu = up->results[0];
                    }
                    ops[tn] = vu;
                    IrSucc cs = {.block = mid, .first = 0, .count = tn + 1u};
                    (void)irb_inst(&cb, IR_BR_OP, ops, tn + 1u,
                                   &(IrAttrs){.succs = &cs, .succ_count = 1}, NULL, 0);
                }
                if (!mid_then) {
                    (void)arc_append_br_arg(m, f, mid, jy, mid_x, arena);
                } else {
                    IrB tb = {.m = m, .f = f, .block = mid_then, .loc = cc->loc};
                    IrValue *tx = irb_param(&tb, mid_then, x->ty, false, IR_OWNED);
                    (void)arc_append_cond_br_arg(m, f, mid, mid_exit_side, jy, mid_x, arena);
                    (void)arc_append_cond_br_arg(m, f, mid, mid_then_side, mid_then, mid_x, arena);
                    (void)arc_append_br_arg(m, f, mid_then, jy, tx, arena);
                }
            } else {
                for (uint32_t k = 0; k < nn; k++) {
                    IrInst *dn = n_dests[k];
                    IrValue *n_val = dn->operands[0];
                    IrBlock *n_blk = dn->block;
                    IrInst *n_term = n_blk->last;
                    SrcLoc n_loc = n_term->loc;
                    uint32_t nnops = n_term->operand_count;
                    IrValue *ops[16];
                    for (uint32_t a = 0; a < nnops; a++) ops[a] = n_term->operands[a];
                    ir_remove(n_term);
                    ir_remove(dn);
                    IrB nb = {.m = m, .f = f, .block = n_blk, .loc = n_loc};
                    ops[nnops] = n_val;
                    IrSucc n_s = {.block = jy, .first = 0, .count = nnops + 1u};
                    (void)irb_inst(&nb, IR_BR_OP, ops, nnops + 1u,
                                   &(IrAttrs){.succs = &n_s, .succ_count = 1}, NULL, 0);
                }
            }

            /* Rewire checked_cast_br to consume x directly and drop copy_inst. */
            cc->operands[0] = x;
            x->uses++;
            c->uses--;
            ir_remove(copy_inst);
            ir_preds(f);
            round = true;
            changed = true;
            break;
        }
        if (!round) break;
    }
    return changed;
}

/* ---- 13. Struct load-copy narrowing & dead copy-across-call elimination ---- */

/* Eliminates `%c = copy_value %x ... destroy_value %x` (or `store %c to [init] %slot
 * ... destroy_addr %slot; destroy_value %x`) when `%x` is @owned and has NO other
 * uses anywhere between `copy_value %x` and `destroy_value %x` (even across calls!).
 * Refcount stays >= 1 throughout and drops at the exact same destroy point. */
static bool arc_elim_dead_copy_across_call(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (int iter = 0; iter < 4; iter++) {
        bool round = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *bb = f->blocks.items[b];
            for (IrInst *ci = bb->first; ci; ) {
                IrInst *ci_next = ci->next;
                if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 || ci->result_count != 1) {
                    ci = ci_next;
                    continue;
                }
                IrValue *x = ci->operands[0];
                IrValue *c = ci->results[0];
                if (!x || !c || x->own != IR_OWNED || c->own != IR_OWNED ||
                    x->ty != c->ty || x->is_addr || c->is_addr || x->uses != 2u) {
                    ci = ci_next;
                    continue;
                }
                /* Find the sole other use of x: must be destroy_value %x in the same block,
                 * after at least one use of c. */
                IrInst *dest_x = NULL;
                bool ok = true;
                bool x_used_other = false;
                bool c_used_after_dest = false;
                bool c_seen = false;
                for (IrInst *it = ci->next; it; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == x) {
                        dest_x = it;
                        break;
                    }
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == x) { x_used_other = true; break; }
                        if (it->operands[k] == c) c_seen = true;
                    }
                    if (x_used_other) { ok = false; break; }
                }
                if (!ok || !dest_x || !c_seen) { ci = ci_next; continue; }
                /* Preserve exact deinit/refcount observation order: require that after
                 * %c is consumed/destroyed, nothing observable (call/trap/is_unique)
                 * happens before dest_x. */
                bool c_gone = false;
                for (IrInst *it = ci->next; it && it != dest_x; it = it->next) {
                    if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                        it->operands[0]->def && it->operands[0]->def->op == IR_BEGIN_BORROW_OP &&
                        it->operands[0]->def->operand_count == 1 &&
                        it->operands[0]->def->operands[0] == x) {
                        ok = false;
                        break;
                    }
                    if (c_gone && (ir_may_call(it) || it->op == IR_IS_UNIQUE_OP ||
                                   it->op == IR_COND_FAIL_OP)) {
                        ok = false;
                        break;
                    }
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == c) {
                        c_gone = true;
                    }
                }
                /* If %c is stored into a slot and destroyed via destroy_addr before dest_x,
                 * also skip if a call happens after that destroy_addr (wait: exact check
                 * above handles destroy_value %c; for store %c -> %slot, allow only if
                 * no observable op lies between the slot's destroy_addr and dest_x). */
                if (ok && !c_gone) {
                    IrValue *stored_slot = NULL;
                    for (IrInst *it = ci->next; it && it != dest_x; it = it->next) {
                        if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                            it->operands[0] == c) {
                            stored_slot = it->operands[1];
                        } else if (stored_slot && it->op == IR_DESTROY_ADDR_OP &&
                                   it->operand_count == 1 && it->operands[0] == stored_slot) {
                            c_gone = true;
                        } else if (c_gone && (ir_may_call(it) || it->op == IR_IS_UNIQUE_OP ||
                                              it->op == IR_COND_FAIL_OP)) {
                            ok = false;
                            break;
                        } else if (it->op == IR_APPLY_OP || it->op == IR_RETURN_OP) {
                            if (!stored_slot) { ok = false; break; }
                        }
                    }
                    if (!c_gone) ok = false;
                }
                (void)c_used_after_dest;
                if (!ok) { ci = ci_next; continue; }

                if (ci_next == dest_x) ci_next = dest_x->next;
                replace_single_value(f, arena, c, x);
                ir_remove(dest_x);
                ir_remove(ci);
                round = true;
                changed = true;
                ci = ci_next;
            }
        }
        if (!round) break;
    }
    return changed;
}

/* ---- 14. Proven-unique local Array is_unique elimination ---- */

static bool arc_is_alloc_uninit_array_call(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol,
                  "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 0;
}

static bool arc_is_array_repeating_init_call(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol,
                  "$sSa9repeating5countSayxGx_SitcfC") == 0;
}

static bool arc_is_array_append_call(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSa6appendyyxnF") == 0;
}

static bool arc_is_array_read_or_modify_callee(const IrValue *cv) {
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
        !cv->def->at.func || !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    return strcmp(sym, "$sSayxSicig") == 0 ||
           strcmp(sym, "$sSayxSiciM") == 0 ||
           strcmp(sym, "$sSayxSicis") == 0 ||
           strcmp(sym, "$sSa5countSivg") == 0 ||
           strcmp(sym, "$sSa7isEmptySbvg") == 0 ||
           strcmp(sym, "$sSlsE7isEmptySbvg") == 0;
}

static bool arc_is_bounds_guarded_write_block(const IrBlock *blk) {
    if (!blk) return false;
    bool saw_cnt_load = false;
    bool saw_bounds_trap = false;
    for (const IrInst *it = blk->first; it; it = it->next) {
        if (it->op == IR_STORE_OP) return saw_bounds_trap;
        if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
            it->operand_count == 1 && it->operands[0]->def &&
            it->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
            it->operands[0]->def->operand_count == 1 &&
            it->operands[0]->def->operands[0]->def &&
            it->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
            it->operands[0]->def->operands[0]->def->operand_count == 2) {
            const IrValue *off = it->operands[0]->def->operands[0]->def->operands[1];
            if (off && off->def && off->def->op == IR_INTEGER_LITERAL_OP &&
                off->def->at.text.len == 2 &&
                memcmp(off->def->at.text.ptr, "16", 2) == 0) {
                saw_cnt_load = true;
            }
        }
        if (saw_cnt_load && it->op == IR_COND_FAIL_OP && it->operand_count >= 1) {
            const IrValue *cond = it->operands[it->operand_count - 1];
            if (cond && cond->def && cond->def->op == IR_BUILTIN_OP &&
                cond->def->operand_count == 2 &&
                cond->def->at.text.len == 13 &&
                memcmp(cond->def->at.text.ptr, "cmp_uge_Int64", 13) == 0) {
                saw_bounds_trap = true;
            }
        }
    }
    return false;
}

static bool arc_is_uniq_native_call(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol,
                  "swift_isUniquelyReferenced_nonNull_native") == 0;
}

static bool arc_is_swift_array_slot(const IrValue *slot) {
    if (!slot || !slot->is_addr || !slot->ty || !ty_is(slot->ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(slot->ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           d->parent->name.len == 5 && memcmp(d->parent->name.ptr, "Swift", 5) == 0 &&
           d->name.len == 5 && memcmp(d->name.ptr, "Array", 5) == 0;
}

static bool arc_is_raw_value_addr_of(const IrValue *v, const IrValue *slot) {
    if (!v || !v->def) return false;
    /* Match struct_element_addr chain ... -> _buffer -> _storage -> rawValue rooted at slot. */
    const IrValue *cur = v;
    for (int depth = 0; depth < 6 && cur && cur->def; depth++) {
        if (cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
            continue;
        }
        if (cur->def->op == IR_BEGIN_ACCESS_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
            continue;
        }
        break;
    }
    return cur == slot;
}

/* True iff starting strictly after `u`, no path in `f` can reach `u` again,
 * nor reach any `is_unique`, `swift_isUniquelyReferenced_nonNull_native`, or
 * `Array.append` / `subscript._modify` on `slot`. Handles read-only exit loops
 * (such as short-string packing) and exits deeper than 4 blocks soundly. */
static bool arc_no_uniq_or_append_reachable_after(const IrFunc *f, const IrInst *u,
                                                  const IrValue *slot, Arena *arena) {
    if (!f || !u || !u->block || !u->block->last) return false;
    const IrBlock *ub = u->block;
    for (const IrInst *it = u->next; it; it = it->next) {
        if (it->op == IR_IS_UNIQUE_OP) return false;
        if (it->op == IR_APPLY_OP && it->operand_count >= 1 &&
            (arc_is_uniq_native_call(it->operands[0]) ||
             arc_is_array_append_call(it->operands[0])))
            return false;
        if (it->op == IR_BEGIN_APPLY_OP && it->operand_count >= 1 &&
            arc_is_array_read_or_modify_callee(it->operands[0]) &&
            arc_is_raw_value_addr_of(it->operands[it->operand_count - 1], slot))
            return false;
    }
    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *seen = ONE_NEW_N(arena, bool, bc);
    IrBlock **stk = ONE_NEW_N(arena, IrBlock *, f->blocks.count + 1);
    uint32_t sp = 0;
    const IrInst *term = ub->last;
    for (uint32_t s = 0; s < term->at.succ_count; s++) {
        IrBlock *dst = term->at.succs[s].block;
        if (!dst || dst->id >= bc) return false;
        if (dst == ub) return false;
        if (!seen[dst->id]) { seen[dst->id] = true; stk[sp++] = dst; }
    }
    while (sp > 0) {
        const IrBlock *cur = stk[--sp];
        for (const IrInst *it = cur->first; it; it = it->next) {
            if (it->op == IR_IS_UNIQUE_OP) return false;
            if (it->op == IR_APPLY_OP && it->operand_count >= 1 &&
                (arc_is_uniq_native_call(it->operands[0]) ||
                 arc_is_array_append_call(it->operands[0])))
                return false;
            if (it->op == IR_BEGIN_APPLY_OP && it->operand_count >= 1 &&
                arc_is_array_read_or_modify_callee(it->operands[0]) &&
                arc_is_raw_value_addr_of(it->operands[it->operand_count - 1], slot))
                return false;
        }
        const IrInst *ct = cur->last;
        if (!ct) continue;
        for (uint32_t s = 0; s < ct->at.succ_count; s++) {
            IrBlock *dst = ct->at.succs[s].block;
            if (!dst || dst->id >= bc) return false;
            if (dst == ub) return false;
            if (!seen[dst->id]) { seen[dst->id] = true; stk[sp++] = dst; }
        }
    }
    return true;
}

static bool arc_is_string_decoding_utf8_call(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol,
                  "$sSS8decoding2asSSx_q_mtcSlRzs16_UnicodeEncodingR_8CodeUnitQy_7ElementRtzr0_lufC") == 0;
}

static bool arc_is_cap_guarded_block(const IrBlock *cap_bb, const IrBlock *slow_bb) {
    if (!cap_bb || !slow_bb || !cap_bb->last) return false;
    const IrInst *term = cap_bb->last;
    if (term->op != IR_COND_BR_OP || term->at.succ_count != 2) return false;
    if (term->at.succs[0].block != slow_bb) return false;
    const IrValue *cond = term->operands[0];
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP ||
        cond->def->operand_count != 2 || cond->def->at.text.len != 13 ||
        memcmp(cond->def->at.text.ptr, "cmp_uge_Int64", 13) != 0)
        return false;
    const IrValue *cap = cond->def->operands[1];
    if (!cap || !cap->def || cap->def->op != IR_BUILTIN_OP ||
        cap->def->operand_count != 2 || cap->def->at.text.len != 10 ||
        memcmp(cap->def->at.text.ptr, "lshr_Int64", 10) != 0)
        return false;
    return true;
}

static bool arc_is_uniq_native_arg_of_slot(const IrValue *arg, const IrValue *slot) {
    const IrValue *src = arg;
    if (src && src->def && src->def->op == IR_BUILTIN_OP &&
        src->def->operand_count == 1 &&
        src->def->at.text.len == 13 &&
        memcmp(src->def->at.text.ptr, "inttoptr_Word", 13) == 0)
        src = src->def->operands[0];
    if (src && src->def && src->def->op == IR_BUILTIN_OP &&
        src->def->operand_count == 2 &&
        src->def->at.text.len == 8 &&
        memcmp(src->def->at.text.ptr, "and_Word", 8) == 0)
        src = src->def->operands[0];
    if (!src || !src->def || src->def->op != IR_LOAD_OP || src->def->operand_count != 1)
        return false;
    const IrValue *la = src->def->operands[0];
    if (la && la->def && la->def->op == IR_POINTER_TO_ADDRESS_OP &&
        la->def->operand_count == 1)
        la = la->def->operands[0];
    return la && la->def && la->def->op == IR_ADDRESS_TO_POINTER_OP &&
           la->def->operand_count == 1 &&
           arc_is_raw_value_addr_of(la->def->operands[0], slot);
}

static bool arc_is_cap_ult_guard_block(const IrBlock *bb, const IrValue *slot) {
    if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2)
        return false;
    for (const IrInst *it = bb->first; it && it != bb->last; it = it->next) {
        if (ir_may_call(it) || it->op == IR_STORE_OP || it->op == IR_COND_FAIL_OP)
            return false;
    }
    const IrValue *c = bb->last->operands[0];
    if (!c || !c->def || c->def->op != IR_BUILTIN_OP || c->def->operand_count != 2 ||
        c->def->at.text.len != 12 || memcmp(c->def->at.text.ptr, "cmp_ult_Word", 12) != 0)
        return false;
    const IrValue *cnt = c->def->operands[0];
    const IrValue *rhs = c->def->operands[1];
    if (!rhs || !rhs->def || rhs->def->op != IR_BUILTIN_OP || rhs->def->operand_count != 2 ||
        rhs->def->at.text.len != 9 || memcmp(rhs->def->at.text.ptr, "lshr_Word", 9) != 0)
        return false;
    const IrValue *cap = rhs->def->operands[0];
    if (!cnt || !cnt->def || cnt->def->op != IR_LOAD_OP || cnt->def->operand_count != 1 ||
        !cap || !cap->def || cap->def->op != IR_LOAD_OP || cap->def->operand_count != 1)
        return false;
    /* Verify both count (+16) and cap (+24) loads trace back to `slot`'s rawValue. */
    const IrValue *ptrs[2] = {cnt->def->operands[0], cap->def->operands[0]};
    const char *offs[2] = {"16", "24"};
    for (int k = 0; k < 2; k++) {
        const IrValue *p = ptrs[k];
        if (!p || !p->def || p->def->op != IR_POINTER_TO_ADDRESS_OP ||
            p->def->operand_count != 1)
            return false;
        p = p->def->operands[0];
        if (!p || !p->def || p->def->op != IR_INDEX_RAW_POINTER_OP ||
            p->def->operand_count != 2 || !p->def->operands[1] ||
            !p->def->operands[1]->def ||
            p->def->operands[1]->def->op != IR_INTEGER_LITERAL_OP ||
            !sv_eq_cstr(p->def->operands[1]->def->at.text, offs[k]))
            return false;
        if (!arc_is_uniq_native_arg_of_slot(p->def->operands[0], slot))
            return false;
    }
    return true;
}

static bool arc_is_recheck_uniq_block(const IrBlock *bb, const IrValue *slot) {
    if (!bb || !bb->last || bb->last->op != IR_BR_OP || bb->last->at.succ_count != 1)
        return false;
    bool saw_call = false;
    for (const IrInst *it = bb->first; it && it != bb->last; it = it->next) {
        if (it->op == IR_FUNCTION_REF_OP || it->op == IR_BUILTIN_OP ||
            it->op == IR_INTEGER_LITERAL_OP ||
            it->op == IR_POINTER_TO_ADDRESS_OP || it->op == IR_ADDRESS_TO_POINTER_OP ||
            it->op == IR_INDEX_RAW_POINTER_OP || it->op == IR_STRUCT_ELEMENT_ADDR_OP ||
            (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL)))
            continue;
        if (it->op == IR_APPLY_OP && it->operand_count == 2 && it->result_count == 1 &&
            arc_is_uniq_native_call(it->operands[0]) &&
            arc_is_uniq_native_arg_of_slot(it->operands[1], slot)) {
            saw_call = true;
            continue;
        }
        return false;
    }
    return saw_call;
}

/* Returns true iff every transitive use of `root_val` (through br/cond_br
 * block params) is strictly a guard on a `count < cap` check or a redundant
 * uniqueness re-check on the same non-escaping local array `slot`. */
static bool arc_uniq_flag_is_cap_guarded(const IrFunc *f, const IrValue *root_val,
                                         const IrValue *slot) {
    const IrValue *wl[32];
    uint32_t wn = 0, wi = 0;
    wl[wn++] = root_val;
    while (wi < wn) {
        const IrValue *v = wl[wi++];
        bool saw_use = false;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            const IrBlock *bb = f->blocks.items[bi];
            for (const IrInst *it = bb->first; it; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != v) continue;
                    saw_use = true;
                    if (it->op == IR_COND_BR_OP && k == 0 && it->at.succ_count == 2) {
                        const IrBlock *tbb = it->at.succs[0].block;
                        if (arc_is_cap_ult_guard_block(tbb, slot) ||
                            arc_is_recheck_uniq_block(tbb, slot))
                            continue;
                        return false;
                    }
                    if ((it->op == IR_BR_OP || it->op == IR_COND_BR_OP)) {
                        bool matched = false;
                        for (uint32_t s = 0; s < it->at.succ_count; s++) {
                            const IrSucc *sc = &it->at.succs[s];
                            if (k >= sc->first && k < sc->first + sc->count) {
                                uint32_t pi = k - sc->first;
                                if (!sc->block || pi >= sc->block->params.count)
                                    return false;
                                const IrValue *pv = sc->block->params.items[pi];
                                bool dup = false;
                                for (uint32_t d = 0; d < wn; d++)
                                    if (wl[d] == pv) dup = true;
                                if (!dup) {
                                    if (wn >= 32) return false;
                                    wl[wn++] = pv;
                                }
                                matched = true;
                            }
                        }
                        if (matched) continue;
                    }
                    return false;
                }
            }
        }
        if (!saw_use) return false;
    }
    return true;
}

static bool arc_elim_unique_on_local_array(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;
    bool changed = false;

    for (uint32_t sb = 0; sb < f->blocks.count; sb++) {
        IrBlock *sbb = f->blocks.items[sb];
        for (IrInst *sa = sbb->first; sa; sa = sa->next) {
            if (sa->op != IR_ALLOC_STACK_OP || sa->result_count != 1) continue;
            IrValue *slot = sa->results[0];
            if (!arc_is_swift_array_slot(slot)) continue;

            /* Verify slot is initialized solely from _allocateUninitializedArray
             * or Array.init(repeating:count:) and never escapes before return. */
            bool has_init = false;
            bool is_repeating_init = false;
            bool ok = true;
            for (uint32_t bi = 0; bi < f->blocks.count && ok; bi++) {
                const IrBlock *bb = f->blocks.items[bi];
                for (const IrInst *it = bb->first; it && ok; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] != slot) continue;
                        if (it->op == IR_STORE_OP && k == 1 && (it->at.flags & IR_F_INIT) &&
                            !has_init) {
                            const IrValue *iv = it->operands[0];
                            if (iv->def && iv->def->op == IR_APPLY_OP &&
                                arc_is_alloc_uninit_array_call(iv->def->operands[0])) {
                                has_init = true;
                            } else if (iv->def && iv->def->op == IR_APPLY_OP &&
                                       iv->def->result_count == 1 &&
                                       arc_is_array_repeating_init_call(iv->def->operands[0])) {
                                has_init = true;
                                is_repeating_init = true;
                            } else {
                                ok = false;
                            }
                        } else if (it->op == IR_DESTROY_ADDR_OP || it->op == IR_DEALLOC_STACK_OP) {
                            /* ok */
                        } else if (it->op == IR_APPLY_OP && k == 1 && it->operand_count == 4 &&
                                   arc_is_string_decoding_utf8_call(it->operands[0]) &&
                                   arc_no_uniq_or_append_reachable_after(f, it, slot, arena)) {
                            /* Cold exit-only String(decoding:as:) consume cannot affect earlier checks. */
                        } else if (it->op == IR_STRUCT_ELEMENT_ADDR_OP && k == 0 &&
                                   it->result_count == 1) {
                            /* Read-only rawValue bit inspection (verified in loop below). */
                        } else if (it->op == IR_BEGIN_ACCESS_OP && k == 0 && it->result_count == 1) {
                            /* Inspect all uses of this access token. */
                            const IrValue *acc = it->results[0];
                            bool is_read = (it->at.number == IR_ACCESS_READ);
                            for (uint32_t bi2 = 0; bi2 < f->blocks.count && ok; bi2++) {
                                for (const IrInst *u = f->blocks.items[bi2]->first; u && ok; u = u->next) {
                                    for (uint32_t m2 = 0; m2 < u->operand_count; m2++) {
                                        if (u->operands[m2] != acc) continue;
                                        if (u->op == IR_END_ACCESS_OP) continue;
                                        if (is_read && u->op == IR_LOAD_OP &&
                                            ((u->at.flags & IR_F_COPY) || (u->at.flags & IR_F_TAKE)) &&
                                            arc_no_uniq_or_append_reachable_after(f, u, slot, arena))
                                            continue;
                                        if (is_read && u->op == IR_LOAD_BORROW_OP &&
                                            u->result_count == 1) {
                                            const IrValue *lb = u->results[0];
                                            for (uint32_t bi3 = 0; bi3 < f->blocks.count && ok; bi3++) {
                                                for (const IrInst *lu = f->blocks.items[bi3]->first; lu && ok; lu = lu->next) {
                                                    for (uint32_t m3 = 0; m3 < lu->operand_count; m3++) {
                                                        if (lu->operands[m3] != lb) continue;
                                                        if (lu->op == IR_END_BORROW_OP ||
                                                            lu->op == IR_STRUCT_EXTRACT_OP)
                                                            continue;
                                                        if (lu->op == IR_APPLY_OP &&
                                                            arc_is_array_read_or_modify_callee(lu->operands[0]))
                                                            continue;
                                                        ok = false;
                                                        break;
                                                    }
                                                }
                                            }
                                            continue;
                                        }
                                        if (!is_read && u->op == IR_APPLY_OP && m2 == 2 &&
                                            u->operand_count == 3 &&
                                            arc_is_array_append_call(u->operands[0]))
                                            continue;
                                        if (!is_read && u->op == IR_BEGIN_APPLY_OP &&
                                            arc_is_array_read_or_modify_callee(u->operands[0]))
                                            continue;
                                        if (!is_read && u->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                            m2 == 0)
                                            continue;
                                        if (is_read && u->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                            m2 == 0)
                                            continue;
                                        ok = false;
                                        break;
                                    }
                                }
                            }
                        } else {
                            ok = false;
                        }
                        if (!ok) break;
                    }
                }
            }
            if (!ok || !has_init) continue;
            (void)is_repeating_init;

            /* Ensure no struct_element_addr derived from slot escapes via store/call
             * (only loads, trivial stores, is_unique, address_to_pointer, and
             * swift_isUniquelyReferenced_nonNull_native). */
            for (uint32_t bi = 0; bi < f->blocks.count && ok; bi++) {
                for (const IrInst *it = f->blocks.items[bi]->first; it && ok; it = it->next) {
                    if (it->op != IR_STRUCT_ELEMENT_ADDR_OP || it->result_count != 1) continue;
                    if (!arc_is_raw_value_addr_of(it->results[0], slot)) continue;
                    const IrValue *fv = it->results[0];
                    for (uint32_t bi2 = 0; bi2 < f->blocks.count && ok; bi2++) {
                        for (const IrInst *u = f->blocks.items[bi2]->first; u && ok; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != fv) continue;
                                if (u->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                    u->op == IR_ADDRESS_TO_POINTER_OP ||
                                    u->op == IR_IS_UNIQUE_OP)
                                    continue;
                                if (u->op == IR_LOAD_OP && (u->at.flags & IR_F_TRIVIAL)) continue;
                                if (u->op == IR_STORE_OP && (u->at.flags & IR_F_TRIVIAL) && k == 1)
                                    continue;
                                ok = false;
                                break;
                            }
                        }
                    }
                }
            }
            if (!ok) continue;

            /* Now fold `is_unique(raw_ad)` and `swift_isUniquelyReferenced_nonNull_native(ptr)`
             * where derived from `slot`'s rawValue and guarded by a capacity check! */
            IrInst *to_fold[32];
            uint32_t nfold = 0;
            for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
                IrBlock *bb = f->blocks.items[bi];
                for (IrInst *it = bb->first; it; ) {
                    IrInst *next = it->next;
                    if (it->op == IR_IS_UNIQUE_OP && it->operand_count == 1 &&
                        it->result_count == 1 &&
                        arc_is_raw_value_addr_of(it->operands[0], slot)) {
                        IrValue *res = it->results[0];
                        if (res->uses == 1u && it->next &&
                            it->next->op == IR_COND_BR_OP &&
                            it->next->operands[0] == res &&
                            it->next->at.succ_count == 2) {
                            IrInst *cbr = it->next;
                            IrBlock *cap_bb = cbr->at.succs[0].block;
                            IrBlock *slow_bb = cbr->at.succs[1].block;
                            if (cbr->at.succs[0].count == 0 &&
                                (arc_is_cap_guarded_block(cap_bb, slow_bb) ||
                                 arc_is_bounds_guarded_write_block(cap_bb))) {
                                IrValue *tr = ir_insert_before(
                                    it, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = i1_ty,
                                               .text = arena_copy_sv(m->cx->arena,
                                                                     sv_make("1", 1))},
                                    NULL, 0)->results[0];
                                replace_single_value(f, arena, res, tr);
                                ir_remove(it);
                                changed = true;
                                it = next;
                                continue;
                            }
                        }
                    }
                    if (it->op == IR_APPLY_OP && it->operand_count == 2 && it->result_count == 1 &&
                        arc_is_uniq_native_call(it->operands[0]) &&
                        arc_is_uniq_native_arg_of_slot(it->operands[1], slot)) {
                        /* Only fold if paired with a cmp_ult_Word (so empty singleton
                         * with count==0, cap==0 still falls through to slow append!),
                         * or if every transitive use through br/cond_br params is
                         * guarded by cmp_ult_Word or a uniqueness re-check on slot. */
                        IrValue *res = it->results[0];
                        bool guarded_by_cap = false;
                        if (res->uses == 1u) {
                            /* Find the sole user of `res` (it may follow unrelated stores/loads). */
                            const IrInst *use_i = NULL;
                            for (const IrInst *u = it->next; u; u = u->next) {
                                for (uint32_t uk = 0; uk < u->operand_count; uk++) {
                                    if (u->operands[uk] == res) { use_i = u; break; }
                                }
                                if (use_i) break;
                            }
                            if (use_i && use_i->op == IR_BUILTIN_OP &&
                                use_i->operand_count == 2 &&
                                use_i->at.text.len == 8 &&
                                memcmp(use_i->at.text.ptr, "and_Int1", 8) == 0 &&
                                (use_i->operands[1] == res || use_i->operands[0] == res)) {
                                const IrValue *other = (use_i->operands[1] == res)
                                    ? use_i->operands[0] : use_i->operands[1];
                                if (other->def && other->def->op == IR_BUILTIN_OP &&
                                    other->def->at.text.len == 12 &&
                                    memcmp(other->def->at.text.ptr, "cmp_ult_Word", 12) == 0) {
                                    guarded_by_cap = true;
                                }
                            } else if (use_i && use_i->op == IR_STORE_OP &&
                                       use_i->operand_count == 2 && use_i->operands[0] == res &&
                                       (use_i->at.flags & IR_F_TRIVIAL) &&
                                       use_i->operands[1]->def &&
                                       use_i->operands[1]->def->op == IR_ALLOC_STACK_OP) {
                                /* Single-stored bool flag slot used only as guard on cmp_ult_Word. */
                                const IrValue *fslot = use_i->operands[1];
                                bool f_ok = true;
                                uint32_t f_uses = 0;
                                for (uint32_t fb = 0; fb < f->blocks.count && f_ok; fb++) {
                                    for (const IrInst *fi = f->blocks.items[fb]->first; fi && f_ok; fi = fi->next) {
                                        for (uint32_t fk = 0; fk < fi->operand_count; fk++) {
                                            if (fi->operands[fk] != fslot) continue;
                                            if (fi == use_i && fk == 1) continue;
                                            if (fi->op == IR_DEALLOC_STACK_OP) continue;
                                            if (fi->op == IR_LOAD_OP && fk == 0 &&
                                                (fi->at.flags & IR_F_TRIVIAL) &&
                                                fi->result_count == 1 &&
                                                arc_uniq_flag_is_cap_guarded(f, fi->results[0], slot)) {
                                                f_uses++;
                                                continue;
                                            }
                                            f_ok = false;
                                            break;
                                        }
                                    }
                                }
                                if (f_ok && f_uses > 0) guarded_by_cap = true;
                            }
                        }
                        if (!guarded_by_cap && arc_uniq_flag_is_cap_guarded(f, res, slot)) {
                            guarded_by_cap = true;
                        }
                        if (guarded_by_cap && nfold < 32u)
                            to_fold[nfold++] = it;
                    }
                    it = next;
                }
            }
            for (uint32_t fi = 0; fi < nfold; fi++) {
                IrInst *it = to_fold[fi];
                if (!it->block || it->result_count != 1) continue;
                IrValue *tr = ir_insert_before(
                    it, IR_INTEGER_LITERAL_OP, NULL, 0,
                    &(IrAttrs){.ty = i1_ty,
                               .text = arena_copy_sv(m->cx->arena,
                                                     sv_make("1", 1))},
                    NULL, 0)->results[0];
                replace_single_value(f, arena, it->results[0], tr);
                ir_remove(it);
                changed = true;
            }
        }
    }
    return changed;
}

static bool arc_is_will_throw_builtin(const IrInst *i) {
    return i && i->op == IR_BUILTIN_OP && i->operand_count == 1 && i->result_count == 0 &&
           sv_eq_cstr(i->at.text, "willThrow");
}

static bool arc_error_types_disjoint_value(const Ty *a, const Ty *b) {
    if (!a || !b || a == b) return false;
    const Dcl *da = ty_is(a, TY_NOMINAL) ? ty_decl(a) : NULL;
    const Dcl *db = ty_is(b, TY_NOMINAL) ? ty_decl(b) : NULL;
    if (da && db && da != db &&
        (da->kind == DCL_STRUCT || da->kind == DCL_ENUM) &&
        (db->kind == DCL_STRUCT || db->kind == DCL_ENUM))
        return true;
    if (ty_is(a, TY_BUILTIN) && ty_is(b, TY_BUILTIN)) return true;
    return false;
}

/* Folds a catch block receiving `@owned any Error` whose every predecessor
 * locally allocates the same concrete trivial error box (`alloc_existential_box`
 * -> `project_existential_box` -> `store` -> optional `willThrow` -> `br`).
 * Replaces the existential box parameter with the unboxed trivial error value,
 * eliminates the box allocation, `willThrow`, and error ARC ops, and folds
 * `checked_cast_addr_br` tests on that value directly to `ok_bb` or `fail_bb`. */
static bool arc_fold_local_error_box(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (!f || f->blocks.count < 2 || f->block_count > 512u) return false;

    bool any_changed = false;
    ir_preds(f);

    for (uint32_t bi = 1; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || bb->params.count != 1 || bb->preds.count == 0 || bb->preds.count > 16u)
            continue;
        IrValue *e = bb->params.items[0];
        if (!e || e->own != IR_OWNED || e->is_addr || !e->ty || !ty_is(e->ty, TY_EXIST))
            continue;

        typedef struct ErrPredInfo {
            IrBlock *pred;
            uint32_t arg_idx;
            IrValue *box;
            IrValue *val;
            IrInst *box_def;
            IrInst *proj_def;
            IrInst *store_def;
            IrInst *rm_insts[16];
            uint32_t rm_n;
        } ErrPredInfo;

        ErrPredInfo preds[16];
        const Ty *err_ty = NULL;
        bool preds_ok = true;

        for (uint32_t pi = 0; pi < bb->preds.count && preds_ok; pi++) {
            IrBlock *P = bb->preds.items[pi];
            if (!P || !P->last) { preds_ok = false; break; }
            IrInst *term = P->last;
            uint32_t hit_edges = 0, arg_idx = 0;
            for (uint32_t s = 0; s < term->at.succ_count; s++) {
                if (term->at.succs[s].block == bb) {
                    hit_edges++;
                    if (term->at.succs[s].count != 1) { preds_ok = false; break; }
                    arg_idx = term->at.succs[s].first;
                }
            }
            if (!preds_ok || hit_edges != 1 || arg_idx >= term->operand_count) {
                preds_ok = false;
                break;
            }
            IrValue *box = term->operands[arg_idx];
            if (!box || !box->def || box->def->op != IR_ALLOC_ERROR_BOX_OP ||
                box->def->block != P || box->def->result_count != 1 || !box->def->at.ty2) {
                preds_ok = false;
                break;
            }
            /* Reject duplicate box across two predecessors. */
            for (uint32_t q = 0; q < pi; q++) {
                if (preds[q].box == box) { preds_ok = false; break; }
            }
            if (!preds_ok) break;

            const Ty *cty = box->def->at.ty2;
            if (!err_ty) {
                err_ty = cty;
                const TlInfo *ti = tl_info(m->cx, err_ty, f->generics);
                if (!ti || !ti->is.known || !ti->fixed || ti->is.address_only || !ti->is.trivial) {
                    preds_ok = false;
                    break;
                }
            } else if (err_ty != cty) {
                preds_ok = false;
                break;
            }

            ErrPredInfo *ep = &preds[pi];
            memset(ep, 0, sizeof *ep);
            ep->pred = P;
            ep->arg_idx = arg_idx;
            ep->box = box;
            ep->box_def = box->def;

            /* Inspect every use of box across f: expect exactly 1 project_existential_box,
             * optional willThrow (direct or via begin_borrow/end_borrow), and term. */
            uint32_t projs = 0, term_hits = 0;
            for (uint32_t b2 = 0; b2 < f->blocks.count && preds_ok; b2++) {
                for (IrInst *u = f->blocks.items[b2]->first; u && preds_ok; u = u->next) {
                    bool uses_box = false;
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] == box) { uses_box = true; break; }
                    }
                    if (!uses_box) continue;
                    if (u == term) {
                        if (u->operands[arg_idx] != box) { preds_ok = false; break; }
                        term_hits++;
                        continue;
                    }
                    if (u->block != P) { preds_ok = false; break; }
                    if (u->op == IR_PROJECT_ERROR_BOX_OP && u->operand_count == 1 &&
                        u->result_count == 1 && u->at.ty == err_ty && projs == 0) {
                        projs++;
                        ep->proj_def = u;
                        continue;
                    }
                    if (arc_is_will_throw_builtin(u)) {
                        if (ep->rm_n >= 16u) { preds_ok = false; break; }
                        ep->rm_insts[ep->rm_n++] = u;
                        continue;
                    }
                    if (u->op == IR_BEGIN_BORROW_OP && u->operand_count == 1 &&
                        u->result_count == 1) {
                        IrValue *bv = u->results[0];
                        for (IrInst *bu = u->next; bu && preds_ok; bu = bu->next) {
                            bool ub = false;
                            for (uint32_t k = 0; k < bu->operand_count; k++) {
                                if (bu->operands[k] == bv) { ub = true; break; }
                            }
                            if (!ub) continue;
                            if (arc_is_will_throw_builtin(bu) ||
                                (bu->op == IR_END_BORROW_OP && bu->operand_count == 1)) {
                                if (ep->rm_n >= 16u) { preds_ok = false; break; }
                                ep->rm_insts[ep->rm_n++] = bu;
                            } else {
                                preds_ok = false;
                            }
                        }
                        if (!preds_ok || ep->rm_n >= 16u) { preds_ok = false; break; }
                        ep->rm_insts[ep->rm_n++] = u;
                        continue;
                    }
                    preds_ok = false;
                }
            }
            if (!preds_ok || projs != 1 || term_hits != 1 || !ep->proj_def) {
                preds_ok = false;
                break;
            }
            /* Verify proj has exactly 1 initializing store of a trivial value. */
            IrValue *proj = ep->proj_def->results[0];
            uint32_t pst = 0;
            for (IrInst *u = P->first; u && preds_ok; u = u->next) {
                for (uint32_t k = 0; k < u->operand_count; k++) {
                    if (u->operands[k] != proj) continue;
                    if (u->op == IR_STORE_OP && u->operand_count == 2 && k == 1 && pst == 0 &&
                        u->operands[0] && u->operands[0]->ty == err_ty &&
                        !u->operands[0]->is_addr && u->operands[0]->own == IR_NONE) {
                        ep->store_def = u;
                        ep->val = u->operands[0];
                        pst++;
                    } else {
                        preds_ok = false;
                        break;
                    }
                }
            }
            if (!preds_ok || pst != 1 || proj->uses != 1u || !ep->val) {
                preds_ok = false;
                break;
            }
            if (ep->val->def && ep->val->def->block != P &&
                ep->val->def->block != f->blocks.items[0]) {
                preds_ok = false;
                break;
            }
        }
        if (!preds_ok || !err_ty) continue;

        /* Walk all values derived from e via begin_borrow / copy_value. */
        IrValue *tracked[64];
        uint32_t tracked_n = 0;
        tracked[tracked_n++] = e;

        typedef struct CastFold {
            IrInst *cast_i;
            IrInst *store_i;
            IrValue *dst_ad;
            IrBlock *target_bb;
            bool match;
            IrInst *loads[16];
            uint32_t load_n;
        } CastFold;

        CastFold casts[16];
        uint32_t cast_n = 0;
        IrInst *rm_arc[128];
        uint32_t rm_arc_n = 0;
        bool uses_ok = true;

        for (uint32_t ti = 0; ti < tracked_n && uses_ok; ti++) {
            IrValue *tv = tracked[ti];
            for (uint32_t b2 = 0; b2 < f->blocks.count && uses_ok; b2++) {
                for (IrInst *u = f->blocks.items[b2]->first; u && uses_ok; u = u->next) {
                    bool hits = false;
                    uint32_t hit_k = 0;
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] == tv) {
                            if (hits) { uses_ok = false; break; }
                            hits = true;
                            hit_k = k;
                        }
                    }
                    if (!uses_ok || !hits) continue;

                    if (u->op == IR_DESTROY_VALUE_OP || u->op == IR_RELEASE_VALUE_OP ||
                        u->op == IR_END_BORROW_OP) {
                        if (u->operand_count != 1 || rm_arc_n >= 128u) { uses_ok = false; break; }
                        rm_arc[rm_arc_n++] = u;
                        continue;
                    }
                    if ((u->op == IR_BEGIN_BORROW_OP || u->op == IR_COPY_VALUE_OP) &&
                        u->operand_count == 1 && u->result_count == 1) {
                        if (tracked_n >= 64u || rm_arc_n >= 128u) { uses_ok = false; break; }
                        tracked[tracked_n++] = u->results[0];
                        rm_arc[rm_arc_n++] = u;
                        continue;
                    }
                    if (u->op == IR_STORE_OP && u->operand_count == 2 && hit_k == 0 &&
                        (u->at.flags & IR_F_INIT)) {
                        IrValue *src_ad = u->operands[1];
                        if (!src_ad || !src_ad->is_addr || !src_ad->def ||
                            src_ad->def->op != IR_ALLOC_STACK_OP ||
                            !src_ad->ty || !ty_is(src_ad->ty, TY_EXIST) ||
                            cast_n >= 16u) {
                            uses_ok = false;
                            break;
                        }
                        /* Verify src_ad is only used by u, one checked_cast_addr_br, and dealloc_stack. */
                        IrInst *cc = NULL;
                        uint32_t src_uses = 0;
                        for (uint32_t b3 = 0; b3 < f->blocks.count && uses_ok; b3++) {
                            for (IrInst *su = f->blocks.items[b3]->first; su && uses_ok; su = su->next) {
                                for (uint32_t sk = 0; sk < su->operand_count; sk++) {
                                    if (su->operands[sk] != src_ad) continue;
                                    src_uses++;
                                    if (su == u && sk == 1) continue;
                                    if (su->op == IR_DEALLOC_STACK_OP && su->operand_count == 1)
                                        continue;
                                    if (su->op == IR_CHECKED_CAST_ADDR_BR_OP &&
                                        su->operand_count == 2 && sk == 0 &&
                                        su->at.succ_count == 2 && !cc &&
                                        su->at.succs[0].count == 0 &&
                                        su->at.succs[1].count == 0) {
                                        cc = su;
                                        continue;
                                    }
                                    uses_ok = false;
                                    break;
                                }
                            }
                        }
                        if (!uses_ok || !cc || src_uses != src_ad->uses) {
                            uses_ok = false;
                            break;
                        }
                        IrValue *dst_ad = cc->operands[1];
                        if (!dst_ad || !dst_ad->is_addr || !dst_ad->def ||
                            dst_ad->def->op != IR_ALLOC_STACK_OP || !dst_ad->ty) {
                            uses_ok = false;
                            break;
                        }
                        bool is_match = (dst_ad->ty == err_ty);
                        if (!is_match && !arc_error_types_disjoint_value(err_ty, dst_ad->ty)) {
                            uses_ok = false;
                            break;
                        }
                        CastFold *cf = &casts[cast_n++];
                        memset(cf, 0, sizeof *cf);
                        cf->cast_i = cc;
                        cf->store_i = u;
                        cf->dst_ad = dst_ad;
                        cf->match = is_match;
                        cf->target_bb = is_match ? cc->at.succs[0].block : cc->at.succs[1].block;
                        if (!cf->target_bb) { uses_ok = false; break; }

                        /* Verify dst_ad is only used by cc, dealloc_stack, and (on match) loads. */
                        uint32_t dst_uses = 0;
                        for (uint32_t b3 = 0; b3 < f->blocks.count && uses_ok; b3++) {
                            for (IrInst *du = f->blocks.items[b3]->first; du && uses_ok; du = du->next) {
                                for (uint32_t dk = 0; dk < du->operand_count; dk++) {
                                    if (du->operands[dk] != dst_ad) continue;
                                    dst_uses++;
                                    if (du == cc && dk == 1) continue;
                                    if (du->op == IR_DEALLOC_STACK_OP && du->operand_count == 1)
                                        continue;
                                    if (du->op == IR_LOAD_OP && du->operand_count == 1 &&
                                        du->result_count == 1) {
                                        if (is_match) {
                                            if (cf->load_n >= 16u ||
                                                !(du->at.flags & IR_F_TRIVIAL) ||
                                                du->results[0]->ty != err_ty) {
                                                uses_ok = false;
                                                break;
                                            }
                                            cf->loads[cf->load_n++] = du;
                                        }
                                        continue;
                                    }
                                    uses_ok = false;
                                    break;
                                }
                            }
                        }
                        if (!uses_ok || dst_uses != dst_ad->uses) {
                            uses_ok = false;
                            break;
                        }
                        continue;
                    }
                    uses_ok = false;
                }
            }
        }
        if (!uses_ok) continue;

        /* Apply rewrite:
         * 1. Rewrite predecessors' terminator operand from box to unboxed val.
         * 2. Remove box allocation, projection, store, and willThrow in each pred.
         * 3. Fold checked_cast_addr_br tests and replace matched loads with e.
         * 4. Remove old ARC/borrow/store instructions on e.
         * 5. Retype block parameter e to err_ty (IR_NONE). */
        for (uint32_t pi = 0; pi < bb->preds.count; pi++) {
            ErrPredInfo *ep = &preds[pi];
            IrInst *term = ep->pred->last;
            ep->box->uses--;
            term->operands[ep->arg_idx] = ep->val;
            ep->val->uses++;
            for (uint32_t k = 0; k < ep->rm_n; k++) {
                if (ep->rm_insts[k] && ep->rm_insts[k]->block)
                    ir_remove(ep->rm_insts[k]);
            }
            if (ep->store_def && ep->store_def->block) ir_remove(ep->store_def);
            if (ep->proj_def && ep->proj_def->block) ir_remove(ep->proj_def);
            if (ep->box_def && ep->box_def->block) ir_remove(ep->box_def);
        }

        for (uint32_t ci = 0; ci < cast_n; ci++) {
            CastFold *cf = &casts[ci];
            if (cf->match) {
                for (uint32_t li = 0; li < cf->load_n; li++) {
                    IrInst *ld = cf->loads[li];
                    if (ld && ld->block && ld->result_count == 1) {
                        replace_single_value(f, arena, ld->results[0], e);
                        ir_remove(ld);
                    }
                }
            }
            if (cf->cast_i && cf->cast_i->block) {
                IrSucc *ns = ONE_NEW(arena, IrSucc);
                *ns = (IrSucc){.block = cf->target_bb, .first = 0, .count = 0};
                IrAttrs ba = {.succs = ns, .succ_count = 1};
                SrcLoc loc = cf->cast_i->loc;
                IrBlock *cb = cf->cast_i->block;
                ir_remove(cf->cast_i);
                IrB fb = {.m = m, .f = f, .block = cb, .loc = loc};
                (void)irb_inst(&fb, IR_BR_OP, NULL, 0, &ba, NULL, 0);
            }
            if (cf->store_i && cf->store_i->block) ir_remove(cf->store_i);
        }

        /* Remove in reverse order so derived values drop uses before their defs. */
        for (uint32_t ri = rm_arc_n; ri > 0; ri--) {
            IrInst *ri_inst = rm_arc[ri - 1];
            if (ri_inst && ri_inst->block) ir_remove(ri_inst);
        }

        e->ty = err_ty;
        e->own = IR_NONE;
        e->is_addr = false;
        ir_preds(f);
        any_changed = true;
    }
    return any_changed;
}

static bool arc_narrow_struct_load_extract(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *addr = ld->operands[0];
            IrValue *sv = ld->results[0];
            if (!addr || !addr->is_addr || !sv || sv->own != IR_OWNED ||
                !sv->ty || !ty_is(sv->ty, TY_NOMINAL)) {
                ld = ld_next;
                continue;
            }
            const Dcl *sd = ty_decl(sv->ty);
            if (!sd || sd->kind != DCL_STRUCT) { ld = ld_next; continue; }

            /* Scan same block: require all uses of sv to be one destroy_value plus
             * a single struct_extract(sv, #field), with no intervening writes/calls. */
            const Dcl *field = NULL;
            IrInst *ext = NULL;
            IrInst *dest = NULL;
            uint32_t ext_count = 0, use_count = 0;
            bool ok = true;
            for (IrInst *it = ld->next; it; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != sv) continue;
                    use_count++;
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && !dest) {
                        dest = it;
                    } else if (it->op == IR_STRUCT_EXTRACT_OP && it->operand_count == 1 &&
                               it->result_count == 1 && it->at.decl) {
                        if (!field) { field = it->at.decl; ext = it; }
                        else if (field != it->at.decl) { ok = false; break; }
                        ext_count++;
                    } else {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                if (dest && use_count == sv->uses) break;
                if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                    it->operands[0] == addr) {
                    continue;
                }
                /* This copy is replaced by the field load itself. It
                 * cannot clobber the surrounding aggregate. */
                if (ext && it->op == IR_COPY_VALUE_OP && it->operands[0] == ext->results[0])
                    continue;
                if (ir_may_call(it) || it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP ||
                    it->op == IR_DESTROY_ADDR_OP) {
                    ok = false;
                    break;
                }
            }
            if (!ok || !field || !dest || ext_count != 1 || !ext || use_count != sv->uses) {
                ld = ld_next;
                continue;
            }
            IrValue *fv = ext->results[0];
            if (fv->own != IR_NONE && fv->own != IR_GUARANTEED) {
                ld = ld_next;
                continue;
            }
            const Ty *fty = fv->ty;
            bool is_trivial_fld = false;
            TlClass fc = tl_class(f->module->cx, fty, f->generics);
            if (fc.known && fc.trivial) is_trivial_fld = true;

            IrInst *copy_u = NULL;
            if (!is_trivial_fld) {
                if (fv->uses != 1u) { ld = ld_next; continue; }
                for (IrInst *it = ext->next; it && it != dest; it = it->next) {
                    if (it->op == IR_COPY_VALUE_OP && it->operand_count == 1 &&
                        it->result_count == 1 && it->operands[0] == fv) {
                        copy_u = it;
                        break;
                    }
                }
                if (!copy_u) { ld = ld_next; continue; }
            }

            /* Insert struct_element_addr + load [copy|trivial] right at ld (inside
             * any enclosing begin_access [read]). */
            IrInst *sea = ir_insert_before(ld, IR_STRUCT_ELEMENT_ADDR_OP, &addr, 1,
                                           &(IrAttrs){.decl = field}, NULL, 0);
            if (!sea || sea->result_count != 1) { ld = ld_next; continue; }
            uint32_t lflags = is_trivial_fld ? IR_F_TRIVIAL : IR_F_COPY;
            IrInst *nld = ir_insert_before(ld, IR_LOAD_OP, &sea->results[0], 1,
                                           &(IrAttrs){.flags = lflags}, NULL, 0);
            if (!nld || nld->result_count != 1) { ir_remove(sea); ld = ld_next; continue; }

            if (is_trivial_fld) {
                replace_single_value(f, arena, fv, nld->results[0]);
                ir_remove(ext);
            } else {
                replace_single_value(f, arena, copy_u->results[0], nld->results[0]);
                ir_remove(copy_u);
                ir_remove(ext);
            }
            if (ld_next == dest) ld_next = dest->next;
            ir_remove(dest);
            ir_remove(ld);
            changed = true;
            ld = ld_next;
        }
    }
    return changed;
}

static bool arc_is_trivial_array_addr_or_val(const IrModule *m, const IrFunc *f,
                                             const IrValue *v);

/* Narrow a cross-block `load [copy]` of a multi-field struct whose uses are
 * solely `begin_borrow`/`struct_extract` of a single field `F` plus
 * `destroy_value`, replacing the full-aggregate copy/destroy with a copy of
 * field `F` alone whenever no reachable op before `destroy_value` can observe
 * the refcount of the skipped fields. */
static bool arc_narrow_struct_borrow_to_field(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !f || !f->blocks.count || f->block_count > 512u) return false;
    bool keep = keep_dbg(m);
    bool changed = false;
    uint32_t bc = f->block_count ? f->block_count : 1;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *addr = ld->operands[0];
            IrValue *sv = ld->results[0];
            if (!addr || !addr->is_addr || !sv || sv->own != IR_OWNED ||
                !sv->ty || !ty_is(sv->ty, TY_NOMINAL)) {
                ld = ld_next;
                continue;
            }
            if (keep && has_scope_use(f, sv)) { ld = ld_next; continue; }
            const Dcl *sd = ty_decl(sv->ty);
            if (!sd || sd->kind != DCL_STRUCT) { ld = ld_next; continue; }
            DclList sfields = {0};
            if (!dcl_fields(m->cx, sd, &sfields) || sfields.count < 2) {
                ld = ld_next;
                continue;
            }

            /* Collect all uses of `sv` (and any `begin_borrow %sv`). */
            const Dcl *fields[8];
            const Ty *ftys[8];
            bool f_trivs[8];
            uint32_t nfields = 0;
            ONE_VEC(IrInst *) borrows = {0};
            ONE_VEC(IrInst *) end_borrows = {0};
            ONE_VEC(IrInst *) extracts = {0};
            ONE_VEC(IrInst *) destroys = {0};
            uint32_t sv_seen = 0;
            bool ok = true;

            for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                for (IrInst *u = f->blocks.items[ub]->first; u && ok; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] != sv) continue;
                        sv_seen++;
                        if (u->op == IR_BEGIN_BORROW_OP && u->operand_count == 1 &&
                            u->result_count == 1 && u->results[0]->own == IR_GUARANTEED) {
                            *ONE_PUSH(arena, &borrows) = u;
                        } else if (u->op == IR_DESTROY_VALUE_OP && u->operand_count == 1) {
                            *ONE_PUSH(arena, &destroys) = u;
                        } else if (u->op == IR_STRUCT_EXTRACT_OP && u->operand_count == 1 &&
                                   u->result_count == 1 && u->at.decl) {
                            uint32_t fi = 0;
                            while (fi < nfields && fields[fi] != u->at.decl) fi++;
                            if (fi == nfields) {
                                if (nfields >= 8u || nfields + 1u >= sfields.count) {
                                    ok = false;
                                    break;
                                }
                                fields[nfields++] = u->at.decl;
                            }
                            *ONE_PUSH(arena, &extracts) = u;
                        } else {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok || !destroys.count || sv_seen != sv->uses ||
                (!borrows.count && !extracts.count)) {
                ld = ld_next;
                continue;
            }

            /* Verify every `begin_borrow %sv` is used only by `end_borrow` and
             * `struct_extract` of at most 8 distinct fields (< sfields.count). */
            for (uint32_t bi = 0; bi < borrows.count && ok; bi++) {
                IrValue *bv = borrows.items[bi]->results[0];
                uint32_t b_seen = 0;
                if (keep && has_scope_use(f, bv)) { ok = false; break; }
                for (uint32_t ub = 0; ub < f->blocks.count && ok; ub++) {
                    for (IrInst *u = f->blocks.items[ub]->first; u && ok; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] != bv) continue;
                            b_seen++;
                            if (u->op == IR_END_BORROW_OP && u->operand_count == 1) {
                                *ONE_PUSH(arena, &end_borrows) = u;
                            } else if (u->op == IR_STRUCT_EXTRACT_OP && u->operand_count == 1 &&
                                       u->result_count == 1 && u->at.decl) {
                                uint32_t fi = 0;
                                while (fi < nfields && fields[fi] != u->at.decl) fi++;
                                if (fi == nfields) {
                                    if (nfields >= 8u || nfields + 1u >= sfields.count) {
                                        ok = false;
                                        break;
                                    }
                                    fields[nfields++] = u->at.decl;
                                }
                                *ONE_PUSH(arena, &extracts) = u;
                            } else {
                                ok = false;
                                break;
                            }
                        }
                    }
                }
                if (b_seen != bv->uses) ok = false;
            }
            if (!ok || !nfields || !extracts.count) { ld = ld_next; continue; }

            bool any_nontriv = false;
            for (uint32_t fi = 0; fi < nfields && ok; fi++) {
                ftys[fi] = NULL;
                f_trivs[fi] = false;
                for (uint32_t ei = 0; ei < extracts.count && ok; ei++) {
                    if (extracts.items[ei]->at.decl != fields[fi]) continue;
                    IrValue *ev = extracts.items[ei]->results[0];
                    if (!ev->ty || ev->is_addr) { ok = false; break; }
                    if (!ftys[fi]) {
                        ftys[fi] = ev->ty;
                        TlClass fc = tl_class(m->cx, ftys[fi], f->generics);
                        f_trivs[fi] = (fc.known && fc.trivial);
                        if (!f_trivs[fi]) any_nontriv = true;
                    } else if (ev->ty != ftys[fi]) {
                        ok = false;
                        break;
                    }
                    if (f_trivs[fi] && ev->own != IR_NONE) { ok = false; break; }
                    if (!f_trivs[fi] && ev->own != IR_GUARANTEED) { ok = false; break; }
                }
                if (!ftys[fi]) ok = false;
            }
            if (!ok) { ld = ld_next; continue; }

            /* Every skipped field must have no custom deinit (allow escaping
             * closure fields when we prove the window is strictly read-only
             * with no calls that could invoke or observe the closure). */
            bool all_other_ok = true;
            for (uint32_t fk = 0; fk < sfields.count; fk++) {
                bool used = false;
                for (uint32_t fi = 0; fi < nfields; fi++) {
                    if (sfields.items[fk] == fields[fi]) { used = true; break; }
                }
                if (used) continue;
                const Ty *ot = ty_of_member(m->cx, sv->ty, sfields.items[fk], f->generics);
                if (!ot) { all_other_ok = false; break; }
                if (ot->kind == TY_LFUNC || ot->kind == TY_FUNC) continue;
                if (!arc_ty_has_no_custom_deinit(m->cx, f->generics, ot, 0)) {
                    all_other_ok = false;
                    break;
                }
            }
            if (!all_other_ok) { ld = ld_next; continue; }

            /* Check that no reachable op between `ld` and `destroy_value %sv`
             * can observe refcounts of the skipped fields. */
            bool *visited = ONE_NEW_N(arena, bool, bc);
            IrBlock **work = ONE_NEW_N(arena, IrBlock *, bc);
            uint32_t head = 0, tail = 0;
            bool start_mid = true;
            visited[bb->id] = true;
            work[tail++] = bb;

            while (head < tail && ok) {
                IrBlock *cb = work[head++];
                const IrInst *it = (start_mid && cb == bb) ? ld->next : cb->first;
                start_mid = false;
                bool stopped = false;
                for (; it; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == sv) {
                        stopped = true;
                        break;
                    }
                    if (it->op == IR_RETURN_OP || it->op == IR_THROW_OP ||
                        it->op == IR_UNWIND_OP || it->op == IR_IS_UNIQUE_OP ||
                        ir_may_suspend(it) || ir_may_yield(it) ||
                        it->op == IR_COPY_ADDR_OP || it->op == IR_STORE_REF_OP ||
                        it->op == IR_DEALLOC_BOX_OP || it->op == IR_DEALLOC_REF_OP ||
                        it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP) {
                        if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP) {
                            const IrValue *op0 = it->operand_count ? it->operands[0] : NULL;
                            if (op0 && op0->ty && arc_ty_has_no_custom_deinit(m->cx, f->generics, op0->ty, 0)) {
                                continue;
                            }
                        }
                        ok = false;
                        break;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count == 2) {
                        const IrValue *dr = slot_root_of(it->operands[1]);
                        if (!dr || !dr->def || dr->def->op != IR_ALLOC_STACK_OP) {
                            ok = false;
                            break;
                        }
                        continue;
                    }
                    if (ir_may_call(it)) {
                        if (it->op == IR_BUILTIN_OP &&
                            (ir_effects_builtin(it) & (IR_EFF_ALL_MEM | IR_EFF_ALLOC |
                                                       IR_EFF_RELEASE | IR_EFF_MAY_CALL |
                                                       IR_EFF_SUSPEND | IR_EFF_YIELD |
                                                       IR_EFF_BARRIER)) == 0) {
                            continue;
                        }
                        if (it->op == IR_LOAD_OP &&
                            ((it->at.flags & IR_F_TRIVIAL) || (it->at.flags & IR_F_COPY))) {
                            continue;
                        }
                        if (cb->last && cb->last->op == IR_UNREACHABLE_OP &&
                            it->op == IR_APPLY_OP && it->operands[0]->def &&
                            it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                            it->operands[0]->def->at.func &&
                            it->operands[0]->def->at.func->symbol &&
                            (strstr(it->operands[0]->def->at.func->symbol, "preconditionFailure") ||
                             strstr(it->operands[0]->def->at.func->symbol, "assertionFailure"))) {
                            continue;
                        }
                        bool ro_arr = false;
                        if (it->op == IR_APPLY_OP && it->operand_count >= 1 &&
                            it->operands[0] && it->operands[0]->def &&
                            it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                            it->operands[0]->def->at.func &&
                            it->operands[0]->def->at.func->symbol) {
                            const char *cs = it->operands[0]->def->at.func->symbol;
                            if ((strcmp(cs, "$sSayxSicig") == 0 ||
                                 strcmp(cs, "$sSa5countSivg") == 0 ||
                                 strcmp(cs, "$sSa7isEmptySbvg") == 0 ||
                                 strcmp(cs, "$sSlsE7isEmptySbvg") == 0 ||
                                 strcmp(cs, "$sSlsE5first7ElementQzSgvg") == 0)) {
                                const IrValue *aarg = it->operands[it->operand_count - 1];
                                if (arc_is_trivial_array_addr_or_val(m, f, aarg)) ro_arr = true;
                            }
                        }
                        if (!ro_arr) { ok = false; break; }
                    }
                }
                if (ok && !stopped && cb->last) {
                    for (uint32_t s = 0; s < cb->last->at.succ_count; s++) {
                        IrBlock *sb = cb->last->at.succs[s].block;
                        if (sb && sb->id < bc && !visited[sb->id]) {
                            visited[sb->id] = true;
                            work[tail++] = sb;
                        }
                    }
                }
            }
            if (!ok) { ld = ld_next; continue; }

            /* Rewrite: load only field `F` directly at `ld` (inside any enclosing
             * `begin_access [read]`). When the base is an unmutated non-escaping
             * local slot or @inout entry param (static access only), borrow field
             * `F` directly across the read-only window to eliminate retain/release. */
            const IrValue *base_slot = slot_root_of(addr);
            bool base_static = !(addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
                                 (addr->def->at.flags & IR_F_DYNAMIC));
            bool base_is_inout = false;
            if (!base_slot || !is_nonescaping_slot(f, base_slot)) {
                const IrValue *io = inout_root_of(f, addr);
                if (io) { base_slot = io; base_is_inout = true; }
            }
            bool borrow_ok = (any_nontriv && base_static && base_slot &&
                              (base_is_inout || is_nonescaping_slot(f, base_slot)));
            /* Ensure nothing inside the BFS window touches `base_slot` directly. */
            if (borrow_ok) {
                for (uint32_t wi = 0; wi < tail && borrow_ok; wi++) {
                    IrBlock *cb = work[wi];
                    const IrInst *it = (cb == bb) ? ld->next : cb->first;
                    for (; it; it = it->next) {
                        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                            it->operands[0] == sv)
                            break;
                        if (it->op == IR_END_ACCESS_OP) continue;
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] &&
                                (slot_root_of(it->operands[k]) == base_slot ||
                                 (base_is_inout && inout_root_of(f, it->operands[k]) == base_slot))) {
                                borrow_ok = false;
                                break;
                            }
                        }
                        if (!borrow_ok) break;
                    }
                }
            }
            bool direct_borrow = borrow_ok;
            /* When we cannot borrow directly, only narrow multi-field loads if
             * doing so actually skips at least one non-trivial field; otherwise
             * introducing begin_borrow on the remaining field can block later
             * load_copy_to_borrow cleanup. */
            if (nfields >= 2u && !direct_borrow) {
                bool skips_nontriv = false;
                for (uint32_t fk = 0; fk < sfields.count; fk++) {
                    bool used = false;
                    for (uint32_t fi = 0; fi < nfields; fi++) {
                        if (sfields.items[fk] == fields[fi]) { used = true; break; }
                    }
                    if (used) continue;
                    const Ty *ot = ty_of_member(m->cx, sv->ty, sfields.items[fk], f->generics);
                    if (ot) {
                        TlClass oc = tl_class(m->cx, ot, f->generics);
                        if (!oc.known || !oc.trivial) { skips_nontriv = true; break; }
                    }
                }
                if (!skips_nontriv) { ld = ld_next; continue; }
            }
            IrValue *sea_base = addr;
            if (direct_borrow && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
                addr->def->at.number == IR_ACCESS_READ && addr->def->operand_count == 1) {
                sea_base = addr->def->operands[0];
            }
            IrValue *fvals[8] = {0};
            IrValue *fborrows[8] = {0};
            IrInst *created_seas[8] = {0};
            IrInst *created_lds[8] = {0};
            IrInst *created_bbs[8] = {0};
            bool emit_ok = true;
            for (uint32_t fi = 0; fi < nfields && emit_ok; fi++) {
                IrInst *sea = ir_insert_before(ld, IR_STRUCT_ELEMENT_ADDR_OP, &sea_base, 1,
                                               &(IrAttrs){.decl = fields[fi]}, NULL, 0);
                if (!sea || sea->result_count != 1) { emit_ok = false; break; }
                created_seas[fi] = sea;
                if (f_trivs[fi]) {
                    IrInst *nld = ir_insert_before(ld, IR_LOAD_OP, &sea->results[0], 1,
                                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (!nld || nld->result_count != 1) { emit_ok = false; break; }
                    created_lds[fi] = nld;
                    fvals[fi] = nld->results[0];
                    fborrows[fi] = nld->results[0];
                } else if (direct_borrow) {
                    IrInst *lb = ir_insert_before(ld, IR_LOAD_BORROW_OP, &sea->results[0], 1,
                                                  NULL, NULL, 0);
                    if (!lb || lb->result_count != 1) { emit_ok = false; break; }
                    created_lds[fi] = lb;
                    fborrows[fi] = lb->results[0];
                } else {
                    IrInst *nld = ir_insert_before(ld, IR_LOAD_OP, &sea->results[0], 1,
                                                   &(IrAttrs){.flags = IR_F_COPY}, NULL, 0);
                    if (!nld || nld->result_count != 1) { emit_ok = false; break; }
                    created_lds[fi] = nld;
                    fvals[fi] = nld->results[0];
                    IrInst *fb_inst = ir_insert_before(ld, IR_BEGIN_BORROW_OP, &fvals[fi], 1,
                                                       NULL, NULL, 0);
                    if (!fb_inst || fb_inst->result_count != 1) { emit_ok = false; break; }
                    created_bbs[fi] = fb_inst;
                    fborrows[fi] = fb_inst->results[0];
                }
            }
            if (!emit_ok) {
                for (int fi = (int)nfields - 1; fi >= 0; fi--) {
                    if (created_bbs[fi]) ir_remove(created_bbs[fi]);
                    if (created_lds[fi]) ir_remove(created_lds[fi]);
                    if (created_seas[fi]) ir_remove(created_seas[fi]);
                }
                ld = ld_next;
                continue;
            }
            for (uint32_t ei = 0; ei < extracts.count; ei++) {
                IrInst *ex = extracts.items[ei];
                if (!ex->block) continue;
                uint32_t fi = 0;
                while (fi < nfields && fields[fi] != ex->at.decl) fi++;
                replace_single_value(f, arena, ex->results[0], fborrows[fi]);
                ir_remove(ex);
            }
            for (uint32_t ebi = 0; ebi < end_borrows.count; ebi++) {
                IrInst *eb = end_borrows.items[ebi];
                if (!eb->block) continue;
                for (int fi = (int)nfields - 1; fi >= 0; fi--) {
                    if (!f_trivs[fi]) {
                        (void)ir_insert_before(eb, IR_END_BORROW_OP, &fborrows[fi], 1,
                                               NULL, NULL, 0);
                    }
                }
                ir_remove(eb);
            }
            for (uint32_t di = 0; di < destroys.count; di++) {
                IrInst *dv = destroys.items[di];
                if (!dv->block) continue;
                if (!end_borrows.count) {
                    for (int fi = (int)nfields - 1; fi >= 0; fi--) {
                        if (!f_trivs[fi]) {
                            (void)ir_insert_before(dv, IR_END_BORROW_OP, &fborrows[fi], 1,
                                                   NULL, NULL, 0);
                        }
                    }
                }
                if (!direct_borrow) {
                    for (int fi = (int)nfields - 1; fi >= 0; fi--) {
                        if (!f_trivs[fi] && fvals[fi]) {
                            (void)ir_insert_before(dv, IR_DESTROY_VALUE_OP, &fvals[fi], 1,
                                                   NULL, NULL, 0);
                        }
                    }
                }
                if (ld_next == dv) ld_next = dv->next;
                ir_remove(dv);
            }
            for (uint32_t bi = 0; bi < borrows.count; bi++) {
                if (borrows.items[bi]->block) ir_remove(borrows.items[bi]);
            }
            ir_remove(ld);
            changed = true;
            ld = ld_next;
        }
    }
    return changed;
}

/* ---- 16. Non-trivial native Array<T>.subscript.getter borrow lowering ---- */

typedef struct ArcArrChain {
    const Dcl *buffer_field;
    const Dcl *storage_field;
    const Dcl *raw_field;
    const Dcl *int_value_field;
} ArcArrChain;

static bool arc_sv_eq(StrView s, const char *cstr) {
    size_t n = strlen(cstr);
    return s.len == n && (n == 0 || memcmp(s.ptr, cstr, n) == 0);
}

static const Dcl *arc_find_field(OneCx *cx, const Ty *struct_ty, const char *name) {
    if (!struct_ty || !ty_is(struct_ty, TY_NOMINAL)) return NULL;
    const Dcl *d = ty_decl(struct_ty);
    if (!d || d->kind != DCL_STRUCT) return NULL;
    DclList fields;
    if (!dcl_fields(cx, d, &fields)) return NULL;
    for (uint32_t k = 0; k < fields.count; k++) {
        if (arc_sv_eq(fields.items[k]->name, name)) return fields.items[k];
    }
    return NULL;
}

static bool arc_resolve_arr_chain(OneCx *cx, const GenSig *gens, const Ty *arr_ty,
                                  const Ty *idx_ty, ArcArrChain *ch) {
    if (!arr_ty || !ty_is(arr_ty, TY_NOMINAL)) return false;
    const Dcl *ad = ty_decl(arr_ty);
    if (!ad || ad->kind != DCL_STRUCT || !ad->parent ||
        !arc_sv_eq(ad->parent->name, "Swift") || !arc_sv_eq(ad->name, "Array"))
        return false;
    const Dcl *bf = arc_find_field(cx, arr_ty, "_buffer");
    if (!bf) return false;
    const Ty *buf_ty = ty_of_member(cx, arr_ty, bf, gens);
    const Dcl *sf = arc_find_field(cx, buf_ty, "_storage");
    if (!sf) return false;
    const Ty *stor_ty = ty_of_member(cx, buf_ty, sf, gens);
    const Dcl *rf = arc_find_field(cx, stor_ty, "rawValue");
    if (!rf) return false;
    const Ty *i64_ty = ty_builtin(cx, "Int64");
    const Dcl *ivf = arc_find_field(cx, idx_ty, "_value");
    if (!ivf || !i64_ty || ty_of_member(cx, idx_ty, ivf, gens) != i64_ty) return false;
    ch->buffer_field = bf;
    ch->storage_field = sf;
    ch->raw_field = rf;
    ch->int_value_field = ivf;
    return true;
}

static bool arc_is_array_get_callee(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSayxSicig") == 0;
}

static bool arc_is_swift_int_ty(const Ty *t) {
    if (!t || !ty_is(t, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(t);
    return d && d->kind == DCL_STRUCT && d->parent &&
           arc_sv_eq(d->parent->name, "Swift") && arc_sv_eq(d->name, "Int");
}

static bool arc_is_lowered_slow_bb(const IrBlock *bb) {
    if (!bb || bb->preds.count != 1) return false;
    const IrBlock *p = bb->preds.items[0];
    if (!p || !p->last || p->last->op != IR_COND_BR_OP || p->last->at.succ_count != 2)
        return false;
    if (p->last->at.succs[0].block != bb) return false;
    return (p->last->at.flags & IR_F_IMPLICIT) != 0;
}

static IrBlock *arc_split_block(IrB *b, IrBlock *bb, IrInst *first_after) {
    IrBlock *cont = irb_block(b);
    cont->first = first_after;
    cont->last = first_after ? bb->last : NULL;
    if (first_after) {
        bb->last = first_after->prev;
        if (first_after->prev) first_after->prev->next = NULL;
        else bb->first = NULL;
        first_after->prev = NULL;
        ir_opt_set_tail_block(first_after, cont);
    }
    return cont;
}

static void arc_place_after(IrFunc *f, IrBlock *after, IrBlock *insert) {
    uint32_t fi = UINT32_MAX, ai = UINT32_MAX;
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        if (f->blocks.items[k] == insert) fi = k;
        if (f->blocks.items[k] == after) ai = k;
    }
    if (fi == UINT32_MAX || ai == UINT32_MAX || fi <= ai + 1) return;
    for (uint32_t k = fi; k > ai + 1; k--) f->blocks.items[k] = f->blocks.items[k - 1];
    f->blocks.items[ai + 1] = insert;
}

static void arc_append_inst(IrBlock *bb, IrInst *i) {
    ir_opt_set_block(i, bb);
    i->prev = bb->last;
    i->next = NULL;
    if (bb->last) bb->last->next = i;
    else bb->first = i;
    bb->last = i;
}

static void arc_detach_inst(IrInst *i) {
    IrBlock *bb = i->block;
    if (!bb) return;
    if (i->prev) i->prev->next = i->next;
    else bb->first = i->next;
    if (i->next) i->next->prev = i->prev;
    else bb->last = i->prev;
    i->prev = i->next = NULL;
    i->block = NULL;
}

static void arc_insert_inst_before(IrInst *pos, IrInst *ins) {
    IrBlock *bb = pos->block;
    ir_opt_set_block(ins, bb);
    ins->next = pos;
    ins->prev = pos->prev;
    if (pos->prev) pos->prev->next = ins;
    else bb->first = ins;
    pos->prev = ins;
}

static bool arc_arr_window_safe_op(const IrInst *it) {
    switch (it->op) {
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_END_ACCESS_OP:
    case IR_WITNESS_METHOD_OP:
        return true;
    case IR_BUILTIN_OP:
        return inst_is_pure_no_trap(it);
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
        return it->result_count == 1 && it->results[0]->own == IR_NONE;
    case IR_LOAD_OP:
        return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STORE_OP:
        return (it->at.flags & IR_F_TRIVIAL) != 0;
    default:
        return false;
    }
}

static bool arc_val_used_after(const IrInst *dest, const IrValue *v) {
    for (const IrInst *it = dest->next; it; it = it->next) {
        if (inst_uses_value(it, v)) return true;
    }
    return false;
}

static bool arc_val_used_outside_block(const IrFunc *f, const IrBlock *bb,
                                       const IrValue *v) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        if (f->blocks.items[b] == bb) continue;
        for (const IrInst *it = f->blocks.items[b]->first; it; it = it->next) {
            if (inst_uses_value(it, v)) return true;
        }
    }
    return false;
}

static bool arc_read_token_is_readonly(const IrFunc *f, const IrValue *tok) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *it = f->blocks.items[b]->first; it; it = it->next) {
            if (!inst_uses_value(it, tok)) continue;
            if (it->op == IR_LOAD_OP || it->op == IR_LOAD_BORROW_OP ||
                it->op == IR_END_ACCESS_OP || it->op == IR_DEBUG_VALUE_OP ||
                it->op == IR_FIX_LIFETIME_OP) {
                continue;
            }
            return false;
        }
    }
    return true;
}

static bool arc_addr_is_readonly_alloc(const IrFunc *f, const IrValue *a) {
    if (!a || !a->is_addr || !a->def || a->def->op != IR_ALLOC_STACK_OP) return false;
    uint32_t init_writes = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *it = f->blocks.items[b]->first; it; it = it->next) {
            if (!inst_uses_value(it, a)) continue;
            if ((it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP) &&
                it->operand_count >= 2 && it->operands[1] == a &&
                it->operands[0] != a && (it->at.flags & IR_F_INIT)) {
                if (++init_writes > 1u) return false;
                continue;
            }
            if (it->op == IR_LOAD_OP || it->op == IR_LOAD_BORROW_OP ||
                it->op == IR_DESTROY_ADDR_OP || it->op == IR_DEALLOC_STACK_OP ||
                it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {
                continue;
            }
            if (it->op == IR_BEGIN_ACCESS_OP && it->at.number == IR_ACCESS_READ &&
                it->operand_count == 1 && it->result_count == 1 &&
                arc_read_token_is_readonly(f, it->results[0])) {
                continue;
            }
            return false;
        }
    }
    return true;
}

static bool arc_val_is_immutable_array_src(const IrFunc *f, const IrValue *arr_v,
                                           const IrValue **root_addr_out) {
    const IrValue *cur = arr_v;
    for (uint32_t d = 0; d < 6u && cur && cur->def; d++) {
        if ((cur->def->op == IR_COPY_VALUE_OP || cur->def->op == IR_MOVE_VALUE_OP ||
             cur->def->op == IR_BEGIN_BORROW_OP || cur->def->op == IR_STRUCT_EXTRACT_OP ||
             cur->def->op == IR_TUPLE_EXTRACT_OP) && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
            continue;
        }
        break;
    }
    if (!cur) return false;
    if (!cur->def) {
        if (cur->block == f->blocks.items[0] && !cur->is_addr) {
            if (root_addr_out) *root_addr_out = NULL;
            return true;
        }
        return false;
    }
    if ((cur->def->op == IR_LOAD_OP || cur->def->op == IR_LOAD_BORROW_OP) &&
        cur->def->operand_count == 1) {
        const IrValue *a = cur->def->operands[0];
        while (a && a->def && a->def->op == IR_BEGIN_ACCESS_OP &&
               a->def->at.number == IR_ACCESS_READ && a->def->operand_count == 1) {
            a = a->def->operands[0];
        }
        if (arc_addr_is_readonly_alloc(f, a)) {
            if (root_addr_out) *root_addr_out = a;
            return true;
        }
        /* Mutable or entry-address slot: never alias root_addr to `a` (it may be
         * mutated after this load). Borrow directly from `arr_v` via store_borrow. */
        if (a && a->is_addr &&
            ((!a->def && a->block == f->blocks.items[0]) ||
             (a->def && a->def->op == IR_ALLOC_STACK_OP))) {
            if (root_addr_out) *root_addr_out = NULL;
            return arr_v->own == IR_GUARANTEED || arr_v->own == IR_OWNED;
        }
    }
    return false;
}

static bool arc_uses_any_val(const IrInst *it, IrValue *const *vals, uint32_t count) {
    for (uint32_t k = 0; k < count; k++) {
        if (inst_uses_value(it, vals[k])) return true;
    }
    return false;
}

static const Conf *arc_remap_opened_conf(OneCx *cx, const GenSig *gens, const Conf *c,
                                         uint32_t old_id, const Ty *new_opened) {
    if (!c) return NULL;
    if (!c->type || !(c->type->flags & TY_HAS_OPENED)) return c;
    const Ty *nt = ty_replace_opened(cx, c->type, old_id, new_opened);
    if (nt == c->type) return c;
    const Conf *nc = NULL;
    if (ty_conforms(cx, nt, c->proto, gens, &nc) != TY_YES || !nc) return NULL;
    return nc;
}

static bool arc_remap_opened_attrs(OneCx *cx, const GenSig *gens, const IrAttrs *src,
                                   uint32_t old_id, const Ty *new_opened,
                                   Arena *arena, IrAttrs *out) {
    *out = *src;
    if (src->ty && (src->ty->flags & TY_HAS_OPENED))
        out->ty = ty_replace_opened(cx, src->ty, old_id, new_opened);
    if (src->ty2 && (src->ty2->flags & TY_HAS_OPENED))
        out->ty2 = ty_replace_opened(cx, src->ty2, old_id, new_opened);
    if (src->conf_count && src->confs) {
        const Conf **nc = ONE_NEW_N(arena, const Conf *, src->conf_count);
        for (uint32_t k = 0; k < src->conf_count; k++) {
            nc[k] = arc_remap_opened_conf(cx, gens, src->confs[k], old_id, new_opened);
            if (!nc[k]) return false;
        }
        out->confs = nc;
    }
    if (src->subs && src->subs->sig) {
        uint32_t nt = src->subs->sig->param_count;
        uint32_t nreq = src->subs->sig->req_count;
        const Ty **tys = nt ? ONE_NEW_N(arena, const Ty *, nt) : NULL;
        for (uint32_t k = 0; k < nt; k++) {
            const Ty *t = src->subs->types[k];
            tys[k] = (t && (t->flags & TY_HAS_OPENED))
                ? ty_replace_opened(cx, t, old_id, new_opened) : t;
        }
        uint32_t nconfs = 0;
        for (uint32_t k = 0; k < nreq; k++) {
            if (src->subs->sig->reqs[k].kind == GEN_CONFORMS) nconfs++;
        }
        const Conf **cfs = nconfs ? ONE_NEW_N(arena, const Conf *, nconfs) : NULL;
        for (uint32_t k = 0; k < nconfs; k++) {
            cfs[k] = arc_remap_opened_conf(cx, gens, src->subs->confs[k], old_id, new_opened);
            if (!cfs[k]) return false;
        }
        out->subs = ty_substs_with(cx, src->subs->sig, tys, cfs);
        if (!out->subs) return false;
    }
    if (src->sig) {
        IrSig tmp = *src->sig;
        bool sig_ch = false;
        if (tmp.param_count && tmp.params) {
            IrSlotTy *ps = ONE_NEW_N(arena, IrSlotTy, tmp.param_count);
            for (uint32_t k = 0; k < tmp.param_count; k++) {
                ps[k] = tmp.params[k];
                if (ps[k].ty && (ps[k].ty->flags & TY_HAS_OPENED)) {
                    const Ty *nt = ty_replace_opened(cx, ps[k].ty, old_id, new_opened);
                    if (nt != ps[k].ty) { ps[k].ty = nt; sig_ch = true; }
                }
            }
            if (sig_ch) tmp.params = ps;
        }
        if (tmp.result_count && tmp.results) {
            IrSlotTy *rs = ONE_NEW_N(arena, IrSlotTy, tmp.result_count);
            bool rch = false;
            for (uint32_t k = 0; k < tmp.result_count; k++) {
                rs[k] = tmp.results[k];
                if (rs[k].ty && (rs[k].ty->flags & TY_HAS_OPENED)) {
                    const Ty *nt = ty_replace_opened(cx, rs[k].ty, old_id, new_opened);
                    if (nt != rs[k].ty) { rs[k].ty = nt; rch = true; }
                }
            }
            if (rch) { tmp.results = rs; sig_ch = true; }
        }
        if (tmp.error && tmp.error->ty && (tmp.error->ty->flags & TY_HAS_OPENED)) {
            const Ty *nt = ty_replace_opened(cx, tmp.error->ty, old_id, new_opened);
            if (nt != tmp.error->ty) {
                IrSlotTy *er = ONE_NEW(arena, IrSlotTy);
                *er = *tmp.error;
                er->ty = nt;
                tmp.error = er;
                sig_ch = true;
            }
        }
        if (sig_ch) {
            out->sig = ir_sig(cx, &tmp);
            if (!out->sig) return false;
        }
    }
    return true;
}

/* Clone an instruction in the matched window onto fast_bb, mapping operand ids
 * through vmap/vcap. */
static IrInst *arc_clone_win_inst(IrB *b, const IrInst *src, IrValue **vmap,
                                  uint32_t vcap, const IrAttrs *at_override, Arena *arena) {
    IrValue **ops = src->operand_count
        ? ONE_NEW_N(arena, IrValue *, src->operand_count) : NULL;
    for (uint32_t k = 0; k < src->operand_count; k++) {
        IrValue *ov = src->operands[k];
        ops[k] = (ov && ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (src->op == IR_BUILTIN_OP && src->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, src->result_count);
        for (uint32_t r = 0; r < src->result_count; r++) rtypes[r] = src->results[r]->ty;
        rcount = src->result_count;
    }
    const IrAttrs *use_at = at_override ? at_override : &src->at;
    IrInst *ni = irb_inst(b, src->op, ops, src->operand_count, use_at, rtypes, rcount);
    if (!ni || ni->result_count != src->result_count) return NULL;
    for (uint32_t r = 0; r < src->result_count; r++) {
        if (src->results[r]->id < vcap) vmap[src->results[r]->id] = ni->results[r];
    }
    return ni;
}

static bool arc_lower_nontrivial_array_get(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 32u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id]) || arc_is_lowered_slow_bb(bb))
            continue;
        for (IrInst *i = bb->first; i && rewrites < 32u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP ||
                ir_own_operands(i) != i->operand_count ||
                i->operand_count != 4 || i->result_count != 0 ||
                !arc_is_array_get_callee(i->operands[0])) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > max_blocks) break;

            IrValue *out_ad = i->operands[1];
            IrValue *idx_val = i->operands[2];
            IrValue *arr_v = i->operands[3];
            if (!out_ad || !out_ad->is_addr || !out_ad->def ||
                out_ad->def->op != IR_ALLOC_STACK_OP ||
                !idx_val || idx_val->is_addr || idx_val->own != IR_NONE ||
                !arc_is_swift_int_ty(idx_val->ty) ||
                !arr_v || arr_v->is_addr) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = out_ad->ty;
            TlClass ec = tl_class(m->cx, elem_ty, f->generics);
            if (!ec.known || ec.trivial) { i = i->next; continue; }

            ArcArrChain ch = {0};
            if (!arc_resolve_arr_chain(m->cx, f->generics, arr_v->ty, idx_val->ty, &ch)) {
                i = i->next;
                continue;
            }

            const IrValue *root_addr = NULL;
            if (!arc_val_is_immutable_array_src(f, arr_v, &root_addr)) {
                i = i->next;
                continue;
            }
            /* Only accept store_borrow fallback on guaranteed/owned array params. */
            if (!root_addr && arr_v->own != IR_GUARANTEED && arr_v->own != IR_OWNED) {
                i = i->next;
                continue;
            }

            IrValue *arr_chain[8];
            uint32_t narr_chain = 0;
            arr_chain[narr_chain++] = arr_v;
            {
                IrValue *ac = arr_v;
                for (uint32_t d = 0; d < 6u && ac && ac->def && narr_chain < 8u; d++) {
                    if ((ac->def->op == IR_COPY_VALUE_OP || ac->def->op == IR_MOVE_VALUE_OP ||
                         ac->def->op == IR_BEGIN_BORROW_OP || ac->def->op == IR_STRUCT_EXTRACT_OP ||
                         ac->def->op == IR_TUPLE_EXTRACT_OP) && ac->def->operand_count == 1) {
                        ac = ac->def->operands[0];
                        if (ac) arr_chain[narr_chain++] = ac;
                        continue;
                    }
                    break;
                }
            }

            bool is_exist = ty_is(elem_ty, TY_EXIST);
            bool is_load_borrow = (!is_exist && !ec.address_only &&
                                   (ty_is(elem_ty, TY_LFUNC) || ty_is(elem_ty, TY_FUNC) ||
                                    ty_is(elem_ty, TY_NOMINAL)));
            if (!is_exist && !is_load_borrow) { i = i->next; continue; }

            /* Match single-block borrow window starting right after `i`. */
            IrInst *win_head = NULL; /* load [take/copy] or open_existential_addr */
            IrInst *win_da = NULL;   /* optional destroy_addr out_ad after load [copy] */
            IrInst *win_end = NULL;  /* destroy_value %v or destroy_addr %out_ad */
            bool ok = true;
            uint32_t win_steps = 0;

            if (is_load_borrow) {
                IrInst *cur = i->next;
                while (cur && !arc_uses_any_val(cur, arr_chain, narr_chain) &&
                       (cur->op == IR_DEBUG_VALUE_OP || cur->op == IR_FIX_LIFETIME_OP ||
                        cur->op == IR_END_ACCESS_OP || cur->op == IR_END_BORROW_OP ||
                        cur->op == IR_FUNCTION_REF_OP || cur->op == IR_METATYPE_OP ||
                        cur->op == IR_INTEGER_LITERAL_OP)) {
                    cur = cur->next;
                }
                if (!cur || cur->op != IR_LOAD_OP || cur->operand_count != 1 ||
                    cur->result_count != 1 || cur->operands[0] != out_ad ||
                    !((cur->at.flags & IR_F_TAKE) || (cur->at.flags & IR_F_COPY))) {
                    i = i->next;
                    continue;
                }
                win_head = cur;
                IrValue *lv = win_head->results[0];
                if (lv->own != IR_OWNED || lv->is_addr) { i = i->next; continue; }
                bool need_da = (win_head->at.flags & IR_F_COPY) != 0;

                /* Track trivial borrows/moves of lv within the window. */
                IrValue *alias_set[8];
                uint32_t nalias = 0;
                alias_set[nalias++] = lv;
                IrValue *borrow_toks[8];
                uint32_t nbtok = 0;

                for (IrInst *it = win_head->next; it && win_steps < 16u; it = it->next, win_steps++) {
                    if (need_da && !win_da && it->op == IR_DESTROY_ADDR_OP &&
                        it->operand_count == 1 && it->operands[0] == out_ad) {
                        win_da = it;
                        continue;
                    }
                    if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                        it->operands[0] == out_ad && (!need_da || win_da)) {
                        continue;
                    }
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == lv) {
                        win_end = it;
                        break;
                    }
                    if (inst_uses_value(it, out_ad) || arc_uses_any_val(it, arr_chain, narr_chain)) {
                        ok = false;
                        break;
                    }
                    if (root_addr && inst_uses_value(it, root_addr)) { ok = false; break; }
                    if (it->op == IR_MOVE_VALUE_OP || it->op == IR_BEGIN_BORROW_OP ||
                        it->op == IR_CONVERT_ESCAPE_OP || it->op == IR_CONVERT_FUNCTION_OP) {
                        bool from_alias = false;
                        for (uint32_t a = 0; a < nalias; a++) {
                            if (it->operand_count == 1 && it->operands[0] == alias_set[a]) {
                                from_alias = true;
                                break;
                            }
                        }
                        if (from_alias && it->result_count == 1 && nalias < 8u &&
                            it->results[0]->ty == lv->ty &&
                            (it->op != IR_MOVE_VALUE_OP || it->results[0]->own == IR_OWNED)) {
                            alias_set[nalias++] = it->results[0];
                            if (it->op == IR_BEGIN_BORROW_OP && nbtok < 8u)
                                borrow_toks[nbtok++] = it->results[0];
                            continue;
                        }
                        ok = false;
                        break;
                    }
                    if (it->op == IR_END_BORROW_OP && it->operand_count == 1) {
                        bool is_bt = false;
                        for (uint32_t t = 0; t < nbtok; t++) {
                            if (it->operands[0] == borrow_toks[t]) { is_bt = true; break; }
                        }
                        if (is_bt) continue;
                        ok = false;
                        break;
                    }
                    if (it->op == IR_APPLY_OP) {
                        if (it->at.subs || (it->at.flags & IR_F_AWAIT) ||
                            ir_own_operands(it) != it->operand_count) {
                            ok = false;
                            break;
                        }
                        const IrSig *csig = ir_call_sig(m->cx, it, f->generics);
                        if (!csig || csig->error) { ok = false; break; }
                        uint32_t fp = ir_sig_first_param(csig);
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            bool is_al = false;
                            for (uint32_t a = 0; a < nalias; a++) {
                                if (it->operands[k] == alias_set[a]) { is_al = true; break; }
                            }
                            if (!is_al) continue;
                            if (k == 0) continue;
                            if (k < 1u + fp) { ok = false; break; }
                            const IrSlotTy *sl = &csig->params[k - 1u - fp];
                            if (sl->conv != IR_IN_GUARANTEED && sl->conv != IR_IN_TRIVIAL) {
                                ok = false;
                                break;
                            }
                        }
                        if (!ok) break;
                        continue;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        slot_root_of(it->operands[1]) == root_addr && root_addr != NULL) {
                        ok = false;
                        break;
                    }
                    if (!arc_arr_window_safe_op(it)) { ok = false; break; }
                }
                if (!ok || !win_end || (need_da && !win_da)) { i = i->next; continue; }
                if (arc_val_used_after(win_end, lv) ||
                    arc_val_used_outside_block(f, bb, lv) ||
                    arc_val_used_outside_block(f, bb, out_ad)) {
                    i = i->next;
                    continue;
                }
                for (const IrInst *it = win_end->next; it; it = it->next) {
                    if (inst_uses_value(it, out_ad) && it->op != IR_DEALLOC_STACK_OP) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) { i = i->next; continue; }
            } else {
                /* Pattern B: existential open_existential_addr [immutable] -> witness call -> destroy_addr */
                IrInst *cur = i->next;
                while (cur && !arc_uses_any_val(cur, arr_chain, narr_chain) &&
                       (cur->op == IR_DEBUG_VALUE_OP || cur->op == IR_FIX_LIFETIME_OP ||
                        cur->op == IR_END_ACCESS_OP || cur->op == IR_END_BORROW_OP ||
                        cur->op == IR_FUNCTION_REF_OP || cur->op == IR_METATYPE_OP ||
                        cur->op == IR_INTEGER_LITERAL_OP)) {
                    cur = cur->next;
                }
                if (!cur || cur->op != IR_OPEN_EXISTENTIAL_ADDR_OP ||
                    cur->operand_count != 1 || cur->result_count != 1 ||
                    cur->operands[0] != out_ad || (cur->at.flags & IR_F_MUTABLE)) {
                    i = i->next;
                    continue;
                }
                win_head = cur;
                IrValue *ov = win_head->results[0];
                for (IrInst *it = win_head->next; it && win_steps < 16u; it = it->next, win_steps++) {
                    if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                        it->operands[0] == out_ad) {
                        win_end = it;
                        break;
                    }
                    if (inst_uses_value(it, out_ad) || arc_uses_any_val(it, arr_chain, narr_chain)) {
                        ok = false;
                        break;
                    }
                    if (root_addr && inst_uses_value(it, root_addr)) { ok = false; break; }
                    if (it->op == IR_APPLY_OP) {
                        if ((it->at.flags & IR_F_AWAIT) ||
                            ir_own_operands(it) != it->operand_count) {
                            ok = false;
                            break;
                        }
                        const IrSig *csig = ir_call_sig(m->cx, it, f->generics);
                        if (!csig || csig->error) { ok = false; break; }
                        uint32_t fp = ir_sig_first_param(csig);
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] != ov) continue;
                            if (k < 1u + fp) { ok = false; break; }
                            const IrSlotTy *sl = &csig->params[k - 1u - fp];
                            if (sl->conv != IR_INDIRECT_IN_GUARANTEED) {
                                ok = false;
                                break;
                            }
                        }
                        if (!ok) break;
                        continue;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        slot_root_of(it->operands[1]) == root_addr && root_addr != NULL) {
                        ok = false;
                        break;
                    }
                    if (!arc_arr_window_safe_op(it)) { ok = false; break; }
                }
                if (!ok || !win_end) { i = i->next; continue; }
                if (arc_val_used_after(win_end, ov) ||
                    arc_val_used_outside_block(f, bb, ov) ||
                    arc_val_used_outside_block(f, bb, out_ad)) {
                    i = i->next;
                    continue;
                }
                for (const IrInst *it = win_end->next; it; it = it->next) {
                    if (inst_uses_value(it, out_ad) && it->op != IR_DEALLOC_STACK_OP) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) { i = i->next; continue; }
            }

            if (!win_end->next) { i = i->next; continue; }

            /* Require at most 1 scalar live-out value defined inside [i .. win_end]. */
            IrValue *live_out = NULL;
            uint32_t nlive = 0;
            for (const IrInst *it = i->next; it && it != win_end; it = it->next) {
                if (it == win_head || it == win_da) continue;
                for (uint32_t r = 0; r < it->result_count; r++) {
                    IrValue *rv = it->results[r];
                    if (arc_val_used_after(win_end, rv) ||
                        arc_val_used_outside_block(f, bb, rv)) {
                        if (rv->is_addr || rv->own != IR_NONE || nlive >= 1u) {
                            ok = false;
                            break;
                        }
                        live_out = rv;
                        nlive++;
                    }
                }
                if (!ok) break;
            }
            if (!ok) { i = i->next; continue; }

            /* Snapshot window instructions before splitting. */
            IrInst *win_insts[24];
            uint32_t nwin = 0;
            for (IrInst *it = i; it; it = it->next) {
                if (nwin >= 24u) { ok = false; break; }
                win_insts[nwin++] = it;
                if (it == win_end) break;
            }
            if (!ok) { i = i->next; continue; }

            /* For Pattern B, pre-allocate a fresh opened type ID and remap all
             * window instruction attributes before mutating the CFG. */
            const Ty *new_opened = NULL;
            uint32_t old_opened_id = 0;
            IrAttrs remapped_at[24];
            if (!is_load_borrow) {
                const Ty *old_opened = win_head->at.ty;
                if (!old_opened || !ty_is(old_opened, TY_OPENED)) { i = i->next; continue; }
                old_opened_id = old_opened->as.opened.id;
                new_opened = ty_opened(m->cx, f->opened_count, old_opened->as.opened.exist);
                if (!new_opened) { i = i->next; continue; }
                bool remap_ok = true;
                for (uint32_t k = 0; k < nwin; k++) {
                    const IrInst *wi = win_insts[k];
                    if (wi == win_end) { remapped_at[k] = wi->at; continue; }
                    if (!arc_remap_opened_attrs(m->cx, f->generics, &wi->at,
                                                old_opened_id, new_opened, arena,
                                                &remapped_at[k])) {
                        remap_ok = false;
                        break;
                    }
                }
                if (!remap_ok) { i = i->next; continue; }
                f->opened_count++;
            }

            /* Reject if any non-window intermediate op sits before win_head
             * (keep detach/move ordering exact). */
            uint32_t vcap = f->value_count;
            IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc,
                     .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = arc_split_block(&b, bb, win_end->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;
            arc_place_after(f, bb, fast_bb);
            arc_place_after(f, fast_bb, cont_bb);

            IrValue *cont_param = NULL;
            if (live_out) {
                cont_param = irb_param(&b, cont_bb, live_out->ty, false, IR_NONE);
            }

            /* Detach window instructions from bb. */
            for (uint32_t k = 0; k < nwin; k++) arc_detach_inst(win_insts[k]);

            /* Emit native Array header check in bb. */
            irb_at(&b, bb);
            IrValue *bits = NULL;
            if (root_addr) {
                IrValue *arr_ad = (IrValue *)root_addr;
                IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_ad, 1,
                                           &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
                IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                           &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
                IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                           &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
                IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                           NULL, NULL, 0)->results[0];
                IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                            &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            } else {
                IrValue *tmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = arr_v->ty}, NULL, 0)->results[0];
                IrValue *sb = irb_inst(&b, IR_STORE_BORROW_OP,
                                       (IrValue *const[]){arr_v, tmp}, 2, NULL, NULL, 0)->results[0];
                IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sb, 1,
                                           &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
                IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                           &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
                IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                           &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
                IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                           NULL, NULL, 0)->results[0];
                IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                            &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_END_BORROW_OP, &sb, 1, NULL, NULL, 0);
                (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp, 1, NULL, NULL, 0);
            }

            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                       &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                       &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, fast_bb);

            /* Emit fast_bb: direct bounds-checked borrowed access into _ContiguousArrayStorage. */
            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){base_p, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                      &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
            IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")},
                                    &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                        (IrValue *const[]){base_p, off32}, 2, NULL, NULL, 0)->results[0];
            IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP,
                                        (IrValue *const[]){data_ad, idx_w}, 2, NULL, NULL, 0)->results[0];

            IrValue *fast_res = NULL;
            if (is_load_borrow) {
                IrValue *bv = irb_inst(&b, IR_LOAD_BORROW_OP, &elem_ad, 1, NULL, NULL, 0)->results[0];
                IrValue *head_v = win_head->results[0];
                vmap[head_v->id] = bv;
                bool skip_tok[4096] = {0};
                bool started = false;
                for (uint32_t k = 0; k < nwin; k++) {
                    const IrInst *wi = win_insts[k];
                    if (wi == win_head) { started = true; continue; }
                    if (wi == win_end) break;
                    if (!started) {
                        if (wi->op == IR_END_ACCESS_OP || wi->op == IR_END_BORROW_OP ||
                            wi->op == IR_FUNCTION_REF_OP || wi->op == IR_METATYPE_OP ||
                            wi->op == IR_INTEGER_LITERAL_OP) {
                            if (!arc_clone_win_inst(&b, wi, vmap, vcap, NULL, arena)) {
                                f->refused = true;
                                return false;
                            }
                        }
                        continue;
                    }
                    if (wi == win_da) continue;
                    if (wi->op == IR_DEBUG_VALUE_OP || wi->op == IR_FIX_LIFETIME_OP) continue;
                    if (wi->op == IR_DEALLOC_STACK_OP && wi->operand_count == 1 &&
                        wi->operands[0] == out_ad) {
                        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &out_ad, 1, NULL, NULL, 0);
                        continue;
                    }
                    if (wi->op == IR_MOVE_VALUE_OP && wi->operand_count == 1 &&
                        wi->operands[0]->id < vcap && vmap[wi->operands[0]->id] == bv) {
                        vmap[wi->results[0]->id] = bv;
                        continue;
                    }
                    if (wi->op == IR_BEGIN_BORROW_OP && wi->operand_count == 1 &&
                        wi->operands[0]->id < vcap && vmap[wi->operands[0]->id] == bv) {
                        vmap[wi->results[0]->id] = bv;
                        if (wi->results[0]->id < 4096u) skip_tok[wi->results[0]->id] = true;
                        continue;
                    }
                    if (wi->op == IR_END_BORROW_OP && wi->operand_count == 1 &&
                        wi->operands[0]->id < 4096u && skip_tok[wi->operands[0]->id]) {
                        continue;
                    }
                    if (!arc_clone_win_inst(&b, wi, vmap, vcap, NULL, arena)) {
                        f->refused = true;
                        return false;
                    }
                }
                (void)irb_inst(&b, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            } else {
                IrValue *open_f = irb_inst(&b, IR_OPEN_EXISTENTIAL_ADDR_OP, &elem_ad, 1,
                                           &(IrAttrs){.ty = new_opened, .flags = 0},
                                           NULL, 0)->results[0];
                vmap[win_head->results[0]->id] = open_f;
                bool started = false;
                for (uint32_t k = 0; k < nwin; k++) {
                    const IrInst *wi = win_insts[k];
                    if (wi == win_head) { started = true; continue; }
                    if (wi == win_end) break;
                    if (!started) {
                        if (wi->op == IR_END_ACCESS_OP || wi->op == IR_END_BORROW_OP ||
                            wi->op == IR_FUNCTION_REF_OP || wi->op == IR_METATYPE_OP ||
                            wi->op == IR_INTEGER_LITERAL_OP) {
                            if (!arc_clone_win_inst(&b, wi, vmap, vcap, &remapped_at[k], arena)) {
                                f->refused = true;
                                return false;
                            }
                        }
                        continue;
                    }
                    if (wi->op == IR_DEBUG_VALUE_OP || wi->op == IR_FIX_LIFETIME_OP) continue;
                    if (!arc_clone_win_inst(&b, wi, vmap, vcap, &remapped_at[k], arena)) {
                        f->refused = true;
                        return false;
                    }
                }
            }
            if (live_out) {
                fast_res = (live_out->id < vcap && vmap[live_out->id]) ? vmap[live_out->id] : live_out;
                irb_br(&b, cont_bb, &fast_res, 1);
            } else {
                irb_br(&b, cont_bb, NULL, 0);
            }

            /* Emit slow_bb: move original window verbatim (keeping any end_access
             * that came between i and win_head on bb before the branch). */
            irb_at(&b, slow_bb);
            for (uint32_t k = 0; k < nwin; k++) arc_append_inst(slow_bb, win_insts[k]);
            if (live_out) {
                irb_br(&b, cont_bb, &live_out, 1);
                /* Replace uses of live_out in cont_bb and other blocks (NOT slow_bb!). */
                for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                    IrBlock *bk = f->blocks.items[b2];
                    if (bk == slow_bb) continue;
                    for (IrInst *it = bk->first; it; it = it->next) {
                        for (uint32_t m2 = 0; m2 < it->operand_count; m2++) {
                            if (it->operands[m2] == live_out) {
                                live_out->uses--;
                                it->operands[m2] = cont_param;
                                cont_param->uses++;
                            }
                        }
                    }
                }
            } else {
                irb_br(&b, cont_bb, NULL, 0);
            }

            changed = true;
            rewrites++;
            break; /* cont_bb is placed right after fast_bb and will be visited next */
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static IrFunc *arc_get_or_make_uniq_native_fn(IrModule *m);

/* Inline fast-path for `Array.subscript.getter` ($sSayxSicig) on fixed-size
 * copyable non-trivial elements (e.g. Optional<Class>, String, Class) even when
 * the loaded element outlives the block (via load [take] %out). When the array
 * comes from a same-block `begin_access [read] [dynamic]` + `load_borrow`,
 * `end_borrow` and `end_access` are hoisted before the slow-path call (with a
 * cold copy_value/destroy_value guard on the slow arm) so the fast arm runs
 * with an untracked `begin_access` (0x0, no `swift_endAccess`). */
static bool arc_lower_copy_array_get(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 32u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id]) || arc_is_lowered_slow_bb(bb))
            continue;
        for (IrInst *i = bb->first; i && rewrites < 32u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP ||
                ir_own_operands(i) != i->operand_count ||
                i->operand_count != 4 || i->result_count != 0 ||
                !arc_is_array_get_callee(i->operands[0]) || !i->next) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > max_blocks) break;

            IrValue *out_ad = i->operands[1];
            IrValue *idx_val = i->operands[2];
            IrValue *arr_v = i->operands[3];
            if (!out_ad || !out_ad->is_addr ||
                !idx_val || idx_val->is_addr || idx_val->own != IR_NONE ||
                !arc_is_swift_int_ty(idx_val->ty) ||
                !arr_v || arr_v->is_addr ||
                (arr_v->own != IR_GUARANTEED && arr_v->own != IR_OWNED)) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = out_ad->ty;
            if (!elem_ty || ty_is(elem_ty, TY_EXIST)) { i = i->next; continue; }
            const TlInfo *ei = tl_info(m->cx, elem_ty, f->generics);
            if (!ei || !ei->is.known || !ei->fixed || ei->is.address_only ||
                ei->is.trivial || !ei->is.copyable) {
                i = i->next;
                continue;
            }

            ArcArrChain ch = {0};
            if (!arc_resolve_arr_chain(m->cx, f->generics, arr_v->ty, idx_val->ty, &ch)) {
                i = i->next;
                continue;
            }

            /* Optionally detect same-block `begin_access [read] [dynamic]` +
             * `load_borrow` whose `end_borrow` / `end_access` close right after
             * this call (possibly after a `load [take] %out`). */
            IrInst *arr_eb = NULL;
            IrInst *acc_ea = NULL;
            IrValue *acc_tok = NULL;
            if (arr_v->def && arr_v->def->block == bb &&
                arr_v->def->op == IR_LOAD_BORROW_OP &&
                arr_v->def->operand_count == 1 && arr_v->def->result_count == 1) {
                IrValue *tok = arr_v->def->operands[0];
                if (tok && tok->def && tok->def->block == bb &&
                    tok->def->op == IR_BEGIN_ACCESS_OP &&
                    (tok->def->at.flags & IR_F_DYNAMIC) &&
                    tok->def->at.number == IR_ACCESS_READ &&
                    tok->uses == 2 && arr_v->uses == 2) {
                    IrInst *found_eb = NULL, *found_ea = NULL;
                    bool ok_win = true;
                    for (IrInst *scan = i->next; scan && !found_ea; scan = scan->next) {
                        if (scan->op == IR_END_BORROW_OP && scan->operand_count == 1 &&
                            scan->operands[0] == arr_v) {
                            found_eb = scan;
                            continue;
                        }
                        if (scan->op == IR_END_ACCESS_OP && scan->operand_count == 1 &&
                            scan->operands[0] == tok) {
                            found_ea = scan;
                            break;
                        }
                        if (inst_uses_value(scan, arr_v) || inst_uses_value(scan, tok)) {
                            ok_win = false;
                            break;
                        }
                        if (scan->op == IR_LOAD_OP && scan->operand_count == 1 &&
                            scan->operands[0] == out_ad && (scan->at.flags & IR_F_TAKE)) {
                            continue;
                        }
                        if (scan->op == IR_DEALLOC_STACK_OP && scan->operand_count == 1 &&
                            scan->operands[0] == out_ad) {
                            continue;
                        }
                        if (scan->op == IR_DEBUG_VALUE_OP || scan->op == IR_FIX_LIFETIME_OP) {
                            continue;
                        }
                        ok_win = false;
                        break;
                    }
                    if (ok_win && found_eb && found_ea) {
                        arr_eb = found_eb;
                        acc_ea = found_ea;
                        acc_tok = tok;
                    }
                }
            }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc,
                     .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = arc_split_block(&b, bb, i->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;
            arc_place_after(f, bb, fast_bb);
            arc_place_after(f, fast_bb, cont_bb);

            arc_detach_inst(i);
            if (arr_eb) ir_remove(arr_eb);
            if (acc_ea) ir_remove(acc_ea);

            /* Emit native contiguous Array header check in bb. */
            irb_at(&b, bb);
            IrValue *tmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                    &(IrAttrs){.ty = arr_v->ty}, NULL, 0)->results[0];
            IrValue *sb = irb_inst(&b, IR_STORE_BORROW_OP,
                                   (IrValue *const[]){arr_v, tmp}, 2, NULL, NULL, 0)->results[0];
            IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sb, 1,
                                       &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                       &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                       &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                       NULL, NULL, 0)->results[0];
            IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_END_BORROW_OP, &sb, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp, 1, NULL, NULL, 0);

            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                       &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                       &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, fast_bb);

            /* fast_bb: direct bounds-checked copy_addr [init] into out_ad. */
            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){base_p, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                      &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
            IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")},
                                    &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                        (IrValue *const[]){base_p, off32}, 2, NULL, NULL, 0)->results[0];
            IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP,
                                        (IrValue *const[]){data_ad, idx_w}, 2, NULL, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_COPY_ADDR_OP, (IrValue *const[]){elem_ad, out_ad}, 2,
                           &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
            if (acc_tok) {
                (void)irb_inst(&b, IR_END_BORROW_OP, &arr_v, 1, NULL, NULL, 0);
                (void)irb_inst(&b, IR_END_ACCESS_OP, &acc_tok, 1, NULL, NULL, 0);
            }
            irb_br(&b, cont_bb, NULL, 0);

            /* slow_bb: end borrow/access before call using an owned copy. */
            i->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            if (acc_tok) {
                IrValue *arr_copy = irb_inst(&b, IR_COPY_VALUE_OP, &arr_v, 1,
                                             NULL, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_END_BORROW_OP, &arr_v, 1, NULL, NULL, 0);
                (void)irb_inst(&b, IR_END_ACCESS_OP, &acc_tok, 1, NULL, NULL, 0);
                arr_v->uses--;
                i->operands[3] = arr_copy;
                arr_copy->uses++;
                arc_append_inst(slow_bb, i);
                (void)irb_inst(&b, IR_DESTROY_VALUE_OP, &arr_copy, 1, NULL, NULL, 0);
            } else {
                arc_append_inst(slow_bb, i);
            }
            irb_br(&b, cont_bb, NULL, 0);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Inline fast-path for canonical `begin_apply $sSayxSiciM -> store [assign]
 * -> end_apply` on fixed-size copyable non-trivial elements (e.g.
 * Optional<Class>). Checks native contiguous non-null storage and uniqueness;
 * falls back to the coroutine on non-native or shared buffers. */
static bool arc_lower_copy_array_modify(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *no_ty = ty_builtin(m->cx, "NativeObject");
    if (!i64_ty || !i1_ty || !rp_ty || !no_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 32u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id]) || arc_is_lowered_slow_bb(bb))
            continue;
        for (IrInst *i = bb->first; i && rewrites < 32u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_BEGIN_APPLY_OP ||
                ir_own_operands(i) != i->operand_count ||
                i->operand_count != 3 || i->result_count != 2) {
                i = i->next;
                continue;
            }
            const IrValue *cv = i->operands[0];
            if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                !cv->def->at.func || !cv->def->at.func->symbol ||
                strcmp(cv->def->at.func->symbol, "$sSayxSiciM") != 0) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > max_blocks) break;

            IrValue *idx_val = i->operands[1];
            IrValue *arr_ad = i->operands[2];
            IrValue *elem_addr = i->results[0];
            IrValue *tok = i->results[1];
            if (!idx_val || idx_val->is_addr || idx_val->own != IR_NONE ||
                !arc_is_swift_int_ty(idx_val->ty) ||
                !arr_ad || !arr_ad->is_addr ||
                !elem_addr || !elem_addr->is_addr || elem_addr->uses != 1 ||
                !tok || tok->uses != 1) {
                i = i->next;
                continue;
            }
            IrInst *st = i->next;
            if (!st || st->op != IR_STORE_OP || st->operand_count != 2 ||
                !(st->at.flags & IR_F_ASSIGN) ||
                st->operands[1] != elem_addr || st->operands[0] == elem_addr) {
                i = i->next;
                continue;
            }
            IrValue *new_val = st->operands[0];
            if (!new_val || new_val->is_addr || new_val->own != IR_OWNED ||
                new_val->ty != elem_addr->ty) {
                i = i->next;
                continue;
            }
            IrInst *ea = st->next;
            if (!ea || ea->op != IR_END_APPLY_OP || ea->operand_count != 1 ||
                ea->operands[0] != tok || !ea->next) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = elem_addr->ty;
            if (!elem_ty || ty_is(elem_ty, TY_EXIST)) { i = i->next; continue; }
            const TlInfo *ei = tl_info(m->cx, elem_ty, f->generics);
            if (!ei || !ei->is.known || !ei->fixed || ei->is.address_only ||
                ei->is.trivial || !ei->is.copyable) {
                i = i->next;
                continue;
            }
            ArcArrChain ch = {0};
            if (!arc_resolve_arr_chain(m->cx, f->generics, arr_ad->ty, idx_val->ty, &ch)) {
                i = i->next;
                continue;
            }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc,
                     .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = arc_split_block(&b, bb, ea->next);
            IrBlock *uniq_bb = irb_block(&b);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;
            arc_place_after(f, bb, uniq_bb);
            arc_place_after(f, uniq_bb, fast_bb);
            arc_place_after(f, fast_bb, cont_bb);

            arc_detach_inst(i);
            arc_detach_inst(st);
            arc_detach_inst(ea);

            /* Check native contiguous non-null storage in bb. */
            irb_at(&b, bb);
            IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_ad, 1,
                                       &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                       &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                       &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                       NULL, NULL, 0)->results[0];
            IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                       &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                       &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, uniq_bb);

            /* Check uniqueness of the non-null native storage. */
            irb_at(&b, uniq_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrFunc *uq_fn = arc_get_or_make_uniq_native_fn(m);
            IrValue *is_uniq = NULL;
            if (uq_fn) {
                IrValue *uq_ref = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                           &(IrAttrs){.func = uq_fn}, NULL, 0)->results[0];
                is_uniq = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){uq_ref, base_p}, 2,
                                   NULL, NULL, 0)->results[0];
            } else {
                IrValue *nat_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                           &(IrAttrs){.ty = no_ty}, NULL, 0)->results[0];
                is_uniq = irb_inst(&b, IR_IS_UNIQUE_OP, &nat_ad, 1, NULL, NULL, 0)->results[0];
            }
            irb_cond_br(&b, is_uniq, fast_bb, slow_bb);

            /* fast_bb: direct bounds-checked store [assign] into storage. */
            irb_at(&b, fast_bb);
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){base_p, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                      &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
            IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")},
                                    &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                        (IrValue *const[]){base_p, off32}, 2, NULL, NULL, 0)->results[0];
            IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP,
                                        (IrValue *const[]){data_ad, idx_w}, 2, NULL, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){new_val, elem_ad}, 2,
                           &(IrAttrs){.flags = IR_F_ASSIGN}, NULL, 0);
            irb_br(&b, cont_bb, NULL, 0);

            /* slow_bb: run original coroutine modify verbatim. */
            i->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            arc_append_inst(slow_bb, i);
            arc_append_inst(slow_bb, st);
            arc_append_inst(slow_bb, ea);
            irb_br(&b, cont_bb, NULL, 0);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool arc_is_zero_bit_optional_class(OneCx *cx, const GenSig *gens,
                                           const Ty *t, const Dcl **empty_decl_out) {
    if (!cx || !t || !ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_ENUM)
        return false;
    if (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_SELF | TY_HAS_OPAQUE | TY_HAS_OPENED))
        return false;
    const TlInfo *info = tl_info(cx, t, gens);
    if (!info || !info->is.known || !info->fixed || info->size != 8 ||
        info->is.address_only || info->is.trivial || !info->is.copyable)
        return false;
    const TlEnum *en = tl_enum(cx, t, gens);
    if (!en || en->open || en->case_count != 2) return false;
    const TlCase *pcase = NULL, *ecase = NULL;
    for (uint32_t k = 0; k < 2; k++) {
        if (en->cases[k].payload) pcase = &en->cases[k];
        else ecase = &en->cases[k];
    }
    if (!pcase || !ecase || pcase->tag != 0 || pcase->bit_count != 0) return false;
    if (ecase->bit_count != 1) return false;
    const TlBits *b = &ecase->bits[0];
    if (b->offset != 0 || b->size != 8 || b->mask != UINT64_MAX || b->value != 0)
        return false;
    const Ty *pt = pcase->payload;
    if (!pt || !ty_is(pt, TY_NOMINAL) || ty_decl(pt)->kind != DCL_CLASS) return false;
    const Dcl *pd = ty_decl(pt);
    if (dcl_foreign(cx, pd) || dcl_reach(cx, pd) == DCL_OBJC) return false;
    if (empty_decl_out) *empty_decl_out = ecase->decl;
    return true;
}

static bool arc_parse_swift_int_const(const IrValue *v, uint64_t *out) {
    if (!v || !v->def) return false;
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
        v = v->def->operands[0];
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView sv = v->def->at.text;
    if (!sv.ptr || !sv.len || sv.len > 10) return false;
    uint64_t val = 0;
    for (uint32_t k = 0; k < sv.len; k++) {
        char c = sv.ptr[k];
        if (c < '0' || c > '9') return false;
        val = val * 10u + (uint64_t)(c - '0');
    }
    if (out) *out = val;
    return true;
}

static bool arc_val_addr_is_known_nil(const IrInst *before, const IrValue *val_ad,
                                      const Dcl *empty_decl) {
    if (!val_ad || !val_ad->is_addr || !val_ad->def ||
        val_ad->def->op != IR_ALLOC_STACK_OP)
        return false;
    for (const IrInst *it = before->prev; it; it = it->prev) {
        if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == val_ad) {
            const IrValue *sv = it->operands[0];
            return sv && sv->def && sv->def->op == IR_ENUM_OP &&
                   sv->def->operand_count == 0 && sv->def->at.decl == empty_decl;
        }
        if (it->op == IR_INJECT_ENUM_ADDR_OP && it->operand_count == 1 &&
            it->operands[0] == val_ad) {
            return it->at.decl == empty_decl;
        }
        if (it->op == IR_ALLOC_STACK_OP && it->result_count == 1 && it->results[0] == val_ad)
            return false;
        if (inst_uses_value(it, val_ad)) return false;
    }
    return false;
}

static IrGlobal *arc_get_or_make_rep_meta_global(IrModule *m, const Ty *elem_ty) {
    if (!m || !elem_ty || !ty_is(elem_ty, TY_NOMINAL)) return NULL;
    const Dcl *d = ty_decl(elem_ty);
    if (!d) return NULL;
    char name[192];
    int n = 0;
    if (d->kind == DCL_ENUM) {
        const Ty *w = ty_wrapped(m->cx, elem_ty);
        if (!w || !ty_is(w, TY_NOMINAL) || !ty_decl(w)) return NULL;
        const Dcl *wd = ty_decl(w);
        n = wd->parent
            ? snprintf(name, sizeof name, "__one_arc_rep_opt_%.*s_%.*s_",
                       (int)wd->parent->name.len, wd->parent->name.ptr,
                       (int)wd->name.len, wd->name.ptr)
            : snprintf(name, sizeof name, "__one_arc_rep_opt_%.*s_",
                       (int)wd->name.len, wd->name.ptr);
    } else {
        return NULL;
    }
    if (n <= 0 || (size_t)n >= sizeof name) return NULL;
    return ir_cache_word(m, name);
}

static IrFunc *arc_get_or_make_alloc_obj_fn(IrModule *m) {
    static const char *const sym = "swift_allocObject";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!raw_ty || !word_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = raw_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
        {.ty = word_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy res = {.ty = raw_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 3,
        .results = &res, .result_count = 1,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

/* Fast-path `Array(repeating: nil, count: N)` ($sSa9repeating5countSayxGx_SitcfC)
 * for zero-bit Optional<Class> elements and small constant counts (1..32):
 * caches the _ContiguousArrayStorage<T> isa pointer on first call, then calls
 * swift_allocObject directly and zeroes the N pointer slots inline. */
static bool arc_lower_repeating_nil_array(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->generics != NULL) return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!word_ty || !i64_ty || !i1_ty || !rp_ty) return false;

    bool changed = false;
    uint32_t rewrites = 0;
    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (IrInst *i = bb->first; i && rewrites < 16u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP ||
                ir_own_operands(i) != i->operand_count ||
                i->operand_count != 4 || i->result_count != 1 ||
                !arc_is_array_repeating_init_call(i->operands[0]) || !i->next) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > max_blocks) break;
            IrValue *val_ad = i->operands[1];
            IrValue *cnt_val = i->operands[2];
            IrValue *res_arr = i->results[0];
            if (!val_ad || !val_ad->is_addr || !res_arr || res_arr->is_addr ||
                res_arr->own != IR_OWNED) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = val_ad->ty;
            const Dcl *empty_decl = NULL;
            if (!arc_is_zero_bit_optional_class(m->cx, f->generics, elem_ty, &empty_decl)) {
                i = i->next;
                continue;
            }
            uint64_t cnt_n = 0;
            if (!arc_parse_swift_int_const(cnt_val, &cnt_n) || cnt_n < 1 || cnt_n > 32) {
                i = i->next;
                continue;
            }
            if (!arc_val_addr_is_known_nil(i, val_ad, empty_decl)) {
                i = i->next;
                continue;
            }
            ArcArrChain ch = {0};
            if (!arc_resolve_arr_chain(m->cx, f->generics, res_arr->ty, cnt_val->ty, &ch)) {
                i = i->next;
                continue;
            }
            IrGlobal *meta_g = arc_get_or_make_rep_meta_global(m, elem_ty);
            IrFunc *alloc_fn = arc_get_or_make_alloc_obj_fn(m);
            if (!meta_g || !alloc_fn) { i = i->next; continue; }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc,
                     .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = arc_split_block(&b, bb, i->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            IrBlock *cache_bb = irb_block(&b);
            arc_place_after(f, bb, fast_bb);
            arc_place_after(f, fast_bb, cont_bb);

            IrValue *j_arr = irb_param(&b, cont_bb, res_arr->ty, false, IR_OWNED);
            replace_single_value(f, arena, res_arr, j_arr);
            arc_detach_inst(i);

            /* bb: check cached metadata pointer. */
            irb_at(&b, bb);
            IrValue *meta_ad = irb_inst(&b, IR_GLOBAL_ADDR_OP, NULL, 0,
                                        &(IrAttrs){.global = meta_g}, NULL, 0)->results[0];
            IrValue *meta_w = irb_inst(&b, IR_LOAD_OP, &meta_ad, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *zw = irb_int(&b, word_ty, 0);
            IrValue *has_meta = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){meta_w, zw}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("cmp_ne_Word")},
                                         &i1_ty, 1)->results[0];
            irb_cond_br(&b, has_meta, fast_bb, slow_bb);

            /* fast_bb: swift_allocObject + header + zero N pointer slots. */
            irb_at(&b, fast_bb);
            IrValue *meta_rp = irb_inst(&b, IR_BUILTIN_OP, &meta_w, 1,
                                        &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                        &rp_ty, 1)->results[0];
            IrValue *total_b = irb_int(&b, word_ty, (int64_t)(32u + cnt_n * 8u));
            IrValue *align_m = irb_int(&b, word_ty, 7);
            IrValue *afref = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                      &(IrAttrs){.func = alloc_fn}, NULL, 0)->results[0];
            IrValue *obj_rp = irb_inst(&b, IR_APPLY_OP,
                                       (IrValue *const[]){afref, meta_rp, total_b, align_m},
                                       4, NULL, NULL, 0)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){obj_rp, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_a = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                      &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){irb_int(&b, word_ty, (int64_t)cnt_n), cnt_a},
                           2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrValue *off24 = irb_int(&b, i64_ty, 24);
            IrValue *cap_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){obj_rp, off24}, 2, NULL, NULL, 0)->results[0];
            IrValue *cap_a = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cap_rp, 1,
                                      &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){irb_int(&b, word_ty, (int64_t)(cnt_n << 1)), cap_a},
                           2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            for (uint64_t k = 0; k < cnt_n; k++) {
                IrValue *off_k = irb_int(&b, i64_ty, (int64_t)(32u + k * 8u));
                IrValue *ep = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){obj_rp, off_k}, 2, NULL, NULL, 0)->results[0];
                IrValue *ea = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ep, 1,
                                       &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){zw, ea}, 2,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            }
            IrValue *obj_w = irb_inst(&b, IR_BUILTIN_OP, &obj_rp, 1,
                                      &(IrAttrs){.text = sv_from_cstr("ptrtoint_Word")},
                                      &word_ty, 1)->results[0];
            IrValue *slot = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                     &(IrAttrs){.ty = res_arr->ty}, NULL, 0)->results[0];
            IrValue *s_buf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &slot, 1,
                                      &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *s_sto = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &s_buf, 1,
                                      &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *s_raw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &s_sto, 1,
                                      &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *s_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &s_raw, 1, NULL, NULL, 0)->results[0];
            IrValue *s_wa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &s_rp, 1,
                                     &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){obj_w, s_wa}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrValue *f_arr = irb_inst(&b, IR_LOAD_OP, &slot, 1,
                                      &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &f_arr, 1);

            /* slow_bb: call original repeating:count: and cache isa if native. */
            i->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            arc_append_inst(slow_bb, i);
            IrValue *stmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                     &(IrAttrs){.ty = res_arr->ty}, NULL, 0)->results[0];
            IrValue *ssb = irb_inst(&b, IR_STORE_BORROW_OP, (IrValue *const[]){res_arr, stmp}, 2,
                                    NULL, NULL, 0)->results[0];
            IrValue *r_buf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ssb, 1,
                                      &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *r_sto = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &r_buf, 1,
                                      &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *r_raw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &r_sto, 1,
                                      &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *r_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &r_raw, 1, NULL, NULL, 0)->results[0];
            IrValue *r_ba = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &r_rp, 1,
                                     &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *s_bits = irb_inst(&b, IR_LOAD_OP, &r_ba, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_END_BORROW_OP, &ssb, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &stmp, 1, NULL, NULL, 0);
            IrValue *s_zero = irb_int(&b, i64_ty, 0);
            IrValue *s_tagm = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *s_msk = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s_bits, s_tagm}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *s_isnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s_msk, s_zero}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                        &i1_ty, 1)->results[0];
            IrValue *s_nz = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s_bits, s_zero}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                     &i1_ty, 1)->results[0];
            IrValue *s_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s_isnat, s_nz}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int1")},
                                     &i1_ty, 1)->results[0];
            irb_cond_br(&b, s_ok, cache_bb, cont_bb);
            /* Patch else-edge argument to cont_bb. */
            {
                IrInst *cb = slow_bb->last;
                IrValue *ops[2] = {s_ok, res_arr};
                IrSucc sc[2] = {
                    {.block = cache_bb, .first = 1, .count = 0},
                    {.block = cont_bb, .first = 1, .count = 1},
                };
                ir_remove(cb);
                irb_at(&b, slow_bb);
                (void)irb_inst(&b, IR_COND_BR_OP, ops, 2,
                               &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
            }
            irb_at(&b, cache_bb);
            IrValue *s_ptrm = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *s_pi = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s_bits, s_ptrm}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                     &i64_ty, 1)->results[0];
            IrValue *s_bp = irb_inst(&b, IR_BUILTIN_OP, &s_pi, 1,
                                     &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                     &rp_ty, 1)->results[0];
            IrValue *isa_a = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &s_bp, 1,
                                      &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            IrValue *isa_w = irb_inst(&b, IR_LOAD_OP, &isa_a, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){isa_w, meta_ad}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&b, cont_bb, &res_arr, 1);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool arc_is_native_class_or_opt(OneCx *cx, const GenSig *gens, const Ty *t) {
    if (!cx || !t) return false;
    const Ty *w = ty_wrapped(cx, t);
    if (w) return arc_is_zero_bit_optional_class(cx, gens, t, NULL);
    if (!ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_CLASS) return false;
    const Dcl *d = ty_decl(t);
    return !dcl_foreign(cx, d) && dcl_reach(cx, d) != DCL_OBJC;
}

static bool arc_is_read_of_obj_field(const IrValue *addr, const bool *in_chain, uint32_t vc) {
    const IrValue *u = unwrap_addr(addr);
    if (!u || !u->def || u->def->op != IR_REF_ELEMENT_ADDR_OP ||
        u->def->operand_count != 1)
        return false;
    const IrValue *obj = unwrap_obj(u->def->operands[0]);
    return obj && obj->id < vc && in_chain[obj->id];
}

static bool arc_ro_op_allowed_call(const IrInst *i) {
    switch (i->op) {
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_LOAD_OP:
    case IR_LOAD_BORROW_OP:
    case IR_STORE_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_REF_ELEMENT_ADDR_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
        return true;
    default:
        return !arc_may_call_non_access(i);
    }
}

/* For strictly read-only functions (no calls, no heap writes, no escaping
 * stores, trivial return) that traverse a @guaranteed native class /
 * Optional<Class> root, borrow every link along the traversal chain instead of
 * retaining/releasing each node on every loop step. Because nothing in the
 * function can mutate any field or release any object reachable from the
 * @guaranteed root, every visited node remains strongly kept alive by the
 * caller for the entire call. */
static bool arc_borrow_readonly_traversal(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || !f->blocks.count || !f->value_count || f->value_count > 4096)
        return false;
    if (keep_dbg(m) && f->scopes.count != 0) return false;
    if (!f->sig || f->sig->error || f->sig->async || f->sig->coro != IR_CORO_NONE)
        return false;

    uint32_t vc = f->value_count;
    const IrBlock *entry = f->blocks.items[0];
    bool *in_chain = ONE_NEW_N(arena, bool, vc);
    bool *zero_enum = ONE_NEW_N(arena, bool, vc);
    bool *chain_slot = ONE_NEW_N(arena, bool, vc);
    bool has_seed = false;
    for (uint32_t p = 0; p < entry->params.count; p++) {
        const IrValue *pv = entry->params.items[p];
        if (pv && !pv->is_addr && pv->own == IR_GUARANTEED &&
            pv->id < vc && arc_is_native_class_or_opt(m->cx, f->generics, pv->ty)) {
            in_chain[pv->id] = true;
            has_seed = true;
        }
    }
    if (!has_seed) return false;

    /* 1. Verify entire function is strictly read-only on the heap and returns trivial. */
    bool any_non_triv_op = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!arc_ro_op_allowed_call(i) || ir_may_suspend(i) || ir_may_yield(i))
                return false;
            switch (i->op) {
            case IR_IS_UNIQUE_OP:
            case IR_COPY_ADDR_OP:
            case IR_ALLOC_REF_OP:
            case IR_ALLOC_REF_DYNAMIC_OP:
            case IR_ALLOC_BOX_OP:
            case IR_DEALLOC_BOX_OP:
            case IR_DEALLOC_REF_OP:
            case IR_RELEASE_VALUE_OP:
            case IR_RETAIN_VALUE_OP:
            case IR_COND_FAIL_OP:
                return false;
            case IR_BEGIN_ACCESS_OP:
                if (i->at.number != IR_ACCESS_READ) {
                    const IrValue *sr = i->operand_count == 1 ? slot_root_of(i->operands[0]) : NULL;
                    if (!sr || !is_nonescaping_slot_allow_dyn(f, sr))
                        return false;
                }
                break;
            case IR_STORE_OP: {
                if (i->operand_count != 2) return false;
                const IrValue *sr = slot_root_of(i->operands[1]);
                if (!sr || !is_nonescaping_slot_allow_dyn(f, sr)) return false;
                if (!(i->at.flags & IR_F_TRIVIAL) && sr->id < vc) {
                    if (!arc_is_native_class_or_opt(m->cx, f->generics, sr->ty))
                        return false;
                    chain_slot[sr->id] = true;
                }
                break;
            }
            case IR_DESTROY_ADDR_OP: {
                if (i->operand_count != 1) return false;
                const IrValue *sr = slot_root_of(i->operands[0]);
                if (!sr || !is_nonescaping_slot_allow_dyn(f, sr) ||
                    !arc_is_native_class_or_opt(m->cx, f->generics, sr->ty))
                    return false;
                break;
            }
            case IR_LOAD_OP:
                if (i->result_count != 1 || i->operand_count != 1) return false;
                if (!(i->at.flags & IR_F_TRIVIAL)) {
                    if (!arc_is_native_class_or_opt(m->cx, f->generics, i->results[0]->ty))
                        return false;
                    any_non_triv_op = true;
                }
                break;
            case IR_COPY_VALUE_OP:
                any_non_triv_op = true;
                break;
            case IR_RETURN_OP:
                if (i->operand_count > 1) return false;
                if (i->operand_count == 1) {
                    const IrValue *rv = i->operands[0];
                    TlClass tc = tl_class(m->cx, rv->ty, f->generics);
                    if (!tc.known || !tc.trivial) return false;
                }
                break;
            case IR_ENUM_OP:
                if (i->operand_count == 0 && i->result_count == 1 &&
                    i->results[0]->id < vc &&
                    arc_is_zero_bit_optional_class(m->cx, f->generics, i->results[0]->ty, NULL)) {
                    zero_enum[i->results[0]->id] = true;
                }
                break;
            default:
                break;
            }
        }
    }
    if (!any_non_triv_op) return false;

    /* 2. Reject any non-trivial local slot that receives a non-chain value. */
    ir_preds(f);
    for (uint32_t iter = 0; iter < 16; iter++) {
        bool ch = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if ((i->op == IR_COPY_VALUE_OP || i->op == IR_MOVE_VALUE_OP ||
                     i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                    i->operand_count == 1 && i->result_count == 1 &&
                    i->operands[0]->id < vc && i->results[0]->id < vc) {
                    if (in_chain[i->operands[0]->id] && !in_chain[i->results[0]->id]) {
                        in_chain[i->results[0]->id] = true;
                        ch = true;
                    }
                } else if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) &&
                           i->operand_count == 1 && i->result_count == 1 &&
                           i->results[0]->id < vc && !(i->at.flags & IR_F_TRIVIAL)) {
                    const IrValue *sr = slot_root_of(i->operands[0]);
                    bool ok_src = (sr && sr->id < vc && chain_slot[sr->id]) ||
                                  arc_is_read_of_obj_field(i->operands[0], in_chain, vc);
                    if (ok_src && !in_chain[i->results[0]->id]) {
                        in_chain[i->results[0]->id] = true;
                        ch = true;
                    }
                } else if (i->op == IR_SWITCH_ENUM_OP && i->operand_count == 1 &&
                           i->operands[0]->id < vc && in_chain[i->operands[0]->id]) {
                    for (uint32_t s = 0; s < i->at.succ_count; s++) {
                        const IrBlock *sb = i->at.succs[s].block;
                        for (uint32_t p = 0; p < sb->params.count; p++) {
                            const IrValue *pv = sb->params.items[p];
                            if (pv && pv->id < vc &&
                                arc_is_native_class_or_opt(m->cx, f->generics, pv->ty) &&
                                !in_chain[pv->id]) {
                                in_chain[pv->id] = true;
                                ch = true;
                            }
                        }
                    }
                }
            }
        }
        /* Propagate across br / cond_br to block params where ALL preds agree. */
        for (uint32_t b = 1; b < f->blocks.count; b++) {
            const IrBlock *bb = f->blocks.items[b];
            if (!bb->preds.count) continue;
            for (uint32_t p = 0; p < bb->params.count; p++) {
                const IrValue *pv = bb->params.items[p];
                if (!pv || pv->id >= vc || in_chain[pv->id]) continue;
                if (!arc_is_native_class_or_opt(m->cx, f->generics, pv->ty)) continue;
                bool all_ok = true;
                bool saw_edge = false;
                for (uint32_t pr = 0; pr < bb->preds.count && all_ok; pr++) {
                    const IrInst *term = bb->preds.items[pr]->last;
                    if (!term) { all_ok = false; break; }
                    for (uint32_t s = 0; s < term->at.succ_count; s++) {
                        if (term->at.succs[s].block != bb) continue;
                        saw_edge = true;
                        if (p >= term->at.succs[s].count) { all_ok = false; break; }
                        const IrValue *arg = term->operands[term->at.succs[s].first + p];
                        if (!arg || arg->id >= vc || (!in_chain[arg->id] && !zero_enum[arg->id])) {
                            all_ok = false;
                            break;
                        }
                    }
                }
                if (saw_edge && all_ok) {
                    in_chain[pv->id] = true;
                    ch = true;
                }
            }
        }
        if (!ch) break;
    }

    /* 3. Verify every store to a chain_slot stores an in_chain or zero_enum value,
     * and every use of every owned in_chain value is strictly non-escaping. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_DESTROY_VALUE_OP &&
                (i->operand_count != 1 || !i->operands[0] ||
                 i->operands[0]->id >= vc || !in_chain[i->operands[0]->id])) {
                return false;
            }
            if (i->op == IR_DESTROY_ADDR_OP) {
                const IrValue *sr = i->operand_count == 1 ? slot_root_of(i->operands[0]) : NULL;
                if (!sr || sr->id >= vc || !chain_slot[sr->id]) return false;
            }
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                const IrValue *sr = slot_root_of(i->operands[1]);
                if (sr && sr->id < vc && chain_slot[sr->id]) {
                    const IrValue *sv = i->operands[0];
                    if (!sv || sv->id >= vc || (!in_chain[sv->id] && !zero_enum[sv->id]))
                        return false;
                }
            }
            if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) &&
                i->operand_count == 1 && i->result_count == 1 &&
                !(i->at.flags & IR_F_TRIVIAL) && i->results[0]->id < vc &&
                !in_chain[i->results[0]->id]) {
                return false;
            }
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op || op->id >= vc || !in_chain[op->id]) continue;
                switch (i->op) {
                case IR_REF_ELEMENT_ADDR_OP:
                case IR_COPY_VALUE_OP:
                case IR_MOVE_VALUE_OP:
                case IR_BEGIN_BORROW_OP:
                case IR_END_BORROW_OP:
                case IR_UNCHECKED_OWNERSHIP_OP:
                case IR_DESTROY_VALUE_OP:
                case IR_SWITCH_ENUM_OP:
                case IR_DEBUG_VALUE_OP:
                case IR_FIX_LIFETIME_OP:
                    break;
                case IR_STORE_OP:
                    if (k != 0) return false;
                    break;
                case IR_BR_OP:
                case IR_COND_BR_OP: {
                    bool ok_edge = false;
                    for (uint32_t s = 0; s < i->at.succ_count; s++) {
                        const IrSucc *sc = &i->at.succs[s];
                        if (k >= sc->first && k < sc->first + sc->count) {
                            uint32_t pi = k - sc->first;
                            if (pi < sc->block->params.count &&
                                sc->block->params.items[pi]->id < vc &&
                                in_chain[sc->block->params.items[pi]->id]) {
                                ok_edge = true;
                            }
                        }
                    }
                    if (!ok_edge) return false;
                    break;
                }
                default:
                    return false;
                }
            }
        }
    }

    /* 4. Rewrite: borrow every node in the chain with zero retain/release. */
    bool changed = false;
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (uint32_t p = 0; p < bb->params.count; p++) {
            IrValue *pv = bb->params.items[p];
            if (pv && pv->id < vc && in_chain[pv->id] && pv->own == IR_OWNED) {
                pv->own = IR_GUARANTEED;
                changed = true;
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; ) {
            IrInst *nx = i->next;
            if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 &&
                i->operands[0]->id < vc && in_chain[i->operands[0]->id]) {
                ir_remove(i);
                changed = true;
            } else if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1) {
                const IrValue *sr = slot_root_of(i->operands[0]);
                if (sr && sr->id < vc && chain_slot[sr->id]) {
                    ir_remove(i);
                    changed = true;
                }
            }
            i = nx;
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; ) {
            IrInst *nx = i->next;
            if (i->op == IR_COPY_VALUE_OP && i->operand_count == 1 && i->result_count == 1 &&
                i->operands[0]->id < vc && in_chain[i->operands[0]->id] &&
                i->results[0]->id < vc && in_chain[i->results[0]->id]) {
                replace_single_value(f, arena, i->results[0], i->operands[0]);
                ir_remove(i);
                changed = true;
            } else if (i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
                       !(i->at.flags & IR_F_TRIVIAL) &&
                       i->results[0]->id < vc && in_chain[i->results[0]->id]) {
                IrInst *lb = ir_insert_before(i, IR_LOAD_BORROW_OP, &i->operands[0], 1,
                                              NULL, NULL, 0);
                if (lb && lb->result_count == 1) {
                    /* The link remains alive via the guaranteed root. End
                     * the local address borrow before its access closes or
                     * the traversal overwrites the stack cursor. */
                    IrInst *link = ir_insert_before(i, IR_UNCHECKED_OWNERSHIP_OP,
                        lb->results, 1, &(IrAttrs){.number = IR_GUARANTEED}, NULL, 0);
                    ir_insert_before(i, IR_END_BORROW_OP, lb->results, 1, NULL, NULL, 0);
                    replace_single_value(f, arena, i->results[0], link->results[0]);
                    ir_remove(i);
                    changed = true;
                }
            } else if (i->op == IR_STORE_OP && i->operand_count == 2) {
                const IrValue *sr = slot_root_of(i->operands[1]);
                if (sr && sr->id < vc && chain_slot[sr->id]) {
                    if (i->at.flags & IR_F_ASSIGN) {
                        i->at.flags = (i->at.flags & ~IR_F_ASSIGN) | IR_F_INIT;
                        changed = true;
                    }
                    if (i->operands[0]->own == IR_GUARANTEED) {
                        IrInst *u = ir_insert_before(i, IR_UNCHECKED_OWNERSHIP_OP,
                                                     &i->operands[0], 1,
                                                     &(IrAttrs){.number = IR_OWNED}, NULL, 0);
                        if (u && u->result_count == 1) {
                            i->operands[0]->uses--;
                            i->operands[0] = u->results[0];
                            u->results[0]->uses++;
                            changed = true;
                        }
                    }
                }
            }
            i = nx;
        }
    }
    return changed;
}

static bool arc_class_release_is_nonreentrant(OneCx *cx, const GenSig *gens, const Ty *t,
                                              const Dcl **seen, uint32_t *nseen, int depth) {
    if (!cx || !t || depth > 8 || ty_is_dependent(t)) return false;
    const TlInfo *info = tl_info(cx, t, gens);
    if (!info || !info->is.known || !info->fixed || info->is.address_only) return false;
    if (info->is.trivial) return true;
    const Ty *w = ty_wrapped(cx, t);
    if (w) return arc_class_release_is_nonreentrant(cx, gens, w, seen, nseen, depth + 1);
    if (!ty_is(t, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(t);
    if (!d) return false;
    if (d->kind == DCL_STRUCT && d->parent && sv_eq_cstr(d->parent->name, "Swift") &&
        (sv_eq_cstr(d->name, "Array") || sv_eq_cstr(d->name, "ContiguousArray") ||
         sv_eq_cstr(d->name, "ArraySlice") || sv_eq_cstr(d->name, "_ContiguousArrayBuffer") ||
         sv_eq_cstr(d->name, "_ArrayBuffer") || sv_eq_cstr(d->name, "Dictionary") ||
         sv_eq_cstr(d->name, "Set"))) {
        if (!t->as.nominal.args || !t->as.nominal.arg_count) return false;
        for (uint32_t k = 0; k < t->as.nominal.arg_count; k++) {
            if (!arc_class_release_is_nonreentrant(cx, gens, t->as.nominal.args[k],
                                                   seen, nseen, depth + 1))
                return false;
        }
        return true;
    }
    if (d->kind != DCL_CLASS || !(d->flags & DCL_F_FINAL)) return false;
    if (dcl_foreign(cx, d) || dcl_reach(cx, d) == DCL_OBJC) return false;
    for (uint32_t k = 0; k < *nseen; k++) {
        if (seen[k] == d) return true;
    }
    if (*nseen >= 16) return false;
    seen[(*nseen)++] = d;
    if (class_has_custom_deinit(cx, t)) return false;
    DclList fields = {0};
    if (!dcl_fields(cx, d, &fields)) return false;
    for (uint32_t k = 0; k < fields.count; k++) {
        const Ty *ft = ty_of_member(cx, t, fields.items[k], gens);
        if (!ft || !arc_class_release_is_nonreentrant(cx, gens, ft, seen, nseen, depth + 1))
            return false;
    }
    return true;
}

static bool arc_is_cand_final_class(OneCx *cx, const GenSig *gens, const Ty *t,
                                    const Dcl **decl_out) {
    if (!cx || !t || !ty_is(t, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(t);
    if (!d || d->kind != DCL_CLASS || !(d->flags & DCL_F_FINAL)) return false;
    if (d->access > DCL_INTERNAL) return false;
    if (dcl_foreign(cx, d) || dcl_reach(cx, d) == DCL_OBJC) return false;
    if (class_has_custom_deinit(cx, t)) return false;
    const Dcl *seen[16];
    uint32_t nseen = 0;
    if (!arc_class_release_is_nonreentrant(cx, gens, t, seen, &nseen, 0)) return false;
    if (decl_out) *decl_out = d;
    return true;
}

static bool arc_ty_mentions_decl(OneCx *cx, const Ty *t, const Dcl *target, int depth) {
    if (!t || !target || depth > 8) return false;
    if (ty_is(t, TY_NOMINAL)) {
        if (ty_decl(t) == target) return true;
        for (uint32_t k = 0; k < t->as.nominal.arg_count; k++) {
            if (arc_ty_mentions_decl(cx, t->as.nominal.args[k], target, depth + 1))
                return true;
        }
        return false;
    }
    const Ty *w = ty_wrapped(cx, t);
    if (w) return arc_ty_mentions_decl(cx, w, target, depth + 1);
    if (t->kind == TY_TUPLE) {
        for (uint32_t k = 0; k < t->as.tuple.count; k++) {
            if (arc_ty_mentions_decl(cx, t->as.tuple.elems[k].type, target, depth + 1))
                return true;
        }
    }
    if (t->kind == TY_LFUNC && t->as.lfunc) {
        for (uint32_t k = 0; k < t->as.lfunc->param_count; k++) {
            if (arc_ty_mentions_decl(cx, t->as.lfunc->params[k].ty, target, depth + 1))
                return true;
        }
        for (uint32_t k = 0; k < t->as.lfunc->result_count; k++) {
            if (arc_ty_mentions_decl(cx, t->as.lfunc->results[k].ty, target, depth + 1))
                return true;
        }
    }
    return false;
}

static bool arc_is_safe_runtime_decl_for_class(const IrFunc *fn) {
    if (!fn || !fn->symbol) return false;
    const char *s = fn->symbol;
    return strcmp(s, "swift_allocObject") == 0 ||
           strcmp(s, "swift_retain") == 0 ||
           strcmp(s, "swift_retain_n") == 0 ||
           strcmp(s, "swift_release") == 0 ||
           strcmp(s, "swift_release_n") == 0 ||
           strcmp(s, "swift_bridgeObjectRetain") == 0 ||
           strcmp(s, "swift_bridgeObjectRelease") == 0 ||
           strcmp(s, "swift_deallocClassInstance") == 0 ||
           strcmp(s, "swift_deallocObject") == 0 ||
           strcmp(s, "swift_isUniquelyReferenced_nonNull_native") == 0 ||
           strcmp(s, "swift_isUniquelyReferenced_nonNull_bridgeObject") == 0 ||
           strcmp(s, "swift_isUniquelyReferenced_native") == 0 ||
           strcmp(s, "swift_isClassOrObjCExistentialType") == 0 ||
           strcmp(s, "_swift_isClassOrObjCExistentialType") == 0 ||
           strcmp(s, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 0 ||
           strcmp(s, "swift_beginAccess") == 0 ||
           strcmp(s, "swift_endAccess") == 0;
}

static bool arc_is_unused_vm_accessor(const IrModule *m, const IrFunc *g) {
    if (!g || !g->symbol) return false;
    size_t len = strlen(g->symbol);
    if (len < 3 || g->symbol[len - 2] != 'v' || g->symbol[len - 1] != 'M') return false;
    if (g->decl && g->decl->access >= DCL_PUBLIC) return false;
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        const IrFunc *h = m->funcs.items[fi];
        if (!h || h == g || h->is_declaration) continue;
        for (uint32_t b = 0; b < h->blocks.count; b++) {
            for (const IrInst *i = h->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_FUNCTION_REF_OP && i->at.func == g) return false;
                if (i->op == IR_CLASS_METHOD_OP && i->at.decl && g->decl && i->at.decl == g->decl)
                    return false;
            }
        }
    }
    return true;
}

static bool arc_ty_is_nonreentrant_for_cands(OneCx *cx, const GenSig *gens, const Ty *t,
                                             const Dcl *const *cands, const bool *ok_cand,
                                             uint32_t nc, int depth) {
    if (!cx || !t || depth > 8) return false;
    if (!ty_is_dependent(t)) {
        const Dcl *seen[16];
        uint32_t nseen = 0;
        if (arc_class_release_is_nonreentrant(cx, gens, t, seen, &nseen, 0))
            return true;
    }
    const Ty *w = ty_wrapped(cx, t);
    if (w) return arc_ty_is_nonreentrant_for_cands(cx, gens, w, cands, ok_cand, nc, depth + 1);
    for (uint32_t k = 0; k < nc; k++) {
        if (ok_cand[k] && ty_is(t, TY_NOMINAL) && ty_decl(t) == cands[k])
            return true;
    }
    return false;
}

static bool arc_is_prim_swift_int(const Ty *t) {
    if (!t || !ty_is(t, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(t);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift"))
        return false;
    return sv_eq_cstr(d->name, "Int") || sv_eq_cstr(d->name, "UInt") ||
           sv_eq_cstr(d->name, "Int8") || sv_eq_cstr(d->name, "UInt8") ||
           sv_eq_cstr(d->name, "Int16") || sv_eq_cstr(d->name, "UInt16") ||
           sv_eq_cstr(d->name, "Int32") || sv_eq_cstr(d->name, "UInt32") ||
           sv_eq_cstr(d->name, "Int64") || sv_eq_cstr(d->name, "UInt64");
}

static bool arc_sym_eq_or_spec(const char *s, const char *base) {
    size_t n = strlen(base);
    return strncmp(s, base, n) == 0 &&
           (s[n] == '\0' || strncmp(s + n, "__ipo_", 6) == 0);
}

static bool arc_is_swift_stdlib_decl(OneCx *cx, const Dcl *d) {
    if (!cx || !d || !d->image) return false;
    const Dcl *array = dcl_known(cx, DCL_K_ARRAY);
    return array && dcl_module_of(d) == dcl_module_of(array);
}

static bool arc_is_safe_swift_collection_ty(OneCx *cx, const Ty *t) {
    if (!t || !ty_is(t, TY_NOMINAL)) return false;
    const Dcl *cd = ty_decl(t);
    if (!cd || cd->kind != DCL_STRUCT || !arc_is_swift_stdlib_decl(cx, cd)) return false;
    if (sv_eq_cstr(cd->name, "Array") ||
        sv_eq_cstr(cd->name, "ContiguousArray") ||
        sv_eq_cstr(cd->name, "ArraySlice") ||
        sv_eq_cstr(cd->name, "EmptyCollection"))
        return true;
    /* Stdlib Dictionary<K, V>.Values / Iterator when K is a primitive Swift integer. */
    if ((sv_eq_cstr(cd->name, "Values") || sv_eq_cstr(cd->name, "Iterator")) &&
        t->as.nominal.arg_count == 2 &&
        arc_is_prim_swift_int(t->as.nominal.args[0]) &&
        t->as.nominal.args[1] && ty_is(t->as.nominal.args[1], TY_NOMINAL)) {
        return true;
    }
    /* Stdlib IndexingIterator<Array<T>> / IndexingIterator<ArraySlice<T>>. */
    if (sv_eq_cstr(cd->name, "IndexingIterator") && t->as.nominal.arg_count == 1) {
        return arc_is_safe_swift_collection_ty(cx, t->as.nominal.args[0]);
    }
    return false;
}

static bool arc_is_safe_std_call_for_class(OneCx *cx, const GenSig *gens, const IrInst *ins,
                                           const IrValue *ba_tok,
                                           const Dcl *const *cands, const bool *ok_cand,
                                           uint32_t nc) {
    if (!ins || ins->op != IR_APPLY_OP || ins->operand_count < 1 ||
        !ins->operands[0] || !ins->operands[0]->def ||
        ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *s = ins->operands[0]->def->at.func->symbol;
    /* Dictionary.init(dictionaryLiteral:) with primitive integer key. */
    if (arc_sym_eq_or_spec(s, "$sSD17dictionaryLiteralSDyxq_Gx_q_td_tcfC")) {
        return ins->result_count == 1 && ins->results[0] &&
               ty_is(ins->results[0]->ty, TY_NOMINAL) &&
               ins->results[0]->ty->as.nominal.arg_count == 2 &&
               arc_is_prim_swift_int(ins->results[0]->ty->as.nominal.args[0]);
    }
    /* Array / Dictionary mutations whose element/value type is non-reentrant. */
    bool is_arr_mut =
        arc_sym_eq_or_spec(s, "$sSa6appendyyxnF") ||
        arc_sym_eq_or_spec(s, "$sSa6insert_2atyxn_SitF") ||
        arc_sym_eq_or_spec(s, "$sSmsSKRzrlE10removeLast7ElementSTQzyF") ||
        arc_sym_eq_or_spec(s, "$sSmsSKRzrlE10removeLastyySiF") ||
        arc_sym_eq_or_spec(s, "$sSmsE11removeFirstyySiF") ||
        arc_sym_eq_or_spec(s, "$sSmsE14removeSubrangeyySny5IndexQzGF") ||
        arc_sym_eq_or_spec(s, "$sSmsSkRzrlE11removeFirstyySiF") ||
        arc_sym_eq_or_spec(s, "$sSmsSkRzrlE11removeFirst7ElementSTQzyF") ||
        arc_sym_eq_or_spec(s, "$sSa10removeLastyySiF") ||
        arc_sym_eq_or_spec(s, "$sSa11removeFirstyySiF") ||
        arc_sym_eq_or_spec(s, "$sSa10removeLastxyF") ||
        arc_sym_eq_or_spec(s, "$sSa11removeFirstxyF");
    if (is_arr_mut && ins->operand_count >= 2) {
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        if (arr && arr->ty && ty_is(arr->ty, TY_NOMINAL) &&
            arc_is_swift_stdlib_decl(cx, ty_decl(arr->ty)) &&
            arr->ty->as.nominal.arg_count == 1 &&
            (arr == ba_tok ||
             arc_ty_is_nonreentrant_for_cands(cx, gens, arr->ty->as.nominal.args[0],
                                              cands, ok_cand, nc, 0)))
            return true;
    }
    bool is_dict_mut =
        arc_sym_eq_or_spec(s, "$sSDyq_Sgxcis") ||
        arc_sym_eq_or_spec(s, "$sSD11removeValue6forKeyq_Sgx_tF");
    if (is_dict_mut && ins->operand_count >= 2) {
        const IrValue *dict = ins->operands[ins->operand_count - 1];
        if (dict && dict->ty && ty_is(dict->ty, TY_NOMINAL) &&
            arc_is_swift_stdlib_decl(cx, ty_decl(dict->ty)) &&
            dict->ty->as.nominal.arg_count == 2 &&
            arc_is_prim_swift_int(dict->ty->as.nominal.args[0]) &&
            arc_ty_is_nonreentrant_for_cands(cx, gens, dict->ty->as.nominal.args[1],
                                             cands, ok_cand, nc, 0))
            return true;
    }
    if ((strncmp(s, "__rapidc_dict_try_set_", 22) == 0 ||
         strncmp(s, "__rapidc_dict_try_update_at_", 28) == 0) &&
        ba_tok && ba_tok->ty && ty_is(ba_tok->ty, TY_NOMINAL) &&
        arc_is_swift_stdlib_decl(cx, ty_decl(ba_tok->ty)) &&
        ba_tok->ty->as.nominal.arg_count == 2 &&
        arc_is_prim_swift_int(ba_tok->ty->as.nominal.args[0]) &&
        arc_ty_is_nonreentrant_for_cands(cx, gens, ba_tok->ty->as.nominal.args[1],
                                         cands, ok_cand, nc, 0)) {
        return true;
    }
    if (strncmp(s, "__rapidc_arr_append_grow_", 25) == 0 && ins->operand_count >= 3) {
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        if (arr && arr->ty && ty_is(arr->ty, TY_NOMINAL) &&
            arc_is_swift_stdlib_decl(cx, ty_decl(arr->ty)) &&
            arr->ty->as.nominal.arg_count == 1 &&
            (arr == ba_tok ||
             arc_ty_is_nonreentrant_for_cands(cx, gens, arr->ty->as.nominal.args[0],
                                              cands, ok_cand, nc, 0)))
            return true;
    }
    bool is_dict_read =
        arc_sym_eq_or_spec(s, "$sSDyq_Sgxcig") ||
        arc_sym_eq_or_spec(s, "$sSD5countSivg") ||
        arc_sym_eq_or_spec(s, "$sSD7isEmptySbvg") ||
        arc_sym_eq_or_spec(s, "$sSD6valuesSD6ValuesVyxq__Gvg") ||
        arc_sym_eq_or_spec(s, "$sSD12makeIteratorSD0B0Vyxq__GyF");
    if (is_dict_read && ins->operand_count >= 2) {
        const IrValue *dict = ins->operands[ins->operand_count - 1];
        if (dict && dict->ty && ty_is(dict->ty, TY_NOMINAL) &&
            arc_is_swift_stdlib_decl(cx, ty_decl(dict->ty)) &&
            dict->ty->as.nominal.arg_count == 2 &&
            arc_is_prim_swift_int(dict->ty->as.nominal.args[0]))
            return true;
    }
    if (arc_sym_eq_or_spec(s, "$sSD8IteratorV4nextx3key_q_5valuetSgyF") &&
        ins->operand_count >= 2) {
        return arc_is_safe_swift_collection_ty(cx, ins->operands[ins->operand_count - 1]->ty);
    }
    if (arc_sym_eq_or_spec(s, "$sSQsE2neoiySbx_xtFZ") && ins->operand_count >= 2) {
        const IrValue *lhs = ins->operands[1];
        if (lhs && lhs->ty && ty_is(lhs->ty, TY_NOMINAL)) {
            const Dcl *d = ty_decl(lhs->ty);
            if (d && arc_is_swift_stdlib_decl(cx, d) && sv_eq_cstr(d->name, "Index") &&
                lhs->ty->as.nominal.arg_count == 2 &&
                arc_is_prim_swift_int(lhs->ty->as.nominal.args[0]))
                return true;
        }
    }
    if (arc_sym_eq_or_spec(s, "$sSMsEy11SubSequenceQzqd__cSXRd__5BoundQyd__5IndexRtzluig") &&
        ins->operand_count >= 2) {
        return arc_is_safe_swift_collection_ty(cx, ins->operands[ins->operand_count - 1]->ty);
    }
    if ((arc_sym_eq_or_spec(s, "$sSlsE5first7ElementQzSgvg") ||
         arc_sym_eq_or_spec(s, "$sSlsE7isEmptySbvg") ||
         arc_sym_eq_or_spec(s, "$sSa5countSivg") ||
         arc_sym_eq_or_spec(s, "$sSa7isEmptySbvg") ||
         arc_sym_eq_or_spec(s, "$sSayxSicig") ||
         arc_sym_eq_or_spec(s, "$sSays10ArraySliceVyxGSnySiGcig") ||
         arc_sym_eq_or_spec(s, "$sSa5index_8offsetBy07limitedC0SiSgSi_S2itF") ||
         arc_sym_eq_or_spec(s, "$ss16IndexingIteratorV4next7ElementQzSgyF")) &&
        ins->operand_count >= 2) {
        const IrValue *col = ins->operands[ins->operand_count - 1];
        if (arc_is_safe_swift_collection_ty(cx, col->ty)) return true;
        if (arc_sym_eq_or_spec(s, "$sSlsE5first7ElementQzSgvg") &&
            ins->operand_count == 3 &&
            arc_is_safe_swift_collection_ty(cx, ins->operands[1]->ty))
            return true;
    }
    if (arc_sym_eq_or_spec(s, "$sSaySayxGqd__c7ElementQyd__RszSTRd__lufC") &&
        ins->operand_count >= 2) {
        return arc_is_safe_swift_collection_ty(cx, ins->operands[1]->ty);
    }
    if (arc_sym_eq_or_spec(s, "$sSa15replaceSubrange_4withySnySiG_qd__nt7ElementQyd__RszSlRd__lF") &&
        ins->operand_count >= 4) {
        const IrValue *col = ins->operands[2];
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        return arc_is_safe_swift_collection_ty(cx, col->ty) &&
               arc_is_safe_swift_collection_ty(cx, arr->ty) &&
               arr->ty->as.nominal.arg_count == 1 &&
               arc_ty_is_nonreentrant_for_cands(cx, gens, arr->ty->as.nominal.args[0],
                                                cands, ok_cand, nc, 0);
    }
    return false;
}

static bool arc_mod_scope_is_leaf(OneCx *cx, const GenSig *gens, const IrInst *ba,
                                  const Dcl *const *cands, const bool *ok_cand, uint32_t nc) {
    if (!ba || !ba->block || ba->result_count != 1 || !ba->results[0]) return false;
    const IrValue *tok = ba->results[0];
    const IrValue *active_apply_tok = NULL;
    const IrValue *active_apply_addr = NULL;

    /* Walk from ba->next through a bounded acyclic region (max 16 blocks)
     * until every path reaches IR_END_ACCESS_OP(tok). */
    const IrBlock *wl[16];
    const IrInst *start_it[16];
    const IrValue *wl_at[16];
    const IrValue *wl_aa[16];
    uint32_t wn = 0, wi = 0;
    wl[wn] = ba->block;
    start_it[wn] = ba->next;
    wl_at[wn] = NULL;
    wl_aa[wn] = NULL;
    wn++;
    uint32_t end_uses = 0;
    uint32_t other_uses = 0;
    bool multi = false;
    /* Check if single-block fast path first (no terminator hit). */
    while (wi < wn) {
        const IrInst *it = start_it[wi];
        active_apply_tok = wl_at[wi];
        active_apply_addr = wl_aa[wi];
        wi++;
        bool closed = false;
        for (; it; it = it->next) {
            if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 && it->operands[0] == tok) {
                if (active_apply_tok) return false;
                end_uses++;
                closed = true;
                break;
            }
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == tok) other_uses++;
            }
            if (it->op == IR_BEGIN_APPLY_OP && !active_apply_tok &&
                it->operand_count == 3 && it->result_count == 2 &&
                it->operands[0] && it->operands[0]->def &&
                it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                it->operands[0]->def->at.func && it->operands[0]->def->at.func->symbol &&
                arc_sym_eq_or_spec(it->operands[0]->def->at.func->symbol, "$sSayxSiciM") &&
                it->operands[2] == tok) {
                active_apply_addr = it->results[0];
                active_apply_tok = it->results[1];
                continue;
            }
            if (it->op == IR_END_APPLY_OP && active_apply_tok &&
                it->operand_count == 1 && it->operands[0] == active_apply_tok) {
                active_apply_addr = NULL;
                active_apply_tok = NULL;
                continue;
            }
            if (it->op == IR_ADDRESS_TO_POINTER_OP || it->op == IR_POINTER_TO_ADDRESS_OP ||
                it->op == IR_INDEX_ADDR_OP || it->op == IR_INDEX_RAW_POINTER_OP ||
                it->op == IR_IS_UNIQUE_OP)
                continue;
            if (it->op == IR_BR_OP || it->op == IR_COND_BR_OP || it->op == IR_SWITCH_ENUM_OP) {
                if (it->at.succ_count == 0) return false;
                multi = true;
                for (uint32_t s = 0; s < it->at.succ_count; s++) {
                    const IrBlock *dst = it->at.succs[s].block;
                    if (!dst) return false;
                    bool dup = false;
                    for (uint32_t d = 0; d < wn; d++) {
                        if (wl[d] == dst) {
                            /* Require matching coroutine state at merge points. */
                            if (wl_at[d] != active_apply_tok || wl_aa[d] != active_apply_addr)
                                return false;
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        if (wn >= 16) return false;
                        wl[wn] = dst;
                        start_it[wn] = dst->first;
                        wl_at[wn] = active_apply_tok;
                        wl_aa[wn] = active_apply_addr;
                        wn++;
                    }
                }
                closed = true;
                break;
            }
            if (it->op == IR_STORE_OP && it->operand_count == 2) {
                if (it->operands[0] == tok) return false;
                if (it->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) continue;
                if ((it->at.flags & IR_F_ASSIGN) &&
                    (it->operands[1] == tok ||
                     (active_apply_addr && it->operands[1] == active_apply_addr) ||
                     arc_ty_is_nonreentrant_for_cands(cx, gens, it->operands[0]->ty, cands, ok_cand, nc, 0)))
                    continue;
                return false;
            }
            if (it->op == IR_LOAD_OP && it->operand_count == 1) {
                if (it->at.flags & (IR_F_TRIVIAL | IR_F_TAKE | IR_F_COPY)) continue;
                return false;
            }
            if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && it->operands[0]) {
                const IrValue *dv = it->operands[0];
                bool ok_dv = arc_ty_is_nonreentrant_for_cands(cx, gens, dv->ty, cands, ok_cand, nc, 0);
                for (int d = 0; !ok_dv && d < 6 && dv && dv->def && dv->def->operand_count == 1; d++) {
                    IrOp dop = dv->def->op;
                    if (dop != IR_UNCHECKED_REF_CAST_OP && dop != IR_UPCAST_OP &&
                        dop != IR_COPY_VALUE_OP && dop != IR_MOVE_VALUE_OP &&
                        dop != IR_STRUCT_EXTRACT_OP)
                        break;
                    dv = dv->def->operands[0];
                    if (dv && arc_ty_is_nonreentrant_for_cands(cx, gens, dv->ty, cands, ok_cand, nc, 0))
                        ok_dv = true;
                }
                if (ok_dv) continue;
                return false;
            }
            if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 && it->operands[0]) {
                if (it->operands[0] == tok ||
                    arc_ty_is_nonreentrant_for_cands(cx, gens, it->operands[0]->ty, cands, ok_cand, nc, 0))
                    continue;
                return false;
            }
            if (it->op == IR_COPY_ADDR_OP && it->operand_count == 2) {
                if (it->operands[0] == tok) return false;
                if (it->at.flags & IR_F_INIT) continue;
                if (it->operands[1] &&
                    (it->operands[1] == tok ||
                     (active_apply_addr && it->operands[1] == active_apply_addr) ||
                     arc_ty_is_nonreentrant_for_cands(cx, gens, it->operands[1]->ty, cands, ok_cand, nc, 0)))
                    continue;
                return false;
            }
            if (it->op == IR_LOAD_BORROW_OP || it->op == IR_COPY_VALUE_OP ||
                it->op == IR_MOVE_VALUE_OP || it->op == IR_UNCHECKED_REF_CAST_OP) continue;
            if (arc_is_safe_std_call_for_class(cx, gens, it, tok, cands, ok_cand, nc)) continue;
            if (!is_no_call_local_op(it)) return false;
        }
        if (!closed) return false;
    }
    (void)multi;
    if (end_uses == 0) return false;
    return end_uses + other_uses == tok->uses;
}

/* Whole-module exclusivity elimination for internal final Swift classes with
 * no custom deinit (and recursively non-reentrant stored properties): if across
 * the entire module no field address of class C is ever passed inout / escaped
 * to a call, closure, existential, public symbol, or external function, and
 * every non-read access on C is a single-block non-reentrant leaf operation,
 * then no dynamic exclusivity conflict on C is reachable and IR_F_DYNAMIC may
 * be stripped from C's field accesses. */
static void arc_check_concrete_inst_nonreentrant(OneCx *cx, const GenSig *gens, const Ty *t,
                                                 const Dcl *const *cands, bool *ok_cand,
                                                 uint32_t nc, int depth) {
    if (!cx || !t || depth > 6 || ty_is_dependent(t)) return;
    const Ty *w = ty_wrapped(cx, t);
    if (w) {
        arc_check_concrete_inst_nonreentrant(cx, gens, w, cands, ok_cand, nc, depth + 1);
        return;
    }
    if (!ty_is(t, TY_NOMINAL)) return;
    const Dcl *od = ty_decl(t);
    for (uint32_t k = 0; k < nc; k++) {
        if (ok_cand[k] && cands[k] == od) {
            const Dcl *seen[16];
            uint32_t nseen = 0;
            if (!arc_class_release_is_nonreentrant(cx, gens, t, seen, &nseen, 0))
                ok_cand[k] = false;
        }
    }
    for (uint32_t a = 0; a < t->as.nominal.arg_count; a++) {
        arc_check_concrete_inst_nonreentrant(cx, gens, t->as.nominal.args[a],
                                             cands, ok_cand, nc, depth + 1);
    }
}

static bool arc_strip_exclusive_final_class_access(IrModule *m, IrFunc *f, Arena *arena) {
    (void)arena;
    if (!m || !f || !m->cx || !m->cx->options ||
        m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (f->generics) return false;

    const Dcl *cands[8];
    bool ok_cand[8];
    uint32_t nc = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BEGIN_ACCESS_OP || !(i->at.flags & IR_F_DYNAMIC) ||
                i->operand_count != 1)
                continue;
            const IrValue *u = unwrap_addr(i->operands[0]);
            if (!u || !u->def || u->def->op != IR_REF_ELEMENT_ADDR_OP ||
                u->def->operand_count != 1)
                continue;
            const Dcl *cd = NULL;
            if (!arc_is_cand_final_class(m->cx, f->generics, u->def->operands[0]->ty, &cd))
                continue;
            bool dup = false;
            for (uint32_t k = 0; k < nc; k++) {
                if (cands[k] == cd) { dup = true; break; }
            }
            if (!dup && nc < 8) {
                cands[nc] = cd;
                ok_cand[nc] = true;
                nc++;
            }
        }
    }
    if (!nc) return false;

    /* Disqualify if any global of public/open access mentions a candidate. */
    for (uint32_t gi = 0; gi < m->globals.count; gi++) {
        const IrGlobal *g = m->globals.items[gi];
        if (!g) continue;
        if (g->linkage == IR_PUBLIC || g->is_declaration) {
            for (uint32_t k = 0; k < nc; k++) {
                if (ok_cand[k] && arc_ty_mentions_decl(m->cx, g->ty, cands[k], 0))
                    ok_cand[k] = false;
            }
        }
    }
    /* Disqualify any candidate class that has a concrete instantiation anywhere
     * in the module whose release could be reentrant. */
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        const IrFunc *g = m->funcs.items[fi];
        if (!g || g->is_declaration) continue;
        if (g->sig) {
            for (uint32_t p = 0; p < g->sig->param_count; p++)
                arc_check_concrete_inst_nonreentrant(m->cx, g->generics, g->sig->params[p].ty,
                                                     cands, ok_cand, nc, 0);
            for (uint32_t r = 0; r < g->sig->result_count; r++)
                arc_check_concrete_inst_nonreentrant(m->cx, g->generics, g->sig->results[r].ty,
                                                     cands, ok_cand, nc, 0);
        }
        for (uint32_t b = 0; b < g->blocks.count; b++) {
            for (const IrInst *i = g->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_ALLOC_REF_DYNAMIC_OP || i->op == IR_METATYPE_OP) {
                    const Ty *mt = i->at.ty;
                    if (!mt && i->result_count) mt = i->results[0]->ty;
                    for (uint32_t k = 0; k < nc; k++) {
                        if (ok_cand[k] && mt && arc_ty_mentions_decl(m->cx, mt, cands[k], 0) &&
                            ty_is_dependent(mt))
                            ok_cand[k] = false;
                    }
                }
                if (i->op != IR_ALLOC_REF_OP && i->op != IR_REF_ELEMENT_ADDR_OP) continue;
                const Ty *ot = (i->op == IR_ALLOC_REF_OP && i->result_count)
                               ? i->results[0]->ty
                               : (i->operand_count ? i->operands[0]->ty : NULL);
                arc_check_concrete_inst_nonreentrant(m->cx, g->generics, ot,
                                                     cands, ok_cand, nc, 0);
            }
        }
    }

    /* Validate every defined function in the module to a fixed point so no
     * candidate survives by trusting another candidate that gets disqualified. */
    bool disq = true;
    while (disq) {
        disq = false;
        bool prev_ok[8];
        for (uint32_t k = 0; k < nc; k++) prev_ok[k] = ok_cand[k];
        for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
            const IrFunc *g = m->funcs.items[fi];
            if (!g || g->is_declaration) continue;
            if (arc_is_unused_vm_accessor(m, g)) continue;
            if (!g->spec_origin && g->linkage == IR_PUBLIC &&
                g->decl && g->decl->access >= DCL_PUBLIC && g->sig) {
                for (uint32_t k = 0; k < nc; k++) {
                    if (!ok_cand[k]) continue;
                    for (uint32_t p = 0; p < g->sig->param_count; p++) {
                        if (arc_ty_mentions_decl(m->cx, g->sig->params[p].ty, cands[k], 0))
                            ok_cand[k] = false;
                    }
                    for (uint32_t r = 0; r < g->sig->result_count; r++) {
                        if (arc_ty_mentions_decl(m->cx, g->sig->results[r].ty, cands[k], 0))
                            ok_cand[k] = false;
                    }
                }
            }
            for (uint32_t b = 0; b < g->blocks.count; b++) {
                for (const IrInst *i = g->blocks.items[b]->first; i; i = i->next) {
                    if (i->op == IR_INIT_EXISTENTIAL_REF_OP || i->op == IR_INIT_EXISTENTIAL_ADDR_OP ||
                        i->op == IR_UPCAST_OP || i->op == IR_OPEN_EXISTENTIAL_REF_OP) {
                        for (uint32_t opi = 0; opi < i->operand_count; opi++) {
                            for (uint32_t k = 0; k < nc; k++) {
                                if (ok_cand[k] && i->operands[opi] &&
                                    arc_ty_mentions_decl(m->cx, i->operands[opi]->ty, cands[k], 0))
                                    ok_cand[k] = false;
                            }
                        }
                    }
                    if (i->op == IR_REF_ELEMENT_ADDR_OP && i->operand_count == 1 &&
                        i->result_count == 1 && i->operands[0] && i->operands[0]->ty &&
                        ty_is(i->operands[0]->ty, TY_NOMINAL)) {
                        const Dcl *cd = ty_decl(i->operands[0]->ty);
                        int ci = -1;
                        for (uint32_t k = 0; k < nc; k++) {
                            if (ok_cand[k] && cands[k] == cd) { ci = (int)k; break; }
                        }
                        if (ci >= 0) {
                            const IrValue *rea = i->results[0];
                            for (uint32_t b2 = 0; b2 < g->blocks.count && ok_cand[ci]; b2++) {
                                for (const IrInst *u = g->blocks.items[b2]->first; u && ok_cand[ci]; u = u->next) {
                                    for (uint32_t uk = 0; uk < u->operand_count; uk++) {
                                        if (u->operands[uk] != rea) continue;
                                        switch (u->op) {
                                        case IR_BEGIN_ACCESS_OP:
                                            if (uk != 0) ok_cand[ci] = false;
                                            else if (u->at.number != IR_ACCESS_READ &&
                                                     !arc_mod_scope_is_leaf(m->cx, g->generics, u, cands, ok_cand, nc))
                                                ok_cand[ci] = false;
                                            break;
                                        case IR_LOAD_OP:
                                        case IR_LOAD_BORROW_OP:
                                            if (uk != 0) ok_cand[ci] = false;
                                            break;
                                        case IR_STORE_OP:
                                            if (uk != 1) ok_cand[ci] = false;
                                            break;
                                        case IR_DESTROY_ADDR_OP:
                                            if (uk != 0 || !arc_ty_is_nonreentrant_for_cands(
                                                    m->cx, g->generics, u->operands[0]->ty,
                                                    cands, ok_cand, nc, 0))
                                                ok_cand[ci] = false;
                                            break;
                                        case IR_COPY_ADDR_OP:
                                            if (!((uk == 1 && (u->at.flags & IR_F_INIT)) ||
                                                  (uk == 0 && (u->at.flags & IR_F_INIT) &&
                                                   !(u->at.flags & IR_F_TAKE))))
                                                ok_cand[ci] = false;
                                            break;
                                        case IR_DEBUG_VALUE_OP:
                                        case IR_FIX_LIFETIME_OP:
                                            break;
                                        default:
                                            ok_cand[ci] = false;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if ((i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
                         i->op == IR_BEGIN_APPLY_OP) && i->operand_count >= 1) {
                        const IrValue *cv = i->operands[0];
                        if (cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
                            cv->def->at.func && cv->def->at.func->is_declaration &&
                            !arc_is_safe_runtime_decl_for_class(cv->def->at.func) &&
                            !arc_is_safe_std_call_for_class(m->cx, g->generics, i, NULL, cands, ok_cand, nc) &&
                            !(i->op == IR_BEGIN_APPLY_OP &&
                              cv->def->at.func->symbol &&
                              arc_sym_eq_or_spec(cv->def->at.func->symbol, "$sSayxSiciM"))) {
                            for (uint32_t opi = 1; opi < i->operand_count; opi++) {
                                for (uint32_t k = 0; k < nc; k++) {
                                    if (ok_cand[k] && i->operands[opi] &&
                                        arc_ty_mentions_decl(m->cx, i->operands[opi]->ty, cands[k], 0))
                                        ok_cand[k] = false;
                                }
                            }
                            if (i->at.subs && i->at.subs->sig) {
                                for (uint32_t si = 0; si < i->at.subs->sig->param_count; si++) {
                                    for (uint32_t k = 0; k < nc; k++) {
                                        if (ok_cand[k] &&
                                            arc_ty_mentions_decl(m->cx, i->at.subs->types[si], cands[k], 0))
                                            ok_cand[k] = false;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        for (uint32_t k = 0; k < nc; k++) {
            if (prev_ok[k] && !ok_cand[k]) disq = true;
        }
    }

    bool any_ok = false;
    for (uint32_t k = 0; k < nc; k++) any_ok |= ok_cand[k];
    if (!any_ok) return false;

    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BEGIN_ACCESS_OP || !(i->at.flags & IR_F_DYNAMIC) ||
                i->operand_count != 1)
                continue;
            const IrValue *u = unwrap_addr(i->operands[0]);
            if (!u || !u->def || u->def->op != IR_REF_ELEMENT_ADDR_OP ||
                u->def->operand_count != 1 || !u->def->operands[0] ||
                !u->def->operands[0]->ty || !ty_is(u->def->operands[0]->ty, TY_NOMINAL))
                continue;
            const Dcl *cd = ty_decl(u->def->operands[0]->ty);
            for (uint32_t k = 0; k < nc; k++) {
                if (ok_cand[k] && cands[k] == cd) {
                    i->at.flags &= ~IR_F_DYNAMIC;
                    changed = true;
                    break;
                }
            }
        }
    }
    return changed;
}

static bool arc_block_only_dealloc_br(const IrBlock *bb, const IrValue *d1,
                                      const IrValue *d2, IrBlock **dst_out) {
    if (!bb || !bb->last || bb->last->op != IR_BR_OP || bb->last->at.succ_count != 1)
        return false;
    bool got1 = false, got2 = false;
    for (const IrInst *it = bb->first; it != bb->last; it = it->next) {
        if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1) {
            if (it->operands[0] == d1 && !got1) { got1 = true; continue; }
            if (it->operands[0] == d2 && !got2) { got2 = true; continue; }
        }
        return false;
    }
    if (!got1 || !got2 || bb->last->operand_count != 0) return false;
    *dst_out = bb->last->at.succs[0].block;
    return *dst_out != NULL;
}

typedef struct ArcCastLink {
    IrBlock *chk_bb, *ok_bb, *fail_bb, *fall_bb, *next_bb;
    IrInst *copy_i, *src_alloc, *dst_alloc, *store_i, *cast_i, *load_i, *sw_i;
    IrValue *src_val, *loaded_val;
    const Ty *target_ty;
    uint32_t fall_idx;
} ArcCastLink;

static bool arc_match_error_cast_block(OneCx *cx, IrBlock *bb, bool allow_params, ArcCastLink *out) {
    memset(out, 0, sizeof *out);
    if (!bb || !bb->last || bb->last->op != IR_CHECKED_CAST_ADDR_BR_OP ||
        bb->last->operand_count != 2 || bb->last->at.succ_count != 2)
        return false;
    if (!allow_params && bb->params.count != 0) return false;
    IrInst *cc = bb->last;
    if (cc->at.succs[0].count != 0 || cc->at.succs[1].count != 0) return false;
    IrValue *src_ad = cc->operands[0];
    IrValue *dst_ad = cc->operands[1];
    if (!src_ad || !dst_ad || !src_ad->def || !dst_ad->def ||
        src_ad->def->op != IR_ALLOC_STACK_OP || dst_ad->def->op != IR_ALLOC_STACK_OP)
        return false;
    const Ty *target_ty = dst_ad->ty;
    if (!target_ty || !ty_known(target_ty) || !ty_is(target_ty, TY_NOMINAL)) return false;
    TlClass tc = tl_class(cx, target_ty, NULL);
    if (!tc.known || !tc.trivial) return false;

    /* Expect bb to hold strictly: [begin_borrow] copy_value(x), alloc src, store [init] c src, alloc dst, checked_cast_addr_br. */
    IrInst *copy_i = NULL, *store_i = NULL;
    for (IrInst *it = bb->first; it != cc; it = it->next) {
        if (it->op == IR_BEGIN_BORROW_OP && !copy_i && it->result_count == 1) {
            continue;
        } else if (it->op == IR_COPY_VALUE_OP && it->operand_count == 1 && it->result_count == 1 && !copy_i) {
            copy_i = it;
        } else if (it == src_ad->def || it == dst_ad->def) {
            continue;
        } else if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                   it->operands[1] == src_ad && copy_i &&
                   it->operands[0] == copy_i->results[0] &&
                   (it->at.flags & IR_F_INIT) && !store_i) {
            store_i = it;
        } else {
            return false;
        }
    }
    if (!copy_i || !store_i) return false;
    IrValue *x = copy_i->operands[0];
    if (!x || x->own != IR_GUARANTEED || x->is_addr) return false;

    IrBlock *ok_bb = cc->at.succs[0].block;
    IrBlock *fail_bb = cc->at.succs[1].block;
    if (!ok_bb || !fail_bb || ok_bb == fail_bb ||
        ok_bb->preds.count != 1 || fail_bb->preds.count != 1)
        return false;
    IrBlock *next_bb = NULL;
    if (!arc_block_only_dealloc_br(fail_bb, dst_ad, src_ad, &next_bb)) return false;

    /* Expect ok_bb: val = load [trivial] dst_ad; dealloc dst_ad; dealloc src_ad; switch_enum val. */
    IrInst *sw = ok_bb->last;
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 || sw->at.succ_count < 2)
        return false;
    IrInst *ld = NULL;
    bool got1 = false, got2 = false;
    for (IrInst *it = ok_bb->first; it != sw; it = it->next) {
        if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL) &&
            it->operand_count == 1 && it->operands[0] == dst_ad &&
            it->result_count == 1 && !ld) {
            ld = it;
        } else if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1) {
            if (it->operands[0] == dst_ad && !got1) got1 = true;
            else if (it->operands[0] == src_ad && !got2) got2 = true;
            else return false;
        } else {
            return false;
        }
    }
    if (!ld || !got1 || !got2 || sw->operands[0] != ld->results[0]) return false;

    /* Find the unique fallthrough arm that simply branches to next_bb. */
    IrBlock *fall_bb = NULL;
    uint32_t fall_idx = 0;
    for (uint32_t s = 0; s < sw->at.succ_count; s++) {
        IrBlock *sb = sw->at.succs[s].block;
        if (!sb || !sb->last || sb->preds.count != 1) continue;
        if (sb->first == sb->last && sb->last->op == IR_BR_OP &&
            sb->last->at.succ_count == 1 && sb->last->at.succs[0].block == next_bb &&
            sb->last->operand_count == 0) {
            if (sb->params.count > 1) continue;
            if (sb->params.count == 1 && sb->params.items[0]->uses != 0) continue;
            fall_bb = sb;
            fall_idx = s;
            break;
        }
    }
    if (!fall_bb) return false;

    out->chk_bb = bb;
    out->ok_bb = ok_bb;
    out->fail_bb = fail_bb;
    out->fall_bb = fall_bb;
    out->next_bb = next_bb;
    out->copy_i = copy_i;
    out->src_alloc = src_ad->def;
    out->dst_alloc = dst_ad->def;
    out->store_i = store_i;
    out->cast_i = cc;
    out->load_i = ld;
    out->sw_i = sw;
    out->src_val = x;
    out->loaded_val = ld->results[0];
    out->target_ty = target_ty;
    out->fall_idx = fall_idx;
    return true;
}

/* Collapses chains of consecutive checked_cast_addr_br tests on the same
 * @guaranteed error/existential value and same concrete trivial target type
 * down to a single cast followed by direct switch_enum dispatch on the loaded value. */
static bool arc_cse_chained_error_cast(IrModule *m, IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        ArcCastLink chain[8];
        uint32_t n = 0;
        if (!arc_match_error_cast_block(m->cx, bb, true, &chain[0])) continue;
        n = 1;
        while (n < 8) {
            IrBlock *nxt = chain[n - 1].next_bb;
            if (!nxt || nxt->preds.count != 2) break;
            bool p0_ok = (nxt->preds.items[0] == chain[n - 1].fail_bb &&
                          nxt->preds.items[1] == chain[n - 1].fall_bb);
            bool p1_ok = (nxt->preds.items[1] == chain[n - 1].fail_bb &&
                          nxt->preds.items[0] == chain[n - 1].fall_bb);
            if (!p0_ok && !p1_ok) break;
            ArcCastLink cand;
            if (!arc_match_error_cast_block(m->cx, nxt, false, &cand)) break;
            if (cand.src_val != chain[0].src_val || cand.target_ty != chain[0].target_ty) break;
            chain[n++] = cand;
        }
        if (n < 2) continue;

        IrValue *shared_val = chain[0].loaded_val;
        IrBlock *final_after = chain[n - 1].next_bb;

        /* Redirect chain[0].fail_bb straight past the entire chain. */
        IrInst *f0_br = chain[0].fail_bb->last;
        f0_br->at.succs[0].block = final_after;

        /* Replace each chain[k-1].fall_bb's `br` with chain[k]'s `switch_enum shared_val`. */
        for (uint32_t k = 1; k < n; k++) {
            IrBlock *fall = chain[k - 1].fall_bb;
            IrInst *sw_k = chain[k].sw_i;
            IrSucc *ns = ONE_NEW_N(arena, IrSucc, sw_k->at.succ_count);
            IrCase *nc = sw_k->at.cases ? ONE_NEW_N(arena, IrCase, sw_k->at.succ_count) : NULL;
            for (uint32_t s = 0; s < sw_k->at.succ_count; s++) {
                ns[s] = sw_k->at.succs[s];
                if (nc) nc[s] = sw_k->at.cases[s];
            }
            IrAttrs sat = sw_k->at;
            sat.succs = ns;
            sat.cases = nc;
            SrcLoc loc = fall->last->loc;
            ir_remove(fall->last);
            IrB fb = {.m = m, .f = f, .block = fall, .loc = loc};
            (void)irb_inst(&fb, IR_SWITCH_ENUM_OP, &shared_val, 1, &sat, NULL, 0);
        }

        /* Detach and remove redundant blocks chain[1..n-1] (ok & fail BEFORE chk
         * so uses of src_ad/dst_ad drop to zero before their alloc_stack defs). */
        for (uint32_t k = 1; k < n; k++) {
            IrBlock *dead[3] = {chain[k].ok_bb, chain[k].fail_bb, chain[k].chk_bb};
            for (int d = 0; d < 3; d++) {
                while (dead[d]->last) {
                    IrInst *li = dead[d]->last;
                    IrInst *prev = li->prev;
                    ir_remove(li);
                    if (dead[d]->last == li) {
                        if (prev == li) break;
                        dead[d]->last = prev;
                        if (prev) prev->next = NULL;
                        else dead[d]->first = NULL;
                    }
                }
                for (uint32_t j = 0; j < f->blocks.count; j++) {
                    if (f->blocks.items[j] == dead[d]) {
                        for (uint32_t q = j + 1; q < f->blocks.count; q++)
                            f->blocks.items[q - 1] = f->blocks.items[q];
                        f->blocks.count--;
                        break;
                    }
                }
            }
        }
        ir_preds(f);
        changed = true;
        break;
    }
    return changed;
}

/* Converts a read-only single-entry/single-exit diamond that does
 *   %acc = begin_access [read] %slot; %v = load [copy] %acc; end_access %acc;
 *   %b = begin_borrow %v; ... cond_br -> (bb_slow, bb_fast) -> bb_join:
 *   ... end_borrow %b; destroy_value %v
 * into a zero-ARC borrow (`load_borrow %acc` with `end_access %acc` moved to bb_join). */
/* Find a bounded acyclic single-entry single-exit (SESE) region starting at
 * `entry` (which must end in cond_br with 2 distinct successors) and converging
 * at a single join block `*join_out`. All interior blocks are written to
 * `interior[0..*n_interior-1]`. Fast-paths the classic 2-block diamond. */
static bool arc_find_sese_join(const IrFunc *f, IrBlock *entry,
                               IrBlock **interior, uint32_t max_interior,
                               uint32_t *n_interior, IrBlock **join_out) {
    if (!entry || !entry->last || entry->last->op != IR_COND_BR_OP ||
        entry->last->at.succ_count != 2)
        return false;
    IrBlock *s0 = entry->last->at.succs[0].block;
    IrBlock *s1 = entry->last->at.succs[1].block;
    if (!s0 || !s1 || s0 == s1 || s0 == entry || s1 == entry) return false;

    /* Fast path: classic 2-block diamond. */
    if (s0->preds.count == 1 && s1->preds.count == 1 &&
        s0->last && s0->last->op == IR_BR_OP && s0->last->at.succ_count == 1 &&
        s1->last && s1->last->op == IR_BR_OP && s1->last->at.succ_count == 1) {
        IrBlock *jn = s0->last->at.succs[0].block;
        if (jn && jn == s1->last->at.succs[0].block && jn->preds.count == 2 &&
            jn != entry && jn != s0 && jn != s1) {
            interior[0] = s0;
            interior[1] = s1;
            *n_interior = 2;
            *join_out = jn;
            return true;
        }
    }

    if (max_interior > 16u) max_interior = 16u;
    IrBlock *front[24];
    uint32_t nfront = 0, nint = 0;
    front[nfront++] = s0;
    front[nfront++] = s1;

    while (nfront > 1u) {
        /* Pick a frontier block whose predecessors are all in {entry} U interior. */
        uint32_t pick = UINT32_MAX;
        for (uint32_t fi = 0; fi < nfront; fi++) {
            IrBlock *cand = front[fi];
            if (!cand || cand == entry || !cand->preds.count) continue;
            bool all_in = true;
            for (uint32_t p = 0; p < cand->preds.count; p++) {
                IrBlock *pr = cand->preds.items[p];
                if (pr == entry) continue;
                bool found = false;
                for (uint32_t ii = 0; ii < nint; ii++) {
                    if (interior[ii] == pr) { found = true; break; }
                }
                if (!found) { all_in = false; break; }
            }
            if (all_in) { pick = fi; break; }
        }
        if (pick == UINT32_MAX || nint >= max_interior) return false;
        IrBlock *b = front[pick];
        if (!b->last || (b->last->op != IR_BR_OP && b->last->op != IR_COND_BR_OP))
            return false;
        /* Remove b from frontier, append to interior. */
        front[pick] = front[--nfront];
        interior[nint++] = b;
        for (uint32_t s = 0; s < b->last->at.succ_count; s++) {
            IrBlock *dst = b->last->at.succs[s].block;
            if (!dst || dst == entry) return false;
            for (uint32_t ii = 0; ii < nint; ii++) {
                if (interior[ii] == dst) return false; /* cycle */
            }
            bool in_front = false;
            for (uint32_t fi = 0; fi < nfront; fi++) {
                if (front[fi] == dst) { in_front = true; break; }
            }
            if (!in_front) {
                if (nfront >= 24u) return false;
                front[nfront++] = dst;
            }
        }
    }
    if (nfront != 1u || !nint) return false;
    IrBlock *jn = front[0];
    if (!jn || jn == entry || !jn->preds.count) return false;
    for (uint32_t ii = 0; ii < nint; ii++) {
        if (interior[ii] == jn) return false;
    }
    for (uint32_t p = 0; p < jn->preds.count; p++) {
        IrBlock *pr = jn->preds.items[p];
        if (pr == entry) continue;
        bool found = false;
        for (uint32_t ii = 0; ii < nint; ii++) {
            if (interior[ii] == pr) { found = true; break; }
        }
        if (!found) return false;
    }
    (void)f;
    *n_interior = nint;
    *join_out = jn;
    return true;
}

static bool arc_elim_dead_load_copy_closure(IrFunc *f) {
    bool changed = false;
    bool has_uniq_fn = false;
    for (uint32_t bi = 0; bi < f->blocks.count && !has_uniq_fn; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_IS_UNIQUE_OP && it->operand_count >= 1 && it->operands[0]->ty &&
                (it->operands[0]->ty->kind == TY_LFUNC || it->operands[0]->ty->kind == TY_FUNC)) {
                has_uniq_fn = true;
                break;
            }
        }
    }
    if (has_uniq_fn) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                (ld->at.flags & IR_F_TAKE) || ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *v = ld->results[0];
            if (!v || v->own != IR_OWNED || v->is_addr || !v->uses ||
                !v->ty || (v->ty->kind != TY_LFUNC && v->ty->kind != TY_FUNC)) {
                ld = ld_next;
                continue;
            }
            bool only_dead = true;
            for (uint32_t b2 = 0; b2 < f->blocks.count && only_dead; b2++) {
                for (const IrInst *u = f->blocks.items[b2]->first; u && only_dead; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] != v) continue;
                        if (u->op != IR_DESTROY_VALUE_OP && u->op != IR_DEBUG_VALUE_OP &&
                            u->op != IR_FIX_LIFETIME_OP) {
                            only_dead = false;
                            break;
                        }
                    }
                }
            }
            if (!only_dead) { ld = ld_next; continue; }
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (IrInst *u = f->blocks.items[b2]->first; u; ) {
                    IrInst *un = u->next;
                    if ((u->op == IR_DESTROY_VALUE_OP || u->op == IR_DEBUG_VALUE_OP ||
                         u->op == IR_FIX_LIFETIME_OP) &&
                        u->operand_count >= 1 && u->operands[0] == v) {
                        if (ld_next == u) ld_next = un;
                        ir_remove(u);
                    }
                    u = un;
                }
            }
            ir_remove(ld);
            changed = true;
            ld = ld_next;
        }
    }
    return changed;
}

static bool arc_load_copy_to_borrow_diamond(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    bool changed = false;
    ir_preds(f);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        IrBlock *interior[16];
        uint32_t nint = 0;
        IrBlock *jn = NULL;
        if (!arc_find_sese_join(f, bb, interior, 16u, &nint, &jn))
            continue;

        for (IrInst *ld = bb->first; ld; ) {
            IrInst *ld_next = ld->next;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1) {
                ld = ld_next;
                continue;
            }
            IrValue *src_ad = ld->operands[0];
            IrValue *acc = src_ad;
            while (acc && acc->def && acc->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                   acc->def->operand_count == 1)
                acc = acc->def->operands[0];
            IrValue *v = ld->results[0];
            if (!v || v->own != IR_OWNED || v->is_addr || v->uses < 1u) {
                ld = ld_next;
                continue;
            }
            bool has_acc = (acc && acc->def && acc->def->op == IR_BEGIN_ACCESS_OP &&
                            acc->def->at.number == IR_ACCESS_READ &&
                            acc->def->operand_count == 1);
            IrValue *root_slot = NULL;
            bool root_is_inout = false;
            IrInst *ea = NULL;
            if (has_acc) {
                root_slot = acc->def->operands[0];
                if (!root_slot || !root_slot->is_addr) { ld = ld_next; continue; }
                if (acc == src_ad) {
                    if (acc->uses != 2u) { ld = ld_next; continue; }
                } else {
                    if (acc->uses != 2u || src_ad->uses != 1u) { ld = ld_next; continue; }
                }
                for (IrInst *it = ld->next; it; it = it->next) {
                    if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                        it->operands[0] == acc) {
                        ea = it;
                        break;
                    }
                    if (it != ld->next &&
                        (it->op != IR_STRUCT_EXTRACT_OP && it->op != IR_TUPLE_EXTRACT_OP &&
                         it->op != IR_BUILTIN_OP && it->op != IR_DEBUG_VALUE_OP &&
                         it->op != IR_FIX_LIFETIME_OP))
                        break;
                }
                if (!ea) { ld = ld_next; continue; }
                if (ea != ld->next && v->uses <= 2u) { ld = ld_next; continue; }
            } else {
                const IrValue *sr = slot_root_of(src_ad);
                if (sr && is_nonescaping_slot(f, sr)) {
                    root_slot = (IrValue *)sr;
                } else {
                    sr = inout_root_of(f, src_ad);
                    if (!sr) { ld = ld_next; continue; }
                    root_slot = (IrValue *)sr;
                    root_is_inout = true;
                }
                ea = ld;
            }
            /* Case 1: begin_borrow %v ... end_borrow %b; destroy_value %v.
             * Case 2: store [init] %v %tmp ... destroy_addr %tmp (no other use of %v).
             * Case 3: direct borrow-compatible + read-only Array getter/count/isEmpty uses
             *         ending in a single destroy_value %v in jn. */
            bool is_store_case = false;
            bool is_direct_case = false;
            IrInst *bbor = NULL;
            IrInst *st_init = NULL;
            IrInst *dest = NULL;
            IrInst *ebor = NULL;
            IrValue *bv = NULL;
            IrValue *tmp_slot = NULL;
            if (has_acc && ea == ld->next && v->uses == 2u) {
                for (IrInst *it = ea->next; it; it = it->next) {
                    if (it->op == IR_BEGIN_BORROW_OP && it->operand_count == 1 &&
                        it->operands[0] == v && it->result_count == 1) {
                        bbor = it;
                        break;
                    }
                }
                if (bbor) {
                    bv = bbor->results[0];
                    for (IrInst *it = jn->first; it; it = it->next) {
                        if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                            it->operands[0] == bv && !ebor)
                            ebor = it;
                        else if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                                 it->operands[0] == v && !dest)
                            dest = it;
                    }
                }
            } else if (has_acc && ea == ld->next && v->uses == 1u) {
                for (IrInst *it = ea->next; it; it = it->next) {
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        it->operands[0] == v && (it->at.flags & IR_F_INIT) &&
                        it->operands[1]->def && it->operands[1]->def->op == IR_ALLOC_STACK_OP &&
                        it->operands[1]->def->block == bb) {
                        st_init = it;
                        tmp_slot = it->operands[1];
                        break;
                    }
                }
                if (st_init && tmp_slot) {
                    for (IrInst *it = jn->first; it; it = it->next) {
                        if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                            it->operands[0] == tmp_slot && !dest) {
                            dest = it;
                            break;
                        }
                    }
                    if (dest) is_store_case = true;
                }
            }
            if (!is_store_case && !(bbor && ebor && dest)) {
                /* Try Case 3: read-only projections + Array query/getter calls. */
                if (v->uses < 2u || v->uses > 16u) { ld = ld_next; continue; }
                for (IrInst *it = jn->first; it; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == v) {
                        if (!dest) dest = it;
                        else { dest = NULL; break; }
                    }
                }
                if (!dest) { ld = ld_next; continue; }
                is_direct_case = true;
            }

            /* Verify root_slot is untouched across bb (after ea), interior blocks, and
             * jn (up to dest), and no calls occur except known read-only Collection/Array
             * queries. For Case 2, also forbid mutating/copying uses of tmp_slot. */
            bool ok = true;
            uint32_t v_uses_seen = 0;
            IrInst *local_bbors[4] = {0};
            IrInst *local_ebors[4] = {0};
            uint32_t n_local_bor = 0;
            const IrValue *ro_sub_addrs[8] = {0};
            uint32_t n_ro_sub = 0;
            uint32_t ro_sub_open = 0;
            if (is_direct_case) {
                /* Scan bb (after ld), interior, and jn (before dest) with the same
                 * read-only SESE safety predicate. */
                for (uint32_t phase = 0; phase < 2u + nint && ok; phase++) {
                    IrInst *it = NULL;
                    IrInst *stop = NULL;
                    bool is_int = false;
                    if (phase == 0) {
                        it = ld->next;
                    } else if (phase <= nint) {
                        it = interior[phase - 1u]->first;
                        is_int = true;
                    } else {
                        it = jn->first;
                        stop = dest;
                    }
                    for (; it && it != stop && ok; it = it->next) {
                        if (phase == 0 && it == ea) continue;
                        if (it->op == IR_IS_UNIQUE_OP || ir_may_suspend(it) || ir_may_yield(it) ||
                            it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP ||
                            it->op == IR_DEALLOC_BOX_OP || it->op == IR_DEALLOC_REF_OP ||
                            (it->op == IR_BEGIN_ACCESS_OP && it->at.number != IR_ACCESS_READ) ||
                            it->op == IR_STORE_REF_OP || it->op == IR_COPY_ADDR_OP ||
                            it->op == IR_STORE_BORROW_OP ||
                            (it->op == IR_LOAD_OP && !(it->at.flags & (IR_F_TRIVIAL | IR_F_COPY)))) {
                            ok = false; break;
                        }
                        if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1) {
                            const IrValue *dr = slot_root_of(it->operands[0]);
                            if (!dr || !dr->def || dr->def->op != IR_ALLOC_STACK_OP || dr == root_slot) {
                                ok = false; break;
                            }
                        }
                        if ((it->op == IR_STORE_OP && it->operand_count == 2) ||
                            (it->op == IR_INJECT_ENUM_ADDR_OP && it->operand_count == 1)) {
                            const IrValue *dst_op = (it->op == IR_STORE_OP) ? it->operands[1] : it->operands[0];
                            const IrValue *dr = slot_root_of(dst_op);
                            if (!dr || !dr->def || dr->def->op != IR_ALLOC_STACK_OP || dr == root_slot) {
                                ok = false; break;
                            }
                        }
                        bool is_ro_call = false;
                        if (ir_may_call(it)) {
                            if (!is_int || it->op != IR_APPLY_OP || it->operand_count < 1 ||
                                !it->operands[0] || !it->operands[0]->def ||
                                it->operands[0]->def->op != IR_FUNCTION_REF_OP ||
                                !it->operands[0]->def->at.func ||
                                !it->operands[0]->def->at.func->symbol) {
                                ok = false; break;
                            }
                            const char *cs = it->operands[0]->def->at.func->symbol;
                            if (strcmp(cs, "$sSlsE7isEmptySbvg") != 0 &&
                                strcmp(cs, "$sSa7isEmptySbvg") != 0 &&
                                strcmp(cs, "$sSa5countSivg") != 0 &&
                                strcmp(cs, "$sSayxSicig") != 0) {
                                ok = false; break;
                            }
                            if (strcmp(cs, "$sSayxSicig") == 0 && it->operand_count == 4) {
                                const IrValue *dr = slot_root_of(it->operands[1]);
                                if (!dr || !dr->def || dr->def->op != IR_ALLOC_STACK_OP || dr == root_slot) {
                                    ok = false; break;
                                }
                            }
                            is_ro_call = true;
                        }
                        /* Track paired begin_borrow/end_borrow of v inside this block. */
                        if (it->op == IR_BEGIN_BORROW_OP && it->operand_count == 1 &&
                            it->operands[0] == v && it->result_count == 1) {
                            if (n_local_bor >= 4u) { ok = false; break; }
                            IrInst *eb = NULL;
                            for (IrInst *j = it->next; j && j != stop; j = j->next) {
                                if (j->op == IR_END_BORROW_OP && j->operand_count == 1 &&
                                    j->operands[0] == it->results[0]) {
                                    eb = j;
                                    break;
                                }
                            }
                            if (!eb) { ok = false; break; }
                            local_bbors[n_local_bor] = it;
                            local_ebors[n_local_bor] = eb;
                            n_local_bor++;
                            v_uses_seen++;
                            continue;
                        }
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            const IrValue *op = it->operands[k];
                            if (op == v) {
                                bool ok_v = is_borrow_compatible_use(it, k);
                                if (!ok_v && is_ro_call && k == it->operand_count - 1) {
                                    const IrSig *csig = it->operands[0]->def->at.func->sig;
                                    uint32_t ind = csig ? ir_sig_indirect_results(csig) : 0u;
                                    if (csig && k >= 1u + ind) {
                                        uint32_t pi = k - 1u - ind;
                                        if (pi < csig->param_count &&
                                            csig->params[pi].conv == IR_IN_GUARANTEED)
                                            ok_v = true;
                                    }
                                }
                                if (!ok_v) { ok = false; break; }
                                if ((it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_TUPLE_EXTRACT_OP) &&
                                    (it->result_count != 1 || it->results[0]->own != IR_NONE)) {
                                    ok = false; break;
                                }
                                if (it->op == IR_REF_ELEMENT_ADDR_OP) { ok = false; break; }
                                v_uses_seen++;
                            }
                            if (op && it->op != IR_END_ACCESS_OP &&
                                it->op != IR_DEBUG_VALUE_OP && it->op != IR_FIX_LIFETIME_OP) {
                                const IrValue *sr = slot_root_of(op);
                                if (sr == root_slot || op == root_slot ||
                                    (root_is_inout && inout_root_of(f, op) == root_slot)) {
                                    ok = false; break;
                                }
                            }
                        }
                    }
                }
                if (ok && v_uses_seen + 1u != v->uses) ok = false;
            } else {
                for (IrInst *it = ea->next; it && ok; it = it->next) {
                    if (it == ea) continue;
                    if (ir_may_call(it) || it->op == IR_IS_UNIQUE_OP ||
                        (!is_store_case && it->op == IR_COND_FAIL_OP && !bbor))
                        ok = false;
                    if (is_store_case && it->op == IR_COND_FAIL_OP) ok = false;
                    /* Allow disjoint nested read-only `begin_access [read]` -> `struct_element_addr`
                     * -> `load [trivial]` -> `end_access` on `root_slot` while borrowing a field. */
                    if (!is_store_case && bbor && it->op == IR_BEGIN_ACCESS_OP &&
                        it->at.number == IR_ACCESS_READ && it->operand_count == 1 &&
                        it->operands[0] == root_slot && it->result_count == 1 && n_ro_sub < 8u) {
                        ro_sub_addrs[n_ro_sub++] = it->results[0];
                        ro_sub_open++;
                        continue;
                    }
                    bool is_ro_sub_op = false;
                    if (!is_store_case && bbor && n_ro_sub &&
                        (it->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                         it->op == IR_END_ACCESS_OP ||
                         (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL))) &&
                        it->operand_count == 1) {
                        for (uint32_t ri = 0; ri < n_ro_sub; ri++) {
                            if (it->operands[0] == ro_sub_addrs[ri]) {
                                is_ro_sub_op = true;
                                if (it->op == IR_END_ACCESS_OP) {
                                    if (ro_sub_open) ro_sub_open--;
                                } else if (it->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                                           it->result_count == 1 && n_ro_sub < 8u) {
                                    ro_sub_addrs[n_ro_sub++] = it->results[0];
                                }
                                break;
                            }
                        }
                    }
                    if (is_ro_sub_op) continue;
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == root_slot) ok = false;
                        for (uint32_t ri = 0; ri < n_ro_sub; ri++)
                            if (it->operands[k] == ro_sub_addrs[ri]) ok = false;
                    }
                    if (is_store_case && it != st_init && inst_uses_value(it, tmp_slot) &&
                        it->op != IR_STRUCT_ELEMENT_ADDR_OP && it->op != IR_ADDRESS_TO_POINTER_OP &&
                        it->op != IR_DEBUG_VALUE_OP && it->op != IR_FIX_LIFETIME_OP)
                        ok = false;
                }
                if (ro_sub_open) ok = false;
                for (uint32_t a = 0; a < nint && ok; a++) {
                    for (IrInst *it = interior[a]->first; it && ok; it = it->next) {
                        bool is_ro_call = false;
                        if (it->op == IR_IS_UNIQUE_OP || (is_store_case && it->op == IR_COND_FAIL_OP)) {
                            ok = false;
                        } else if (ir_may_call(it)) {
                            if (it->op != IR_APPLY_OP || it->operand_count < 1 ||
                                !arc_is_array_read_or_modify_callee(it->operands[0]))
                                ok = false;
                            else if (it->operands[0]->def && it->operands[0]->def->at.func &&
                                     it->operands[0]->def->at.func->symbol) {
                                const char *cs = it->operands[0]->def->at.func->symbol;
                                bool ok_get = (!is_store_case && bbor && strcmp(cs, "$sSayxSicig") == 0);
                                if (strcmp(cs, "$sSlsE7isEmptySbvg") != 0 &&
                                    strcmp(cs, "$sSa7isEmptySbvg") != 0 &&
                                    strcmp(cs, "$sSa5countSivg") != 0 && !ok_get)
                                    ok = false;
                                else if (ok_get && it->operand_count == 4) {
                                    const IrValue *dr = slot_root_of(it->operands[1]);
                                    if (!dr || !dr->def || dr->def->op != IR_ALLOC_STACK_OP || dr == root_slot)
                                        ok = false;
                                    else is_ro_call = true;
                                } else {
                                    is_ro_call = true;
                                }
                            } else {
                                ok = false;
                            }
                        }
                        for (uint32_t k = 0; k < it->operand_count; k++)
                            if (it->operands[k] == root_slot) ok = false;
                        if (is_store_case && inst_uses_value(it, tmp_slot) && !is_ro_call &&
                            it->op != IR_STRUCT_ELEMENT_ADDR_OP && it->op != IR_ADDRESS_TO_POINTER_OP &&
                            it->op != IR_DEBUG_VALUE_OP && it->op != IR_FIX_LIFETIME_OP)
                            ok = false;
                    }
                }
                for (IrInst *it = jn->first; it && it != dest && ok; it = it->next) {
                    if (ir_may_call(it) || it->op == IR_IS_UNIQUE_OP ||
                        (is_store_case && it->op == IR_COND_FAIL_OP))
                        ok = false;
                    for (uint32_t k = 0; k < it->operand_count; k++)
                        if (it->operands[k] == root_slot) ok = false;
                    if (is_store_case && inst_uses_value(it, tmp_slot) &&
                        it->op != IR_STRUCT_ELEMENT_ADDR_OP && it->op != IR_ADDRESS_TO_POINTER_OP &&
                        it->op != IR_DEBUG_VALUE_OP && it->op != IR_FIX_LIFETIME_OP)
                        ok = false;
                }
                if (is_store_case && ok) {
                    for (IrInst *it = dest->next; it; it = it->next) {
                        if (inst_uses_value(it, tmp_slot) && it->op != IR_DEALLOC_STACK_OP) {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok) { ld = ld_next; continue; }

            if (is_direct_case) {
                IrInst *lb = ir_insert_before(ld, IR_LOAD_BORROW_OP, &src_ad, 1, NULL, NULL, 0);
                if (!lb || lb->result_count != 1) { ld = ld_next; continue; }
                IrValue *lbv = lb->results[0];
                for (uint32_t bi2 = 0; bi2 < n_local_bor; bi2++) {
                    IrInst *lbb = local_bbors[bi2];
                    IrInst *leb = local_ebors[bi2];
                    if (ld_next == lbb) ld_next = lbb->next;
                    if (ld_next == leb) ld_next = leb->next;
                    replace_single_value(f, arena, lbb->results[0], lbv);
                    ir_remove(leb);
                    ir_remove(lbb);
                }
                (void)ir_insert_before(dest, IR_END_BORROW_OP, &lbv, 1, NULL, NULL, 0);
                if (has_acc)
                    (void)ir_insert_before(dest, IR_END_ACCESS_OP, &acc, 1, NULL, NULL, 0);
                if (ld_next == ea) ld_next = ea->next;
                if (has_acc) ir_remove(ea);
                ir_remove(dest);
                replace_single_value(f, arena, v, lbv);
                ir_remove(ld);
            } else if (!is_store_case) {
                /* Rewrite: load_borrow %src_ad -> replace bbor with %v_lb, drop end_borrow %bv,
                 * replace destroy_value %v with end_borrow %v_lb; end_access %acc. */
                IrInst *lb = ir_insert_before(ld, IR_LOAD_BORROW_OP, &src_ad, 1, NULL, NULL, 0);
                if (!lb || lb->result_count != 1) { ld = ld_next; continue; }
                IrValue *lbv = lb->results[0];
                replace_single_value(f, arena, bv, lbv);
                (void)ir_insert_before(dest, IR_END_BORROW_OP, &lbv, 1, NULL, NULL, 0);
                (void)ir_insert_before(dest, IR_END_ACCESS_OP, &acc, 1, NULL, NULL, 0);
                if (ld_next == ea) ld_next = ea->next;
                if (ld_next == bbor) ld_next = bbor->next;
                ir_remove(ebor);
                ir_remove(dest);
                ir_remove(bbor);
                ir_remove(ea);
                ir_remove(ld);
            } else {
                /* Rewrite Case 2: load_borrow %src_ad; store_borrow %lb %tmp; replace uses of
                 * %tmp after st_init (except dealloc_stack %tmp) with %sb; end_borrow %sb;
                 * end_borrow %lb; end_access %acc before dealloc_stack %tmp. */
                IrInst *lb = ir_insert_before(ld, IR_LOAD_BORROW_OP, &src_ad, 1, NULL, NULL, 0);
                if (!lb || lb->result_count != 1) { ld = ld_next; continue; }
                IrValue *lbv = lb->results[0];
                IrInst *sb = ir_insert_before(st_init, IR_STORE_BORROW_OP,
                                              (IrValue *[]){lbv, tmp_slot}, 2, NULL, NULL, 0);
                if (!sb || sb->result_count != 1) { ir_remove(lb); ld = ld_next; continue; }
                IrValue *sbv = sb->results[0];
                for (IrInst *it = st_init->next; it; it = it->next) {
                    if (it->op == IR_DEALLOC_STACK_OP) continue;
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == tmp_slot) {
                            tmp_slot->uses--;
                            it->operands[k] = sbv;
                            sbv->uses++;
                        }
                    }
                }
                for (uint32_t a = 0; a < nint; a++) {
                    for (IrInst *it = interior[a]->first; it; it = it->next) {
                        if (it->op == IR_DEALLOC_STACK_OP) continue;
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == tmp_slot) {
                                tmp_slot->uses--;
                                it->operands[k] = sbv;
                                sbv->uses++;
                            }
                        }
                    }
                }
                for (IrInst *it = jn->first; it && it != dest; it = it->next) {
                    if (it->op == IR_DEALLOC_STACK_OP) continue;
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == tmp_slot) {
                            tmp_slot->uses--;
                            it->operands[k] = sbv;
                            sbv->uses++;
                        }
                    }
                }
                (void)ir_insert_before(dest, IR_END_BORROW_OP, &sbv, 1, NULL, NULL, 0);
                (void)ir_insert_before(dest, IR_END_BORROW_OP, &lbv, 1, NULL, NULL, 0);
                (void)ir_insert_before(dest, IR_END_ACCESS_OP, &acc, 1, NULL, NULL, 0);
                if (ld_next == ea) ld_next = ea->next;
                if (ld_next == st_init) ld_next = st_init->next;
                ir_remove(dest);
                ir_remove(st_init);
                ir_remove(ea);
                ir_remove(ld);
            }
            changed = true;
            break;
        }
    }
    return changed;
}

/* Eliminates `%v = load [copy] %acc; %c = copy_value %v; store [init] %c %slot;
 * ... (single-entry/exit acyclic region) ... destroy_addr %slot; dealloc_stack %slot;
 * destroy_value %v` by moving ownership of %v directly into %slot. */
static bool arc_elim_copy_into_diamond_destroy(IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        IrBlock *interior[16];
        uint32_t nint = 0;
        IrBlock *jn = NULL;
        if (!arc_find_sese_join(f, bb, interior, 16u, &nint, &jn))
            continue;

        for (IrInst *ci = bb->first; ci; ) {
            IrInst *ci_next = ci->next;
            if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 || ci->result_count != 1) {
                ci = ci_next;
                continue;
            }
            IrValue *x = ci->operands[0];
            IrValue *c = ci->results[0];
            if (!x || !c || x->own != IR_OWNED || c->own != IR_OWNED ||
                x->ty != c->ty || x->is_addr || c->is_addr ||
                x->uses != 2u || c->uses != 1u) {
                ci = ci_next;
                continue;
            }
            IrInst *st = ci->next;
            if (!st || st->op != IR_STORE_OP || st->operand_count != 2 ||
                st->operands[0] != c || !(st->at.flags & IR_F_INIT)) {
                ci = ci_next;
                continue;
            }
            IrValue *slot = st->operands[1];
            IrInst *da = NULL, *dx = NULL;
            for (IrInst *it = jn->first; it; it = it->next) {
                if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 &&
                    it->operands[0] == slot && !da) {
                    da = it;
                } else if (da && it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                           it->operands[0] == x && !dx) {
                    dx = it;
                    break;
                } else if (da && (ir_may_call(it) || it->op == IR_COND_FAIL_OP ||
                                  it->op == IR_IS_UNIQUE_OP)) {
                    break;
                }
            }
            if (!da || !dx) { ci = ci_next; continue; }
            replace_single_value(f, arena, c, x);
            ir_remove(dx);
            ir_remove(ci);
            changed = true;
            ci = ci_next;
        }
    }
    return changed;
}

/* ---- 17. Dominating native-storage / is_unique proof propagation ---- */

typedef struct ArcArrKey {
    const IrValue *root;
    const Dcl *flds[6];
    uint32_t nflds;
} ArcArrKey;

static bool arc_trace_arr_key_from_addr(const IrValue *addr, ArcArrKey *out) {
    if (!addr) return false;
    const Dcl *tmp[6];
    uint32_t nf = 0;
    const IrValue *cur = addr;
    for (int d = 0; d < 12 && cur && cur->def; d++) {
        if (cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP && cur->def->operand_count == 1 &&
            cur->def->at.decl) {
            if (nf >= 6) return false;
            tmp[nf++] = cur->def->at.decl;
            cur = cur->def->operands[0];
        } else if (cur->def->op == IR_BEGIN_ACCESS_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
        } else if (cur->def->op == IR_STORE_BORROW_OP && cur->def->operand_count == 2) {
            cur = cur->def->operands[0];
        } else if (cur->def->op == IR_LOAD_BORROW_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
        } else if (cur->def->op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1 &&
                   cur->def->at.decl) {
            if (nf >= 6) return false;
            tmp[nf++] = cur->def->at.decl;
            cur = cur->def->operands[0];
        } else {
            break;
        }
    }
    if (!cur || (!cur->is_addr && !(cur->own == IR_GUARANTEED && !cur->def))) return false;
    bool is_alloc = (cur->is_addr && cur->def && cur->def->op == IR_ALLOC_STACK_OP);
    bool is_param = (!cur->def);
    if (!is_alloc && !is_param) return false;
    out->root = cur;
    out->nflds = nf;
    for (uint32_t k = 0; k < nf; k++) out->flds[k] = tmp[k];
    return true;
}

static bool arc_same_arr_key(const ArcArrKey *a, const ArcArrKey *b) {
    if (a->root != b->root || a->nflds != b->nflds) return false;
    for (uint32_t k = 0; k < a->nflds; k++) if (a->flds[k] != b->flds[k]) return false;
    return true;
}

static bool arc_trace_arr_key_from_bits(const IrValue *bits, ArcArrKey *out);

static bool arc_is_nonnative_cond_key_ex(const IrValue *cond, ArcArrKey *out, bool *strict_out) {
    if (strict_out) *strict_out = false;
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP || cond->def->operand_count != 2 ||
        !sv_eq_cstr(cond->def->at.text, "or_Int1"))
        return false;
    const IrValue *l = cond->def->operands[0];
    const IrValue *r = cond->def->operands[1];
    if (!l || !r || !l->def || !r->def || l->def->op != IR_BUILTIN_OP || r->def->op != IR_BUILTIN_OP)
        return false;
    if (l->def->operand_count != 2 || r->def->operand_count != 2) return false;
    bool l_ne = sv_eq_cstr(l->def->at.text, "cmp_ne_Int64") || sv_eq_cstr(l->def->at.text, "cmp_ne_Word");
    bool r_eq = sv_eq_cstr(r->def->at.text, "cmp_eq_Int64") || sv_eq_cstr(r->def->at.text, "cmp_eq_Word");
    if (!l_ne || !r_eq) return false;
    const IrValue *andv = l->def->operands[0];
    const IrValue *bits = r->def->operands[0];
    if (!andv || !bits || !andv->def || andv->def->op != IR_BUILTIN_OP ||
        andv->def->operand_count != 2 ||
        (!sv_eq_cstr(andv->def->at.text, "and_Int64") &&
         !sv_eq_cstr(andv->def->at.text, "and_Word")) ||
        andv->def->operands[0] != bits)
        return false;
    const IrValue *mask = andv->def->operands[1];
    if (!mask || !mask->def || mask->def->op != IR_INTEGER_LITERAL_OP) return false;
    /* Match 0xc000000000000001 or 0xc000000000000000 in signed or unsigned decimal form. */
    bool is_strict = sv_eq_cstr(mask->def->at.text, "-4611686018427387903") ||
                     sv_eq_cstr(mask->def->at.text, "13835058055282163713");
    if (!is_strict &&
        !sv_eq_cstr(mask->def->at.text, "-4611686018427387904") &&
        !sv_eq_cstr(mask->def->at.text, "13835058055282163712"))
        return false;
    if (strict_out) *strict_out = is_strict;
    if (!bits->def) return false;
    return arc_trace_arr_key_from_bits(bits, out);
}

static bool arc_is_nonnative_cond_key(const IrValue *cond, ArcArrKey *out) {
    return arc_is_nonnative_cond_key_ex(cond, out, NULL);
}

static bool arc_is_native_array_init_val(const IrValue *v, uint8_t *st_out);
static bool arc_is_trivial_array_addr_or_val(const IrModule *m, const IrFunc *f,
                                             const IrValue *v);

static bool arc_is_fresh_native_array_val(const IrFunc *f, const IrValue *v,
                                          uint8_t *st_out, int depth);

/* Proves a local alloc_stack Swift.Array<T> (with trivial T) never escapes its
 * address or storage reference, so unrelated calls cannot affect its native or
 * uniqueness bits. */
static bool arc_is_non_escaping_local_arr_slot(const IrModule *m, const IrFunc *f,
                                               const IrValue *slot, Arena *arena) {
    if (!m || !f || !slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    if (!arc_is_trivial_array_addr_or_val(m, f, slot)) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        for (const IrInst *it = bb->first; it; it = it->next) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] != slot) continue;
                if (it->op == IR_STORE_OP && k == 1 && (it->at.flags & IR_F_INIT)) {
                    uint8_t st = 0;
                    if (!arc_is_fresh_native_array_val(f, it->operands[0], &st, 0)) return false;
                    continue;
                }
                if (it->op == IR_LOAD_OP && k == 0 && (it->at.flags & IR_F_COPY) &&
                    it->result_count == 1 && it->next && it->next->op == IR_APPLY_OP &&
                    it->next->operand_count == 2 && it->next->operands[1] == it->results[0] &&
                    arc_is_array_read_or_modify_callee(it->next->operands[0]) &&
                    it->next->next && it->next->next->op == IR_DESTROY_VALUE_OP &&
                    it->next->next->operand_count == 1 &&
                    it->next->next->operands[0] == it->results[0] &&
                    it->results[0]->uses == 2u) {
                    continue;
                }
                if (it->op == IR_DESTROY_ADDR_OP || it->op == IR_DEALLOC_STACK_OP) continue;
                if (it->op == IR_APPLY_OP && k == 1 && it->operand_count == 4 &&
                    arc_is_string_decoding_utf8_call(it->operands[0]) &&
                    arc_no_uniq_or_append_reachable_after(f, it, slot, arena)) continue;
                if (it->op == IR_STRUCT_ELEMENT_ADDR_OP && k == 0 && it->result_count == 1)
                    continue;
                if (it->op == IR_BEGIN_ACCESS_OP && k == 0 && it->result_count == 1) {
                    const IrValue *acc = it->results[0];
                    bool is_read = (it->at.number == IR_ACCESS_READ);
                    for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                            for (uint32_t m2 = 0; m2 < u->operand_count; m2++) {
                                if (u->operands[m2] != acc) continue;
                                if (u->op == IR_END_ACCESS_OP) continue;
                                if (!is_read && u->op == IR_STORE_OP && m2 == 1 &&
                                    (u->at.flags & IR_F_INIT)) {
                                    uint8_t st = 0;
                                    if (!arc_is_fresh_native_array_val(f, u->operands[0], &st, 0))
                                        return false;
                                    continue;
                                }
                                if (is_read && u->op == IR_LOAD_OP &&
                                    ((u->at.flags & IR_F_COPY) || (u->at.flags & IR_F_TAKE)) &&
                                    arc_no_uniq_or_append_reachable_after(f, u, slot, arena))
                                    continue;
                                if (is_read && u->op == IR_LOAD_BORROW_OP && u->result_count == 1) {
                                    const IrValue *lb = u->results[0];
                                    for (uint32_t b3 = 0; b3 < f->blocks.count; b3++) {
                                        for (const IrInst *lu = f->blocks.items[b3]->first; lu; lu = lu->next) {
                                            for (uint32_t m3 = 0; m3 < lu->operand_count; m3++) {
                                                if (lu->operands[m3] != lb) continue;
                                                if (lu->op == IR_END_BORROW_OP ||
                                                    lu->op == IR_STRUCT_EXTRACT_OP)
                                                    continue;
                                                if (lu->op == IR_STORE_BORROW_OP && m3 == 0 &&
                                                    lu->result_count == 1) {
                                                    const IrValue *sb = lu->results[0];
                                                    for (uint32_t b4 = 0; b4 < f->blocks.count; b4++) {
                                                        for (const IrInst *su = f->blocks.items[b4]->first; su; su = su->next) {
                                                            for (uint32_t m4 = 0; m4 < su->operand_count; m4++) {
                                                                if (su->operands[m4] != sb) continue;
                                                                if (su->op == IR_END_BORROW_OP ||
                                                                    su->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                                                                    su->op == IR_ADDRESS_TO_POINTER_OP)
                                                                    continue;
                                                                if (su->op == IR_APPLY_OP &&
                                                                    arc_is_array_read_or_modify_callee(su->operands[0]))
                                                                    continue;
                                                                return false;
                                                            }
                                                        }
                                                    }
                                                    continue;
                                                }
                                                if (lu->op == IR_APPLY_OP &&
                                                    arc_is_array_read_or_modify_callee(lu->operands[0]))
                                                    continue;
                                                return false;
                                            }
                                        }
                                    }
                                    continue;
                                }
                                if (u->op == IR_STRUCT_ELEMENT_ADDR_OP && m2 == 0) continue;
                                if (!is_read && u->op == IR_APPLY_OP && m2 == 2 &&
                                    u->operand_count == 3 &&
                                    arc_is_array_append_call(u->operands[0]))
                                    continue;
                                if (!is_read && u->op == IR_BEGIN_APPLY_OP &&
                                    arc_is_array_read_or_modify_callee(u->operands[0]))
                                    continue;
                                if (!is_read && u->op == IR_APPLY_OP &&
                                    (arc_is_array_read_or_modify_callee(u->operands[0]) ||
                                     (m2 == u->operand_count - 1 &&
                                      (u->operand_count == 2 || u->operand_count == 3) &&
                                      u->operands[0] && u->operands[0]->def &&
                                      u->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                                      u->operands[0]->def->at.func &&
                                      u->operands[0]->def->at.func->symbol &&
                                      strcmp(u->operands[0]->def->at.func->symbol,
                                             "$sSmsSKRzrlE10removeLast7ElementSTQzyF") == 0)))
                                    continue;
                                return false;
                            }
                        }
                    }
                    continue;
                }
                return false;
            }
        }
    }
    /* Ensure derived rawValue field addresses never escape. */
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op != IR_STRUCT_ELEMENT_ADDR_OP || it->result_count != 1) continue;
            if (!arc_is_raw_value_addr_of(it->results[0], slot)) continue;
            const IrValue *fv = it->results[0];
            for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
                for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] != fv) continue;
                        if (u->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                            u->op == IR_ADDRESS_TO_POINTER_OP ||
                            u->op == IR_IS_UNIQUE_OP)
                            continue;
                        if (u->op == IR_LOAD_OP && (u->at.flags & IR_F_TRIVIAL)) continue;
                        if (u->op == IR_STORE_OP && (u->at.flags & IR_F_TRIVIAL) && k == 1)
                            continue;
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static bool arc_val_may_reference_slot(const IrValue *v, const IrValue *slot, int depth) {
    if (!v || depth > 14) return false;
    if (v == slot) return true;
    if (!v->def) return false;
    switch (v->def->op) {
    case IR_BEGIN_ACCESS_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_INDEX_ADDR_OP:
    case IR_LOAD_BORROW_OP:
    case IR_LOAD_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_STORE_BORROW_OP:
    case IR_BUILTIN_OP:
        for (uint32_t k = 0; k < v->def->operand_count; k++) {
            if (arc_val_may_reference_slot(v->def->operands[k], slot, depth + 1)) return true;
        }
        return false;
    default:
        return false;
    }
}

static bool arc_inst_touches_slot(const IrInst *ins, const IrValue *slot) {
    for (uint32_t k = 0; k < ins->operand_count; k++) {
        if (arc_val_may_reference_slot(ins->operands[k], slot, 0)) return true;
    }
    return false;
}

static IrFunc *arc_get_or_make_uniq_native_fn(IrModule *m) {
    static const char *const sym = "swift_isUniquelyReferenced_nonNull_native";
    IrFunc *fn = ir_find_func(m, sym);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1) return fn;
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!raw_ty || !i1_ty) return NULL;
    IrSlotTy p = {.ty = raw_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy r = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = &p, .param_count = 1, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, sym, IR_EXTERNAL, sig, NULL) : NULL;
}

static bool arc_is_bridge_raw_addr(const IrValue *addr) {
    return addr && addr->is_addr && addr->ty && ty_is(addr->ty, TY_BUILTIN) &&
           sv_eq_cstr(addr->ty->as.builtin, "BridgeObject");
}

static bool arc_trace_arr_key_from_bits(const IrValue *bits, ArcArrKey *out) {
    if (!bits || !bits->def) return false;
    if (bits->def->op == IR_LOAD_OP && (bits->def->at.flags & IR_F_TRIVIAL) &&
        bits->def->operand_count == 1) {
        const IrValue *pa = bits->def->operands[0];
        if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP ||
            pa->def->operand_count != 1)
            return false;
        const IrValue *ap = pa->def->operands[0];
        if (!ap || !ap->def || ap->def->op != IR_ADDRESS_TO_POINTER_OP ||
            ap->def->operand_count != 1)
            return false;
        return arc_trace_arr_key_from_addr(ap->def->operands[0], out);
    }
    if (bits->def->op == IR_BUILTIN_OP && bits->def->operand_count == 1 &&
        sv_eq_cstr(bits->def->at.text, "castBitPatternFromBridgeObject")) {
        const Dcl *tmp[6];
        uint32_t nf = 0;
        const IrValue *cur = bits->def->operands[0];
        while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP &&
               cur->def->operand_count == 1 && cur->def->at.decl) {
            if (nf >= 6) return false;
            tmp[nf++] = cur->def->at.decl;
            cur = cur->def->operands[0];
        }
        if (cur && cur->def &&
            (cur->def->op == IR_LOAD_BORROW_OP || cur->def->op == IR_LOAD_OP) &&
            cur->def->operand_count == 1) {
            ArcArrKey base;
            if (!arc_trace_arr_key_from_addr(cur->def->operands[0], &base)) return false;
            if (nf + base.nflds > 6) return false;
            out->root = base.root;
            out->nflds = nf + base.nflds;
            for (uint32_t k = 0; k < nf; k++) out->flds[k] = tmp[k];
            for (uint32_t k = 0; k < base.nflds; k++) out->flds[nf + k] = base.flds[k];
            return true;
        }
        if (cur && !cur->def && !cur->is_addr && cur->own == IR_GUARANTEED && nf == 3) {
            out->root = cur;
            out->nflds = nf;
            for (uint32_t k = 0; k < nf; k++) out->flds[k] = tmp[k];
            return true;
        }
    }
    return false;
}

static bool arc_is_zero_int_lit(const IrValue *v) {
    return v && v->def && v->def->op == IR_INTEGER_LITERAL_OP &&
           sv_eq_cstr(v->def->at.text, "0");
}

static bool arc_is_one_int_lit(const IrValue *v) {
    return v && v->def && v->def->op == IR_INTEGER_LITERAL_OP &&
           sv_eq_cstr(v->def->at.text, "1");
}

/* Matches `cond` of cond_br testing `array.isEmpty` (either lowered `count == 0`
 * or unlowered isEmpty call). Sets *nonempty_succ_out to 0 or 1. */
static bool arc_is_isempty_cond_key(const IrValue *cond, ArcArrKey *out,
                                    uint32_t *nonempty_succ_out) {
    bool negated = false;
    const IrValue *cur = cond;
    for (int d = 0; d < 6 && cur && cur->def; d++) {
        if (cur->def->op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
            continue;
        }
        if (cur->def->op == IR_BUILTIN_OP && cur->def->operand_count == 2 &&
            sv_eq_cstr(cur->def->at.text, "xor_Int1")) {
            if (arc_is_one_int_lit(cur->def->operands[1])) {
                negated = !negated;
                cur = cur->def->operands[0];
                continue;
            }
            if (arc_is_one_int_lit(cur->def->operands[0])) {
                negated = !negated;
                cur = cur->def->operands[1];
                continue;
            }
        }
        break;
    }
    if (!cur || !cur->def) return false;
    if (cur->def->op == IR_BUILTIN_OP && cur->def->operand_count == 2 &&
        (sv_eq_cstr(cur->def->at.text, "cmp_eq_Int64") ||
         sv_eq_cstr(cur->def->at.text, "cmp_eq_Word"))) {
        const IrValue *lhs = cur->def->operands[0];
        const IrValue *rhs = cur->def->operands[1];
        const IrValue *cnt = arc_is_zero_int_lit(rhs) ? lhs : (arc_is_zero_int_lit(lhs) ? rhs : NULL);
        if (!cnt || !cnt->def || cnt->def->op != IR_LOAD_OP ||
            !(cnt->def->at.flags & IR_F_TRIVIAL) || cnt->def->operand_count != 1)
            return false;
        const IrValue *pa = cnt->def->operands[0];
        if (!pa || !pa->def || pa->def->op != IR_POINTER_TO_ADDRESS_OP ||
            pa->def->operand_count != 1)
            return false;
        const IrValue *idx = pa->def->operands[0];
        if (!idx || !idx->def || idx->def->op != IR_INDEX_RAW_POINTER_OP ||
            idx->def->operand_count != 2 || !idx->def->operands[1] ||
            !idx->def->operands[1]->def ||
            idx->def->operands[1]->def->op != IR_INTEGER_LITERAL_OP ||
            !sv_eq_cstr(idx->def->operands[1]->def->at.text, "16"))
            return false;
        const IrValue *ip = idx->def->operands[0];
        if (!ip || !ip->def || ip->def->op != IR_BUILTIN_OP || ip->def->operand_count != 1 ||
            (!sv_eq_cstr(ip->def->at.text, "inttoptr_RawPointer") &&
             !sv_eq_cstr(ip->def->at.text, "inttoptr_Word")))
            return false;
        const IrValue *an = ip->def->operands[0];
        if (!an || !an->def || an->def->op != IR_BUILTIN_OP || an->def->operand_count != 2 ||
            (!sv_eq_cstr(an->def->at.text, "and_Int64") &&
             !sv_eq_cstr(an->def->at.text, "and_Word")))
            return false;
        const IrValue *amask = an->def->operands[1];
        if (!amask || !amask->def || amask->def->op != IR_INTEGER_LITERAL_OP ||
            (!sv_eq_cstr(amask->def->at.text, "-8") &&
             !sv_eq_cstr(amask->def->at.text, "1152921504606846968") &&
             !sv_eq_cstr(amask->def->at.text, "18446744073709551608")))
            return false;
        if (!arc_trace_arr_key_from_bits(an->def->operands[0], out)) return false;
        if (nonempty_succ_out) *nonempty_succ_out = negated ? 0u : 1u;
        return true;
    }
    return false;
}

static bool arc_store_is_safe_for_arr_state(const IrInst *st, const ArcArrKey *key) {
    if (!st || st->op != IR_STORE_OP || st->operand_count != 2) return false;
    const IrValue *dst = st->operands[1];
    if (!dst || !dst->def) return false;
    /* Safe if storing into a distinct local alloc_stack (not key->root),
     * when trivial or initializing a fresh slot. */
    const IrValue *r = slot_root_of(dst);
    if ((st->at.flags & (IR_F_TRIVIAL | IR_F_INIT)) &&
        r && r->def && r->def->op == IR_ALLOC_STACK_OP && r != key->root)
        return true;
    if (!(st->at.flags & IR_F_TRIVIAL)) return false;
    /* Safe if storing into an array buffer payload at offset >= 16 (count or elements). */
    const IrValue *p = dst;
    while (p && p->def && p->def->op == IR_STRUCT_ELEMENT_ADDR_OP && p->def->operand_count == 1)
        p = p->def->operands[0];
    if (p && p->def && p->def->op == IR_INDEX_ADDR_OP && p->def->operand_count >= 1)
        p = p->def->operands[0];
    if (p && p->def && p->def->op == IR_POINTER_TO_ADDRESS_OP && p->def->operand_count == 1)
        p = p->def->operands[0];
    if (p && p->def && p->def->op == IR_INDEX_RAW_POINTER_OP && p->def->operand_count == 2) {
        const IrValue *off = p->def->operands[1];
        const IrValue *bp = p->def->operands[0];
        bool ok_off = false;
        if (off && off->def && off->def->op == IR_INTEGER_LITERAL_OP &&
            (sv_eq_cstr(off->def->at.text, "16") || sv_eq_cstr(off->def->at.text, "32"))) {
            ok_off = true;
        } else if (off && off->def && off->def->op == IR_BUILTIN_OP &&
                   off->def->operand_count == 2 &&
                   (sv_eq_cstr(off->def->at.text, "add_Word") ||
                    sv_eq_cstr(off->def->at.text, "add_Int64"))) {
            const IrValue *o0 = off->def->operands[0];
            const IrValue *o1 = off->def->operands[1];
            if ((o1 && o1->def && o1->def->op == IR_INTEGER_LITERAL_OP &&
                 sv_eq_cstr(o1->def->at.text, "32")) ||
                (o0 && o0->def && o0->def->op == IR_INTEGER_LITERAL_OP &&
                 sv_eq_cstr(o0->def->at.text, "32"))) {
                ok_off = true;
            }
        }
        if (ok_off && bp && bp->def && bp->def->op == IR_BUILTIN_OP &&
            (sv_eq_cstr(bp->def->at.text, "inttoptr_RawPointer") ||
             sv_eq_cstr(bp->def->at.text, "inttoptr_Word")))
            return true;
    }
    return false;
}

static bool arc_is_unique_native_cond_key(const IrValue *cond, ArcArrKey *out, int depth) {
    if (!cond || !cond->def || depth > 2) return false;
    if (cond->def->op == IR_IS_UNIQUE_OP && cond->def->operand_count == 1)
        return arc_trace_arr_key_from_addr(cond->def->operands[0], out);
    if (cond->def->op == IR_BUILTIN_OP && cond->def->operand_count == 2 &&
        sv_eq_cstr(cond->def->at.text, "and_Int1")) {
        return arc_is_unique_native_cond_key(cond->def->operands[0], out, depth + 1) ||
               arc_is_unique_native_cond_key(cond->def->operands[1], out, depth + 1);
    }
    if (cond->def->op == IR_APPLY_OP && cond->def->operand_count == 2 &&
        cond->def->operands[0] && cond->def->operands[0]->def &&
        cond->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        cond->def->operands[0]->def->at.func && cond->def->operands[0]->def->at.func->symbol &&
        strcmp(cond->def->operands[0]->def->at.func->symbol,
               "swift_isUniquelyReferenced_nonNull_native") == 0) {
        const IrValue *ip = cond->def->operands[1];
        if (!ip || !ip->def || ip->def->op != IR_BUILTIN_OP || ip->def->operand_count != 1 ||
            (!sv_eq_cstr(ip->def->at.text, "inttoptr_Word") &&
             !sv_eq_cstr(ip->def->at.text, "inttoptr_RawPointer")))
            return false;
        const IrValue *an = ip->def->operands[0];
        if (!an || !an->def || an->def->op != IR_BUILTIN_OP || an->def->operand_count != 2 ||
            (!sv_eq_cstr(an->def->at.text, "and_Word") &&
             !sv_eq_cstr(an->def->at.text, "and_Int64")))
            return false;
        return arc_trace_arr_key_from_bits(an->def->operands[0], out);
    }
    return false;
}

static void arc_rewrite_cond_br_to_br(IrInst *cbr, uint32_t taken_idx, Arena *arena) {
    IrSucc ts = cbr->at.succs[taken_idx];
    IrValue **args = ts.count ? ONE_NEW_N(arena, IrValue *, ts.count) : NULL;
    for (uint32_t k = 0; k < ts.count; k++) args[k] = cbr->operands[ts.first + k];
    IrBlock *bb = cbr->block;
    SrcLoc loc = cbr->loc;
    const IrScope *scope = cbr->scope;
    ir_remove(cbr);
    IrB b = {.m = bb->func->module, .f = bb->func, .block = bb, .loc = loc, .scope = scope};
    IrSucc ns = {.block = ts.block, .first = 0, .count = ts.count};
    (void)irb_inst(&b, IR_BR_OP, args, ts.count, &(IrAttrs){.succs = &ns, .succ_count = 1}, NULL, 0);
}

static bool arc_remove_unreachable_blocks(IrFunc *f, Arena *arena) {
    if (!f->blocks.count) return false;
    uint32_t bc = f->block_count ? f->block_count : 1;
    uint32_t reachable_count = 0;
    IrBlock *const *order = ir_order(f, arena, &reachable_count);
    bool *reach = ONE_NEW_N(arena, bool, bc);
    for (uint32_t k = 0; k < reachable_count; k++) {
        if (order[k]->id < bc) reach[order[k]->id] = true;
    }
    bool removed = false;
    uint32_t w = 0;
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *bb = f->blocks.items[i];
        if (i == 0 || (bb->id < bc && reach[bb->id])) {
            f->blocks.items[w++] = bb;
            continue;
        }
        removed = true;
        for (IrInst *ins = bb->first; ins; ins = ins->next) {
            for (uint32_t k = 0; k < ins->operand_count; k++) {
                if (ins->operands[k] && ins->operands[k]->uses) ins->operands[k]->uses--;
            }
            ins->block = NULL;
        }
        bb->first = bb->last = NULL;
    }
    f->blocks.count = w;
    if (removed) ir_preds(f);
    return removed;
}

static bool arc_arr_key_is_array_of(const ArcArrKey *raw_key, const ArcArrKey *arr_key) {
    /* raw_key walks bottom-up: [rawValue, _storage, _buffer, <arr_key fields...>]. */
    if (raw_key->root != arr_key->root) return false;
    if (raw_key->nflds != arr_key->nflds + 3u) return false;
    for (uint32_t k = 0; k < arr_key->nflds; k++) {
        if (raw_key->flds[3u + k] != arr_key->flds[k]) return false;
    }
    return true;
}

static bool arc_is_pos_int_lit(const IrValue *v) {
    if (!v || !v->def) return false;
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1)
        v = v->def->operands[0];
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP || !v->def->at.text.len)
        return false;
    const char *p = v->def->at.text.ptr;
    size_t n = v->def->at.text.len;
    if (p[0] == '-' || p[0] == '+') return false;
    bool any_nz = false;
    for (size_t i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
        if (p[i] != '0') any_nz = true;
    }
    return any_nz;
}

static bool arc_is_native_array_init_val(const IrValue *v, uint8_t *st_out) {
    if (!v || !v->def || v->def->op != IR_APPLY_OP || v->def->operand_count < 1 ||
        !v->def->operands[0] || !v->def->operands[0]->def ||
        v->def->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !v->def->operands[0]->def->at.func || !v->def->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = v->def->operands[0]->def->at.func->symbol;
    if (strcmp(sym, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 0) {
        bool pos = (v->def->operand_count >= 2 && arc_is_pos_int_lit(v->def->operands[1]));
        *st_out = pos ? 7u : 5u;
        return true;
    }
    if (strcmp(sym, "$ss27_finalizeUninitializedArrayySayxGABnlF") == 0) {
        bool pos = false;
        if (v->def->operand_count >= 2 && v->def->operands[1] &&
            v->def->operands[1]->def && v->def->operands[1]->def->op == IR_APPLY_OP &&
            v->def->operands[1]->def->operand_count >= 2 &&
            arc_is_alloc_uninit_array_call(v->def->operands[1]->def->operands[0]) &&
            arc_is_pos_int_lit(v->def->operands[1]->def->operands[1])) {
            pos = true;
        }
        *st_out = pos ? 7u : 5u;
        return true;
    }
    if (strcmp(sym, "$sSa9repeating5countSayxGx_SitcfC") == 0) {
        bool pos = (v->def->operand_count >= 3 && arc_is_pos_int_lit(v->def->operands[2]));
        *st_out = pos ? 7u : 5u;
        return true;
    }
    if (strncmp(sym, "__rapidc_arr_rep_", 17) == 0) {
        bool pos = (v->def->operand_count >= 3 && arc_is_pos_int_lit(v->def->operands[2]));
        *st_out = pos ? 7u : 5u;
        return true;
    }
    return false;
}

static bool arc_is_fresh_native_array_val(const IrFunc *f, const IrValue *v,
                                          uint8_t *st_out, int depth) {
    if (!f || !v || depth > 2) return false;
    if (arc_is_native_array_init_val(v, st_out)) return true;
    /* tuple_extract 0 of _allocateUninitializedArray(...) */
    if (v->def && v->def->op == IR_TUPLE_EXTRACT_OP && v->def->operand_count == 1 &&
        v->def->at.number == 0 && arc_is_native_array_init_val(v->def->operands[0], st_out))
        return true;
    /* Match `load [take] %tmp` where %tmp is a local alloc_stack initialized solely
     * with ptrtoint(swift_allocObject(...)). */
    if (v->def && v->def->op == IR_LOAD_OP && (v->def->at.flags & IR_F_TAKE) &&
        v->def->operand_count == 1 && v->def->operands[0] &&
        v->def->operands[0]->def && v->def->operands[0]->def->op == IR_ALLOC_STACK_OP) {
        const IrValue *tmp = v->def->operands[0];
        bool saw_alloc = false;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
                if (it->op == IR_STORE_OP && it->operand_count == 2) {
                    const IrValue *dst = it->operands[1];
                    while (dst && dst->def &&
                           (dst->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                            dst->def->op == IR_POINTER_TO_ADDRESS_OP ||
                            dst->def->op == IR_ADDRESS_TO_POINTER_OP ||
                            dst->def->op == IR_BEGIN_ACCESS_OP))
                        dst = dst->def->operands[0];
                    if (dst != tmp) continue;
                    const IrValue *sv = it->operands[0];
                    if (sv && sv->def && sv->def->op == IR_BUILTIN_OP &&
                        sv->def->operand_count == 1 &&
                        (sv_eq_cstr(sv->def->at.text, "ptrtoint_Word") ||
                         sv_eq_cstr(sv->def->at.text, "ptrtoint_Int64")) &&
                        sv->def->operands[0] && sv->def->operands[0]->def &&
                        sv->def->operands[0]->def->op == IR_APPLY_OP &&
                        sv->def->operands[0]->def->operand_count >= 1 &&
                        sv->def->operands[0]->def->operands[0] &&
                        sv->def->operands[0]->def->operands[0]->def &&
                        sv->def->operands[0]->def->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                        sv->def->operands[0]->def->operands[0]->def->at.func &&
                        sv->def->operands[0]->def->operands[0]->def->at.func->symbol &&
                        strcmp(sv->def->operands[0]->def->operands[0]->def->at.func->symbol,
                               "swift_allocObject") == 0) {
                        saw_alloc = true;
                    } else {
                        return false;
                    }
                }
            }
        }
        if (saw_alloc) { *st_out = 7u; return true; }
    }
    /* Match a block parameter where every incoming edge supplies a fresh native array
     * (e.g., inlined reserveCapacity merging swift_allocObject and _allocateUninitializedArray). */
    if (!v->def && v->block && v->block != f->blocks.items[0] && v->block->preds.count > 0) {
        uint32_t pidx = UINT32_MAX;
        for (uint32_t i = 0; i < v->block->params.count; i++) {
            if (v->block->params.items[i] == v) { pidx = i; break; }
        }
        if (pidx == UINT32_MAX) return false;
        uint8_t acc_st = 0xFF;
        for (uint32_t p = 0; p < v->block->preds.count; p++) {
            IrBlock *pb = v->block->preds.items[p];
            if (!pb || !pb->last) return false;
            bool matched = false;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block != v->block) continue;
                if (pidx >= pb->last->at.succs[s].count) return false;
                const IrValue *arg = pb->last->operands[pb->last->at.succs[s].first + pidx];
                uint8_t ast = 0;
                if (!arc_is_fresh_native_array_val(f, arg, &ast, depth + 1)) return false;
                acc_st &= ast;
                matched = true;
            }
            if (!matched) return false;
        }
        if (acc_st && acc_st != 0xFF) { *st_out = acc_st; return true; }
    }
    return false;
}

static bool arc_is_trivial_array_addr_or_val(const IrModule *m, const IrFunc *f,
                                             const IrValue *v) {
    if (!m || !m->cx || !v || !v->ty || !ty_is(v->ty, TY_NOMINAL)) return false;
    const Dcl *ad = ty_decl(v->ty);
    if (!ad || !sv_eq_cstr(ad->name, "Array")) return false;
    if (!v->ty->as.nominal.args || v->ty->as.nominal.arg_count != 1) return false;
    TlClass ec = tl_class(m->cx, v->ty->as.nominal.args[0], f ? f->generics : NULL);
    return ec.known && ec.trivial;
}

static bool arc_is_harmless_call_for_arr_state(const IrModule *m, const IrFunc *f,
                                               const IrInst *ins, const ArcArrKey *key) {
    if (!ins || (ins->op != IR_APPLY_OP && ins->op != IR_BEGIN_APPLY_OP)) return false;
    if (ins->operand_count < 1 || !ins->operands[0] || !ins->operands[0]->def ||
        ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ins->operands[0]->def->at.func->symbol;
    /* Constructing a brand-new trivial-element Array cannot alias or mutate key->root. */
    if (ins->op == IR_APPLY_OP &&
        (strcmp(sym, "$sSa9repeating5countSayxGx_SitcfC") == 0 ||
         strncmp(sym, "__rapidc_arr_rep_", 17) == 0)) {
        if (ins->result_count == 1 && arc_is_trivial_array_addr_or_val(m, f, ins->results[0]))
            return true;
    }
    /* Read-only queries on a trivial-element Array cannot mutate or retain any array. */
    if (ins->op == IR_APPLY_OP &&
        (strcmp(sym, "$sSa5countSivg") == 0 ||
         strcmp(sym, "$sSa7isEmptySbvg") == 0 ||
         strcmp(sym, "$sSlsE7isEmptySbvg") == 0 ||
         strcmp(sym, "$sSayxSicig") == 0)) {
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        if (arc_is_trivial_array_addr_or_val(m, f, arr))
            return true;
    }
    /* Subscript._modify on a DISTINCT local alloc_stack trivial-element Array cannot
     * mutate or alias key->root (provided key->root is also a local alloc_stack). */
    if (ins->op == IR_BEGIN_APPLY_OP && strcmp(sym, "$sSayxSiciM") == 0 &&
        key->root && key->root->def && key->root->def->op == IR_ALLOC_STACK_OP) {
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        ArcArrKey ak;
        if (arc_trace_arr_key_from_addr(arr, &ak) && ak.root &&
            ak.root->def && ak.root->def->op == IR_ALLOC_STACK_OP &&
            ak.root != key->root &&
            arc_is_trivial_array_addr_or_val(m, f, arr))
            return true;
    }
    return false;
}

static bool arc_is_pure_for_arr_state(const IrInst *ins) {
    if (!ins) return false;
    if (ins->op == IR_IS_UNIQUE_OP) return true;
    if (ins->op == IR_LOAD_OP && (ins->at.flags & IR_F_TRIVIAL)) return true;
    if (ins->op == IR_BUILTIN_OP &&
        sv_eq_cstr(ins->at.text, "castBitPatternFromBridgeObject"))
        return true;
    if (ins->op == IR_APPLY_OP && ins->operand_count == 2 && ins->operands[0] &&
        ins->operands[0]->def && ins->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        ins->operands[0]->def->at.func && ins->operands[0]->def->at.func->symbol) {
        const char *sym = ins->operands[0]->def->at.func->symbol;
        return strcmp(sym, "swift_isUniquelyReferenced_nonNull_native") == 0 ||
               strcmp(sym, "swift_isUniquelyReferenced_nonNull_bridgeObject") == 0;
    }
    return false;
}

static bool arc_is_uniq_preserving_array_mut(const IrInst *ins, const ArcArrKey *key,
                                             uint8_t *st_out) {
    /* Only valid for Swift Array<T> mutations (append / subscript._modify / removeLast)
     * when the call operates directly on key->root (with key->flds) and cannot escape. */
    if (!ins || (ins->op != IR_APPLY_OP && ins->op != IR_BEGIN_APPLY_OP)) return false;
    if (ins->operand_count < 2 || !ins->operands[0] || !ins->operands[0]->def ||
        ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ins->operands[0]->def->at.func->symbol;
    bool is_append = (strcmp(sym, "$sSa6appendyyxnF") == 0 ||
                      (ins->op == IR_APPLY_OP && ins->operand_count == 3 &&
                       strncmp(sym, "__rapidc_arr_append_grow_", 25) == 0));
    bool is_modify = (strcmp(sym, "$sSayxSiciM") == 0 ||
                      (ins->op == IR_APPLY_OP && ins->operand_count == 4 &&
                       strcmp(sym, "$sSayxSicis") == 0));
    bool is_remove_last = (ins->op == IR_APPLY_OP &&
                           (ins->operand_count == 2 || ins->operand_count == 3) &&
                           (strcmp(sym, "$sSmsSKRzrlE10removeLast7ElementSTQzyF") == 0 ||
                            strcmp(sym, "$sSa17_customRemoveLastxSgyF") == 0)) ||
                          (ins->op == IR_APPLY_OP &&
                           (ins->operand_count == 3 || ins->operand_count == 4) &&
                           strcmp(sym, "$sSa6remove2atxSi_tF") == 0);
    if (!is_append && !is_modify && !is_remove_last) return false;
    /* Check element type is trivial so COW element ops cannot retain the array. */
    const IrValue *arr_arg = ins->operands[ins->operand_count - 1];
    ArcArrKey ak;
    if (!arc_trace_arr_key_from_addr(arr_arg, &ak) || !arc_arr_key_is_array_of(key, &ak))
        return false;
    if (!arr_arg->ty || !ty_is(arr_arg->ty, TY_NOMINAL)) return false;
    const Dcl *ad = ty_decl(arr_arg->ty);
    if (!ad || !sv_eq_cstr(ad->name, "Array")) return false;
    if (!arr_arg->ty->as.nominal.args || arr_arg->ty->as.nominal.arg_count != 1) return false;
    TlClass ec = tl_class(ins->block->func->module->cx, arr_arg->ty->as.nominal.args[0],
                          ins->block->func->generics);
    if (!ec.known || !ec.trivial) return false;
    /* removeLast guarantees NATIVE | UNIQUE_IF_NONEMPTY (5u);
     * append / subscript._modify guarantee NATIVE | UNIQUE | UNIQUE_IF_NONEMPTY (7u). */
    *st_out = is_remove_last ? 5u : 7u;
    return true;
}

typedef struct ArcArrState {
    uint8_t st;
    const IrValue *active_mut_tok;
    const IrValue *active_mut_addr;
    uint8_t active_mut_st;
} ArcArrState;

static void arc_arr_state_reset(ArcArrState *s, uint8_t st) {
    s->st = st;
    s->active_mut_tok = NULL;
    s->active_mut_addr = NULL;
    s->active_mut_st = 0;
}

/* Shared per-instruction transfer function for both dataflow propagation and
 * inline uniqueness-call folding so the two cannot diverge. */
static const IrInst *arc_arr_state_step(const IrModule *m, const IrFunc *f,
                                        const ArcArrKey *key, bool root_is_guar_val,
                                        bool root_non_esc, const IrInst *ins,
                                        ArcArrState *s) {
    if (root_is_guar_val) {
        /* An immutable @guaranteed SSA Array value never changes its
         * native/strict tag bits across any instruction or call. */
        s->st &= 9u;
        return ins;
    }
    uint8_t mut_st = 0;
    if (arc_is_uniq_preserving_array_mut(ins, key, &mut_st)) {
        if (ins->op == IR_BEGIN_APPLY_OP && ins->result_count >= 2 &&
            ins->results[0] && ins->results[1]) {
            s->active_mut_addr = ins->results[0];
            s->active_mut_tok = ins->results[1];
            s->active_mut_st = (uint8_t)(mut_st | 8u);
        } else {
            /* If already uniquely referenced (bit 2), removeLast on a
             * trivial-element Array keeps the unique native buffer even
             * when count drops to 0. */
            s->st = (uint8_t)(mut_st | 8u | ((s->st & 2u) ? 2u : 0u));
        }
    } else if (ins->op == IR_END_APPLY_OP) {
        if (s->active_mut_tok && ins->operand_count >= 1 &&
            ins->operands[0] == s->active_mut_tok) {
            arc_arr_state_reset(s, s->active_mut_st);
        } else if (!root_non_esc) {
            arc_arr_state_reset(s, 0);
        }
    } else if (arc_is_pure_for_arr_state(ins)) {
        /* Pure refcount query / trivial load / bitcast cannot mutate or alias the array. */
    } else if (arc_is_harmless_call_for_arr_state(m, f, ins, key)) {
        if (ins->op == IR_BEGIN_APPLY_OP) {
            if (!s->active_mut_tok && ins->result_count >= 2 &&
                ins->results[0] && ins->results[1]) {
                s->active_mut_addr = ins->results[0];
                s->active_mut_tok = ins->results[1];
                s->active_mut_st = s->st;
            } else {
                arc_arr_state_reset(s, 0);
            }
        }
    } else if (root_non_esc &&
               (ins->op == IR_APPLY_OP || ins->op == IR_BEGIN_APPLY_OP ||
                ins->op == IR_PARTIAL_APPLY_OP || ins->op == IR_WITNESS_METHOD_OP ||
                ins->op == IR_DESTROY_ADDR_OP || ins->op == IR_COPY_ADDR_OP ||
                ins->op == IR_BUILTIN_OP) &&
               !arc_inst_touches_slot(ins, key->root)) {
        /* Non-escaping local Array cannot be mutated or aliased by unrelated calls. */
    } else if (ins->op == IR_COPY_VALUE_OP) {
        if (!root_non_esc || arc_inst_touches_slot(ins, key->root))
            s->st &= (uint8_t)~6u;
    } else if (ins->op == IR_COND_FAIL_OP && (s->st & 4u) &&
               ins->operand_count >= 1 && ins->operands[0] &&
               ins->operands[0]->def &&
               ins->operands[0]->def->op == IR_BUILTIN_OP &&
               ins->operands[0]->def->operand_count == 2 &&
               (sv_eq_cstr(ins->operands[0]->def->at.text, "cmp_uge_Int64") ||
                sv_eq_cstr(ins->operands[0]->def->at.text, "cmp_uge_Word"))) {
        /* Passing an unsigned bounds check `idx < count` proves
         * `count >= 1`, promoting UNIQUE_IF_NONEMPTY to UNIQUE. */
        const IrValue *cnt = ins->operands[0]->def->operands[1];
        if (cnt && cnt->def && cnt->def->op == IR_LOAD_OP &&
            (cnt->def->at.flags & IR_F_TRIVIAL) &&
            cnt->def->operand_count == 1 && cnt->def->operands[0] &&
            cnt->def->operands[0]->def &&
            cnt->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP &&
            cnt->def->operands[0]->def->operand_count == 1 &&
            cnt->def->operands[0]->def->operands[0] &&
            cnt->def->operands[0]->def->operands[0]->def &&
            cnt->def->operands[0]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
            cnt->def->operands[0]->def->operands[0]->def->operand_count == 2) {
            const IrInst *irp = cnt->def->operands[0]->def->operands[0]->def;
            if (irp->operands[1] && irp->operands[1]->def &&
                irp->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                sv_eq_cstr(irp->operands[1]->def->at.text, "16") &&
                irp->operands[0] && irp->operands[0]->def &&
                irp->operands[0]->def->op == IR_BUILTIN_OP &&
                (sv_eq_cstr(irp->operands[0]->def->at.text, "inttoptr_RawPointer") ||
                 sv_eq_cstr(irp->operands[0]->def->at.text, "inttoptr_Word")) &&
                irp->operands[0]->def->operand_count == 1 &&
                irp->operands[0]->def->operands[0] &&
                irp->operands[0]->def->operands[0]->def &&
                irp->operands[0]->def->operands[0]->def->op == IR_BUILTIN_OP &&
                irp->operands[0]->def->operands[0]->def->operand_count == 2 &&
                (sv_eq_cstr(irp->operands[0]->def->operands[0]->def->at.text, "and_Int64") ||
                 sv_eq_cstr(irp->operands[0]->def->operands[0]->def->at.text, "and_Word"))) {
                ArcArrKey ck_b;
                if (arc_trace_arr_key_from_bits(
                        irp->operands[0]->def->operands[0]->def->operands[0],
                        &ck_b) &&
                    arc_same_arr_key(&ck_b, key)) {
                    s->st |= 15u;
                }
            }
        }
    } else if (ins->op == IR_LOAD_OP && (ins->at.flags & IR_F_COPY) &&
               ins->result_count == 1 && ins->next &&
               ins->next->op == IR_APPLY_OP &&
               ins->next->operand_count == 2 &&
               ins->next->operands[1] == ins->results[0] &&
               arc_is_array_read_or_modify_callee(ins->next->operands[0]) &&
               ins->next->next &&
               ins->next->next->op == IR_DESTROY_VALUE_OP &&
               ins->next->next->operand_count == 1 &&
               ins->next->next->operands[0] == ins->results[0] &&
               ins->results[0]->uses == 2u) {
        /* Transient single-block read-only count/isEmpty copy
         * finishes its destroy before the block continues. */
        return ins->next->next;
    } else if (ins->op == IR_LOAD_OP && (ins->at.flags & IR_F_COPY)) {
        const IrValue *r = ins->operand_count >= 1 ? slot_root_of(ins->operands[0]) : NULL;
        if (!root_non_esc) {
            if (!(r && r->def && r->def->op == IR_ALLOC_STACK_OP && r != key->root))
                s->st &= (uint8_t)~6u;
        } else if (arc_inst_touches_slot(ins, key->root)) {
            s->st &= (uint8_t)~6u;
        }
    } else if (ins->op == IR_DESTROY_VALUE_OP && root_non_esc &&
               !arc_inst_touches_slot(ins, key->root)) {
        /* Destroying an unrelated value cannot affect a
         * non-escaping local Array's native or unique bits. */
    } else if (ins->op == IR_TRY_APPLY_OP || ir_may_call(ins) || ir_may_yield(ins)) {
        arc_arr_state_reset(s, 0);
    } else if (ins->op == IR_STORE_OP) {
        uint8_t init_st = 0;
        const IrValue *st_dst = NULL;
        if (ins->operand_count == 2 && (ins->at.flags & IR_F_INIT) &&
            key->nflds == 3 && key->root->def && key->root->def->op == IR_ALLOC_STACK_OP) {
            st_dst = ins->operands[1];
            while (st_dst && st_dst->def && st_dst->def->op == IR_BEGIN_ACCESS_OP &&
                   st_dst->def->at.number == IR_ACCESS_MODIFY &&
                   st_dst->def->operand_count == 1)
                st_dst = st_dst->def->operands[0];
        }
        bool init_match = (st_dst != NULL && st_dst == key->root && ins->operands[0] != NULL &&
                           arc_is_fresh_native_array_val(f, ins->operands[0], &init_st, 0));
        if (init_match && ins->operands[0]->uses > 1u) {
            for (uint32_t ub = 0; ub < f->blocks.count && init_match; ub++) {
                for (const IrInst *ui = f->blocks.items[ub]->first; ui && init_match; ui = ui->next) {
                    if (ui == ins) continue;
                    if (inst_uses_value(ui, ins->operands[0]) &&
                        ui->op != IR_STRUCT_EXTRACT_OP &&
                        ui->op != IR_DEBUG_VALUE_OP &&
                        ui->op != IR_FIX_LIFETIME_OP)
                        init_match = false;
                }
            }
        }
        if (init_match) {
            arc_arr_state_reset(s, (uint8_t)(init_st | 8u));
        } else {
            bool is_active_mut_store =
                (s->active_mut_addr && ins->operand_count == 2 &&
                 (ins->at.flags & IR_F_TRIVIAL) &&
                 ins->operands[1] == s->active_mut_addr);
            if (!is_active_mut_store &&
                !(root_non_esc && ins->operand_count == 2 &&
                  !arc_val_may_reference_slot(ins->operands[1], key->root, 0)) &&
                !arc_store_is_safe_for_arr_state(ins, key)) {
                arc_arr_state_reset(s, 0);
            }
        }
    } else if (ins->op == IR_COPY_ADDR_OP || ins->op == IR_DESTROY_ADDR_OP ||
               ins->op == IR_DESTROY_VALUE_OP) {
        for (uint32_t k = 0; k < ins->operand_count; k++) {
            if (slot_root_of(ins->operands[k]) == key->root) {
                arc_arr_state_reset(s, 0);
                break;
            }
        }
        if (ins->op == IR_DESTROY_VALUE_OP &&
            (!root_non_esc || arc_inst_touches_slot(ins, key->root)))
            s->st &= (uint8_t)~6u;
    }
    return ins;
}

static bool arc_dom_native_unique_fold(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (!f || !f->blocks.count || f->block_count > 512u) return false;
    bool any = false;
    for (int round = 0; round < 16; round++) {
        ir_preds(f);
        /* Collect distinct array keys that have an is_unique or nonnative cond_br. */
        ArcArrKey keys[16];
        uint32_t nkeys = 0;
        for (uint32_t b = 0; b < f->blocks.count && nkeys < 16; b++) {
            IrInst *t = f->blocks.items[b]->last;
            if (!t || t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
            const IrValue *c = t->operands[0];
            if (!c || !c->def || c->def->op != IR_IS_UNIQUE_OP || c->def->operand_count != 1)
                continue;
            ArcArrKey k;
            if (!arc_trace_arr_key_from_addr(c->def->operands[0], &k)) continue;
            bool dup = false;
            for (uint32_t j = 0; j < nkeys; j++) if (arc_same_arr_key(&keys[j], &k)) dup = true;
            if (!dup) keys[nkeys++] = k;
        }
        for (uint32_t b = 0; b < f->blocks.count && nkeys < 16; b++) {
            IrInst *t = f->blocks.items[b]->last;
            if (!t || t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
            ArcArrKey k;
            if (!arc_is_nonnative_cond_key(t->operands[0], &k)) continue;
            bool dup = false;
            for (uint32_t j = 0; j < nkeys; j++) if (arc_same_arr_key(&keys[j], &k)) dup = true;
            if (!dup) keys[nkeys++] = k;
        }
        if (!nkeys) break;

        bool round_chg = false;
        uint32_t bc = f->block_count ? f->block_count : 1;
        for (uint32_t ki = 0; ki < nkeys; ki++) {
            const ArcArrKey *key = &keys[ki];
            bool root_is_guar_val = (key->root && !key->root->def &&
                                     !key->root->is_addr &&
                                     key->root->own == IR_GUARANTEED &&
                                     key->nflds == 3);
            bool root_non_esc = (key->nflds == 3 &&
                                 arc_is_non_escaping_local_arr_slot(m, f, key->root, arena));
            /* state bits:
             *   1 = NATIVE
             *   2 = UNIQUE (implies NATIVE)
             *   4 = UNIQUE_IF_NONEMPTY (promotes to 7 on false edge of isEmpty)
             *   8 = NATIVE_STRICT (no low tag bit 0, safe for nonNull_native)
             *   0x80 = unvisited. */
            uint8_t *in_st = ONE_NEW_N(arena, uint8_t, bc);
            uint8_t *end_st = ONE_NEW_N(arena, uint8_t, bc);
            for (uint32_t i = 0; i < bc; i++) { in_st[i] = 0x80; end_st[i] = 0x80; }
            in_st[f->blocks.items[0]->id] = 0;

            bool df_chg = true;
            for (uint32_t it = 0; it < bc * 4u + 4u && df_chg; it++) {
                df_chg = false;
                for (uint32_t b = 0; b < f->blocks.count; b++) {
                    IrBlock *bb = f->blocks.items[b];
                    if (in_st[bb->id] == 0x80) continue;
                    ArcArrState s = {.st = in_st[bb->id]};
                    for (const IrInst *ins = bb->first; ins; ins = ins->next) {
                        ins = arc_arr_state_step(m, f, key, root_is_guar_val, root_non_esc, ins, &s);
                    }
                    uint8_t st = s.st;
                    if (end_st[bb->id] != st) { end_st[bb->id] = st; df_chg = true; }
                    IrInst *tm = bb->last;
                    if (!tm) continue;
                    ArcArrKey ck;
                    uint32_t nonempty_succ = 2u;
                    bool nn_strict = false;
                    bool is_nn = (tm->op == IR_COND_BR_OP && tm->at.succ_count == 2 &&
                                  arc_is_nonnative_cond_key_ex(tm->operands[0], &ck, &nn_strict) &&
                                  arc_same_arr_key(&ck, key));
                    bool is_uq = (tm->op == IR_COND_BR_OP && tm->at.succ_count == 2 &&
                                  arc_is_unique_native_cond_key(tm->operands[0], &ck, 0) &&
                                  arc_same_arr_key(&ck, key));
                    bool is_ie = (tm->op == IR_COND_BR_OP && tm->at.succ_count == 2 &&
                                  arc_is_isempty_cond_key(tm->operands[0], &ck, &nonempty_succ) &&
                                  arc_same_arr_key(&ck, key));
                    for (uint32_t s = 0; s < tm->at.succ_count; s++) {
                        IrBlock *dst = tm->at.succs[s].block;
                        if (!dst || dst->id >= bc) continue;
                        uint8_t est = st;
                        if (is_nn && s == 1) est |= nn_strict ? 9u : 1u;
                        if (is_uq && s == 0) est |= 15u;
                        if (is_ie && s == nonempty_succ && (est & 4u)) est |= 15u;
                        if (root_is_guar_val) est &= 9u;
                        if (in_st[dst->id] == 0x80) {
                            in_st[dst->id] = est;
                            df_chg = true;
                        } else {
                            uint8_t met = (uint8_t)(in_st[dst->id] & est);
                            if (met != in_st[dst->id]) { in_st[dst->id] = met; df_chg = true; }
                        }
                    }
                }
            }

            bool key_chg = false;
            const Ty *i1_ty = ty_builtin(m->cx, "Int1");
            for (uint32_t b = 0; b < f->blocks.count; b++) {
                IrBlock *bb = f->blocks.items[b];
                uint8_t st = end_st[bb->id];
                if (st == 0x80 || st == 0) continue;
                /* Fold inline swift_isUniquelyReferenced_nonNull_native calls when UNIQUE
                 * is proven at entry to the call inside bb. */
                if ((in_st[bb->id] & 2u) && i1_ty) {
                    ArcArrState cs = {.st = in_st[bb->id]};
                    for (IrInst *it = bb->first; it; ) {
                        IrInst *nx = it->next;
                        if (it->op == IR_APPLY_OP && it->operand_count == 2 &&
                            it->result_count == 1 && (cs.st & 2u) &&
                            it->operands[0] && it->operands[0]->def &&
                            it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                            it->operands[0]->def->at.func &&
                            it->operands[0]->def->at.func->symbol &&
                            strcmp(it->operands[0]->def->at.func->symbol,
                                   "swift_isUniquelyReferenced_nonNull_native") == 0) {
                            ArcArrKey uk;
                            if (arc_is_unique_native_cond_key(it->results[0], &uk, 0) &&
                                arc_same_arr_key(&uk, key)) {
                                IrInst *one = ir_insert_before(
                                    it, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = i1_ty,
                                               .text = arena_copy_sv(m->cx->arena, sv_make("1", 1))},
                                    NULL, 0);
                                if (one && one->result_count == 1) {
                                    replace_single_value(f, arena, it->results[0], one->results[0]);
                                    ir_remove(it);
                                    key_chg = true;
                                }
                                it = nx;
                                continue;
                            }
                        }
                        const IrInst *after = arc_arr_state_step(
                            m, f, key, root_is_guar_val, root_non_esc, it, &cs);
                        if (after != it) {
                            it = after ? after->next : NULL;
                            continue;
                        }
                        it = nx;
                    }
                }
                IrInst *tm = bb->last;
                if (!tm || tm->op != IR_COND_BR_OP || tm->at.succ_count != 2) continue;
                ArcArrKey ck;
                if ((st & 1u) && arc_is_nonnative_cond_key(tm->operands[0], &ck) &&
                    arc_same_arr_key(&ck, key)) {
                    arc_rewrite_cond_br_to_br(tm, 1, arena);
                    key_chg = true;
                } else if ((st & 2u) && tm->operands[0]->def &&
                           tm->operands[0]->def->op == IR_IS_UNIQUE_OP &&
                           tm->operands[0]->def->operand_count == 1 &&
                           arc_trace_arr_key_from_addr(tm->operands[0]->def->operands[0], &ck) &&
                           arc_same_arr_key(&ck, key)) {
                    IrInst *uq_inst = tm->operands[0]->def;
                    arc_rewrite_cond_br_to_br(tm, 0, arena);
                    if (uq_inst->result_count == 1 && uq_inst->results[0]->uses == 0)
                        ir_remove(uq_inst);
                    key_chg = true;
                }
            }
            if (key_chg) {
                /* Sweep any dead is_unique ops left behind after branch folding. */
                for (uint32_t b = 0; b < f->blocks.count; b++) {
                    for (IrInst *it = f->blocks.items[b]->first; it; ) {
                        IrInst *nx = it->next;
                        if (it->op == IR_IS_UNIQUE_OP && it->result_count == 1 &&
                            it->results[0]->uses == 0)
                            ir_remove(it);
                        it = nx;
                    }
                }
                (void)arc_remove_unreachable_blocks(f, arena);
                round_chg = true;
                any = true;
                break;
            }
        }
        if (!round_chg) break;
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *it = f->blocks.items[b]->first; it; ) {
            IrInst *nx = it->next;
            if (it->op == IR_IS_UNIQUE_OP && it->result_count == 1 &&
                it->results[0]->uses == 0) {
                ir_remove(it);
                any = true;
            }
            it = nx;
        }
    }
    return any;
}

/* Lower surviving non-loop BridgeObject is_unique checks immediately guarded by
 * a strict non-native test (0xc000000000000001) to swift_isUniquelyReferenced_nonNull_native.
 * Runs only after local-array elimination and only outside natural loops so loop
 * hoisting passes still recognize IR_IS_UNIQUE_OP. */
static bool arc_lower_native_is_unique(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (!f || !f->blocks.count || f->block_count > 1024u) return false;
    ir_preds(f);
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !raw_ty) return false;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb->first || bb->first->op != IR_IS_UNIQUE_OP || bb->first->operand_count != 1 ||
            bb->first->result_count != 1)
            continue;
        IrInst *it = bb->first;
        if (!arc_is_bridge_raw_addr(it->operands[0])) continue;
        if (bb->preds.count != 1) continue;
        IrBlock *pb = bb->preds.items[0];
        if (!pb || !pb->last || pb->last->op != IR_COND_BR_OP || pb->last->at.succ_count != 2)
            continue;
        if (pb->last->at.succs[1].block != bb) continue;
        ArcArrKey pk, uk;
        bool strict = false;
        if (!arc_is_nonnative_cond_key_ex(pb->last->operands[0], &pk, &strict) || !strict)
            continue;
        if (!arc_trace_arr_key_from_addr(it->operands[0], &uk) || !arc_same_arr_key(&pk, &uk))
            continue;
        /* Leave local alloc_stack arrays alone so unique-elim / loop-hoist passes handle them. */
        if (uk.root && uk.root->def && uk.root->def->op == IR_ALLOC_STACK_OP) continue;
        IrFunc *uq_fn = arc_get_or_make_uniq_native_fn(m);
        if (!uq_fn) continue;
        (void)arena;
        IrValue *raw_ad = it->operands[0];
        IrValue *ap = ir_insert_before(it, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                       NULL, NULL, 0)->results[0];
        IrValue *pa = ir_insert_before(it, IR_POINTER_TO_ADDRESS_OP, &ap, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *bits = ir_insert_before(it, IR_LOAD_OP, &pa, 1,
                                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *mask = ir_insert_before(it, IR_INTEGER_LITERAL_OP, NULL, 0,
                                         &(IrAttrs){.ty = i64_ty,
                                                    .text = arena_copy_sv(m->cx->arena,
                                                                          sv_make("1152921504606846968", 19))},
                                         NULL, 0)->results[0];
        IrValue *an_ops[2] = {bits, mask};
        IrValue *masked = ir_insert_before(it, IR_BUILTIN_OP, an_ops, 2,
                                           &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                           &i64_ty, 1)->results[0];
        IrValue *ptr = ir_insert_before(it, IR_BUILTIN_OP, &masked, 1,
                                        &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                        &raw_ty, 1)->results[0];
        IrValue *fref = ir_insert_before(it, IR_FUNCTION_REF_OP, NULL, 0,
                                         &(IrAttrs){.func = uq_fn}, NULL, 0)->results[0];
        IrValue *call_ops[2] = {fref, ptr};
        IrInst *nc = ir_insert_before(it, IR_APPLY_OP, call_ops, 2, NULL, NULL, 0);
        if (nc && nc->result_count == 1) {
            replace_single_value(f, arena, it->results[0], nc->results[0]);
            ir_remove(it);
            changed = true;
        }
    }
    return changed;
}

/* Eliminates retain/release on a read-only native inner `Array<T>` (trivial T)
 * loaded from a `@guaranteed` outer `Array<Array<T>>` parameter solely for a
 * fast-path lowered loop iteration. The slow path (non-native inner array) keeps
 * the original `load [copy]` + `makeIterator` sequence. */
static bool arc_trace_guar_array_elem_addr(const IrValue *elem_ad, const IrValue **param_out) {
    if (!elem_ad || !elem_ad->def || elem_ad->def->op != IR_INDEX_ADDR_OP ||
        elem_ad->def->operand_count != 2)
        return false;
    const IrValue *p = elem_ad->def->operands[0];
    if (!p || !p->def || p->def->op != IR_POINTER_TO_ADDRESS_OP ||
        p->def->operand_count != 1)
        return false;
    p = p->def->operands[0];
    if (!p || !p->def || p->def->op != IR_INDEX_RAW_POINTER_OP ||
        p->def->operand_count != 2 || !p->def->operands[1] ||
        !p->def->operands[1]->def ||
        p->def->operands[1]->def->op != IR_INTEGER_LITERAL_OP ||
        !sv_eq_cstr(p->def->operands[1]->def->at.text, "32"))
        return false;
    p = p->def->operands[0];
    if (!p || !p->def || p->def->op != IR_BUILTIN_OP || p->def->operand_count != 1 ||
        (!sv_eq_cstr(p->def->at.text, "inttoptr_Word") &&
         !sv_eq_cstr(p->def->at.text, "inttoptr_RawPointer")))
        return false;
    p = p->def->operands[0];
    if (!p || !p->def || p->def->op != IR_BUILTIN_OP || p->def->operand_count != 2 ||
        (!sv_eq_cstr(p->def->at.text, "and_Word") &&
         !sv_eq_cstr(p->def->at.text, "and_Int64")))
        return false;
    p = p->def->operands[0];
    if (!p || !p->def || p->def->op != IR_BUILTIN_OP || p->def->operand_count != 1 ||
        !sv_eq_cstr(p->def->at.text, "castBitPatternFromBridgeObject"))
        return false;
    const IrValue *cur = p->def->operands[0];
    uint32_t steps = 0;
    while (cur && cur->def && cur->def->op == IR_STRUCT_EXTRACT_OP &&
           cur->def->operand_count == 1 && steps < 4u) {
        cur = cur->def->operands[0];
        steps++;
    }
    if (steps != 3u || !cur || cur->def || cur->is_addr || cur->own != IR_GUARANTEED)
        return false;
    if (!cur->ty || !ty_is(cur->ty, TY_NOMINAL)) return false;
    const Dcl *ad = ty_decl(cur->ty);
    if (!ad || !sv_eq_cstr(ad->name, "Array")) return false;
    if (param_out) *param_out = cur;
    return true;
}

static bool arc_call_safe_for_guar_arr_borrow(const IrModule *m, const IrFunc *f,
                                              const IrInst *ins, const IrValue *param) {
    if (!ir_may_call(ins)) return true;
    if (ins->op != IR_APPLY_OP || ins->operand_count < 1 || !ins->operands[0] ||
        !ins->operands[0]->def || ins->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ins->operands[0]->def->at.func || !ins->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ins->operands[0]->def->at.func->symbol;
    if (strcmp(sym, "swift_isUniquelyReferenced_nonNull_native") == 0 ||
        strcmp(sym, "swift_isUniquelyReferenced_nonNull_bridgeObject") == 0)
        return !arc_inst_touches_slot(ins, param);
    if (strcmp(sym, "$sSa6appendyyxnF") == 0 ||
        strcmp(sym, "$sSa5countSivg") == 0 ||
        strcmp(sym, "$sSa7isEmptySbvg") == 0 ||
        strcmp(sym, "$sSlsE7isEmptySbvg") == 0 ||
        strcmp(sym, "$sSayxSicig") == 0) {
        const IrValue *arr = ins->operands[ins->operand_count - 1];
        const IrValue *rt = arr;
        for (int d = 0; d < 8 && rt && rt->def; d++) {
            if ((rt->def->op == IR_BEGIN_ACCESS_OP || rt->def->op == IR_STRUCT_ELEMENT_ADDR_OP) &&
                rt->def->operand_count == 1)
                rt = rt->def->operands[0];
            else
                break;
        }
        if (rt && rt->is_addr && rt->def && rt->def->op == IR_ALLOC_STACK_OP &&
            arc_is_trivial_array_addr_or_val(m, f, arr) &&
            !arc_inst_touches_slot(ins, param))
            return true;
    }
    return false;
}

static bool arc_inner_loop_safe_for_guar_borrow(const IrModule *m, const IrFunc *f,
                                                IrBlock *start_bb, IrBlock *stop_bb,
                                                const IrValue *param, Arena *arena) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *seen = ONE_NEW_N(arena, bool, bc);
    IrBlock **q = ONE_NEW_N(arena, IrBlock *, bc);
    uint32_t qh = 0, qt = 0;
    if (start_bb->id >= bc || stop_bb->id >= bc) return false;
    seen[start_bb->id] = true;
    q[qt++] = start_bb;
    while (qh < qt) {
        IrBlock *bb = q[qh++];
        if (bb == stop_bb) continue;
        for (const IrInst *it = bb->first; it; it = it->next) {
            if (!arc_call_safe_for_guar_arr_borrow(m, f, it, param)) return false;
            if (it->op == IR_STORE_OP && it->operand_count == 2) {
                const IrValue *dst = it->operands[1];
                if (arc_val_may_reference_slot(dst, param, 0)) return false;
            }
            if ((it->op == IR_COPY_ADDR_OP || it->op == IR_DESTROY_ADDR_OP ||
                 it->op == IR_DESTROY_VALUE_OP) &&
                arc_inst_touches_slot(it, param))
                return false;
        }
        if (!bb->last) return false;
        for (uint32_t s = 0; s < bb->last->at.succ_count; s++) {
            IrBlock *dst = bb->last->at.succs[s].block;
            if (!dst || dst->id >= bc) return false;
            if (dst == stop_bb) continue;
            if (!seen[dst->id]) {
                seen[dst->id] = true;
                q[qt++] = dst;
            }
        }
    }
    return true;
}

static void arc_append_br_arg_local(IrInst *br, IrValue *arg, Arena *arena) {
    uint32_t nc = br->operand_count + 1;
    IrValue **ops = ONE_NEW_N(arena, IrValue *, nc);
    for (uint32_t k = 0; k < br->operand_count; k++) ops[k] = br->operands[k];
    ops[br->operand_count] = arg;
    br->operands = ops;
    br->operand_count = nc;
    br->at.succs[0].count++;
    arg->uses++;
}

static bool arc_borrow_guar_array_elem_iter(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (!f || !f->blocks.count || f->block_count + 4u > 256u) return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    const Ty *raw_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!word_ty || !raw_ty || !i1_ty) return false;
    ir_preds(f);
    bool changed = false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb_join = f->blocks.items[bi];
        if (!bb_join || bb_join->params.count != 1 || bb_join->preds.count != 2) continue;
        IrValue *is_fast_p = bb_join->params.items[0];
        if (!is_fast_p->ty || !ty_is(is_fast_p->ty, TY_BUILTIN) ||
            !sv_eq_cstr(is_fast_p->ty->as.builtin, "Int1"))
            continue;
        if (!bb_join->first || bb_join->first->op != IR_DEALLOC_STACK_OP ||
            bb_join->first->operand_count != 1)
            continue;
        IrValue *box_slot = bb_join->first->operands[0];
        if (!box_slot || !box_slot->def || box_slot->def->op != IR_ALLOC_STACK_OP) continue;
        if (!arc_is_trivial_array_addr_or_val(m, f, box_slot)) continue;
        IrBlock *bb_chk = box_slot->def->block;
        if (!bb_chk || !bb_chk->last || bb_chk->last->op != IR_COND_BR_OP ||
            bb_chk->last->at.succ_count != 2)
            continue;
        IrBlock *bb_slow = bb_chk->last->at.succs[0].block;
        IrBlock *bb_fast = bb_chk->last->at.succs[1].block;
        if (!bb_fast || !bb_slow || bb_fast == bb_slow ||
            bb_fast->preds.count != 1 || bb_slow->preds.count != 1)
            continue;
        if (!bb_fast->last || bb_fast->last->op != IR_BR_OP ||
            bb_fast->last->at.succ_count != 1 ||
            bb_fast->last->at.succs[0].block != bb_join ||
            bb_fast->last->at.succs[0].count != 1 ||
            !arc_is_one_int_lit(bb_fast->last->operands[bb_fast->last->at.succs[0].first]))
            continue;
        if (!bb_slow->last || bb_slow->last->op != IR_BR_OP ||
            bb_slow->last->at.succ_count != 1 ||
            bb_slow->last->at.succs[0].block != bb_join ||
            bb_slow->last->at.succs[0].count != 1 ||
            !arc_is_zero_int_lit(bb_slow->last->operands[bb_slow->last->at.succs[0].first]))
            continue;
        if (!bb_join->last || bb_join->last->op != IR_COND_BR_OP ||
            bb_join->last->at.succ_count != 2 ||
            bb_join->last->operands[0] != is_fast_p)
            continue;
        IrBlock *bb_fast_hdr = bb_join->last->at.succs[0].block;
        if (!bb_fast_hdr) continue;

        /* Verify bb_chk starts with `load [take] %tmp; dealloc_stack %tmp` and stores
         * it into `box_slot`, with `%tmp` filled from a fast load [copy] in a pred `bb_load`. */
        if (!bb_chk->first || bb_chk->first->op != IR_LOAD_OP ||
            !(bb_chk->first->at.flags & IR_F_TAKE) ||
            bb_chk->first->operand_count != 1 || bb_chk->first->result_count != 1)
            continue;
        IrValue *tmp_slot = bb_chk->first->operands[0];
        if (!tmp_slot || !tmp_slot->def || tmp_slot->def->op != IR_ALLOC_STACK_OP) continue;
        if (!bb_chk->first->next || bb_chk->first->next->op != IR_DEALLOC_STACK_OP ||
            bb_chk->first->next->operand_count != 1 ||
            bb_chk->first->next->operands[0] != tmp_slot)
            continue;

        /* Match bb_fast stores to (pos_slot, cnt_slot, ptr_slot) and copy_addr [take] box->keep. */
        IrValue *pos_slot = NULL, *cnt_slot = NULL, *ptr_slot = NULL, *keep_slot = NULL;
        IrInst *copy_keep = NULL;
        bool fast_ok = true;
        for (IrInst *it = bb_fast->first; it && it != bb_fast->last; it = it->next) {
            if (it->op == IR_COPY_ADDR_OP && it->operand_count == 2 &&
                (it->at.flags & IR_F_TAKE) && (it->at.flags & IR_F_INIT) &&
                it->operands[0] == box_slot && !copy_keep) {
                keep_slot = it->operands[1];
                copy_keep = it;
            } else if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                       (it->at.flags & IR_F_TRIVIAL)) {
                IrValue *sv = it->operands[0], *da = it->operands[1];
                if (arc_is_zero_int_lit(sv) && !pos_slot) {
                    pos_slot = da;
                } else if (sv && sv->def && sv->def->op == IR_LOAD_OP &&
                           (sv->def->at.flags & IR_F_TRIVIAL) && !cnt_slot) {
                    cnt_slot = da;
                } else if (sv && sv->def && sv->def->op == IR_INDEX_RAW_POINTER_OP &&
                           sv->def->operand_count == 2 &&
                           sv->def->operands[1]->def &&
                           sv->def->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                           sv->def->operands[1]->def->at.text.len == 2 &&
                           memcmp(sv->def->operands[1]->def->at.text.ptr, "32", 2) == 0 &&
                           !ptr_slot) {
                    ptr_slot = da;
                } else {
                    fast_ok = false;
                    break;
                }
            } else if (it->op == IR_INTEGER_LITERAL_OP || it->op == IR_BUILTIN_OP ||
                       it->op == IR_INDEX_RAW_POINTER_OP || it->op == IR_POINTER_TO_ADDRESS_OP ||
                       (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL))) {
                continue;
            } else {
                fast_ok = false;
                break;
            }
        }
        if (!fast_ok || !pos_slot || !cnt_slot || !ptr_slot || !keep_slot || !copy_keep)
            continue;
        if (!keep_slot->def || keep_slot->def->op != IR_ALLOC_STACK_OP || keep_slot->uses != 3u)
            continue;

        /* Find bb_rel (sole destroy_addr of keep_slot) and bb_disp (cond_br %is_fast, bb_rel, bb_slow_rel). */
        IrBlock *bb_rel = NULL, *bb_exit = NULL, *bb_disp = NULL;
        for (uint32_t bj = 0; bj < f->blocks.count; bj++) {
            IrBlock *b = f->blocks.items[bj];
            if (b->first && b->first->op == IR_DESTROY_ADDR_OP &&
                b->first->operand_count == 1 && b->first->operands[0] == keep_slot &&
                b->first->next == b->last && b->last && b->last->op == IR_BR_OP &&
                b->last->at.succ_count == 1 && b->preds.count == 1) {
                bb_rel = b;
                bb_exit = b->last->at.succs[0].block;
                bb_disp = b->preds.items[0];
                break;
            }
        }
        if (!bb_rel || !bb_exit || !bb_disp || !bb_disp->last ||
            bb_disp->last->op != IR_COND_BR_OP || bb_disp->last->at.succ_count != 2 ||
            bb_disp->last->operands[0] != is_fast_p ||
            bb_disp->last->at.succs[0].block != bb_rel ||
            bb_disp->last->at.succs[0].count != 0)
            continue;
        bool has_dealloc_keep = false;
        for (IrInst *it = bb_exit->first; it; it = it->next) {
            if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                it->operands[0] == keep_slot)
                has_dealloc_keep = true;
        }
        if (!has_dealloc_keep) continue;

        /* Verify bb_chk has a pred `bb_load` ending in: load [copy] %elem_ad; store [init] %tmp; br bb_chk. */
        IrBlock *bb_load = NULL;
        IrInst *ld_copy = NULL, *st_tmp = NULL;
        const IrValue *guar_param = NULL;
        for (uint32_t pi = 0; pi < bb_chk->preds.count; pi++) {
            IrBlock *pb = bb_chk->preds.items[pi];
            if (!pb || !pb->last || pb->last->op != IR_BR_OP ||
                pb->last->at.succ_count != 1 || pb->last->at.succs[0].block != bb_chk)
                continue;
            IrInst *st = pb->last->prev;
            IrInst *ld = st ? st->prev : NULL;
            if (!st || !ld || st->op != IR_STORE_OP || st->operand_count != 2 ||
                !(st->at.flags & IR_F_INIT) || st->operands[1] != tmp_slot)
                continue;
            if (ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1 ||
                st->operands[0] != ld->results[0] || ld->results[0]->uses != 1u)
                continue;
            const IrValue *param = NULL;
            if (!arc_trace_guar_array_elem_addr(ld->operands[0], &param)) continue;
            bb_load = pb;
            ld_copy = ld;
            st_tmp = st;
            guar_param = param;
            break;
        }
        if (!bb_load || !ld_copy || !st_tmp || !guar_param) continue;

        /* Confirm the inner fast loop cannot mutate or release guar_param. */
        if (!arc_inner_loop_safe_for_guar_borrow(m, f, bb_fast_hdr, bb_disp, guar_param, arena))
            continue;
        /* Also ensure bb_disp dominates? We check bb_rel is only reachable from bb_disp,
         * and bb_join dominates bb_fast_hdr -> bb_disp. */
        uint32_t bc = f->block_count ? f->block_count : 1;
        IrDom *dom = ir_dom(f, arena);
        if (!dom || bb_join->id >= bc || bb_disp->id >= bc ||
            !ir_dominates(dom, bb_join, bb_disp))
            continue;

        /* Rewrite:
         * 1. Move dealloc_stack %box from bb_join->first into bb_fast and bb_slow.
         * 2. Add %need_rel : Int1 to bb_join (bb_fast passes 1, bb_slow passes 0).
         * 3. Redirect bb_disp true edge through bb_chk_rel: cond_br %need_rel, bb_rel, bb_exit.
         * 4. Split bb_load before ld_copy: check nonnative bits read trivially from elem_ad;
         *    slow path executes original ld_copy/st_tmp -> bb_chk;
         *    fast path loads count & elems base directly and branches to bb_join(1, 0). */
        IrInst *da_box = bb_join->first;
        ir_insert_before(bb_fast->last, IR_DEALLOC_STACK_OP, &box_slot, 1, NULL, NULL, 0);
        ir_insert_before(bb_slow->last, IR_DEALLOC_STACK_OP, &box_slot, 1, NULL, NULL, 0);
        ir_remove(da_box);

        IrB mk_b = {.m = m, .f = f, .block = bb_join, .loc = ld_copy->loc, .scope = ld_copy->scope};
        IrValue *need_rel_p = irb_param(&mk_b, bb_join, i1_ty, false, IR_NONE);
        IrValue *one_f = ir_insert_before(
            bb_fast->last, IR_INTEGER_LITERAL_OP, NULL, 0,
            &(IrAttrs){.ty = i1_ty,
                       .text = arena_copy_sv(m->cx->arena, sv_make("1", 1))},
            NULL, 0)->results[0];
        IrValue *zero_s = ir_insert_before(
            bb_slow->last, IR_INTEGER_LITERAL_OP, NULL, 0,
            &(IrAttrs){.ty = i1_ty,
                       .text = arena_copy_sv(m->cx->arena, sv_make("0", 1))},
            NULL, 0)->results[0];
        arc_append_br_arg_local(bb_fast->last, one_f, m->cx->arena);
        arc_append_br_arg_local(bb_slow->last, zero_s, m->cx->arena);

        IrBlock *bb_chk_rel = irb_block(&mk_b);
        arc_place_after(f, bb_disp, bb_chk_rel);
        {
            IrB bc_b = {.m = m, .f = f, .block = bb_chk_rel, .loc = bb_disp->last->loc,
                        .scope = bb_disp->last->scope};
            IrSucc cs[2] = {{.block = bb_rel, .first = 1, .count = 0},
                            {.block = bb_exit, .first = 1, .count = 0}};
            (void)irb_inst(&bc_b, IR_COND_BR_OP, &need_rel_p, 1,
                           &(IrAttrs){.succs = cs, .succ_count = 2}, NULL, 0);
        }
        bb_disp->last->at.succs[0].block = bb_chk_rel;

        IrBlock *bb_load_slow = arc_split_block(&(IrB){.m = m, .f = f, .block = bb_load,
                                                       .loc = ld_copy->loc,
                                                       .scope = ld_copy->scope},
                                                bb_load, ld_copy);
        IrBlock *bb_load_fast = irb_block(&mk_b);
        arc_place_after(f, bb_load, bb_load_fast);

        IrValue *elem_ad = ld_copy->operands[0];
        {
            IrB bl = {.m = m, .f = f, .block = bb_load, .loc = ld_copy->loc,
                      .scope = ld_copy->scope};
            IrValue *ap = irb_inst(&bl, IR_ADDRESS_TO_POINTER_OP, &elem_ad, 1,
                                   NULL, NULL, 0)->results[0];
            IrValue *pw = irb_inst(&bl, IR_POINTER_TO_ADDRESS_OP, &ap, 1,
                                   &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&bl, IR_LOAD_OP, &pw, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *z = irb_inst(&bl, IR_INTEGER_LITERAL_OP, NULL, 0,
                                  &(IrAttrs){.ty = word_ty,
                                             .text = arena_copy_sv(m->cx->arena, sv_make("0", 1))},
                                  NULL, 0)->results[0];
            IrValue *nn_m = irb_inst(&bl, IR_INTEGER_LITERAL_OP, NULL, 0,
                                     &(IrAttrs){.ty = word_ty,
                                                .text = arena_copy_sv(m->cx->arena,
                                                                      sv_make("13835058055282163712", 20))},
                                     NULL, 0)->results[0];
            IrValue *an_ops[2] = {bits, nn_m};
            IrValue *masked = irb_inst(&bl, IR_BUILTIN_OP, an_ops, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Word")},
                                       &word_ty, 1)->results[0];
            IrValue *ne_ops[2] = {masked, z};
            IrValue *is_tag = irb_inst(&bl, IR_BUILTIN_OP, ne_ops, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Word")},
                                       &i1_ty, 1)->results[0];
            IrValue *eq_ops[2] = {bits, z};
            IrValue *is_nil = irb_inst(&bl, IR_BUILTIN_OP, eq_ops, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Word")},
                                       &i1_ty, 1)->results[0];
            IrValue *or_ops[2] = {is_tag, is_nil};
            IrValue *is_nn = irb_inst(&bl, IR_BUILTIN_OP, or_ops, 2,
                                      &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                      &i1_ty, 1)->results[0];
            IrSucc lcs[2] = {{.block = bb_load_slow, .first = 1, .count = 0},
                             {.block = bb_load_fast, .first = 1, .count = 0}};
            (void)irb_inst(&bl, IR_COND_BR_OP, &is_nn, 1,
                           &(IrAttrs){.succs = lcs, .succ_count = 2}, NULL, 0);

            IrB bf = {.m = m, .f = f, .block = bb_load_fast, .loc = ld_copy->loc,
                      .scope = ld_copy->scope};
            IrValue *pm = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = word_ty,
                                              .text = arena_copy_sv(m->cx->arena,
                                                                    sv_make("1152921504606846968", 19))},
                                   NULL, 0)->results[0];
            IrValue *ba_ops[2] = {bits, pm};
            IrValue *bword = irb_inst(&bf, IR_BUILTIN_OP, ba_ops, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Word")},
                                      &word_ty, 1)->results[0];
            IrValue *bptr = irb_inst(&bf, IR_BUILTIN_OP, &bword, 1,
                                     &(IrAttrs){.text = sv_from_cstr("inttoptr_Word")},
                                     &raw_ty, 1)->results[0];
            IrValue *c16 = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = word_ty,
                                               .text = arena_copy_sv(m->cx->arena, sv_make("16", 2))},
                                    NULL, 0)->results[0];
            IrValue *cp_ops[2] = {bptr, c16};
            IrValue *cptr = irb_inst(&bf, IR_INDEX_RAW_POINTER_OP, cp_ops, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *caddr = irb_inst(&bf, IR_POINTER_TO_ADDRESS_OP, &cptr, 1,
                                      &(IrAttrs){.ty = word_ty}, NULL, 0)->results[0];
            IrValue *cnt = irb_inst(&bf, IR_LOAD_OP, &caddr, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *c32 = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = word_ty,
                                               .text = arena_copy_sv(m->cx->arena, sv_make("32", 2))},
                                    NULL, 0)->results[0];
            IrValue *ep_ops[2] = {bptr, c32};
            IrValue *eptr = irb_inst(&bf, IR_INDEX_RAW_POINTER_OP, ep_ops, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *z0 = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = word_ty,
                                              .text = arena_copy_sv(m->cx->arena, sv_make("0", 1))},
                                   NULL, 0)->results[0];
            IrValue *st0[2] = {z0, pos_slot};
            (void)irb_inst(&bf, IR_STORE_OP, st0, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrValue *st1[2] = {cnt, cnt_slot};
            (void)irb_inst(&bf, IR_STORE_OP, st1, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrValue *st2[2] = {eptr, ptr_slot};
            (void)irb_inst(&bf, IR_STORE_OP, st2, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            (void)irb_inst(&bf, IR_DEALLOC_STACK_OP, &tmp_slot, 1, NULL, NULL, 0);
            IrValue *jf = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = i1_ty,
                                              .text = arena_copy_sv(m->cx->arena, sv_make("1", 1))},
                                   NULL, 0)->results[0];
            IrValue *jn = irb_inst(&bf, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = i1_ty,
                                              .text = arena_copy_sv(m->cx->arena, sv_make("0", 1))},
                                   NULL, 0)->results[0];
            IrValue *jops[2] = {jf, jn};
            IrSucc js = {.block = bb_join, .first = 0, .count = 2};
            (void)irb_inst(&bf, IR_BR_OP, jops, 2, &(IrAttrs){.succs = &js, .succ_count = 1},
                           NULL, 0);
        }
        changed = true;
        ir_preds(f);
        break;
    }
    return changed;
}

/* Eliminates the redundant copy_value + copy_addr + destroy_addr on the native
 * fast path of `for x in arr` when `arr` is a Swift.Array SSA value (either
 * directly or via struct_extract from an @owned / @guaranteed owner) that stays
 * live and unmodified past the fast-path loop exit. The copy_value / store /
 * alloc_stack / dealloc_stack are sunk strictly into the non-native slow path. */
static bool arc_borrow_owned_array_iter(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    if (!f || f->blocks.count < 6) return false;
    bool has_cv = false, has_ca = false, has_ds = false;
    for (uint32_t bi = 0; bi < f->blocks.count && !(has_cv && has_ca && has_ds); bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_COPY_VALUE_OP) has_cv = true;
            else if (it->op == IR_COPY_ADDR_OP) has_ca = true;
            else if (it->op == IR_DEALLOC_STACK_OP) has_ds = true;
            if (has_cv && has_ca && has_ds) break;
        }
    }
    if (!(has_cv && has_ca && has_ds)) return false;
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!word_ty) return false;
    ir_preds(f);
    bool changed = false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb_join = f->blocks.items[bi];
        if (!bb_join || bb_join->params.count != 1 || bb_join->preds.count != 2) continue;
        IrValue *is_fast_p = bb_join->params.items[0];
        if (!is_fast_p->ty || !ty_is(is_fast_p->ty, TY_BUILTIN) ||
            !sv_eq_cstr(is_fast_p->ty->as.builtin, "Int1"))
            continue;
        IrInst *da_box = bb_join->first;
        if (!da_box || da_box->op != IR_DEALLOC_STACK_OP || da_box->operand_count != 1)
            continue;
        IrValue *box_slot = da_box->operands[0];
        if (!box_slot || !box_slot->def || box_slot->def->op != IR_ALLOC_STACK_OP) continue;
        if (!arc_is_trivial_array_addr_or_val(m, f, box_slot)) continue;
        IrInst *alloc_box = box_slot->def;
        IrBlock *bb_chk = alloc_box->block;
        if (!bb_chk || !bb_chk->last || bb_chk->last->op != IR_COND_BR_OP ||
            bb_chk->last->at.succ_count != 2)
            continue;
        IrBlock *bb_slow = bb_chk->last->at.succs[0].block;
        IrBlock *bb_fast = bb_chk->last->at.succs[1].block;
        if (!bb_fast || !bb_slow || bb_fast == bb_slow ||
            bb_fast->preds.count != 1 || bb_slow->preds.count != 1)
            continue;
        if (!bb_fast->last || bb_fast->last->op != IR_BR_OP ||
            bb_fast->last->at.succ_count != 1 ||
            bb_fast->last->at.succs[0].block != bb_join ||
            bb_fast->last->at.succs[0].count != 1 ||
            !arc_is_one_int_lit(bb_fast->last->operands[bb_fast->last->at.succs[0].first]))
            continue;
        if (!bb_slow->last || bb_slow->last->op != IR_BR_OP ||
            bb_slow->last->at.succ_count != 1 ||
            bb_slow->last->at.succs[0].block != bb_join ||
            bb_slow->last->at.succs[0].count != 1 ||
            !arc_is_zero_int_lit(bb_slow->last->operands[bb_slow->last->at.succs[0].first]))
            continue;
        if (!bb_join->last || bb_join->last->op != IR_COND_BR_OP ||
            bb_join->last->at.succ_count != 2 ||
            bb_join->last->operands[0] != is_fast_p)
            continue;
        IrBlock *bb_fast_hdr = bb_join->last->at.succs[0].block;
        if (!bb_fast_hdr) continue;

        /* Match bb_chk: alloc_box -> copy_value %arr -> store [init] %copy, %box_slot
         * -> struct_element_addr chain -> addr_to_ptr -> ptr_to_addr -> load [trivial] %bits. */
        IrInst *copy_ins = alloc_box->next;
        IrInst *st_box = copy_ins ? copy_ins->next : NULL;
        if (!copy_ins || !st_box ||
            copy_ins->op != IR_COPY_VALUE_OP || copy_ins->operand_count != 1 ||
            copy_ins->result_count != 1 ||
            st_box->op != IR_STORE_OP || st_box->operand_count != 2 ||
            !(st_box->at.flags & IR_F_INIT) ||
            st_box->operands[0] != copy_ins->results[0] ||
            st_box->operands[1] != box_slot ||
            copy_ins->results[0]->uses != 1u)
            continue;
        IrValue *arr_val = copy_ins->operands[0];
        if (!arr_val || arr_val->is_addr ||
            (arr_val->own != IR_NONE && arr_val->own != IR_GUARANTEED && arr_val->own != IR_OWNED))
            continue;
        const IrValue *owner = arr_val;
        if (arr_val->def && arr_val->def->op == IR_STRUCT_EXTRACT_OP &&
            arr_val->def->operand_count == 1 && arr_val->def->operands[0]) {
            owner = arr_val->def->operands[0];
        }
        if (!owner || owner->is_addr || (owner->own != IR_OWNED && owner->own != IR_GUARANTEED))
            continue;
        ArcArrChain ch;
        if (!arc_resolve_arr_chain(m->cx, f->generics, arr_val->ty,
                                   ty_builtin(m->cx, "Int64"), &ch)) {
            /* Fallback: find Int field decl not needed for Array chain; fetch fields directly. */
            const Dcl *bf = arc_find_field(m->cx, arr_val->ty, "_buffer");
            const Ty *buf_ty = bf ? ty_of_member(m->cx, arr_val->ty, bf, f->generics) : NULL;
            const Dcl *sf = buf_ty ? arc_find_field(m->cx, buf_ty, "_storage") : NULL;
            const Ty *stor_ty = sf ? ty_of_member(m->cx, buf_ty, sf, f->generics) : NULL;
            const Dcl *rf = stor_ty ? arc_find_field(m->cx, stor_ty, "rawValue") : NULL;
            if (!bf || !sf || !rf) continue;
            ch = (ArcArrChain){.buffer_field = bf, .storage_field = sf, .raw_field = rf};
        }

        IrInst *s1 = st_box->next;
        IrInst *s2 = s1 ? s1->next : NULL;
        IrInst *s3 = s2 ? s2->next : NULL;
        IrInst *ap = s3 ? s3->next : NULL;
        IrInst *pa = ap ? ap->next : NULL;
        IrInst *ld_bits = pa ? pa->next : NULL;
        if (!s1 || !s2 || !s3 || !ap || !pa || !ld_bits ||
            s1->op != IR_STRUCT_ELEMENT_ADDR_OP || s1->operand_count != 1 || s1->operands[0] != box_slot ||
            s1->at.decl != ch.buffer_field || s1->result_count != 1 || s1->results[0]->uses != 1u ||
            s2->op != IR_STRUCT_ELEMENT_ADDR_OP || s2->operand_count != 1 || s2->operands[0] != s1->results[0] ||
            s2->at.decl != ch.storage_field || s2->result_count != 1 || s2->results[0]->uses != 1u ||
            s3->op != IR_STRUCT_ELEMENT_ADDR_OP || s3->operand_count != 1 || s3->operands[0] != s2->results[0] ||
            s3->at.decl != ch.raw_field || s3->result_count != 1 || s3->results[0]->uses != 1u ||
            ap->op != IR_ADDRESS_TO_POINTER_OP || ap->operand_count != 1 || ap->operands[0] != s3->results[0] ||
            ap->result_count != 1 || ap->results[0]->uses != 1u ||
            pa->op != IR_POINTER_TO_ADDRESS_OP || pa->operand_count != 1 || pa->operands[0] != ap->results[0] ||
            pa->result_count != 1 || pa->results[0]->uses != 1u ||
            ld_bits->op != IR_LOAD_OP || !(ld_bits->at.flags & IR_F_TRIVIAL) ||
            ld_bits->operand_count != 1 || ld_bits->operands[0] != pa->results[0] ||
            ld_bits->result_count != 1)
            continue;
        IrValue *bits_val = ld_bits->results[0];
        if (!bits_val->ty || !ty_is(bits_val->ty, TY_BUILTIN) ||
            !sv_eq_cstr(bits_val->ty->as.builtin, "Word"))
            continue;

        /* Verify bb_fast uses box_slot only in copy_addr [take] box_slot -> keep_slot. */
        IrValue *keep_slot = NULL;
        IrInst *copy_keep = NULL;
        bool fast_ok = true;
        for (IrInst *it = bb_fast->first; it && it != bb_fast->last; it = it->next) {
            if (it->op == IR_COPY_ADDR_OP && it->operand_count == 2 &&
                (it->at.flags & IR_F_TAKE) && (it->at.flags & IR_F_INIT) &&
                it->operands[0] == box_slot && !copy_keep) {
                keep_slot = it->operands[1];
                copy_keep = it;
            } else if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                       (it->at.flags & IR_F_TRIVIAL)) {
                continue;
            } else if (it->op == IR_INTEGER_LITERAL_OP || it->op == IR_BUILTIN_OP ||
                       it->op == IR_INDEX_RAW_POINTER_OP || it->op == IR_POINTER_TO_ADDRESS_OP ||
                       (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL))) {
                continue;
            } else {
                fast_ok = false;
                break;
            }
        }
        if (!fast_ok || !keep_slot || !copy_keep) continue;
        if (!keep_slot->def || keep_slot->def->op != IR_ALLOC_STACK_OP || keep_slot->uses != 3u)
            continue;

        /* Ensure box_slot is used nowhere else except st_box, s1, copy_keep, da_box,
         * and inside bb_slow (makeIterator). */
        uint32_t slow_box_uses = 0;
        IrInst *slow_last_box_use = NULL;
        for (IrInst *it = bb_slow->first; it && it != bb_slow->last; it = it->next) {
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == box_slot) { slow_box_uses++; slow_last_box_use = it; }
            }
        }
        if (slow_box_uses != 1u || !slow_last_box_use ||
            slow_last_box_use->op != IR_APPLY_OP ||
            box_slot->uses != 5u)
            continue;

        /* Check that no other alloc_stack is allocated strictly after alloc_box and
         * deallocated before da_box (keeps stack strictly LIFO when moved to bb_slow). */
        bool lifo_ok = true;
        for (IrInst *it = ld_bits->next; it && it != bb_chk->last; it = it->next) {
            if (it->op == IR_ALLOC_STACK_OP || it->op == IR_DEALLOC_STACK_OP ||
                ir_may_call(it) || it->op == IR_DESTROY_VALUE_OP || it->op == IR_DESTROY_ADDR_OP ||
                arc_inst_touches_slot(it, owner)) {
                lifo_ok = false;
                break;
            }
        }
        if (!lifo_ok) continue;
        /* Verify bb_slow has no alloc_stack/dealloc_stack that would violate LIFO. */
        for (IrInst *it = bb_slow->first; it && it != bb_slow->last; it = it->next) {
            if (it->op == IR_ALLOC_STACK_OP || it->op == IR_DEALLOC_STACK_OP) {
                lifo_ok = false;
                break;
            }
        }
        if (!lifo_ok) continue;

        /* Find bb_rel (sole destroy_addr of keep_slot) and bb_disp (cond_br %is_fast, bb_rel, bb_slow_rel). */
        IrBlock *bb_rel = NULL, *bb_exit = NULL, *bb_disp = NULL;
        for (uint32_t bj = 0; bj < f->blocks.count; bj++) {
            IrBlock *b = f->blocks.items[bj];
            if (b->first && b->first->op == IR_DESTROY_ADDR_OP &&
                b->first->operand_count == 1 && b->first->operands[0] == keep_slot &&
                b->first->next == b->last && b->last && b->last->op == IR_BR_OP &&
                b->last->at.succ_count == 1 && b->preds.count == 1) {
                bb_rel = b;
                bb_exit = b->last->at.succs[0].block;
                bb_disp = b->preds.items[0];
                break;
            }
        }
        if (!bb_rel || !bb_exit || !bb_disp || !bb_disp->last ||
            bb_disp->last->op != IR_COND_BR_OP || bb_disp->last->at.succ_count != 2 ||
            bb_disp->last->operands[0] != is_fast_p ||
            bb_disp->last->at.succs[0].block != bb_rel ||
            bb_disp->last->at.succs[0].count != 0)
            continue;
        bool has_dealloc_keep = false;
        for (IrInst *it = bb_exit->first; it; it = it->next) {
            if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                it->operands[0] == keep_slot)
                has_dealloc_keep = true;
        }
        if (!has_dealloc_keep) continue;

        /* Ensure bb_join dominates bb_disp and owner is untouched across the fast path. */
        uint32_t bc = f->block_count ? f->block_count : 1;
        IrDom *dom = ir_dom(f, arena);
        if (!dom || bb_join->id >= bc || bb_disp->id >= bc ||
            !ir_dominates(dom, bb_join, bb_disp))
            continue;
        if (!arc_inner_loop_safe_for_guar_borrow(m, f, bb_fast_hdr, bb_disp, owner, arena))
            continue;
        bool join_safe = true;
        for (IrInst *it = bb_join->first; it && it != bb_join->last; it = it->next) {
            if (it == da_box) continue;
            if (!arc_call_safe_for_guar_arr_borrow(m, f, it, owner) ||
                arc_inst_touches_slot(it, owner)) {
                join_safe = false;
                break;
            }
        }
        if (!join_safe) continue;

        /* Rewrite:
         * 1. Emit direct struct_extract + castBitPatternFromBridgeObject on arr_val.
         * 2. Move alloc_box, copy_ins, st_box to start of bb_slow; move da_box after
         *    makeIterator in bb_slow (strictly LIFO on slow path, zero work on fast path).
         * 3. Remove address-chain load from bb_chk, copy_addr from bb_fast, and
         *    destroy_addr from bb_rel. */
        const Ty *buf_ty = ty_of_member(m->cx, arr_val->ty, ch.buffer_field, f->generics);
        const Ty *stor_ty = buf_ty ? ty_of_member(m->cx, buf_ty, ch.storage_field, f->generics) : NULL;
        const Ty *raw_ty = stor_ty ? ty_of_member(m->cx, stor_ty, ch.raw_field, f->generics) : NULL;
        if (!buf_ty || !stor_ty || !raw_ty) continue;
        IrInst *eb = ir_insert_before(ld_bits, IR_STRUCT_EXTRACT_OP, &arr_val, 1,
                                      &(IrAttrs){.decl = ch.buffer_field}, NULL, 0);
        IrInst *es = eb && eb->result_count == 1
            ? ir_insert_before(ld_bits, IR_STRUCT_EXTRACT_OP, &eb->results[0], 1,
                               &(IrAttrs){.decl = ch.storage_field}, NULL, 0) : NULL;
        IrInst *er = es && es->result_count == 1
            ? ir_insert_before(ld_bits, IR_STRUCT_EXTRACT_OP, &es->results[0], 1,
                               &(IrAttrs){.decl = ch.raw_field}, NULL, 0) : NULL;
        IrInst *ew = er && er->result_count == 1
            ? ir_insert_before(ld_bits, IR_BUILTIN_OP, &er->results[0], 1,
                               &(IrAttrs){.text = sv_from_cstr("castBitPatternFromBridgeObject")},
                               &word_ty, 1) : NULL;
        if (!eb || !es || !er || !ew || ew->result_count != 1) {
            if (er) ir_remove(er);
            if (es) ir_remove(es);
            if (eb) ir_remove(eb);
            continue;
        }
        replace_single_value(f, arena, bits_val, ew->results[0]);
        ir_remove(ld_bits);
        ir_remove(pa);
        ir_remove(ap);
        ir_remove(s3);
        ir_remove(s2);
        ir_remove(s1);

        arc_detach_inst(alloc_box);
        arc_detach_inst(copy_ins);
        arc_detach_inst(st_box);
        arc_detach_inst(da_box);
        IrInst *slow_head = bb_slow->first;
        arc_insert_inst_before(slow_head, alloc_box);
        arc_insert_inst_before(slow_head, copy_ins);
        arc_insert_inst_before(slow_head, st_box);
        arc_insert_inst_before(slow_last_box_use->next, da_box);

        ir_remove(copy_keep);
        ir_remove(bb_rel->first);

        changed = true;
        ir_preds(f);
        break;
    }
    return changed;
}

/* ---- 13. ARCLoopOpts (loop-invariant copy_value + destroy_value hoisting) ---- */

static bool arc_callee_has_no_is_unique(const IrFunc *callee) {
    if (!callee || callee->is_declaration || callee->refused) return false;
    for (uint32_t b = 0; b < callee->blocks.count; b++) {
        for (const IrInst *i = callee->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_IS_UNIQUE_OP) return false;
            if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
                i->op == IR_BEGIN_APPLY_OP)
                return false;
        }
    }
    return true;
}

bool ir_opt_arc_is_readonly_stdlib(const IrFunc *callee) {
    if (!callee || !callee->symbol) return false;
    static const char *const safe_names[] = {
        "$sSayxSicig",
        "$sSa5countSivg",
        "$sSS4utf8SS8UTF8ViewVvg",
        "$sSS8UTF8ViewV5countSivg",
        "$sSS4hash4intoys6HasherVz_tF",
        "$ss6HasherV5_seedABSi_tcfC",
        "$ss6HasherV9_finalizeSiyF",
        "$ss16IndexingIteratorV4next7ElementQzSgyF",
        "$sSD8IteratorV4nextx3key_q_5valuetSgyF",
        "$sSD5countSivg",
    };
    for (size_t k = 0; k < sizeof safe_names / sizeof *safe_names; k++) {
        if (strcmp(callee->symbol, safe_names[k]) == 0) return true;
    }
    return false;
}

static bool arc_loop_call_safe_for_hoist(const IrInst *i, const IrValue *x) {
    if (!ir_may_call(i)) return true;
    if (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_END_ACCESS_OP ||
        i->op == IR_COPY_VALUE_OP)
        return true;
    if (i->op == IR_DESTROY_VALUE_OP && i->operand_count == 1 && i->operands[0]) {
        /* Destroying a copy of %x while %x stays alive in the loop cannot hit RC=0. */
        if (x && i->operands[0]->def && i->operands[0]->def->op == IR_COPY_VALUE_OP &&
            i->operands[0]->def->operand_count == 1 &&
            i->operands[0]->def->operands[0] == x)
            return true;
        return false;
    }
    if (i->op == IR_BUILTIN_OP) {
        IrBuiltin id = ir_find_builtin(i->at.text);
        return id != IR_BI_NONE && !(ir_builtins[id].flags & IR_BIF_CALL);
    }
    if (i->op == IR_APPLY_OP && i->operand_count >= 1 && i->operands[0] &&
        i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
        i->operands[0]->def->at.func) {
        const IrFunc *cf = i->operands[0]->def->at.func;
        return arc_callee_has_no_is_unique(cf) || ir_opt_arc_is_readonly_stdlib(cf);
    }
    return false;
}

static bool arc_loop_use_is_nonconsuming(const IrInst *u, uint32_t k,
                                         const IrInst *start, const IrInst *end) {
    if (u->op == IR_STRUCT_EXTRACT_OP || u->op == IR_TUPLE_EXTRACT_OP) {
        return k == 0 && u->result_count == 1 && u->results[0] &&
               u->results[0]->own == IR_NONE;
    }
    if (u->op == IR_COPY_VALUE_OP) return k == 0;
    if (u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP ||
        u->op == IR_CLASS_METHOD_OP || u->op == IR_SUPER_METHOD_OP ||
        u->op == IR_SELECT_ENUM_OP)
        return k == 0;
    if (u->op == IR_REF_ELEMENT_ADDR_OP && k == 0 && u->result_count == 1 && u->results[0]) {
        const IrValue *rea = u->results[0];
        uint32_t in_win = 0;
        for (const IrInst *it = start->next; it && it != end; it = it->next) {
            for (uint32_t m = 0; m < it->operand_count; m++) {
                if (it->operands[m] == rea) in_win++;
            }
        }
        return rea->uses == in_win;
    }
    if (u->op == IR_BEGIN_BORROW_OP && k == 0 && u->result_count == 1 && u->results[0]) {
        const IrValue *bv = u->results[0];
        for (const IrInst *it = u->next; it && it != end; it = it->next) {
            if (it->op == IR_END_BORROW_OP && it->operand_count == 1 && it->operands[0] == bv)
                return true;
        }
        return false;
    }
    if (u->op == IR_APPLY_OP && k >= 1 && u->operands[0] && u->operands[0]->ty &&
        ty_is(u->operands[0]->ty, TY_LFUNC)) {
        const IrSig *sig = u->operands[0]->ty->as.lfunc;
        uint32_t pi = k - 1;
        if (sig && pi < sig->param_count && sig->params[pi].conv == IR_IN_GUARANTEED)
            return true;
    }
    return false;
}

static bool arc_loop_hoist(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || f->blocks.count < 3 || f->block_count > 512) return false;
    bool any_changed = false;
    for (int iter = 0; iter < 4; iter++) {
        ir_preds(f);
        IrDom *dom = ir_dom(f, arena);
        if (!dom) break;
        uint32_t max_bid = f->block_count;
        IrBlock *entry = f->blocks.items[0];
        bool hoisted_one = false;

        for (uint32_t hb = 0; hb < f->blocks.count && !hoisted_one; hb++) {
            IrBlock *H = f->blocks.items[hb];
            if (!H || H == entry || H->id >= max_bid || H->preds.count < 2) continue;

            /* Collect latches dominating-edge back to H. */
            bool *in_loop = ONE_NEW_N(arena, bool, max_bid);
            IrBlock **stack = ONE_NEW_N(arena, IrBlock *, max_bid);
            uint32_t sp = 0;
            bool has_backedge = false;
            in_loop[H->id] = true;
            for (uint32_t p = 0; p < H->preds.count; p++) {
                IrBlock *pr = H->preds.items[p];
                if (pr && pr->id < max_bid && ir_dominates(dom, H, pr)) {
                    has_backedge = true;
                    if (!in_loop[pr->id]) {
                        in_loop[pr->id] = true;
                        stack[sp++] = pr;
                    }
                }
            }
            if (!has_backedge) continue;

            /* Reverse DFS to compute natural loop body. */
            uint32_t loop_sz = 1;
            while (sp > 0) {
                IrBlock *cur = stack[--sp];
                loop_sz++;
                if (loop_sz > 64) break;
                for (uint32_t p = 0; p < cur->preds.count; p++) {
                    IrBlock *pr = cur->preds.items[p];
                    if (pr && pr->id < max_bid && !in_loop[pr->id]) {
                        in_loop[pr->id] = true;
                        stack[sp++] = pr;
                    }
                }
            }
            if (loop_sz > 64) continue;

            /* Require unique preheader P outside loop ending in unconditional br H. */
            IrBlock *P = NULL;
            bool bad_ph = false;
            for (uint32_t p = 0; p < H->preds.count; p++) {
                IrBlock *pr = H->preds.items[p];
                if (!pr || pr->id >= max_bid) { bad_ph = true; break; }
                if (in_loop[pr->id]) continue;
                if (P && P != pr) { bad_ph = true; break; }
                P = pr;
            }
            if (bad_ph || !P || !P->last || P->last->op != IR_BR_OP) continue;

            /* Check every loop block: no is_unique, safe calls only, no return/throw,
             * and every exit target must be a dedicated exit block (all preds in loop). */
            IrBlock **exits = ONE_NEW_N(arena, IrBlock *, max_bid);
            bool *is_exit = ONE_NEW_N(arena, bool, max_bid);
            uint32_t n_exits = 0;
            bool loop_ok = true;
            for (uint32_t bi = 0; bi < f->blocks.count && loop_ok; bi++) {
                IrBlock *bb = f->blocks.items[bi];
                if (!bb || bb->id >= max_bid || !in_loop[bb->id]) continue;
                for (const IrInst *it = bb->first; it; it = it->next) {
                    if (it->op == IR_IS_UNIQUE_OP || it->op == IR_RETURN_OP ||
                        it->op == IR_THROW_OP || it->op == IR_UNREACHABLE_OP ||
                        it->op == IR_YIELD_OP) {
                        loop_ok = false;
                        break;
                    }
                }
                if (!loop_ok || !bb->last) { loop_ok = false; break; }
                for (uint32_t s = 0; s < bb->last->at.succ_count; s++) {
                    IrBlock *sb = bb->last->at.succs[s].block;
                    if (!sb || sb->id >= max_bid) { loop_ok = false; break; }
                    if (in_loop[sb->id]) continue;
                    if (!ir_dominates(dom, H, sb)) { loop_ok = false; break; }
                    for (uint32_t ep = 0; ep < sb->preds.count; ep++) {
                        IrBlock *epr = sb->preds.items[ep];
                        if (!epr || epr->id >= max_bid || !in_loop[epr->id]) {
                            loop_ok = false;
                            break;
                        }
                    }
                    if (!loop_ok) break;
                    if (!is_exit[sb->id]) {
                        is_exit[sb->id] = true;
                        exits[n_exits++] = sb;
                    }
                }
            }
            if (!loop_ok || n_exits == 0) continue;

            /* Search for a matched loop-invariant copy_value %x + destroy_value %c pair
             * in a single loop block B where %x is alive across the whole loop. */
            for (uint32_t bi = 0; bi < f->blocks.count && !hoisted_one; bi++) {
                IrBlock *B = f->blocks.items[bi];
                if (!B || B->id >= max_bid || !in_loop[B->id]) continue;
                for (IrInst *ci = B->first; ci && !hoisted_one; ci = ci->next) {
                    if (ci->op != IR_COPY_VALUE_OP || ci->operand_count != 1 ||
                        ci->result_count != 1)
                        continue;
                    IrValue *x = ci->operands[0];
                    IrValue *c = ci->results[0];
                    if (!x || !c || x->is_addr || c->is_addr || c->own != IR_OWNED ||
                        (x->own != IR_OWNED && x->own != IR_GUARANTEED))
                        continue;
                    const IrBlock *xdef_bb = x->def ? x->def->block : x->block;
                    if (!xdef_bb || xdef_bb->id >= max_bid || in_loop[xdef_bb->id]) continue;
                    if (!ir_dominates(dom, xdef_bb, P)) continue;

                    /* Ensure every instruction in the loop is hoist-safe with respect to %x,
                     * and %x is never consumed, destroyed, stored, or moved inside the loop. */
                    bool x_safe = true;
                    for (uint32_t lb = 0; lb < f->blocks.count && x_safe; lb++) {
                        IrBlock *lbb = f->blocks.items[lb];
                        if (!lbb || lbb->id >= max_bid || !in_loop[lbb->id]) continue;
                        for (const IrInst *it = lbb->first; it && x_safe; it = it->next) {
                            if (!arc_loop_call_safe_for_hoist(it, x)) {
                                x_safe = false;
                                break;
                            }
                            for (uint32_t k = 0; k < it->operand_count; k++) {
                                if (it->operands[k] != x) continue;
                                if (it->op == IR_DESTROY_VALUE_OP || it->op == IR_END_LIFETIME_OP ||
                                    it->op == IR_MOVE_VALUE_OP || it->op == IR_STORE_OP ||
                                    it->op == IR_DEALLOC_REF_OP || it->op == IR_DEALLOC_BOX_OP) {
                                    x_safe = false;
                                    break;
                                }
                                if (it->op == IR_APPLY_OP && k >= 1 && it->operands[0] &&
                                    it->operands[0]->ty && ty_is(it->operands[0]->ty, TY_LFUNC)) {
                                    const IrSig *sig = it->operands[0]->ty->as.lfunc;
                                    uint32_t pi = k - 1;
                                    if (!sig || pi >= sig->param_count ||
                                        sig->params[pi].conv != IR_IN_GUARANTEED) {
                                        x_safe = false;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    if (!x_safe) continue;

                    /* Find matching destroy_value %c in the same block B with all uses
                     * strictly non-consuming inside [ci .. dest]. */
                    IrInst *dest = NULL;
                    uint32_t seen_uses = 0;
                    bool pair_ok = true;
                    for (IrInst *it = ci->next; it; it = it->next) {
                        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                            it->operands[0] == c) {
                            dest = it;
                            seen_uses++;
                            break;
                        }
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] != c) continue;
                            if (!arc_loop_use_is_nonconsuming(it, k, ci, B->last)) {
                                pair_ok = false;
                                break;
                            }
                            seen_uses++;
                        }
                        if (!pair_ok) break;
                    }
                    if (!pair_ok || !dest || c->uses != seen_uses) continue;
                    /* Re-check any ref_element_addr uses actually stay before `dest`. */
                    for (IrInst *it = ci->next; it && it != dest && pair_ok; it = it->next) {
                        if (it->op == IR_REF_ELEMENT_ADDR_OP && it->operand_count == 1 &&
                            it->operands[0] == c && it->result_count == 1 && it->results[0]) {
                            const IrValue *rea = it->results[0];
                            uint32_t before_dest = 0;
                            for (const IrInst *it2 = it->next; it2 && it2 != dest; it2 = it2->next) {
                                for (uint32_t m2 = 0; m2 < it2->operand_count; m2++) {
                                    if (it2->operands[m2] == rea) before_dest++;
                                }
                            }
                            if (rea->uses != before_dest) pair_ok = false;
                        }
                    }
                    if (!pair_ok) continue;

                    /* Hoist: insert copy_value %x before P->last and destroy_value %hc at each exit. */
                    IrInst *hc_inst = ir_insert_before(P->last, IR_COPY_VALUE_OP, &x, 1, NULL, NULL, 0);
                    if (!hc_inst || hc_inst->result_count != 1) continue;
                    IrValue *hc = hc_inst->results[0];
                    for (uint32_t ei = 0; ei < n_exits; ei++) {
                        if (exits[ei]->first)
                            (void)ir_insert_before(exits[ei]->first, IR_DESTROY_VALUE_OP,
                                                   &hc, 1, NULL, NULL, 0);
                    }
                    ir_remove(dest);
                    replace_single_value(f, arena, c, hc);
                    ir_remove(ci);
                    hoisted_one = true;
                    any_changed = true;
                }
            }
        }
        if (!hoisted_one) break;
    }
    return any_changed;
}

/* Check whether `elem_ad` is a read-only element address into an immutable
 * native contiguous Swift.Array storage (originating from an @guaranteed
 * parameter or a single-init read-only local slot). */
static bool arc_is_immutable_native_elem_addr(const IrFunc *f, const IrValue *elem_ad) {
    if (!f || !f->blocks.count || !elem_ad || !elem_ad->is_addr || !elem_ad->def)
        return false;
    const IrInst *ia = elem_ad->def;
    if (ia->op != IR_INDEX_ADDR_OP || ia->operand_count != 2 || !ia->operands[0])
        return false;
    const IrInst *p2a = ia->operands[0]->def;
    if (!p2a || p2a->op != IR_POINTER_TO_ADDRESS_OP || p2a->operand_count != 1 || !p2a->operands[0])
        return false;
    const IrInst *irp = p2a->operands[0]->def;
    if (!irp || irp->op != IR_INDEX_RAW_POINTER_OP || irp->operand_count != 2)
        return false;
    if (!irp->operands[1] || !irp->operands[1]->def ||
        irp->operands[1]->def->op != IR_INTEGER_LITERAL_OP ||
        !arc_sv_eq(irp->operands[1]->def->at.text, "32"))
        return false;
    const IrInst *i2p = irp->operands[0] ? irp->operands[0]->def : NULL;
    if (!i2p || i2p->op != IR_BUILTIN_OP || i2p->operand_count != 1 ||
        (!arc_sv_eq(i2p->at.text, "inttoptr_Word") &&
         !arc_sv_eq(i2p->at.text, "inttoptr_RawPointer")))
        return false;
    const IrInst *and_i = i2p->operands[0] ? i2p->operands[0]->def : NULL;
    if (!and_i || and_i->op != IR_BUILTIN_OP || and_i->operand_count != 2 ||
        (!arc_sv_eq(and_i->at.text, "and_Word") && !arc_sv_eq(and_i->at.text, "and_Int64")))
        return false;
    const IrInst *msk = and_i->operands[1] ? and_i->operands[1]->def : NULL;
    if (!msk || msk->op != IR_INTEGER_LITERAL_OP ||
        !arc_sv_eq(msk->at.text, "1152921504606846968"))
        return false;
    const IrInst *cbp = and_i->operands[0] ? and_i->operands[0]->def : NULL;
    if (!cbp || cbp->op != IR_BUILTIN_OP || cbp->operand_count != 1 ||
        !arc_sv_eq(cbp->at.text, "castBitPatternFromBridgeObject"))
        return false;
    const IrValue *cur = cbp->operands[0];
    for (uint32_t d = 0; d < 8u && cur && cur->def; d++) {
        const IrInst *cd = cur->def;
        if ((cd->op == IR_STRUCT_EXTRACT_OP || cd->op == IR_TUPLE_EXTRACT_OP ||
             cd->op == IR_COPY_VALUE_OP || cd->op == IR_BEGIN_BORROW_OP) &&
            cd->operand_count == 1) {
            cur = cd->operands[0];
            continue;
        }
        break;
    }
    if (!cur) return false;
    /* Immutable @guaranteed parameter (or field extracted from one). */
    if (!cur->def && cur->block == f->blocks.items[0] && !cur->is_addr &&
        cur->own == IR_GUARANTEED)
        return true;
    /* Or load/load_borrow from a single-init read-only local alloc_stack. */
    if (cur->def && (cur->def->op == IR_LOAD_OP || cur->def->op == IR_LOAD_BORROW_OP) &&
        cur->def->operand_count == 1) {
        const IrValue *a = cur->def->operands[0];
        while (a && a->def && a->def->op == IR_BEGIN_ACCESS_OP &&
               a->def->at.number == IR_ACCESS_READ && a->def->operand_count == 1)
            a = a->def->operands[0];
        if (arc_addr_is_readonly_alloc(f, a)) return true;
    }
    return false;
}

/* Eliminate retain/release + call overhead across `copy_array_get` merges:
 *   pred_bb:   %c = load [copy] %elem_ad; store %c to [init] %slot; br merge_bb
 *   merge_bb:  %v = load [take] %slot; dealloc_stack %slot;
 *              (%cnt = apply $sSa5countSivg(%v)
 *               OR %out = alloc_stack $T; apply $sSayxSicig(%out, %i, %v);
 *                  %res = load [trivial] %out; dealloc_stack %out);
 *              destroy_value %v
 * Rewrites each qualifying read-only fast predecessor to borrow %elem_ad directly
 * and inline-check native storage for `.count` or trivial `[i]` without any
 * retain, release, stack round-trip, or call on the hot path. */
static bool arc_borrow_arr_elem_use_across_merge(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    bool changed = false;
    uint32_t rewrites = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *mg = f->blocks.items[bi];
        if (!mg || mg->params.count != 0 || !mg->first) continue;
        ir_preds(f);
        if (mg->preds.count < 2) continue;

        IrInst *ld_t = mg->first;
        if (ld_t->op != IR_LOAD_OP || !(ld_t->at.flags & IR_F_TAKE) ||
            ld_t->operand_count != 1 || ld_t->result_count != 1)
            continue;
        IrValue *slot = ld_t->operands[0];
        IrValue *v = ld_t->results[0];
        if (!slot || !slot->is_addr || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
            !arc_is_swift_array_slot(slot) || !v || v->is_addr || v->own != IR_OWNED)
            continue;
        IrInst *da_slot = ld_t->next;
        if (!da_slot || da_slot->op != IR_DEALLOC_STACK_OP ||
            da_slot->operand_count != 1 || da_slot->operands[0] != slot)
            continue;

        /* Match window: either Array.count or trivial Array.subscript.getter. */
        bool is_count = false;
        IrInst *win_call = NULL, *win_dv = NULL;
        IrValue *live_out = NULL, *idx_val = NULL, *out_ad = NULL;
        IrInst *it = da_slot->next;
        while (it && (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP))
            it = it->next;
        if (it && it->op == IR_APPLY_OP && it->operand_count == 2 && it->result_count == 1 &&
            it->operands[1] == v && it->operands[0] && it->operands[0]->def &&
            it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            it->operands[0]->def->at.func && it->operands[0]->def->at.func->symbol &&
            strcmp(it->operands[0]->def->at.func->symbol, "$sSa5countSivg") == 0) {
            win_call = it;
            live_out = it->results[0];
            IrInst *nx = it->next;
            while (nx && (nx->op == IR_DEBUG_VALUE_OP || nx->op == IR_FIX_LIFETIME_OP))
                nx = nx->next;
            if (nx && nx->op == IR_DESTROY_VALUE_OP && nx->operand_count == 1 &&
                nx->operands[0] == v && live_out && !live_out->is_addr &&
                live_out->own == IR_NONE && arc_is_swift_int_ty(live_out->ty)) {
                win_dv = nx;
                is_count = true;
            }
        } else if (it && it->op == IR_ALLOC_STACK_OP && it->result_count == 1) {
            out_ad = it->results[0];
            IrInst *c = it->next;
            if (c && c->op == IR_APPLY_OP && c->operand_count == 4 && c->result_count == 0 &&
                c->operands[1] == out_ad && c->operands[3] == v &&
                arc_is_array_get_callee(c->operands[0])) {
                win_call = c;
                idx_val = c->operands[2];
                IrInst *ld = c->next;
                IrInst *dl = ld ? ld->next : NULL;
                IrInst *dv = dl ? dl->next : NULL;
                if (ld && dl && dv &&
                    ld->op == IR_LOAD_OP && (ld->at.flags & IR_F_TRIVIAL) &&
                    ld->operand_count == 1 && ld->operands[0] == out_ad &&
                    ld->result_count == 1 &&
                    dl->op == IR_DEALLOC_STACK_OP && dl->operand_count == 1 &&
                    dl->operands[0] == out_ad &&
                    dv->op == IR_DESTROY_VALUE_OP && dv->operand_count == 1 &&
                    dv->operands[0] == v && idx_val && !idx_val->is_addr &&
                    idx_val->own == IR_NONE && arc_is_swift_int_ty(idx_val->ty)) {
                    TlClass ec = tl_class(m->cx, out_ad->ty, f->generics);
                    if (ec.known && ec.trivial && ld->results[0] &&
                        !ld->results[0]->is_addr && ld->results[0]->own == IR_NONE) {
                        win_dv = dv;
                        live_out = ld->results[0];
                    }
                }
            }
        }
        if (!win_dv || !win_dv->next || !live_out) continue;
        if (v->uses != 2u) continue; /* win_call + win_dv only */
        if (!is_count && out_ad->uses != 3u) continue; /* win_call + win_ld + win_do */

        /* Resolve Array field chain for inline native storage check. */
        const Ty *arr_ty = slot->ty;
        const Dcl *bf = arc_find_field(m->cx, arr_ty, "_buffer");
        const Ty *buf_ty = bf ? ty_of_member(m->cx, arr_ty, bf, f->generics) : NULL;
        const Dcl *sf = buf_ty ? arc_find_field(m->cx, buf_ty, "_storage") : NULL;
        const Ty *stor_ty = sf ? ty_of_member(m->cx, buf_ty, sf, f->generics) : NULL;
        const Dcl *rf = stor_ty ? arc_find_field(m->cx, stor_ty, "rawValue") : NULL;
        const Dcl *ivf = NULL;
        if (!bf || !sf || !rf) continue;
        if (!is_count) {
            ivf = arc_find_field(m->cx, idx_val->ty, "_value");
            if (!ivf || ty_of_member(m->cx, idx_val->ty, ivf, f->generics) != i64_ty) continue;
        }

        /* Collect qualifying fast predecessors ending in:
         *   %c = load [copy] %elem_ad; store %c to [init] %slot; br mg */
        IrDom *dom = ir_dom(f, arena);
        if (!dom) continue;
        IrBlock *qpreds[16];
        IrInst *qld[16], *qst[16];
        uint32_t nqp = 0;
        for (uint32_t p = 0; p < mg->preds.count && nqp < 16u; p++) {
            IrBlock *pb = mg->preds.items[p];
            if (!pb || pb == mg || !pb->last || pb->last->op != IR_BR_OP ||
                pb->last->at.succ_count != 1 || pb->last->at.succs[0].block != mg ||
                pb->last->at.succs[0].count != 0)
                continue;
            IrInst *st = pb->last->prev;
            IrInst *ld = st ? st->prev : NULL;
            if (!st || !ld || st->op != IR_STORE_OP || st->operand_count != 2 ||
                !(st->at.flags & IR_F_INIT) || st->operands[1] != slot ||
                ld->op != IR_LOAD_OP || !(ld->at.flags & IR_F_COPY) ||
                ld->operand_count != 1 || ld->result_count != 1 ||
                st->operands[0] != ld->results[0] || ld->results[0]->uses != 1u)
                continue;
            if (!arc_is_immutable_native_elem_addr(f, ld->operands[0])) continue;
            if (!is_count) {
                const IrBlock *idb = idx_val->def ? idx_val->def->block : idx_val->block;
                if (!idb || idb == mg || !ir_dominates(dom, idb, pb)) continue;
            }
            const IrBlock *cfb = win_call->operands[0]->def
                ? win_call->operands[0]->def->block : NULL;
            if (cfb && cfb != mg && !ir_dominates(dom, cfb, pb)) continue;
            qpreds[nqp] = pb;
            qld[nqp] = ld;
            qst[nqp] = st;
            nqp++;
        }
        if (!nqp) continue;
        if (f->blocks.count + 1u + nqp * 2u > max_blocks) break;

        /* Ensure win_call's callee function_ref dominates all rewritten preds
         * (if defined inside mg, recreate it in each slow_arm). */
        IrValue *callee_v = win_call->operands[0];
        bool callee_in_mg = (callee_v->def && callee_v->def->block == mg);
        if (callee_in_mg && (!callee_v->def || callee_v->def->op != IR_FUNCTION_REF_OP ||
                             !callee_v->def->at.func))
            continue;
        IrFunc *callee_fn = callee_v->def ? callee_v->def->at.func : NULL;
        const Substs *callee_subs = win_call->at.subs;

        /* Split mg right after win_dv into mg (for remaining preds) and cont_bb. */
        IrB b = {.m = m, .f = f, .block = mg, .loc = win_call->loc,
                 .scope = win_call->scope, .implicit = true};
        IrBlock *cont_bb = arc_split_block(&b, mg, win_dv->next);
        arc_place_after(f, mg, cont_bb);
        IrValue *cont_param = irb_param(&b, cont_bb, live_out->ty, false, IR_NONE);
        irb_at(&b, mg);
        irb_br(&b, cont_bb, &live_out, 1);

        /* Rewrite uses of live_out everywhere outside mg and cont_bb (cont_bb uses cont_param). */
        for (uint32_t b2 = 0; b2 < f->blocks.count; b2++) {
            IrBlock *bk = f->blocks.items[b2];
            if (bk == mg) continue;
            for (IrInst *it2 = bk->first; it2; it2 = it2->next) {
                for (uint32_t m2 = 0; m2 < it2->operand_count; m2++) {
                    if (it2->operands[m2] == live_out) {
                        live_out->uses--;
                        it2->operands[m2] = cont_param;
                        cont_param->uses++;
                    }
                }
            }
        }

        /* Rewrite each qualifying predecessor to borrow elem_ad directly and
         * inline-check native storage. */
        for (uint32_t qi = 0; qi < nqp; qi++) {
            IrBlock *pb = qpreds[qi];
            IrInst *ld = qld[qi];
            IrInst *st = qst[qi];
            IrInst *old_br = pb->last;
            IrValue *elem_ad = ld->operands[0];
            ir_remove(old_br);
            ir_remove(st);
            ir_remove(ld);

            IrBlock *fast_arm = irb_block(&b);
            IrBlock *slow_arm = irb_block(&b);
            arc_place_after(f, pb, fast_arm);
            arc_place_after(f, fast_arm, slow_arm);

            irb_at(&b, pb);
            b.loc = win_call->loc;
            b.scope = win_call->scope;
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
            IrValue *bv = irb_inst(&b, IR_LOAD_BORROW_OP, &elem_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *buf_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &bv, 1,
                                      &(IrAttrs){.decl = bf}, NULL, 0)->results[0];
            IrValue *sto_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &buf_v, 1,
                                      &(IrAttrs){.decl = sf}, NULL, 0)->results[0];
            IrValue *raw_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &sto_v, 1,
                                      &(IrAttrs){.decl = rf}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_BUILTIN_OP, &raw_v, 1,
                                     &(IrAttrs){.text = sv_from_cstr("castBitPatternFromBridgeObject")},
                                     &i64_ty, 1)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                       &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                       &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_arm, fast_arm);

            /* fast_arm: direct load of count or bounds-checked element. */
            irb_at(&b, fast_arm);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){base_p, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *fast_res = NULL;
            if (is_count) {
                fast_res = irb_inst(&b, IR_STRUCT_OP, &cnt_v, 1,
                                    &(IrAttrs){.ty = live_out->ty}, NULL, 0)->results[0];
            } else {
                IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                          &(IrAttrs){.decl = ivf}, NULL, 0)->results[0];
                IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")},
                                        &i1_ty, 1)->results[0];
                (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                               &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
                IrValue *off32 = irb_int(&b, i64_ty, 32);
                IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                            (IrValue *const[]){base_p, off32}, 2, NULL, NULL, 0)->results[0];
                IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                            &(IrAttrs){.ty = live_out->ty}, NULL, 0)->results[0];
                IrValue *ea = irb_inst(&b, IR_INDEX_ADDR_OP,
                                       (IrValue *const[]){data_ad, idx_w}, 2, NULL, NULL, 0)->results[0];
                fast_res = irb_inst(&b, IR_LOAD_OP, &ea, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            }
            (void)irb_inst(&b, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &fast_res, 1);

            /* slow_arm: fallback call using the borrowed array (still zero retain/release!). */
            irb_at(&b, slow_arm);
            IrValue *use_cal = callee_v;
            if (callee_in_mg) {
                use_cal = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                   &(IrAttrs){.func = callee_fn}, NULL, 0)->results[0];
            }
            IrValue *slow_res = NULL;
            if (is_count) {
                slow_res = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){use_cal, bv}, 2,
                                    &(IrAttrs){.subs = callee_subs, .flags = IR_F_IMPLICIT},
                                    NULL, 0)->results[0];
            } else {
                IrValue *so = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                       &(IrAttrs){.ty = live_out->ty}, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){use_cal, so, idx_val, bv}, 4,
                               &(IrAttrs){.subs = callee_subs, .flags = IR_F_IMPLICIT},
                               NULL, 0);
                slow_res = irb_inst(&b, IR_LOAD_OP, &so, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &so, 1, NULL, NULL, 0);
            }
            (void)irb_inst(&b, IR_END_BORROW_OP, &bv, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &slow_res, 1);
        }

        changed = true;
        rewrites++;
        break; /* restart with fresh preds/blocks */
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Inline-check remaining non-implicit `Array.subscript.getter` ($sSayxSicig)
 * calls on trivial fixed-size elements when earlier array passes hit their
 * rewrite budget. Only runs when at most 4 candidates remain in the function
 * so large subscript-heavy functions do not regress register allocation. */
static bool arc_lower_trivial_array_get(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED)
        return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    uint32_t cand_count = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (!(i->at.flags & IR_F_IMPLICIT) && i->op == IR_APPLY_OP &&
                i->operand_count == 4 && i->result_count == 0 &&
                arc_is_array_get_callee(i->operands[0]) && i->operands[1] &&
                i->operands[1]->is_addr) {
                TlClass ec = tl_class(m->cx, i->operands[1]->ty, f->generics);
                if (ec.known && ec.trivial && !ec.address_only && ++cand_count > 4u)
                    return false;
            }
        }
    }
    if (!cand_count) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id]) || arc_is_lowered_slow_bb(bb))
            continue;
        for (IrInst *i = bb->first; i && rewrites < 16u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP ||
                ir_own_operands(i) != i->operand_count ||
                i->operand_count != 4 || i->result_count != 0 ||
                !arc_is_array_get_callee(i->operands[0]) || !i->next) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > max_blocks) break;
            IrValue *out_ad = i->operands[1];
            IrValue *idx_val = i->operands[2];
            IrValue *arr_v = i->operands[3];
            if (!out_ad || !out_ad->is_addr ||
                !idx_val || idx_val->is_addr || idx_val->own != IR_NONE ||
                !arc_is_swift_int_ty(idx_val->ty) ||
                !arr_v || arr_v->is_addr ||
                (arr_v->own != IR_GUARANTEED && arr_v->own != IR_OWNED)) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = out_ad->ty;
            TlClass ec = tl_class(m->cx, elem_ty, f->generics);
            if (!ec.known || !ec.trivial || ec.address_only) {
                i = i->next;
                continue;
            }
            ArcArrChain ch = {0};
            if (!arc_resolve_arr_chain(m->cx, f->generics, arr_v->ty, idx_val->ty, &ch)) {
                i = i->next;
                continue;
            }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc,
                     .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = arc_split_block(&b, bb, i->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;
            arc_place_after(f, bb, fast_bb);
            arc_place_after(f, fast_bb, cont_bb);
            arc_detach_inst(i);

            irb_at(&b, bb);
            IrValue *bits = NULL;
            if (arr_v->own == IR_GUARANTEED) {
                IrValue *buf_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &arr_v, 1,
                                          &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
                IrValue *sto_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &buf_v, 1,
                                          &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
                IrValue *raw_v = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &sto_v, 1,
                                          &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
                bits = irb_inst(&b, IR_BUILTIN_OP, &raw_v, 1,
                                &(IrAttrs){.text = sv_from_cstr("castBitPatternFromBridgeObject")},
                                &i64_ty, 1)->results[0];
            } else {
                IrValue *tmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = arr_v->ty}, NULL, 0)->results[0];
                IrValue *sb = irb_inst(&b, IR_STORE_BORROW_OP,
                                       (IrValue *const[]){arr_v, tmp}, 2, NULL, NULL, 0)->results[0];
                IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sb, 1,
                                           &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
                IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                           &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
                IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                           &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
                IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1,
                                           NULL, NULL, 0)->results[0];
                IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                            &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                (void)irb_inst(&b, IR_END_BORROW_OP, &sb, 1, NULL, NULL, 0);
                (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp, 1, NULL, NULL, 0);
            }
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                       &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")},
                                       &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")},
                                       &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, fast_bb);

            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")},
                                      &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                       (IrValue *const[]){base_p, off16}, 2, NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                      &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
            IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")},
                                    &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                        (IrValue *const[]){base_p, off32}, 2, NULL, NULL, 0)->results[0];
            IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP,
                                        (IrValue *const[]){data_ad, idx_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *ev = irb_inst(&b, IR_LOAD_OP, &elem_ad, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_STORE_OP, (IrValue *const[]){ev, out_ad}, 2,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            irb_br(&b, cont_bb, NULL, 0);

            i->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            arc_append_inst(slow_bb, i);
            irb_br(&b, cont_bb, NULL, 0);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Reuse only affirmative ownership tests on the same local reference
 * field. A failed test says nothing about a later one. In particular a
 * path that copied, released or replaced storage must check again. */
typedef struct ArcUniqueSite {
    IrInst *check;
    bool reuse;
} ArcUniqueSite;

static bool arc_check_path(const IrInst *i, ArcArrKey *k) {
    if (i->op != IR_IS_UNIQUE_OP || i->operand_count != 1) return false;
    const IrValue *addr = i->operands[0];
    const IrFunc *f = i->block->func;
    if (!(ty_is(addr->ty, TY_BUILTIN) &&
          (sv_eq_cstr(addr->ty->as.builtin, "NativeObject") ||
           sv_eq_cstr(addr->ty->as.builtin, "BridgeObject"))) &&
        !arc_is_native_class_or_opt(f->module->cx, f->generics, addr->ty)) return false;
    k->nflds = 0;
    while (addr->def && addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP) {
        if (!addr->def->at.decl || k->nflds == 6) return false;
        k->flds[k->nflds++] = addr->def->at.decl;
        addr = addr->def->operands[0];
    }
    k->root = addr;
    return addr->def && addr->def->op == IR_ALLOC_STACK_OP;
}

/* A pointer to object storage can be wrapped or forwarded through a
 * block argument. Every incoming edge must establish disjointness. */
static bool arc_is_bridge_payload_ptr(const IrValue *v, unsigned *fuel) {
    if (!v || !*fuel || !v->def) return false;
    --*fuel;
    const IrInst *d = v->def;
    if (d->op == IR_INDEX_ADDR_OP || d->op == IR_POINTER_TO_ADDRESS_OP ||
        d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP)
        return d->operand_count >= 1 && arc_is_bridge_payload_ptr(d->operands[0], fuel);
    if (d->op == IR_INDEX_RAW_POINTER_OP && d->operand_count == 2) {
        const IrValue *off = d->operands[1];
        if (off && off->def && off->def->op == IR_INTEGER_LITERAL_OP &&
            off->def->at.text.len) {
            uint64_t val = 0;
            bool ok = true;
            for (uint32_t k = 0; k < off->def->at.text.len; k++) {
                char c = off->def->at.text.ptr[k];
                if (c < '0' || c > '9') { ok = false; break; }
                val = val * 10u + (uint64_t)(c - '0');
                if (val >= 32u) break;
            }
            if (ok && val >= 32u) {
                const IrValue *bp = d->operands[0];
                if (bp && bp->def && bp->def->op == IR_BUILTIN_OP &&
                    bp->def->operand_count == 1 &&
                    (sv_eq_cstr(bp->def->at.text, "inttoptr_RawPointer") ||
                     sv_eq_cstr(bp->def->at.text, "inttoptr_Word"))) {
                    const IrValue *m = bp->def->operands[0];
                    if (m && m->def && m->def->op == IR_BUILTIN_OP &&
                        m->def->operand_count == 2 &&
                        (sv_eq_cstr(m->def->at.text, "and_Int64") ||
                         sv_eq_cstr(m->def->at.text, "and_Word"))) {
                        const IrValue *cb = m->def->operands[0];
                        if (cb && cb->def &&
                            ((cb->def->op == IR_BUILTIN_OP && cb->def->operand_count == 1 &&
                              sv_eq_cstr(cb->def->at.text, "castBitPatternFromBridgeObject")) ||
                             (cb->def->op == IR_LOAD_OP && (cb->def->at.flags & IR_F_TRIVIAL) &&
                              cb->def->operand_count == 1)))
                            return true;
                    }
                }
            }
        }
    }
    return false;
}

static bool arc_external_address(const IrValue *v, const IrValue *slot, unsigned *fuel) {
    if (!v || !*fuel) return false;
    --*fuel;
    if (arc_disjoint_destination(slot, v)) return true;
    unsigned pfuel = *fuel;
    if (arc_is_bridge_payload_ptr(v, &pfuel)) { *fuel = pfuel; return true; }
    if (!v->def) {
        const IrBlock *bb = v->block;
        if (!bb || !bb->preds.count) return false;
        for (uint32_t j = 0; j < bb->preds.count; ++j) {
            const IrInst *t = bb->preds.items[j]->last;
            if (t->op != IR_BR_OP && t->op != IR_COND_BR_OP) return false;
            for (uint32_t k = 0; k < t->at.succ_count; ++k) {
                const IrSucc *s = &t->at.succs[k];
                if (s->block != bb) continue;
                if (v->index >= s->count ||
                    !arc_external_address(t->operands[s->first + v->index], slot, fuel)) return false;
            }
        }
        return true;
    }
    switch (v->def->op) {
    case IR_STRUCT_OP:
        if (v->def->operand_count != 1) return false;
        break;
    case IR_STRUCT_EXTRACT_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP:
    case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
        break;
    default: return false;
    }
    return arc_external_address(v->def->operands[0], slot, fuel);
}

static bool arc_keeps_unique(const IrInst *i, const IrValue *slot) {
    switch (i->op) {
    case IR_ALLOC_STACK_OP:
        return i->results[0] != slot;
    case IR_DEALLOC_STACK_OP:
        return i->operands[0] != slot;
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STORE_OP:
        return (i->at.flags & IR_F_TRIVIAL) &&
               arc_external_address(i->operands[1], slot, &(unsigned){48});
    case IR_INJECT_ENUM_ADDR_OP:
        return arc_disjoint_destination(slot, i->operands[0]);
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id != IR_BI_TAKE_ARRAY && id != IR_BI_COPY_ARRAY &&
            id != IR_BI_ASSIGN_COPY && id != IR_BI_ASSIGN_TAKE)
            return (ir_effects_builtin(i) & ~(IR_EFF_TRAP | IR_EFF_NON_SPECULATABLE)) == 0;
        const IrFunc *f = i->block->func;
        if (!i->at.subs || !i->at.subs->types || !i->at.subs->sig ||
            !i->at.subs->sig->param_count || i->operand_count != 3) return false;
        TlClass t = tl_class(f->module->cx, i->at.subs->types[0], f->generics);
        return t.known && t.trivial && arc_external_address(i->operands[0], slot, &(unsigned){48});
    }
    case IR_LOAD_BORROW_OP: case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
    case IR_FIX_LIFETIME_OP: case IR_DEBUG_VALUE_OP:
    case IR_COND_FAIL_OP: case IR_BR_OP: case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP: case IR_SWITCH_ENUM_OP: case IR_SWITCH_ENUM_ADDR_OP:
        return true;
    case IR_IS_UNIQUE_OP: case IR_GLOBAL_ADDR_OP: case IR_RAW_POINTER_TO_REF_OP: case IR_UNMANAGED_TO_REF_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
        return false;
    case IR_APPLY_OP: {
        if (i->operand_count >= 2 && i->operands[0] && i->operands[0]->def &&
            i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
            i->operands[0]->def->at.func && i->operands[0]->def->at.func->symbol) {
            const char *sym = i->operands[0]->def->at.func->symbol;
            if (strcmp(sym, "$sSa5countSivg") == 0 ||
                strcmp(sym, "$sSa7isEmptySbvg") == 0 ||
                strcmp(sym, "$sSlsE7isEmptySbvg") == 0)
                return true;
            if (strcmp(sym, "$sSayxSicig") == 0) {
                const IrValue *arr = i->operands[i->operand_count - 1];
                const IrFunc *f = i->block->func;
                if (arr && arr->ty && ty_is(arr->ty, TY_NOMINAL) &&
                    arr->ty->as.nominal.arg_count == 1) {
                    TlClass ec = tl_class(f->module->cx, arr->ty->as.nominal.args[0], f->generics);
                    if (ec.known && ec.trivial) return true;
                }
            }
            if (strncmp(sym, "__one_map_v1_", 13) == 0 && i->result_count == 1 &&
                i->results[0] && !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                bool pure_scalar = true;
                for (uint32_t k = 1; k < i->operand_count; k++) {
                    if (!i->operands[k] || i->operands[k]->is_addr ||
                        i->operands[k]->own != IR_NONE) {
                        pure_scalar = false;
                        break;
                    }
                }
                if (pure_scalar) return true;
            }
        }
        return ir_effects_inst(NULL, i) == IR_EFF_NONE;
    }
    default:
        return ir_effects_inst(NULL, i) == IR_EFF_NONE;
    }
}

static void arc_save_unique(IrInst *before, IrValue *flag, IrValue *state) {
    ir_insert_before(before, IR_STORE_OP, (IrValue *[]){flag, state}, 2,
                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
}

static void arc_guard_unique(IrModule *m, IrFunc *f, Arena *a, IrInst *i,
                             IrValue *state, IrValue *one) {
    IrBlock *bb = i->block;
    IrB b = {.m = m, .f = f, .block = bb, .scope = i->scope, .loc = i->loc, .implicit = true};
    IrInst *term = i->next;
    if (term->op == IR_COND_BR_OP && term->operand_count == 1 &&
        term->operands[0] == i->results[0] && i->results[0]->uses == 1) {
        IrBlock *hot = term->at.succs[0].block;
        IrBlock *slow = arc_split_block(&b, bb, i);
        arc_save_unique(term, i->results[0], state);
        irb_cond_br(&b, irb_load(&b, state, IR_F_TRIVIAL), hot, slow);
    } else {
        IrBlock *cont = arc_split_block(&b, bb, i->next);
        arc_place_after(f, bb, cont);
        IrBlock *slow = irb_block(&b);
        IrValue *flag = irb_param(&b, cont, one->ty, false, IR_NONE);
        replace_single_value(f, a, i->results[0], flag);
        arc_detach_inst(i);
        arc_append_inst(slow, i);
        IrValue *hot = irb_load(&b, state, IR_F_TRIVIAL);
        IrSucc dests[] = {{.block = cont, .first = 1, .count = 1}, {.block = slow, .first = 2}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){hot, one}, 2,
                 &(IrAttrs){.succ_count = 2, .succs = dests}, NULL, 0);
        irb_at(&b, slow);
        irb_br(&b, cont, i->results, 1);
        arc_save_unique(cont->first, flag, state);
    }
    /* Compute single-use field addresses only on the checking path. */
    while (i->operands[0]->uses == 1 && i->operands[0]->def &&
           i->operands[0]->def->op == IR_STRUCT_ELEMENT_ADDR_OP) {
        IrInst *d = i->operands[0]->def;
        if (has_scope_use(f, d->results[0])) break;
        arc_detach_inst(d);
        arc_insert_inst_before(i, d);
        i = d;
    }
}

static bool arc_is_transient_array_read(const IrInst *i, const IrInst **end_out) {
    if (!i || i->op != IR_LOAD_OP || !(i->at.flags & IR_F_COPY) ||
        i->result_count != 1 || i->results[0]->uses != 2u)
        return false;
    const IrValue *v = i->results[0];
    const IrInst *ap = i->next;
    if (!ap || ap->op != IR_APPLY_OP || ap->operand_count != 2 || ap->operands[1] != v ||
        !ap->operands[0] || !ap->operands[0]->def ||
        ap->operands[0]->def->op != IR_FUNCTION_REF_OP ||
        !ap->operands[0]->def->at.func || !ap->operands[0]->def->at.func->symbol)
        return false;
    const char *sym = ap->operands[0]->def->at.func->symbol;
    if (strcmp(sym, "$sSa5countSivg") != 0 &&
        strcmp(sym, "$sSa7isEmptySbvg") != 0 &&
        strcmp(sym, "$sSlsE7isEmptySbvg") != 0)
        return false;
    const IrInst *ds = ap->next;
    if (!ds || ds->op != IR_DESTROY_VALUE_OP || ds->operand_count != 1 || ds->operands[0] != v)
        return false;
    if (end_out) *end_out = ds;
    return true;
}

static bool arc_reuse_unique_one(IrModule *m, IrFunc *f, Arena *a,
                                 const ArcArrKey *skip, uint32_t nskip,
                                 ArcArrKey *picked_out) {
    ArcArrKey keys[8];
    uint32_t hits[8] = {0}, nkeys = 0;
    int best = -1;
    for (uint32_t bi = 0; bi < f->blocks.count; ++bi) {
        for (IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            ArcArrKey k;
            if (!arc_check_path(i, &k)) continue;
            bool skip_it = false;
            for (uint32_t s = 0; s < nskip; s++) {
                if (arc_same_arr_key(&skip[s], &k)) { skip_it = true; break; }
            }
            if (skip_it) continue;
            uint32_t j = 0;
            while (j < nkeys && !arc_same_arr_key(&keys[j], &k)) ++j;
            if (j == 8) continue;
            if (j == nkeys) keys[nkeys++] = k;
            hits[j]++;
            if (best < 0 || hits[j] > hits[best]) best = (int)j;
        }
    }
    if (best < 0) return false;
    if (picked_out) *picked_out = keys[best];
    /* Keep at most one extra bit live across calls and loop back edges.
     * Even a single site inside a loop can reach itself on the next iteration. */
    if (hits[best] < 1 || hits[best] > 32) return false;
    const ArcArrKey *key = &keys[best];
    ArcUniqueSite sites[32] = {0};
    ArcUniqueSite **at = ONE_NEW_N(a, ArcUniqueSite *, f->value_count);
    ONE_VEC(IrInst *) work = {0}, kill = {0};
    uint32_t n = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; ++bi) {
        for (IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            ArcArrKey k;
            if (!arc_check_path(i, &k) || !arc_same_arr_key(key, &k)) continue;
            sites[n].check = i;
            at[i->results[0]->id] = &sites[n++];
            *ONE_PUSH(a, &work) = i->next;
        }
    }
    /* Walk from each test to the next test or barrier. Each block entry
     * is queued at most once. A loop can reach its own test. */
    ir_preds(f);
    bool *seen = ONE_NEW_N(a, bool, f->block_count);
    bool reuse = false;
    for (uint32_t j = 0; j < work.count; ++j) {
        for (IrInst *i = work.items[j]; i; i = i->next) {
            if (i->op == IR_IS_UNIQUE_OP && at[i->results[0]->id]) {
                at[i->results[0]->id]->reuse = reuse = true;
                break;
            }
            const IrInst *tr_end = NULL;
            if (arc_is_transient_array_read(i, &tr_end)) {
                i = (IrInst *)tr_end;
                continue;
            }
            if (!arc_keeps_unique(i, key->root)) {
                if (i->next || i->at.succ_count) *ONE_PUSH(a, &kill) = i;
                break;
            }
            for (uint32_t k = 0; k < i->at.succ_count; ++k) {
                IrBlock *dst = i->at.succs[k].block;
                if (seen[dst->id]) continue;
                seen[dst->id] = true;
                *ONE_PUSH(a, &work) = dst->first;
            }
        }
    }
    if (!reuse) return false;

    IrInst *first = f->blocks.items[0]->first;
    const Ty *bit = sites[0].check->results[0]->ty;
    IrValue *state = ir_insert_before(first, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = bit}, NULL, 0)->results[0];
    IrValue *zero = ir_insert_before(first, IR_INTEGER_LITERAL_OP, NULL, 0,
        &(IrAttrs){.ty = bit, .text = sv_from_cstr("0")}, NULL, 0)->results[0];
    IrValue *one = ir_insert_before(first, IR_INTEGER_LITERAL_OP, NULL, 0,
        &(IrAttrs){.ty = bit, .text = sv_from_cstr("1")}, NULL, 0)->results[0];
    arc_save_unique(first, zero, state);
    for (uint32_t j = 0; j < kill.count; ++j) arc_save_unique(kill.items[j], zero, state);
    for (uint32_t bi = 0; bi < f->blocks.count; ++bi) {
        IrInst *t = f->blocks.items[bi]->last;
        if (t->op == IR_RETURN_OP || t->op == IR_THROW_OP || t->op == IR_UNWIND_OP)
            ir_insert_before(t, IR_DEALLOC_STACK_OP, &state, 1, NULL, NULL, 0);
    }
    for (uint32_t j = 0; j < n; ++j) {
        IrInst *i = sites[j].check;
        if (sites[j].reuse) arc_guard_unique(m, f, a, i, state, one);
        else arc_save_unique(i->next, i->results[0], state);
    }
    ir_preds(f);
    return true;
}

bool ir_opt_reuse_unique(IrModule *m, IrFunc *f, Arena *a) {
    if (!f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE || keep_dbg(m) ||
        f->block_count > 2048 || f->value_count > 40960) return false;
    ArcArrKey tried[8];
    uint32_t ntried = 0;
    bool any = false;
    while (ntried < 8 && f->block_count <= 2048 && f->value_count <= 40960) {
        ArcArrKey picked = {0};
        if (arc_reuse_unique_one(m, f, a, tried, ntried, &picked)) {
            any = true;
            tried[ntried++] = picked;
        } else if (picked.root) {
            tried[ntried++] = picked;
        } else {
            break;
        }
    }
    return any;
}

/* Run again after dead code elimination. A last unused borrow can be the
 * only reason an indirect argument still needs its own stack slot. */
bool ir_opt_arc_projections(IrFunc *f) {
    bool changed = arc_simplify_buffer_access(f);
    changed |= arc_fold_lifetime_slot(f);
    changed |= arc_narrow_address_copy(f);
    changed |= arc_borrow_address_copy(f);
    changed |= arc_promote_borrow_slot(f);
    changed |= arc_borrow_local_projection(f);
    return changed;
}

bool ir_opt_arc_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    bool changed = false;
    if (arc_inline_owned(m, f, arena)) {
        changed = true;
        (void)arc_merge_straight_lines(f, arena);
    }
    if (arc_partial_apply_devirt(m, f, arena)) {
        changed = true;
        if (arc_inline_owned(m, f, arena)) (void)arc_merge_straight_lines(f, arena);
    }
    if (arc_fold_local_error_box(m, f, arena)) {
        changed = true;
        (void)arc_merge_straight_lines(f, arena);
    }
    if (arc_cse_chained_error_cast(m, f, arena)) changed = true;
    if (arc_narrow_struct_load_extract(f, arena)) changed = true;
    if (arc_narrow_struct_borrow_to_field(m, f, arena)) changed = true;
    if (arc_elim_dead_copy_across_call(f, arena)) changed = true;
    if (arc_elim_dead_load_copy_closure(f)) changed = true;
    if (arc_elim_copy_into_diamond_destroy(f, arena)) changed = true;
    if (arc_load_copy_to_borrow_diamond(m, f, arena)) changed = true;
    while (arc_borrow_arr_elem_use_across_merge(m, f, arena)) changed = true;
    if (arc_dom_native_unique_fold(m, f, arena)) changed = true;
    if (arc_elim_unique_on_local_array(m, f, arena)) changed = true;
    if (arc_borrow_guar_array_elem_iter(m, f, arena)) changed = true;
    if (arc_borrow_owned_array_iter(m, f, arena)) changed = true;
    if (ir_opt_utf8_late_pass(m, f, arena)) changed = true;
    if (arc_thread_optional_cast(m, f, arena)) {
        changed = true;
        (void)arc_merge_straight_lines(f, arena);
    }
    if (arc_release_hoist(m, f, arena)) changed = true;
    if (arc_checked_cast_elim_copy(m, f, arena)) changed = true;
    if (arc_forward_copies(f, arena)) changed = true;
    if (arc_retain_sink(f, arena)) changed = true;
    if (arc_forward_copies(f, arena)) changed = true;
    if (arc_lower_nontrivial_array_get(m, f, arena)) changed = true;
    if (arc_lower_trivial_array_get(m, f, arena)) changed = true;
    if (arc_lower_copy_array_get(m, f, arena)) changed = true;
    if (arc_lower_copy_array_modify(m, f, arena)) changed = true;
    if (arc_lower_repeating_nil_array(m, f, arena)) changed = true;
    if (arc_capture_promotion(m, f, arena)) changed = true;
    if (arc_alloc_box_to_stack(m, f, arena)) changed = true;
    if (arc_dead_object_elim(m, f, arena)) changed = true;
    if (arc_take_forward(m, f, arena)) changed = true;
    if (arc_slot_take_last(m, f, arena)) changed = true;
    if (arc_strip_local_dynamic_access(f, arena)) changed = true;
    if (arc_strip_single_owner_box_access(m, f)) changed = true;
    if (arc_access_enforcement_dom(f, arena)) changed = true;
    if (arc_unique_take_next(m, f, arena)) changed = true;
    if (arc_forward_cow_reads(f, arena)) changed = true;
    if (arc_unwrap_enum_ref_to_raw(m, f, arena)) changed = true;
    if (arc_copy_to_borrow(f, arena)) changed = true;
    if (arc_loop_hoist(m, f, arena)) changed = true;
    if (ir_opt_arc_projections(f)) changed = true;
    if (arc_forward_load_copy_of_store_borrow(f, arena)) changed = true;
    if (arc_slot_load_copy_to_borrow(m, f, arena)) changed = true;
    if (arc_elim_copy_of_guaranteed(m, f, arena)) changed = true;
    if (arc_borrow_switch_enum_copy(m, f, arena)) changed = true;
    if (arc_take_store_into_new_box(f)) changed = true;
    if (arc_coro_elide(f, arena)) changed = true;
    if (changed) {
        (void)arc_cse_chained_error_cast(m, f, arena);
        (void)arc_narrow_struct_load_extract(f, arena);
        (void)arc_narrow_struct_borrow_to_field(m, f, arena);
        (void)arc_elim_dead_copy_across_call(f, arena);
        (void)arc_elim_dead_load_copy_closure(f);
        (void)arc_elim_copy_into_diamond_destroy(f, arena);
        (void)arc_load_copy_to_borrow_diamond(m, f, arena);
        while (arc_borrow_arr_elem_use_across_merge(m, f, arena)) {}
        (void)arc_dom_native_unique_fold(m, f, arena);
        (void)arc_elim_unique_on_local_array(m, f, arena);
        (void)ir_opt_utf8_late_pass(m, f, arena);
        (void)arc_release_hoist(m, f, arena);
        (void)arc_forward_copies(f, arena);
        (void)arc_lower_nontrivial_array_get(m, f, arena);
        (void)arc_lower_trivial_array_get(m, f, arena);
        (void)arc_lower_copy_array_get(m, f, arena);
        (void)arc_forward_load_copy_of_store_borrow(f, arena);
        (void)arc_slot_load_copy_to_borrow(m, f, arena);
        (void)arc_dom_native_unique_fold(m, f, arena);
        (void)arc_lower_copy_array_modify(m, f, arena);
        (void)arc_checked_cast_elim_copy(m, f, arena);
        (void)arc_elim_copy_of_guaranteed(m, f, arena);
        (void)arc_access_enforcement_dom(f, arena);
        if (arc_borrow_switch_enum_copy(m, f, arena)) {
            (void)arc_elim_dead_copy_across_call(f, arena);
            (void)arc_forward_copies(f, arena);
        }
        (void)arc_take_store_into_new_box(f);
    }
    if (arc_borrow_readonly_traversal(m, f, arena)) changed = true;
    if (arc_strip_exclusive_final_class_access(m, f, arena)) changed = true;
    if (arc_lower_native_is_unique(m, f, arena)) changed = true;
    return changed;
}
