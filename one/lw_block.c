/*
 * lw_block.c: function values between Swift, Objective-C and C.
 *
 * A block for a closure holds the closure in its storage; its C function, the invoke function, bridges the arguments and
 * calls it. A closure for a block is a function that has the block as its last argument. Both functions are made once
 * for each pair of signatures.
 */
#include "lw_foreign.h"
#include "one_abi.h"

#define fb_refuse(f, why, ...) lw_refuse(f, ONE_WHY_##why, ONE_CAP_C_INTEROP, (f)->b.loc, __VA_ARGS__)

/* ---- Functions made here ---- */

static IrFunc *shared(IrModule *m, const char *symbol, const IrSig *sig) {
    IrFunc *known = symbol ? ir_find_func(m, symbol) : NULL;
    return known || !symbol ? known : ir_func(m, symbol, IR_SHARED, sig, NULL);
}

IrFunc *lw_helper(LwFn *f, const char *what, const IrSig *sig) {
    const char *symbol = one_printf(f->cx->module->arena, "%s.%s.%u", f->func->symbol, what, irb_new_opened(&f->b));
    IrFunc *func = sig ? ir_func(f->m, symbol, IR_PRIVATE, sig, NULL) : NULL;
    if (func) func->is_thunk = true;
    return func;
}

LwVal lw_taken_param(LwFn *f, uint32_t index) {
    LwVal p = lw_param(f, index);
    if (!p.v || p.cleanup.index || p.v->is_addr || lw_class(f, p.v->ty).trivial) return p;
    const Ty *inner = ty_wrapped(f->cx, p.v->ty) ? ty_wrapped(f->cx, p.v->ty) : p.v->ty;
    if (ty_is(inner, TY_LFUNC)) return lw_own(f, lw_one(f, IR_COPY_BLOCK_OP, &p.v, 1, (IrAttrs){0}));
    return lw_own(f, irb_copy(&f->b, p.v));
}

/* ---- Signatures ---- */

const IrSig *lw_invoke_sig(OneCx *cx, const Ty *storage, const IrSig *block) {
    Arena *arena = cx->arena;
    IrSlotTy *params = ONE_NEW_N(arena, IrSlotTy, block->param_count + 1);
    params[0] = (IrSlotTy){.ty = storage, .conv = IR_INDIRECT_ALIASABLE};
    for (uint32_t i = 0; i < block->param_count; i++) params[i + 1] = block->params[i];
    IrSig sig = *block;
    sig.rep = IR_REP_C;
    sig.noescape = sig.sendable = false;
    sig.params = params;
    sig.param_count++;
    if (block->foreign) {
        AbiForeign *facts = ONE_NEW(cx->module->arena, AbiForeign);
        AbiForeignSlot *slots = ONE_NEW_N(cx->module->arena, AbiForeignSlot, sig.param_count);
        slots[0] = (AbiForeignSlot){0};
        for (uint32_t i = 0; i < block->param_count; i++) slots[i + 1] = block->foreign->params[i];
        *facts = *block->foreign;
        facts->params = slots;
        facts->fixed_args++;
        sig.foreign = facts;
    }
    return ir_sig(cx, &sig);
}

/* `to` with a value of signature `from` behind its parameters. */
static const IrSig *forwarder_sig(OneCx *cx, const IrSig *from, const IrSig *to) {
    const Ty *held = ty_lfunc(cx, from);
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, to->param_count + 1);
    for (uint32_t i = 0; i < to->param_count; i++) params[i] = to->params[i];
    bool trivial = tl_class(cx, held, NULL).trivial;
    params[to->param_count] = (IrSlotTy){.ty = held, .conv = trivial ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
    IrSig sig = *to;
    sig.rep = IR_REP_THIN;
    sig.sendable = sig.noescape = sig.erased_iso = false;
    sig.params = params;
    sig.param_count++;
    return ir_sig(cx, &sig);
}

