/*
 * Inline short compositions of higher-order calls while the individual
 * calls still have their substitutions. Expanding the constructors in the
 * adapter first hides both the original argument and the callback bodies
 * from specialization in the caller.
 */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

static bool enabled(const IrModule *m) {
    return ir_opt_module_mode(m->cx) && m->cx->options->optimize == ONE_LEVEL_SPEED &&
           !m->cx->options->debug_variables;
}

static const IrFunc *direct(const IrInst *i) {
    const IrInst *ref = i->operands[0]->def;
    return ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
}

/* An empty capture list is not by itself enough. There may still be
 * generic arguments or an isolation parameter in the context. */
static bool thin_callback(IrModule *m, const IrInst *i) {
    if (i->operand_count != 1 || i->at.flags || i->at.subs || !i->at.sig) return false;
    const IrFunc *fn = direct(i);
    if (!fn || !fn->sig || fn->sig->rep != IR_REP_THIN || fn->generics || fn->context ||
        fn->sig->generics || fn->sig->async || fn->sig->coro != IR_CORO_NONE ||
        fn->sig->caller_iso || fn->sig->erased_iso) return false;
    IrSig thick = *fn->sig;
    thick.rep = IR_REP_THICK;
    return ir_sig(m->cx, &thick) == i->at.sig;
}

/* Each step initializes a fresh temporary, except the last, which writes
 * the caller's result. The only use of a callback is as a guaranteed
 * argument. Preserve all address cleanups, including consuming steps. */
bool ir_sequence_adapter(IrModule *m, const IrFunc *f) {
    if (!f || !f->spec_origin || !f->spec_origin->inlinable_ext || !f->decl || !f->decl->image ||
        f->linkage != IR_PRIVATE || f->refused || f->stage != IR_CANONICAL || f->file_bound ||
        f->is_dynamic_replaceable || f->context || f->generics || f->opt_cycle || f->defers.count ||
        f->blocks.count != 1 || f->value_count > 64 || !enabled(m) ||
        dcl_inline_hint(f->decl) == DCL_INLINE_NEVER) return false;
    const IrSig *sig = f->sig;
    if (!sig || sig->async || sig->error || sig->generics || sig->coro != IR_CORO_NONE ||
        sig->param_count != 2 || sig->result_count != 1 || sig->results[0].conv != IR_INDIRECT_OUT ||
        sig->params[0].conv != IR_IN_GUARANTEED || sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED)
        return false;
    const IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 3 || bb->params.items[1]->uses != 1) return false;
    const IrValue *input = bb->params.items[2];
    uint32_t steps = 0, budget = 32;
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (!budget--) return false;
        switch (i->op) {
        case IR_FUNCTION_REF_OP: case IR_DEALLOC_STACK_OP: case IR_DESTROY_ADDR_OP:
            break;
        case IR_ALLOC_STACK_OP: {
            if (i->operand_count) return false;
            const TlInfo *t = tl_info(m->cx, i->at.ty, NULL);
            if (!t || !t->is.known || !t->fixed || t->is.trivial || t->is.address_only ||
                !t->is.copyable || !t->takable || t->addressable || t->raw_layout || t->size > 128)
                return false;
            break;
        }
        case IR_PARTIAL_APPLY_OP:
            if (!thin_callback(m, i) || i->results[0]->uses != 2) return false;
            break;
        case IR_DESTROY_VALUE_OP:
            if (!i->operands[0]->def || i->operands[0]->def->op != IR_PARTIAL_APPLY_OP) return false;
            break;
        case IR_APPLY_OP: {
            if (i->operand_count != 4 || i->result_count || input == bb->params.items[0] ||
                i->operands[3] != input ||
                i->operands[1] == input || !i->operands[1]->is_addr) return false;
            const IrFunc *fn = direct(i);
            const IrSig *s = fn ? fn->sig : NULL;
            if (!s || s->async || s->error || s->coro != IR_CORO_NONE ||
                s->result_count != 1 || s->results[0].conv != IR_INDIRECT_OUT || s->param_count != 2 ||
                s->params[0].conv != IR_IN_GUARANTEED ||
                (s->params[1].conv != IR_INDIRECT_IN && s->params[1].conv != IR_INDIRECT_IN_GUARANTEED))
                return false;
            const IrValue *cb = i->operands[2];
            if (!steps) {
                if (cb != bb->params.items[1]) return false;
            } else if (!cb->def || cb->def->op != IR_PARTIAL_APPLY_OP) return false;
            input = i->operands[1];
            if (input != bb->params.items[0] && (!input->def || input->def->op != IR_ALLOC_STACK_OP))
                return false;
            ++steps;
            break;
        }
        case IR_RETURN_OP:
            return steps > 1 && !i->operand_count && input == bb->params.items[0];
        default:
            return false;
        }
    }
    return false;
}

