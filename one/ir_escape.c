/*
 * ir_escape.c: closures that may live longer than what they hold on to.
 *
 * A closure that can escape is an object. It must not keep the address of an inout parameter or of a mutating self, which
 * belong to the caller and are gone with the call, nor a closure that was promised not to escape. Runs on raw IR, where
 * every closure and every local function that is used as a value is a partial_apply.
 *
 * A local function that is only handed to a parameter that does not escape is a closure on the heap all the same: the way of
 * its value shows that nothing keeps it. That is looked at once for a function, and only where something is lent.
 */
#include "ir_pass.h"

#include <string.h>

static const char *what_escapes(const IrFunc *made) {
    if (made && made->decl && made->decl->kind == DCL_FUNC) return "local function";
    return made && made->is_autoclosure ? "autoclosure" : "closure";
}

/* The parameter of the function that this is, by the way of accesses and copies, or NULL. */
static const IrValue *parameter_of(const IrValue *v) {
    while (v->def) {
        switch (v->def->op) {
        case IR_BEGIN_ACCESS_OP: case IR_MARK_UNINIT_OP: case IR_CHECK_NONCOPYABLE_OP: case IR_BEGIN_BORROW_OP: case IR_COPY_VALUE_OP:
        case IR_MOVE_VALUE_OP: case IR_CONVERT_FUNCTION_OP: case IR_MARK_DEPENDENCE_OP:
            v = v->def->operands[0];
            break;
        default: return NULL;
        }
    }
    return v->block->id ? NULL : v;
}

static bool is_self(const Dcl *d) { return d && d->kind == DCL_PARAM && d->sub == UINT32_MAX; }

static bool lent_memory(OneCx *cx, const IrInst *closure, const IrFunc *made, const IrValue *address) {
    const IrValue *param = parameter_of(address);
    if (!param)
        return one_refuse_at(cx, ONE_HERE, ONE_VERIFY, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, closure->loc,
                             "a closure that can escape keeps the address of a variable");
    if (is_self(param->var))
        return one_refuse_at(cx, ONE_HERE, ONE_VERIFY, ONE_WHY_SOURCE, ONE_CAP_BASE, closure->loc,
                             "escaping %s captures mutating 'self' parameter", what_escapes(made));
    const StrView name = param->var ? param->var->name : (StrView){0};
    return one_refuse_at(cx, ONE_HERE, ONE_VERIFY, ONE_WHY_SOURCE, ONE_CAP_BASE, closure->loc,
                         "escaping %s captures 'inout' parameter '%.*s'", what_escapes(made), (int)name.len, name.ptr);
}

static bool lent_closure(OneCx *cx, const IrInst *closure, const IrFunc *made, const IrValue *held) {
    const IrValue *param = parameter_of(held);
    const StrView name = param && param->var ? param->var->name : (StrView){0};
    return one_refuse_at(cx, ONE_HERE, ONE_VERIFY, param ? ONE_WHY_SOURCE : ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, closure->loc,
                         "escaping %s captures non-escaping parameter '%.*s'", what_escapes(made), (int)name.len, name.ptr);
}

static const IrFunc *made_by(const IrInst *closure) {
    const IrInst *callee = closure->operands[0]->def;
    return callee && callee->op == IR_FUNCTION_REF_OP ? callee->at.func : NULL;
}

/* The closure that `i` gives on as a copy, as another type or inside a thunk; NULL: it does something else.
 * Thunks guarded by `destroy_not_escaped_closure` (`withoutActuallyEscaping`) verify non-escape at runtime and do not
 * propagate escaping back to the captured closure. */
static const IrValue *passes_on(const IrInst *i, const bool *not_escaped) {
    switch (i->op) {
    case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: case IR_CONVERT_FUNCTION_OP: return i->operands[0];
    case IR_PARTIAL_APPLY_OP: {
        if (not_escaped && i->result_count && not_escaped[i->results[0]->id]) return NULL;
        const IrFunc *made = made_by(i);
        const uint32_t first = ir_first_capture(i);
        return made && made->is_thunk && i->operand_count == first + 1 ? i->operands[first] : NULL;
    }
    default: return NULL;
    }
}

/* Uses that are over with the instruction, or that make a closure of which the type says that it does not escape, and a child
 * task, which ends before its variable does. */
static bool only_looks(IrOp op) {
    return op == IR_CONVERT_ESCAPE_OP || op == IR_DESTROY_NOT_ESCAPED_OP || op == IR_END_BORROW_OP ||
           op == IR_DESTROY_VALUE_OP || op == IR_DEBUG_VALUE_OP || op == IR_FIX_LIFETIME_OP || op == IR_START_ASYNC_LET_OP;
}

/* Backwards edge from a value (e.g. a block parameter) to an incoming branch argument or forwarded value. */
typedef struct FlowEdge { const IrValue *src; const IrValue *dst; } FlowEdge;