static const IrSig *escaping(OneCx *cx, const IrSig *sig) {
    if (!sig->noescape) return sig;
    IrSig s = *sig;
    s.noescape = false;
    return ir_sig(cx, &s);
}

static bool is_c(const IrSig *sig) { return sig->rep == IR_REP_C || sig->rep == IR_REP_BLOCK; }

/* Whether a thunk between the two can be written: C has no place for errors, tasks or type arguments. */
static bool can_convert(LwFn *f, const IrSig *from, const IrSig *to) {
    const IrSig *in_c = is_c(from) ? from : to;
    if (from->param_count != to->param_count || from->async || to->async || (from->error && in_c == to)) {
        return fb_refuse(f, UNSUPPORTED, "a function that C cannot call");
    }
    if (from->result_count > 1 || to->result_count > 1 || from->result_count != to->result_count) {
        return fb_refuse(f, UNSUPPORTED, "a function with several results as a block");
    }
    if (ty_is_dependent(ty_lfunc(f->cx, from)) || ty_is_dependent(ty_lfunc(f->cx, to))) {
        return fb_refuse(f, TODO, "a block whose types depend on a generic function");
    }
    return true;
}

/* ---- Bodies ---- */

static const Ty *result_type(OneCx *cx, const IrSig *sig) { return sig->result_count ? sig->results[0].ty : ty_void(cx); }

/* Calls `func` with the parameters of the function being made, from `first` on, and returns what it gives. A lowered type
 * is its own lowered type, so it serves as the formal one here. */
static bool forward_call(LwFn *f, IrValue *func, uint32_t first, const IrSig *as) {
    const IrSig *sig = func->ty->as.lfunc;
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, sig->param_count + 1);
    for (uint32_t i = 0; i < sig->param_count; i++) {
        const Ty *to = sig->params[i].ty;
        LwVal given = is_c(as) ? lw_taken_param(f, first + i) : lw_param(f, first + i);
        args[i] = is_c(as) ? lw_from_objc(f, given, to) : lw_to_objc(f, given, to);
        if (lw_failed(args[i], to)) return false;
    }
    LwVal result = lw_plain(NULL);
    const Ty *given = result_type(f->cx, sig), *wanted = result_type(f->cx, as);
    if (is_c(sig)) {
        uint32_t mark = one_mark(f->cx);
        result = lw_apply_c(f, func, sig, NULL, args, sig->param_count);
        if (!one_clean_since(f->cx, mark)) return false;
    } else {
        const LwCallee callee = {.func = func, .sig = sig, .pattern = tl_exact()};
        if (!lw_apply(f, &callee, args, sig->param_count, NULL, false, given, lw_want(LW_OWNED), &result)) return false;
    }
    if (!sig->result_count || !irb_reachable(&f->b)) return lw_return(f, lw_plain(NULL));
    result = is_c(as) ? lw_to_objc(f, result, wanted) : lw_from_objc(f, result, wanted);
    return !lw_failed(result, wanted) && lw_return(f, result);
}

static LwFn *begin_thunk(IrModule *m, const RqItem *item, const IrSig *sig) {
    IrFunc *func = sig ? shared(m, item->symbol, sig) : NULL;
    if (!func || func->sig != sig) {
        one_refuse(m->cx, ONE_LOWER, func ? ONE_WHY_BUG : ONE_WHY_UNKNOWN, ONE_CAP_C_INTEROP, item->loc,
                   func ? "two kinds of closures and blocks share one thunk" : "the thunk of a closure or block is not known");
        return NULL;
    }
    func->is_thunk = func->is_transparent = true;
    return lw_begin(m, func, item->loc);
}