static void expand(IrInst *call, const IrBlock *bb) {
    IrValue *map[64] = {0};
    for (uint32_t p = 0; p < 3; ++p) map[bb->params.items[p]->id] = call->operands[p + 1];
    for (const IrInst *i = bb->first; i != bb->last; i = i->next) {
        /* A thin function with a null context has no +1 to balance. */
        if (i->op == IR_DESTROY_VALUE_OP) continue;
        IrOp op = i->op == IR_PARTIAL_APPLY_OP ? IR_THIN_TO_THICK_OP : i->op;
        IrAttrs at = i->at;
        if (op == IR_ALLOC_STACK_OP) at.decl = NULL;
        IrValue *args[4], *dest = NULL;
        for (uint32_t k = 0; k < i->operand_count; ++k) args[k] = map[i->operands[k]->id];
        if (op == IR_APPLY_OP && args[1] != call->operands[1]) {
            dest = args[1];
            args[1] = ir_insert_before(call, IR_ALLOC_STACK_OP, NULL, 0,
                &(IrAttrs){.ty = dest->ty}, NULL, 0)->results[0];
        }
        IrInst *copy = ir_insert_before(call, op, args, i->operand_count, &at, NULL, 0);
        if (i->result_count) map[i->results[0]->id] = copy->results[0];
        if (dest) {
            /* Give the returned value its own SSA definition, just like
             * two separate expressions. Transfer ownership without copying. */
            IrInst *take = ir_insert_before(call, IR_LOAD_OP, &args[1], 1,
                &(IrAttrs){.flags = IR_F_TAKE}, NULL, 0);
            ir_insert_before(call, IR_DEALLOC_STACK_OP, &args[1], 1, NULL, NULL, 0);
            ir_insert_before(call, IR_STORE_OP, (IrValue *[]){take->results[0], dest}, 2,
                &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
        }
    }
    ir_remove(call);
}

bool ir_sequence_expand(IrModule *m, IrFunc *f) {
    if (!enabled(m) || f->generics || f->spec_origin || f->template_helper || f->inlinable_ext)
        return false;
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op != IR_APPLY_OP || i->operand_count != 4 || i->result_count ||
                i->at.subs || i->at.sig || i->at.flags || !i->operands[2]->def ||
                i->operands[2]->def->op != IR_THIN_TO_THICK_OP) continue;
            const IrFunc *fn = direct(i);
            if (!ir_sequence_adapter(m, fn)) continue;
            expand(i, fn->blocks.items[0]);
            if (++count == 8) return true;
        }
    }
    return count != 0;
}

/* In an imported helper without a source location the force check has
 * only a synthesized line zero. Use the same trap as other checked
 * operations. Keep calls with a real source location or any other work. */
static bool synthetic_trap(IrModule *m, const IrBlock *bb) {
    if (bb->last->op != IR_UNREACHABLE_OP || bb->preds.count != 1 || bb->params.count) return false;
    const IrInst *call = bb->last->prev;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 6 || call->result_count) return false;
    const IrFunc *fn = direct(call);
    uint64_t line;
    if (!fn || !fn->decl || fn->is_dynamic_replaceable ||
        !dcl_is_known(m->cx, fn->decl, DCL_K_UNEXPECTED_NIL) ||
        !ir_opt_integer_literal(call->operands[4], &line, NULL) || line) return false;
    for (const IrInst *i = bb->first; i != call; i = i->next) {
        if ((i->op != IR_FUNCTION_REF_OP && i->op != IR_INTEGER_LITERAL_OP &&
             i->op != IR_STRING_LITERAL_OP) || i->results[0]->uses != 1) return false;
    }
    return true;
}

