#ifndef TEST_ONE_IR_FIXTURE_H
#define TEST_ONE_IR_FIXTURE_H

#include "em.h"
#include "fixture.h"

/* These fixtures start at canonical IR. Keep their links, use counts
 * and successor arguments explicit so they need no lowering passes. */
static inline IrBlock *block(IrFunc *f) {
    Arena *a = f->module->cx->arena;
    IrBlock *bb = ONE_NEW(a, IrBlock);
    bb->id = f->block_count++;
    bb->func = f;
    *ONE_PUSH(a, &f->blocks) = bb;
    return bb;
}

static inline IrValue *value(IrBlock *bb, const Ty *ty, IrInst *def) {
    Arena *a = bb->func->module->cx->arena;
    IrValue *v = ONE_NEW(a, IrValue);
    *v = (IrValue){.ty = ty, .block = bb, .def = def, .id = bb->func->value_count++};
    if (def) {
        IrValue **results = ONE_NEW_N(a, IrValue *, 1);
        results[0] = v;
        def->results = results;
        def->result_count = 1;
    } else {
        v->index = bb->params.count;
        *ONE_PUSH(a, &bb->params) = v;
    }
    return v;
}

static inline IrBlock *function(IrModule *m, const char *name, const IrSig *sig) {
    IrFunc *f = ONE_NEW(m->cx->arena, IrFunc);
    *f = (IrFunc){.module = m, .symbol = name, .linkage = IR_PUBLIC,
                  .sig = sig, .generics = sig->generics, .stage = IR_CANONICAL, .id = m->funcs.count};
    f->loc = (SrcLoc){.line = f->id * 10 + 1, .col = 1};
    *ONE_PUSH(m->cx->arena, &m->funcs) = f;
    IrBlock *entry = block(f);
    for (uint32_t i = 0; i < sig->result_count; ++i)
        if (ir_conv_is_addr(sig->results[i].conv))
            value(entry, sig->results[i].ty, NULL)->is_addr = true;
    if (ir_sig_error_addr(sig)) value(entry, sig->error->ty, NULL)->is_addr = true;
    for (uint32_t i = 0; i < sig->param_count; ++i)
        value(entry, sig->params[i].ty, NULL)->is_addr = ir_conv_is_addr(sig->params[i].conv);
    return entry;
}

static inline IrInst *append(IrBlock *bb, IrOp op, IrValue *const *args, uint32_t count) {
    Arena *a = bb->func->module->cx->arena;
    IrInst *i = ONE_NEW(a, IrInst);
    *i = (IrInst){.op = op, .block = bb, .prev = bb->last, .operand_count = count};
    i->loc = (SrcLoc){.line = bb->func->loc.line + bb->id + 1, .col = 5};
    if (count) i->operands = ONE_NEW_N(a, IrValue *, count);
    for (uint32_t j = 0; j < count; ++j) {
        i->operands[j] = args[j];
        ++args[j]->uses;
    }
    if (bb->last) bb->last->next = i;
    else bb->first = i;
    bb->last = i;
    return i;
}

static inline IrValue *call(IrBlock *bb, IrFunc *target, IrValue *const *args) {
    OneCx *cx = bb->func->module->cx;
    const IrSig *sig = target->sig;
    CHECK(sig->result_count == 1);
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED,
                                    .as.lfunc = sig}, fx_fixed(8, 8));
    IrInst *ref = append(bb, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = target;
    IrValue **in = ONE_NEW_N(cx->arena, IrValue *, sig->param_count + 1);
    in[0] = value(bb, fn, ref);
    for (uint32_t j = 0; j < sig->param_count; ++j) in[j + 1] = args[j];
    IrInst *apply = append(bb, IR_APPLY_OP, in, sig->param_count + 1);
    return value(bb, sig->results[0].ty, apply);
}

static inline void branch(IrBlock *bb, IrBlock *yes, IrBlock *no, IrValue *const *args, uint32_t count) {
    Arena *a = bb->func->module->cx->arena;
    IrInst *term = append(bb, no ? IR_COND_BR_OP : IR_BR_OP, args, count);
    term->at.succ_count = no ? 2 : 1;
    term->at.succs = ONE_NEW_N(a, IrSucc, term->at.succ_count);
    uint32_t first = no ? 1 : 0;
    for (uint32_t j = 0; j < term->at.succ_count; ++j) {
        IrBlock *dest = j ? no : yes;
        *ONE_PUSH(a, &dest->preds) = bb;
        term->at.succs[j] = (IrSucc){.block = dest, .first = first, .count = dest->params.count};
        first += dest->params.count;
    }
    CHECK(first == count);
}

static inline IrValue *literal(IrBlock *bb, const Ty *ty, const char *digits) {
    IrInst *i = append(bb, IR_INTEGER_LITERAL_OP, NULL, 0);
    i->at.ty = ty;
    i->at.text = sv_from_cstr(digits);
    return value(bb, ty, i);
}

static inline IrValue *stack_slot(IrBlock *bb, const Ty *ty) {
    IrInst *i = append(bb, IR_ALLOC_STACK_OP, NULL, 0);
    i->at.ty = ty;
    IrValue *slot = value(bb, ty, i);
    slot->is_addr = true;
    return slot;
}

#endif