/* key: `from` the closure, `to` the block. */
bool lw_make_block_invoke(IrModule *m, RqItem *item) {
    const IrSig *from = item->key.from;
    const Ty *held = ty_lfunc(m->cx, from);
    LwFn *f = begin_thunk(m, item, lw_invoke_sig(m->cx, ty_block_storage(m->cx, held), item->key.to));
    if (!f) return false;
    bool ok = can_convert(f, from, item->key.to);
    if (ok) {
        IrValue *place = irb_cast(&f->b, IR_PROJECT_BLOCK_STORAGE_OP, lw_param(f, 0).v, held);
        LwVal closure = lw_own(f, irb_load(&f->b, place, IR_F_COPY));
        ok = forward_call(f, lw_borrowed(f, closure), 1, item->key.to);
    }
    return lw_end(f) && ok;
}

/* key: `from` the block or C function, `to` the closure. */
bool lw_make_block_to_func(IrModule *m, RqItem *item) {
    const IrSig *to = item->key.to;
    LwFn *f = begin_thunk(m, item, forwarder_sig(m->cx, item->key.from, to));
    if (!f) return false;
    bool ok = can_convert(f, item->key.from, to) && forward_call(f, lw_borrowed(f, lw_param(f, to->param_count)), 0, to);
    return lw_end(f) && ok;
}

/* ---- A closure as a block ---- */

IrValue *lw_stack_block(LwFn *f, LwVal capture, const IrSig *block, IrFunc *invoke) {
    const Ty *held = capture.v->ty, *storage = ty_block_storage(f->cx, held);
    IrValue *memory = lw_temp(f, storage);
    IrValue *place = irb_cast(&f->b, IR_PROJECT_BLOCK_STORAGE_OP, memory, held);
    lw_put(f, capture, place);
    lw_push_destroy_addr(f, place);
    IrValue *const parts[2] = {memory, irb_func_ref(&f->b, invoke)};
    return lw_one(f, IR_INIT_BLOCK_STORAGE_OP, parts, 2, (IrAttrs){.sig = block});
}

typedef struct NotEscaped { IrValue *closure; } NotEscaped;

static void check_not_escaped(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    IrValue *closure = ((const NotEscaped *)data)->closure;
    IrValue *escaped = lw_one(f, IR_DESTROY_NOT_ESCAPED_OP, &closure, 1, (IrAttrs){.number = 1});
    irb_cond_fail(&f->b, escaped, "closure argument was escaped in withoutActuallyEscaping block");
}

/* Objective-C promises not to keep the block. A block needs a closure that it can retain, so there is one around the
 * closure on the stack, and when the call is over nobody else may still have it. */
static LwVal closure_to_retain(LwFn *f, LwVal v) {
    const IrSig *from = v.v->ty->as.lfunc, *to = escaping(f->cx, from);
    const char *symbol = rq_reabstraction(f->cx, from, to, NULL, NULL, f->b.loc);
    IrFunc *thunk = shared(f->m, symbol, forwarder_sig(f->cx, from, to));
    if (!thunk) return lw_plain(NULL);
    IrValue *stays = lw_borrowed(f, v), *held = irb_copy(&f->b, stays);
    IrValue *closure = irb_partial_apply(&f->b, irb_func_ref(&f->b, thunk), NULL, NULL, &held, 1, to, 0);
    IrValue *const parts[2] = {closure, stays};
    NotEscaped *n = ONE_NEW(f->cx->arena, NotEscaped);
    n->closure = lw_one(f, IR_MARK_DEPENDENCE_OP, parts, 2, (IrAttrs){0});
    lw_push_cleanup(f, check_not_escaped, n);
    return lw_plain(n->closure);
}

static LwVal closure_to_block(LwFn *f, LwVal v, const IrSig *to) {
    const IrSig *from = v.v->ty->as.lfunc;
    if (!can_convert(f, from, to)) return lw_plain(NULL);
    if (from->noescape) {
        if (!to->noescape) {
            fb_refuse(f, BUG, "a closure that may not escape becomes a block that does");
            return lw_plain(NULL);
        }
        v = closure_to_retain(f, v);
        if (!v.v) return v;
        from = v.v->ty->as.lfunc;
    }
    const char *symbol = rq_block_invoke(f->cx, from, to, NULL, f->b.loc);
    IrFunc *invoke = shared(f->m, symbol, lw_invoke_sig(f->cx, ty_block_storage(f->cx, v.v->ty), to));
    if (!invoke) return lw_plain(NULL);
    LwScope scope = lw_scope(f);
    IrValue *on_stack = lw_stack_block(f, v.cleanup.index ? v : lw_copy(f, v), to, invoke);
    IrValue *block = lw_one(f, IR_COPY_BLOCK_OP, &on_stack, 1, (IrAttrs){0});
    lw_end_scope(f, scope);
    return lw_own(f, block);
}