/* A concrete callback can still have the address-based case split of
 * its generic template. For a trivial payload, pass it on the case edge
 * instead. Handle both a borrowed test and a take from a private copy. */
bool ir_sequence_scalarize_callback(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f->spec_origin || !f->spec_origin->template_helper || f->file != ONE_NO_FILE ||
        f->generics || f->context || f->scopes.count || f->blocks.count > 16 || !enabled(m))
        return false;
    const IrSig *sig = f->sig;
    if (!sig || sig->rep != IR_REP_THIN || sig->async || sig->error || sig->coro != IR_CORO_NONE ||
        sig->param_count != 1 || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->result_count != 1) return false;
    const Ty *type = sig->params[0].ty, *wrapped = ty_wrapped(m->cx, type);
    if (!wrapped || ty_is_void(wrapped)) return false;
    const TlInfo *t = tl_info(m->cx, type, NULL);
    if (!t || !t->is.known || !t->is.trivial || !t->fixed || t->is.address_only ||
        !t->is.copyable || !t->takable || t->addressable || t->raw_layout) return false;
    const TlEnum *layout = tl_enum(m->cx, type, NULL);
    if (!layout || layout->case_count != 2) return false;
    const TlCase *full = &layout->cases[layout->cases[0].payload ? 0 : 1];
    if (full->payload != wrapped) return false;
    IrBlock *entry = f->blocks.items[0];
    IrValue *arg = entry->params.items[entry->params.count - 1];
    if (arg->ty != type || arg->uses != 1) return false;
    ir_preds(f);
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *sw = f->blocks.items[k]->last;
        if (sw->op != IR_SWITCH_ENUM_ADDR_OP || sw->at.case_count != 2 || sw->at.succ_count != 2 ||
            !sw->at.cases[0].decl || !sw->at.cases[1].decl || sw->operands[0]->ty != type) continue;
        uint32_t n = sw->at.cases[0].decl == full->decl ? 0 : 1;
        if (sw->at.cases[n].decl != full->decl) continue;
        IrBlock *some = sw->at.succs[n].block, *none = sw->at.succs[1 - n].block;
        if (some->preds.count != 1 || some->params.count || some == sw->block) continue;
        IrValue *slot = sw->operands[0];
        IrInst *payload = NULL;
        if (slot != arg) {
            IrInst *store = sw->prev, *take = some->first;
            if (sw->block != entry || !slot->def || slot->def->op != IR_ALLOC_STACK_OP ||
                slot->uses != 4 || some->last->op != IR_RETURN_OP ||
                !store || store->op != IR_STORE_OP || store->operands[1] != slot ||
                !store->operands[0]->def || store->operands[0]->def->op != IR_LOAD_OP ||
                store->operands[0]->def->operands[0] != arg || !take || take->op != IR_TAKE_ENUM_DATA_ADDR_OP ||
                take->operands[0] != slot || take->results[0]->uses != 1 || take->at.decl != sw->at.cases[n].decl ||
                !take->next || take->next->op != IR_LOAD_OP || take->next->operands[0] != take->results[0] ||
                take->next->results[0]->ty != wrapped || !some->last->prev ||
                some->last->prev->op != IR_DEALLOC_STACK_OP || some->last->prev->operands[0] != slot ||
                !synthetic_trap(m, none)) continue;
            payload = take->next;
        }
        IrB builder = {.m = m, .f = f, .loc = sw->loc, .scope = sw->scope};
        IrValue *v = irb_param(&builder, some, wrapped, false, IR_NONE);
        if (payload) {
            IrInst *take = payload->prev;
            IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
            by[payload->results[0]->id] = v;
            ir_replace_uses(f, by);
            ir_remove(payload);
            ir_remove(take);
            while (none->last) ir_remove(none->last);
            irb_at(&builder, none);
            irb_cond_fail(&builder, irb_int(&builder, ty_builtin(m->cx, "Int1"), -1),
                          "unexpected nil while unwrapping an optional");
            irb_unreachable(&builder);
        }
        IrInst *load = ir_insert_before(sw, IR_LOAD_OP, &slot, 1,
            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        --slot->uses;
        sw->operands[0] = load->results[0];
        ++sw->operands[0]->uses;
        sw->op = IR_SWITCH_ENUM_OP;
        return true;
    }
    return false;
}