static const bool *find_not_escaped(OneCx *cx, const IrFunc *f) {
    bool *guarded = ONE_NEW_N(cx->scratch, bool, f->value_count + 1);
    memset(guarded, 0, f->value_count + 1);
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_DESTROY_NOT_ESCAPED_OP || !i->operand_count) continue;
            for (const IrValue *v = i->operands[0]; v && !guarded[v->id];) {
                guarded[v->id] = true;
                if (!v->def) break;
                switch (v->def->op) {
                case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: case IR_CONVERT_FUNCTION_OP:
                case IR_MARK_DEPENDENCE_OP:
                    v = v->def->operands[0];
                    break;
                default: v = NULL; break;
                }
            }
        }
    return guarded;
}

static bool is_guarded_thunk(const IrInst *i, const bool *not_escaped) {
    return not_escaped && i->op == IR_PARTIAL_APPLY_OP && i->result_count && not_escaped[i->results[0]->id];
}

/* By value: whether something may keep it. Tracks pass-through ops and terminator edge arguments so merging non-escaping
 * closures across branches (e.g. `b ? { fn() } : { fn() }` passed to a non-escaping parameter) does not look escaping,
 * while still catching any merge result that escapes. */
static const bool *find_kept(OneCx *cx, const IrFunc *f) {
    const bool *not_escaped = find_not_escaped(cx, f);
    bool *kept = ONE_NEW_N(cx->scratch, bool, f->value_count + 1);
    memset(kept, 0, f->value_count + 1);
    ONE_VEC(FlowEdge) edges = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (only_looks(i->op) || is_guarded_thunk(i, not_escaped) || passes_on(i, not_escaped)) continue;
            if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)) continue;
            const uint32_t own_end = i->at.succ_count ? i->at.succs[0].first : i->operand_count;
            /* A closure that is called on the spot is over with the call. */
            const uint32_t first = ir_is_apply(i) && i->op != IR_PARTIAL_APPLY_OP ? 1 : 0;
            for (uint32_t n = first; n < own_end && n < i->operand_count; n++)
                for (const IrValue *v = i->operands[n]; v && !kept[v->id]; v = v->def ? passes_on(v->def, not_escaped) : NULL)
                    kept[v->id] = true;
            for (uint32_t s = 0; s < i->at.succ_count; s++) {
                const IrSucc *succ = &i->at.succs[s];
                const IrBlock *target = succ->block;
                if (!target || target->params.count < succ->count) {
                    for (uint32_t j = 0; j < succ->count && succ->first + j < i->operand_count; j++)
                        for (const IrValue *v = i->operands[succ->first + j]; v && !kept[v->id];
                             v = v->def ? passes_on(v->def, not_escaped) : NULL)
                            kept[v->id] = true;
                    continue;
                }
                const uint32_t offset = target->params.count - succ->count;
                for (uint32_t j = 0; j < succ->count && succ->first + j < i->operand_count; j++) {
                    const IrValue *src = i->operands[succ->first + j];
                    const IrValue *dst = target->params.items[offset + j];
                    if (src && dst) *ONE_PUSH(cx->scratch, &edges) = (FlowEdge){src, dst};
                }
            }
        }
    bool changed = true;
    while (changed && edges.count) {
        changed = false;
        for (uint32_t e = 0; e < edges.count; e++) {
            const FlowEdge edge = edges.items[e];
            if (!kept[edge.dst->id]) continue;
            for (const IrValue *v = edge.src; v && !kept[v->id]; v = v->def ? passes_on(v->def, not_escaped) : NULL) {
                kept[v->id] = true;
                changed = true;
            }
        }
    }
    return kept;
}

typedef struct Escape { OneCx *cx; const IrFunc *f; const bool *kept; } Escape;

static bool is_kept(Escape *e, const IrInst *closure) {
    if (!e->kept) e->kept = find_kept(e->cx, e->f);
    return e->kept[closure->results[0]->id];
}

static bool check_closure(Escape *e, const IrInst *closure) {
    OneCx *cx = e->cx;
    const IrSig *sig = ir_call_sig(cx, closure, e->f->generics);
    const IrFunc *made = made_by(closure);
    if (made && made->is_thunk) return true;                 /* made by the compiler, with a check where it matters */
    if (!closure->loc.line) return true;                     /* a library body has no places, and was checked where the library was built */
    const uint32_t first = ir_first_capture(closure), count = closure->operand_count - first;
    for (uint32_t n = 0; sig && n < count; n++) {
        const IrValue *v = closure->operands[first + n];
        const IrSlotTy *slot = ir_capture_slot(sig, n, count);
        const bool memory = slot && (slot->conv == IR_INDIRECT_ALIASABLE || slot->conv == IR_INDIRECT_INOUT);
        if (!memory && !(ty_is(v->ty, TY_LFUNC) && v->ty->as.lfunc->noescape)) continue;
        if (!is_kept(e, closure)) return true;
        return memory ? lent_memory(cx, closure, made, v) : lent_closure(cx, closure, made, v);
    }
    return true;
}

bool ir_escape_pass(IrModule *m, IrFunc *f) {
    bool ok = true;
    Escape e = {.cx = m->cx, .f = f};
    if (f->is_declaration || f->stage != IR_RAW) return true;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_PARTIAL_APPLY_OP && !(i->at.flags & IR_F_ON_STACK)) ok = check_closure(&e, i) && ok;
    return ok;
}