/* ---- A block or C function as a closure ---- */

static LwVal block_to_closure(LwFn *f, LwVal v, const IrSig *to) {
    const IrSig *from = v.v->ty->as.lfunc, *made = escaping(f->cx, to);
    if (!can_convert(f, from, to)) return lw_plain(NULL);
    const char *symbol = rq_block_to_func(f->cx, from, made, NULL, f->b.loc);
    IrFunc *thunk = shared(f->m, symbol, forwarder_sig(f->cx, from, made));
    if (!thunk) return lw_plain(NULL);
    IrValue *held = lw_forward(f, v);
    LwVal closure = lw_own(f, irb_partial_apply(&f->b, irb_func_ref(&f->b, thunk), NULL, NULL, &held, 1, made, 0));
    if (made == to) return closure;
    IrValue *whole = lw_borrowed(f, closure);
    return lw_plain(lw_one(f, IR_CONVERT_ESCAPE_OP, &whole, 1, (IrAttrs){.sig = to}));
}

/* ---- A Swift function as a C function ---- */

/* The function that a value is, if it is one without captures. */
static IrFunc *plain_function(const IrValue *v) {
    while (v->def) {
        switch (v->def->op) {
        case IR_FUNCTION_REF_OP: return v->def->at.func;
        case IR_THIN_TO_THICK_OP: case IR_CONVERT_FUNCTION_OP: case IR_CONVERT_ESCAPE_OP: case IR_COPY_VALUE_OP:
        case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: v = v->def->operands[0]; break;
        default: return NULL;
        }
    }
    return NULL;
}

static LwVal function_to_c(LwFn *f, LwVal v, const IrSig *to) {
    IrFunc *swift = plain_function(v.v);
    if (!swift) {
        /* A raw `nil` typed as a thick Optional function reaches here through TT_C_MAP_OPTIONAL's dead `some` arm. */
        const IrValue *base = v.v;
        while (base && base->def) {
            switch (base->def->op) {
            case IR_THIN_TO_THICK_OP: case IR_CONVERT_FUNCTION_OP: case IR_CONVERT_ESCAPE_OP: case IR_COPY_VALUE_OP:
            case IR_BEGIN_BORROW_OP: case IR_MOVE_VALUE_OP: base = base->def->operands[0]; break;
            default: base = NULL; break;
            }
        }
        if (base && base->block && base->block == f->b.block && base->index == 0 && base->block != f->func->blocks.items[0]) {
            const IrBlock *only = NULL;
            bool unique = true;
            for (uint32_t bi = 0; bi < f->func->blocks.count && unique; bi++) {
                const IrBlock *blk = f->func->blocks.items[bi];
                const IrInst *term = blk->last;
                if (!term) continue;
                for (uint32_t si = 0; si < term->at.succ_count; si++) {
                    if (term->at.succs[si].block != base->block) continue;
                    if (only) { unique = false; break; }
                    only = blk;
                }
            }
            if (unique && only && only->last->op == IR_SWITCH_ENUM_OP && only->last->operand_count == 1) {
                const IrValue *scrut = only->last->operands[0];
                while (scrut->def && (scrut->def->op == IR_COPY_VALUE_OP || scrut->def->op == IR_BEGIN_BORROW_OP ||
                                      scrut->def->op == IR_MOVE_VALUE_OP)) scrut = scrut->def->operands[0];
                if (scrut->def && scrut->def->op == IR_ENUM_OP && !scrut->def->operand_count && scrut->def->at.decl) {
                    for (uint32_t si = 0; si < only->last->at.succ_count && si < only->last->at.case_count; si++) {
                        if (only->last->at.succs[si].block == base->block &&
                            only->last->at.cases[si].decl && only->last->at.cases[si].decl != scrut->def->at.decl) {
                            irb_unreachable(&f->b);
                            return lw_plain(lw_one(f, IR_UNDEF_OP, NULL, 0, (IrAttrs){.ty = ty_lfunc(f->cx, to)}));
                        }
                    }
                }
            }
        }
        fb_refuse(f, UNSUPPORTED, "a closure with captures as a C function");
        return lw_plain(NULL);
    }
    if (swift->sig->generics) { fb_refuse(f, UNSUPPORTED, "a generic function as a C function"); return lw_plain(NULL); }
    if (!can_convert(f, swift->sig, to)) return lw_plain(NULL);
    const char *symbol = one_printf(f->cx->module->arena, "%sTo", swift->symbol);
    IrFunc *entry = ir_find_func(f->m, symbol);
    if (entry && entry->sig != to) {
        fb_refuse(f, TODO, "one function as C functions of two types");
        return lw_plain(NULL);
    }
    if (!entry) {
        entry = ir_func(f->m, symbol, IR_PRIVATE, to, NULL);
        entry->is_thunk = true;
        LwFn *inner = lw_begin(f->m, entry, f->b.loc);
        bool ok = forward_call(inner, irb_func_ref(&inner->b, swift), 0, to);
        if (!lw_end(inner) || !ok) return lw_plain(NULL);
    }
    return lw_plain(irb_func_ref(&f->b, entry));
}

/* The code around the function goes into a function that is in no module and is thrown away. */
IrFunc *lw_constant_function(IrModule *m, const TtExpr *e) {
    OneCx *cx = m->cx;
    const char *outer = cx->symbol;
    IrFunc *around = ONE_NEW(cx->arena, IrFunc);
    *around = (IrFunc){.symbol = outer ? outer : "", .linkage = IR_PRIVATE, .sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN}),
                       .loc = e->loc, .end = e->loc, .module = m};
    LwFn *f = lw_begin(m, around, e->loc);
    LwVal value;
    const bool ok = lw_expr(f, e, lw_want(LW_ANY), &value);
    cx->symbol = outer;
    IrFunc *func = ok && value.v ? plain_function(value.v) : NULL;
    return func && !func->refused && !func->sig->async && !func->sig->generics ? func : NULL;
}

/* ---- A Swift function as a thin function, and vice versa ---- */

static LwVal function_to_thin(LwFn *f, LwVal v, const IrSig *to) {
    IrFunc *swift = plain_function(v.v);
    if (!swift) { fb_refuse(f, UNSUPPORTED, "a closure with captures as a thin function"); return lw_plain(NULL); }
    if (swift->sig->generics) { fb_refuse(f, UNSUPPORTED, "a generic function as a thin function"); return lw_plain(NULL); }
    if (swift->sig->rep != IR_REP_THIN || !tl_same_abi(f->cx, swift->sig, to)) {
        fb_refuse(f, UNSUPPORTED, "a function of another kind as a thin function");
        return lw_plain(NULL);
    }
    IrValue *ref = irb_func_ref(&f->b, swift);
    if (swift->sig == to) return lw_plain(ref);
    return lw_plain(lw_one(f, IR_CONVERT_FUNCTION_OP, &ref, 1, (IrAttrs){.sig = to}));
}

static LwVal thin_to_thick(LwFn *f, LwVal v, const IrSig *to) {
    IrSig as_thin = *to;
    as_thin.rep = IR_REP_THIN;
    as_thin.noescape = false;
    if (!tl_same_abi(f->cx, v.v->ty->as.lfunc, ir_sig(f->cx, &as_thin))) {
        fb_refuse(f, UNSUPPORTED, "a thin function as a closure with another convention");
        return lw_plain(NULL);
    }
    IrValue *raw = lw_forward(f, v);
    return lw_plain(lw_one(f, IR_THIN_TO_THICK_OP, &raw, 1, (IrAttrs){.sig = to}));
}

/* A block invoke function cannot take generic arguments. A class-bound
 * parameter passed directly is already one reference, also through a single
 * Optional. Erase only the types of such slots, keeping ownership and nullability. */
static const IrSlotTy *object_slots(LwFn *f, const IrSlotTy *slots, uint32_t count) {
    IrSlotTy *out = NULL;
    for (uint32_t i = 0; i < count; i++) {
        const IrSlotTy *slot = &slots[i];
        if (!ty_is_dependent(slot->ty) || ir_conv_is_addr(slot->conv) || ir_conv_is_direct_addr(slot->conv)) continue;
        const Ty *wrapped = ty_wrapped(f->cx, slot->ty);
        const Ty *object = wrapped ? wrapped : slot->ty;
        if (!ty_is_class(f->cx, object, f->sig) || !lw_class(f, object).single_ref) continue;
        if (!out) {
            out = ONE_NEW_N(f->cx->arena, IrSlotTy, count);
            for (uint32_t k = 0; k < count; k++) out[k] = slots[k];
        }
        const Ty *erased = lw_any_object(f);
        out[i].ty = wrapped ? ty_optional(f->cx, erased) : erased;
    }
    return out ? out : slots;
}

static const IrSig *block_abi(LwFn *f, const IrSig *sig) {
    if (!ty_is_dependent(ty_lfunc(f->cx, sig)) || sig->generics) return sig;
    IrSig copy = *sig;
    copy.params = object_slots(f, sig->params, sig->param_count);
    copy.results = object_slots(f, sig->results, sig->result_count);
    return ir_sig(f->cx, &copy);
}

/* ---- Any of them ---- */

LwVal lw_function_as(LwFn *f, LwVal v, const Ty *to) {
    if (!v.v || v.v->ty == to) return v;
    const IrSig *a = v.v->ty->as.lfunc, *b = to->as.lfunc;
    if (a->rep == b->rep && tl_same_abi(f->cx, a, b)) {
        if (b->noescape && !a->noescape && a->rep == IR_REP_THICK) {
            IrValue *whole = lw_borrowed(f, v);
            return lw_plain(lw_one(f, IR_CONVERT_ESCAPE_OP, &whole, 1, (IrAttrs){.sig = b}));
        }
        IrValue *x = lw_forward(f, v);
        return lw_own(f, lw_one(f, IR_CONVERT_FUNCTION_OP, &x, 1, (IrAttrs){.sig = b}));
    }
    const bool to_block = b->rep == IR_REP_BLOCK && (a->rep == IR_REP_THICK || a->rep == IR_REP_C);
    if (to_block || (b->rep == IR_REP_THICK && a->rep == IR_REP_BLOCK)) {
        const IrSig *from = block_abi(f, a), *into = block_abi(f, b);
        v = lw_recast(f, v, IR_CONVERT_FUNCTION_OP, ty_lfunc(f->cx, from));
        LwVal result = to_block ? closure_to_block(f, v, into) : block_to_closure(f, v, into);
        return lw_recast(f, result, IR_CONVERT_FUNCTION_OP, to);
    }
    if (b->rep == IR_REP_THICK && a->rep == IR_REP_C) return block_to_closure(f, v, b);
    if (b->rep == IR_REP_C && !is_c(a)) return function_to_c(f, v, b);
    if (b->rep == IR_REP_THIN && a->rep == IR_REP_THICK) return function_to_thin(f, v, b);
    if (b->rep == IR_REP_THICK && a->rep == IR_REP_THIN) return thin_to_thick(f, v, b);
    fb_refuse(f, UNSUPPORTED, "a function changes into one of another kind");
    return lw_plain(NULL);
}
