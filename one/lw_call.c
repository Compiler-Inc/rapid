/*
 * lw_call.c: calls. The order in which arguments are evaluated, and the apply with its results and its way out for errors.
 * Which function a reference means: lw_ref.c.
 */
#include "ir_pass.h"
#include "ir_region.h"
#include "lw_place.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P44); these lines go when they are there. */
TlPattern lw_pattern_here(LwFn *f, TlPattern pattern);
uint32_t lw_pack_takes(const Ty *tuple, uint32_t from, const Ty *slot);
bool lw_pack_is(const Ty *whole, const Ty *slot);
IrValue *lw_tuple_elem(LwFn *f, IrValue *tuple, uint32_t index);
IrValue *lw_pack_of_tuple(LwFn *f, IrValue *tuple, uint32_t first, const Ty *pack);

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "%s", what);
}
static bool bug(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "%s", what); }
static bool todo(LwFn *f, OneCap cap, const char *what) {
    return lw_refuse(f, ONE_WHY_TODO, cap, f->b.loc, "%s", what);
}

static bool value_callee(LwFn *f, IrValue *func, LwCallee *out) {
    if (!func || !ty_is(func->ty, TY_LFUNC)) return bug(f, "what is called is no function");
    *out = (LwCallee){.func = func, .sig = func->ty->as.lfunc, .pattern = tl_exact()};
    return true;
}

/* The signature with the types of this call. */
static const IrSig *applied_sig(LwFn *f, const LwCallee *c) {
    const IrSig *sig = c->sig && c->sig->generics ? ir_sig_subst(f->cx, c->sig, c->subs, f->sig) : c->sig;
    if (!sig) return NULL;
    if (sig->coro != IR_CORO_NONE) { bug(f, "a coroutine is called like a function"); return NULL; }
    return sig;
}

static bool is_foreign(const IrSig *sig) {
    return sig->rep == IR_REP_C || sig->rep == IR_REP_BLOCK || sig->rep == IR_REP_OBJC_METHOD;
}

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to);         /* lw_reabstract.c */
void lw_no_lend(LwFn *f, LwScope from);                      /* lw_core.c */
void lw_clear_lent(LwFn *f, LwLent before, LwLent after, LwScope from, LwScope to); /* lw_core.c */

/* ---- Operands ---- */

static IrValue *in_memory(LwFn *f, LwVal v, const Ty *ty) {
    IrValue *memory = lw_temp(f, ty);
    lw_put(f, v, memory);
    return memory;
}

/* An entry-block indirect parameter (or stored field chain inside one) that was already loaded for borrowing
 * can be passed by its original address for `@in_guaranteed` instead of spilling a copy to a temp. */
static bool is_entry_param_addr(const LwFn *f, const IrValue *root) {
    if (!root || root->def || !f->func->blocks.count || root->block != f->func->blocks.items[0]) return false;
    const uint32_t first = ir_sig_first_param(f->func->sig);
    if (root->index < first) return false;
    const uint32_t p = root->index - first;
    if (p >= f->func->sig->param_count) return false;
    const IrConv conv = f->func->sig->params[p].conv;
    return conv == IR_INDIRECT_IN_GUARANTEED || conv == IR_INDIRECT_INOUT;
}

static IrValue *borrowed_source_addr(const LwFn *f, const IrValue *v, const Ty *want_ty) {
    if (!v || v->is_addr || !v->def) return NULL;
    const bool is_borrow = v->def->op == IR_LOAD_BORROW_OP;
    const bool is_copy_load = v->def->op == IR_LOAD_OP && !(v->def->at.flags & IR_F_TAKE);
    if (!is_borrow && !is_copy_load) return NULL;
    IrValue *addr = v->def->operands[0];
    if (!addr || !addr->is_addr || addr->ty != want_ty || ty_is(addr->ty, TY_REF)) return NULL;
    const IrValue *root = addr;
    while (root->def && (root->def->op == IR_STRUCT_ELEMENT_ADDR_OP || root->def->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                         root->def->op == IR_CHECK_NONCOPYABLE_OP)) {
        root = root->def->operands[0];
    }
    if (!is_entry_param_addr(f, root)) return NULL;
    if (is_copy_load) {
        const IrConv conv = f->func->sig->params[root->index - ir_sig_first_param(f->func->sig)].conv;
        if (conv != IR_INDIRECT_IN_GUARANTEED) return NULL;
    }
    return addr;
}

static IrValue *operand(LwFn *f, LwVal v, const IrSlotTy *slot) {
    if (v.v && v.v->ty != slot->ty) {
        bug(f, one_printf(f->cx->arena, "an argument has another type than its parameter: %s, %s", ty_str(f->cx, v.v->ty),
                          ty_str(f->cx, slot->ty)));
        return NULL;
    }
    switch (slot->conv) {
    case IR_IN_OWNED: case IR_IN_GUARANTEED: case IR_IN_TRIVIAL:
        if (!v.v && ty_is_void(slot->ty)) return irb_tuple(&f->b, slot->ty, NULL, 0);
        return slot->conv == IR_IN_OWNED ? lw_forward(f, v) : lw_borrowed(f, v);
    case IR_INDIRECT_IN:                                     /* the callee empties it */
        if (!v.v || !v.v->is_addr || !v.cleanup.index) {
            const LwScope before = lw_scope(f);
            IrValue *memory = in_memory(f, v, slot->ty);
            lw_no_lend(f, before);
            return memory;
        }
        lw_cleanup_off(f, v.cleanup);
        return v.v;
    case IR_PACK_OWNED:                                      /* the callee empties what the addresses in it point to */
        if (v.v && v.v->is_addr && v.cleanup.index) { lw_cleanup_off(f, v.cleanup); return v.v; }
        bug(f, "a pack that is given away is not ours");
        return NULL;
    case IR_INDIRECT_IN_GUARANTEED: {
        if (v.v && v.v->is_addr) return v.v;
        IrValue *addr = borrowed_source_addr(f, v.v, slot->ty);
        if (addr) return addr;
        if (v.v && !v.cleanup.index && v.v->own == IR_GUARANTEED) {
            IrValue *memory = lw_temp(f, slot->ty);
            IrValue *ops[2] = {v.v, memory};
            IrValue *lent = irb_inst(&f->b, IR_STORE_BORROW_OP, ops, 2, NULL, NULL, 0)->results[0];
            lw_push_end_borrow(f, lent);
            return lent;
        }
        IrValue *memory = in_memory(f, v, slot->ty);
        lw_push_destroy_addr(f, memory);
        return memory;
    }
    default:
        if (v.v && v.v->is_addr) return v.v;
        if (v.v && ty_is(v.v->ty, TY_OPENED) && lw_class(f, v.v->ty).single_ref) {
            IrValue *memory = in_memory(f, v, slot->ty);
            lw_push_destroy_addr(f, memory);
            return memory;
        }
        bug(f, "an inout argument is no address");
        return NULL;
    }
}

/* What a nonisolated(nonsending) function gets in front of its arguments: the actor that we run on. */
static bool caller_isolation(LwFn *f, const IrSlotTy *slot, LwVal *out) {
    if (f->func->sig->caller_iso) { *out = lw_param(f, 0); return true; }
    const TtExpr *here = tt_expr(f->cx, TT_E_CURRENT_ISO, slot->ty, f->b.loc);
    return lw_expr(f, here, lw_want(LW_BORROWED), out);
}

/* ---- Apply ---- */

typedef struct Apply {
    LwFn *f;
    const LwCallee *callee;
    const IrSig *sig;            /* with the types of this call */
    IrValue **ops;               /* the arguments, in the order of the signature */
    uint32_t op_count, flags;
    IrValue **memory;            /* one per result: where it goes, NULL for a direct one that stays an object */
    IrValue *error_addr;
    bool in_place;               /* all results are written to what the caller wanted */
    IrValue *whole;              /* or to this memory for all of them */
} Apply;

/* The number of elements of the tuple `ty`, from `i` on, that result `at` stands for as a pack; 0: it is none. */
static uint32_t pack_result(const Ty *ty, uint32_t i, const IrSig *sig, uint32_t at) {
    uint32_t n = at < sig->result_count ? lw_pack_takes(ty, i, sig->results[at].ty) : 0;
    return n == UINT32_MAX ? 0 : n;
}

/* A pack without elements gives nothing. With `memory`, it gets a place all the same. */
static void pass_empty(LwFn *f, const IrSig *sig, uint32_t *at, IrValue **memory) {
    for (; *at < sig->result_count && ty_is(sig->results[*at].ty, TY_PACK) && !sig->results[*at].ty->as.pack.count; ++*at) {
        if (memory) memory[*at] = lw_pack_of_tuple(f, NULL, 0, sig->results[*at].ty);
    }
}

/* The parts of `into` that the results go to. */
static void aim(LwFn *f, const Ty *ty, IrValue *into, const IrSig *sig, uint32_t *at, IrValue **memory) {
    pass_empty(f, sig, at, memory);
    if (*at < sig->result_count && lw_pack_is(ty, sig->results[*at].ty)) {
        memory[*at] = lw_pack_of_tuple(f, into, 0, sig->results[*at].ty);
        ++*at;
        pass_empty(f, sig, at, memory);
        return;
    }
    if (*at < sig->result_count && sig->results[*at].ty == ty) {
        memory[(*at)++] = into;
        pass_empty(f, sig, at, memory);
        return;
    }
    for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
        const Ty *part = ty->as.tuple.elems[i].type;
        pass_empty(f, sig, at, memory);
        uint32_t taken = pack_result(ty, i, sig, *at);
        if (taken) {
            memory[*at] = lw_pack_of_tuple(f, into, i, sig->results[*at].ty);
            ++*at;
            i += taken - 1;
            continue;
        }
        bool is_empty = ty_is(part, TY_TUPLE) && !lw_slot_count(part, sig->results, sig->result_count, *at);
        if (!is_empty) aim(f, part, lw_tuple_elem(f, into, i), sig, at, memory);
    }
    pass_empty(f, sig, at, memory);
}

/* Whether a value of type `ty` can be put together from the results without a change of abstraction. */
static bool results_fit(const Ty *ty, const IrSig *sig, uint32_t *at) {
    pass_empty(NULL, sig, at, NULL);
    if (*at < sig->result_count && (sig->results[*at].ty == ty || lw_pack_is(ty, sig->results[*at].ty))) {
        ++*at;
        pass_empty(NULL, sig, at, NULL);
        return true;
    }
    if (!ty_is(ty, TY_TUPLE)) return false;
    for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
        uint32_t taken = pack_result(ty, i, sig, *at);
        if (taken) { ++*at; i += taken - 1; continue; }
        if (!results_fit(ty->as.tuple.elems[i].type, sig, at)) return false;
    }
    pass_empty(NULL, sig, at, NULL);
    return true;
}

/* The elements of a pack are written where the caller says; they become a value when all of them are there. */
static bool has_pack_result(const IrSig *sig) {
    for (uint32_t i = 0; i < sig->result_count; i++) if (sig->results[i].conv == IR_PACK_OUT) return true;
    return false;
}

static void place_results(Apply *a, const Ty *wanted, LwWant want) {
    const LwScope before = lw_scope(a->f);
    uint32_t n = a->sig->result_count, at = 0;
    a->memory = ONE_NEW_N(a->f->cx->arena, IrValue *, n + 1);
    a->in_place = (want.use == LW_INTO || has_pack_result(a->sig)) && results_fit(wanted, a->sig, &at) && at == n;
    if (a->in_place && want.use != LW_INTO) a->whole = want.into = lw_temp(a->f, wanted);
    at = 0;
    if (a->in_place) aim(a->f, wanted, want.into, a->sig, &at, a->memory);
    for (uint32_t i = 0; i < n; i++) {
        if (!ir_conv_is_addr(a->sig->results[i].conv)) continue;
        if (!a->memory[i] && a->sig->results[i].conv == IR_PACK_OUT) unknown(a->f, "the results of a call do not fit its type");
        if (!a->memory[i]) a->memory[i] = lw_temp(a->f, a->sig->results[i].ty);
        a->ops[a->op_count++] = a->memory[i];
    }
    if (ir_sig_error_addr(a->sig)) a->ops[a->op_count++] = a->error_addr = lw_temp(a->f, a->sig->error->ty);
    lw_no_lend(a->f, before);
}

static IrOwn own_of_result(IrConv conv) {
    if (conv == IR_OUT_TRIVIAL || ir_conv_is_direct_addr(conv)) return IR_NONE;
    if (conv == IR_OUT_GUARANTEED) return IR_GUARANTEED;
    return conv == IR_OUT_UNOWNED ? IR_UNOWNED : IR_OWNED;
}

/* The error edge: everything open is left as if a `throw` stood here. */
static void error_edge(Apply *a, IrBlock *block, bool hopped) {
    LwFn *f = a->f;
    LwScope scope = lw_scope(f);
    irb_at(&f->b, block);
    if (hopped) lw_hop_back(f);
    IrValue *error = a->error_addr ? a->error_addr : block->params.items[0];
    lw_throw(f, lw_own(f, error), a->sig->error->ty);
    lw_end_scope(f, scope);
}

/* A known stack closure can use the thin entry directly. The captures
 * already have the lifetime of the call and follow the explicit arguments.
 * Keeping the original result slots preserves every part of a tuple. */
static const IrInst *direct_closure(const Apply *a) {
    const IrInst *pa = a->callee->func->def;
    if (!pa || pa->op != IR_PARTIAL_APPLY_OP || !pa->operand_count || !(pa->at.flags & IR_F_ON_STACK) ||
        (pa->at.flags & IR_F_ISOLATED_ANY) || a->callee->subs || a->sig->async || a->sig->error ||
        !pa->operands[0]->def || pa->operands[0]->def->op != IR_FUNCTION_REF_OP) return NULL;
    const IrSig *sig = ir_call_sig(a->f->cx, pa, a->f->sig);
    const uint32_t captures = pa->operand_count - 1;
    if (!sig || sig->rep != IR_REP_THIN || sig->param_count != a->sig->param_count + captures) return NULL;
    for (uint32_t i = 0; i < captures; i++) {
        const IrSlotTy *slot = ir_capture_slot(sig, i, captures);
        if (!slot || (slot->conv != IR_IN_TRIVIAL && slot->conv != IR_IN_GUARANTEED &&
                      slot->conv != IR_INDIRECT_IN_GUARANTEED && slot->conv != IR_INDIRECT_ALIASABLE)) return NULL;
    }
    return pa;
}

/* Gives the direct results, in order. */
static IrValue *const *emit(Apply *a, bool can_throw, bool hopped) {
    IrB *b = &a->f->b;
    if (!can_throw) {
        const IrInst *pa = direct_closure(a);
        const uint32_t count = a->op_count + (pa ? pa->operand_count : 1);
        IrValue **all = ONE_NEW_N(a->f->cx->arena, IrValue *, count);
        all[0] = pa ? pa->operands[0] : a->callee->func;
        for (uint32_t i = 0; i < a->op_count; i++) all[i + 1] = a->ops[i];
        if (pa) for (uint32_t i = 1; i < pa->operand_count; ++i) all[a->op_count + i] = pa->operands[i];
        uint32_t flags = a->flags | (a->sig->error ? IR_F_NOTHROW : 0u);
        const IrAttrs at = {.subs = pa ? pa->at.subs : a->callee->subs, .flags = flags};
        const IrInst *i = irb_inst(b, IR_APPLY_OP, all, count, &at, NULL, 0);
        if (hopped) lw_hop_back(a->f);
        return i->results;
    }
    bool reachable = irb_reachable(b);
    IrBlock *normal = irb_block(b), *error = irb_block(b);
    for (uint32_t i = 0; i < a->sig->result_count; i++) {
        const IrSlotTy *slot = &a->sig->results[i];
        if (!ir_conv_is_addr(slot->conv))
            irb_param(b, normal, slot->ty, ir_conv_is_direct_addr(slot->conv), own_of_result(slot->conv));
    }
    if (!a->error_addr) irb_param(b, error, a->sig->error->ty, false, own_of_result(a->sig->error->conv));
    irb_try_apply(b, a->callee->func, a->callee->subs, a->ops, a->op_count, a->flags, normal, error);
    if (reachable) error_edge(a, error, hopped);
    irb_at(b, reachable ? normal : NULL);
    if (hopped) lw_hop_back(a->f);
    return normal->params.items;
}

/* ---- == of an enum with a raw type ----
 * The library compares the raw values. Stock compares the cases instead, so a `rawValue` that is written may use ==. */

static bool is_raw_equality(LwFn *f, const LwCallee *callee, bool *out) {
    const IrInst *def = callee->func->def;
    const Dcl *func = def && def->op == IR_FUNCTION_REF_OP ? def->at.func->decl : NULL;
    const StrView *texts;
    uint32_t count;
    bool found = false;
    *out = false;
    if (!func || !callee->subs || func->file != UINT32_MAX || !sv_eq_cstr(func->name, "==")) return true;
    if (!dcl_semantics(f->cx, func, &texts, &count)) return unknown(f, "what == of the library means is not known");
    for (uint32_t i = 0; i < count; i++) found |= sv_eq_cstr(texts[i], "rawrepresentable.is_equal");
    const Dcl *type = found ? ty_decl(callee->subs->types[0]) : NULL;
    if (!type) return true;
    return dcl_has_raw_type(f->cx, type, out) || unknown(f, "whether an enum has a raw type is not known");
}

/* No case holds anything, so equal cases have equal bits. */
static IrValue *compare_cases(Apply *a) {
    LwFn *f = a->f;
    const Ty *type = tl_lower(f->cx, a->callee->subs->types[0], tl_opaque()), *bit = ty_builtin(f->cx, "Int1");
    const TlInfo *info = tl_info(f->cx, type, f->sig);
    if (!info || !info->is.known || !info->fixed || info->size > 8 || a->op_count != 2 || a->sig->result_count != 1) {
        lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ENUMS, f->b.loc, "the cases of an enum are compared whose layout is not known");
        return NULL;
    }
    IrValue *same = NULL, *bits[2];
    if (info->size) {
        const Ty *word = ty_builtin(f->cx, one_printf(f->cx->arena, "Int%u", info->size * 8));
        for (int i = 0; i < 2; i++) {
            IrValue *v = a->ops[i];
            bits[i] = irb_load(&f->b, irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, v, word), IR_F_COPY);
        }
        same = irb_builtin(&f->b, one_printf(f->cx->arena, "cmp_eq_Int%u", info->size * 8), NULL, bit, bits, 2);
    } else {
        same = irb_int(&f->b, bit, -1);
    }
    return irb_struct(&f->b, a->sig->results[0].ty, &same, 1);
}

static bool take_results(Apply *a, IrValue *const *direct, LwVal *parts) {
    LwFn *f = a->f;
    for (uint32_t i = 0; i < a->sig->result_count; i++) {
        IrConv conv = a->sig->results[i].conv;
        if (ir_conv_is_addr(conv)) {
            parts[i] = a->in_place ? lw_plain(NULL) : lw_own(f, a->memory[i]);
            continue;
        }
        if (conv == IR_OUT_INNER_POINTER) return todo(f, ONE_CAP_OBJC_CALLS, "a result that points into its object");
        IrValue *v = *direct++;
        if (ir_conv_is_direct_addr(conv) || conv == IR_OUT_GUARANTEED) parts[i] = lw_plain(v);
        else parts[i] = lw_own(f, conv == IR_OUT_UNOWNED ? irb_copy(&f->b, v) : v);
        if (a->in_place) lw_put(f, parts[i], a->memory[i]);
    }
    return true;
}

/* Reabstracts individual non-tuple result slots when a tuple return differs only in element abstraction.
 * With `out_parts == NULL`, only checks shape compatibility without emitting instructions. */
static bool reabstract_tuple_slots(Apply *a, const LwVal *in_parts, LwVal *out_parts, IrSlotTy *out_slots,
                                   const Ty *wanted, uint32_t *at) {
    const IrSig *sig = a->sig;
    pass_empty(NULL, sig, at, NULL);
    if (*at < sig->result_count && (sig->results[*at].ty == wanted || lw_pack_is(wanted, sig->results[*at].ty))) {
        ++*at;
        pass_empty(NULL, sig, at, NULL);
        return true;
    }
    if (!ty_is(wanted, TY_TUPLE)) {
        if (*at >= sig->result_count || !in_parts[*at].v) return false;
        const Ty *got = sig->results[*at].ty;
        const bool compatible = (got->kind == TY_LFUNC && wanted->kind == TY_LFUNC) ||
                                (got->kind == TY_METATYPE && wanted->kind == TY_METATYPE) ||
                                (ty_wrapped(a->f->cx, got) && ty_wrapped(a->f->cx, wanted));
        if (!compatible) return false;
        if (out_parts) {
            LwVal fixed = lw_to_lowered(a->f, in_parts[*at], wanted);
            if (!fixed.v || fixed.v->ty != wanted) return false;
            out_parts[*at] = fixed;
            out_slots[*at].ty = wanted;
        }
        ++*at;
        pass_empty(NULL, sig, at, NULL);
        return true;
    }
    for (uint32_t i = 0; i < wanted->as.tuple.count; i++) {
        uint32_t taken = pack_result(wanted, i, sig, *at);
        if (taken) { ++*at; i += taken - 1; continue; }
        if (!reabstract_tuple_slots(a, in_parts, out_parts, out_slots, wanted->as.tuple.elems[i].type, at))
            return false;
    }
    pass_empty(NULL, sig, at, NULL);
    return true;
}

/* One value out of the results, abstracted as wanted. */
static bool build_result(Apply *a, const LwVal *parts, const Ty *formal, const Ty *wanted, LwWant want, LwVal *out) {
    LwFn *f = a->f;
    uint32_t n = a->sig->result_count, at = 0;
    if (a->in_place) { *out = a->whole && !ty_is_void(wanted) ? lw_own(f, a->whole) : lw_plain(NULL); return true; }
    if (results_fit(wanted, a->sig, &at) && at == n) {
        at = 0;
        return lw_gather(f, parts, wanted, a->sig->results, n, &at, out);
    }
    const TlPattern from = tl_result(f->cx, a->callee->pattern);
    /* A function inside a tuple may still use the callee's generic convention.
     * Assemble the tuple first, even if empty elements leave just one slot. */
    const Ty *offered = ty_is(wanted, TY_TUPLE) ? lw_lowered(f, formal, from) : NULL;
    LwVal result;
    at = 0;
    if (ty_is(offered, TY_TUPLE) && results_fit(offered, a->sig, &at) && at == n) {
        at = 0;
        if (!lw_gather(f, parts, offered, a->sig->results, n, &at, &result)) return false;
        *out = lw_reabstract(f, result, formal, from, want.pattern);
    } else if (ty_is(wanted, TY_TUPLE)) {
        uint32_t check = 0;
        if (reabstract_tuple_slots(a, parts, NULL, NULL, wanted, &check) && check == n) {
            LwVal *fixed_parts = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
            IrSlotTy *fixed_slots = ONE_NEW_N(f->cx->arena, IrSlotTy, n + 1);
            for (uint32_t i = 0; i < n; i++) { fixed_parts[i] = parts[i]; fixed_slots[i] = a->sig->results[i]; }
            at = 0;
            if (!reabstract_tuple_slots(a, parts, fixed_parts, fixed_slots, wanted, &at) || at != n)
                return unknown(f, "the results of a call do not fit its type");
            at = 0;
            return lw_gather(f, fixed_parts, wanted, fixed_slots, n, &at, out);
        }
        if (n != 1 || !parts[0].v) return unknown(f, "the results of a call do not fit its type");
        *out = lw_reabstract(f, a->callee->by_base ? lw_narrowed(f, parts[0], wanted) : parts[0], formal, from, want.pattern);
    } else {
        if (n != 1 || !parts[0].v) return unknown(f, "the results of a call do not fit its type");
        result = a->callee->by_base ? lw_narrowed(f, parts[0], wanted) : parts[0];
        *out = lw_reabstract(f, result, formal, from, want.pattern);
    }
    return out->v && out->v->ty == wanted ? true : unknown(f, "the result of a call has another abstraction");
}

static bool hop_to_callee(LwFn *f, const TtHop *hop, IrValue *callee) {
    LwVal actor = lw_plain(NULL);
    if (hop->actor && !lw_expr(f, hop->actor, lw_want(LW_BORROWED), &actor)) return false;
    lw_hop(f, hop->to, hop->to.kind == DCL_ISO_ERASED ? callee : actor.v);
    return true;
}

bool lw_apply(LwFn *f, const LwCallee *callee, LwVal *args, uint32_t count, const TtHop *hop, bool can_throw,
              const Ty *formal_result, LwWant want, LwVal *out) {
    uint32_t mark = one_mark(f->cx);
    *out = lw_plain(NULL);
    LwCallee target = *callee;
    if (target.sig && !target.sig->generics && target.subs) {
        target.subs = NULL;
        target.pattern = tl_exact();
    }
    callee = &target;
    /* A substitution using a method's or closure's dynamic Self reads metadata
     * from this body's entry parameter. Its caller may have a different self. */
    if (callee->subs && (f->func->self_from || ir_sig_self(f->func->sig) != UINT32_MAX)) {
        for (uint32_t i = 0; i < callee->subs->sig->param_count; ++i)
            if (ty_known(callee->subs->types[i]) && (callee->subs->types[i]->flags & TY_HAS_SELF))
                f->func->file_bound = true;
    }
    Apply a = {.f = f, .callee = callee, .sig = applied_sig(f, callee)};
    if (!a.sig) return one_clean_since(f->cx, mark) ? unknown(f, "the signature of a call is not known") : false;
    uint32_t first = a.sig->caller_iso ? 1u : 0u;
    if (count + first != a.sig->param_count) return bug(f, "a call with the wrong number of arguments");
    if (is_foreign(a.sig)) return todo(f, ONE_CAP_OBJC_CALLS, "a call of a C function that needs lw_foreign.c");
    if (can_throw && !a.sig->error) return bug(f, "a call that throws, of a function that does not");
    if (a.sig->error && ty_is_never(f->cx, a.sig->error->ty)) can_throw = false;
    /* An async function goes to its own executor, and may come back on any. */
    const bool elsewhere = hop && hop->needed, hopped = elsewhere || a.sig->async;
    if (elsewhere && !a.sig->async && !hop_to_callee(f, hop, callee->func)) return false;

    a.flags = a.sig->async ? IR_F_AWAIT : 0u;
    a.ops = ONE_NEW_N(f->cx->arena, IrValue *, ir_sig_first_param(a.sig) + a.sig->param_count + 1);
    const Ty *wanted = lw_lowered(f, formal_result, want.pattern);
    place_results(&a, wanted, want);
    LwVal isolation;
    if (first) {
        if (!caller_isolation(f, &a.sig->params[0], &isolation)) return false;
        a.ops[a.op_count++] = operand(f, isolation, &a.sig->params[0]);
    }
    const SrcLoc here = f->b.loc;
    for (uint32_t i = 0; i < count; i++) {
        if (callee->places && callee->places[i].line) f->b.loc = callee->places[i];
        a.ops[a.op_count++] = operand(f, args[i], &a.sig->params[first + i]);
        f->b.loc = here;
    }
    if (!one_clean_since(f->cx, mark)) return false;

    bool by_case;
    if (!is_raw_equality(f, callee, &by_case)) return false;
    IrValue *same = by_case ? compare_cases(&a) : NULL;
    IrValue *const *direct = by_case ? &same : emit(&a, can_throw, hopped);
    if (!one_clean_since(f->cx, mark)) return false;
    if (ty_is_never(f->cx, formal_result)) {
        if (irb_reachable(&f->b)) irb_unreachable(&f->b);
        return one_clean_since(f->cx, mark);
    }
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, a.sig->result_count + 1);
    if (!take_results(&a, direct, parts) || !build_result(&a, parts, formal_result, wanted, want, out)) return false;
    *out = lw_finish(f, *out, want);
    return one_clean_since(f->cx, mark);
}

/* ---- self.init and super.init ----
 * lw_init.c knows where the object of an init lives. It takes the node apart and hands the call back with a placeholder
 * as its base: that self is taken out of its variable when the arguments are there. */

#define LATE_SELF 0u                                         /* tt_new_hole starts at 1 */

bool lw_init_call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out);

__attribute__((weak)) bool lw_init_call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    *out = lw_plain(NULL);
    return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_BASE, e->loc, "a call of self.init or super.init");
}
__attribute__((weak)) bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out) {
    (void)formal;
    *out = lw_plain(NULL);
    return todo(f, ONE_CAP_BASE, "a call of self.init or super.init");
}

static bool is_late_self(const TtExpr *base) {
    return base && base->kind == TT_E_PLACEHOLDER && base->as.hole == LATE_SELF;
}
static bool is_init_on_self(const TtRef *callee) {
    return callee->decl && callee->decl->kind == DCL_INIT && !callee->allocating && !is_late_self(callee->base);
}

/* ---- What other files do for a call ----
 * lw_foreign.c: everything about a call to C or Objective-C, and `&x` as a pointer. lw_pack.c: the arguments that make up
 * one parameter pack. */

bool lw_is_foreign_call(LwFn *f, const TtCall *c);
bool lw_call_foreign(LwFn *f, const TtExpr *call, LwWant want, LwVal *out);
bool lw_is_late_pointer(const TtExpr *arg);
LwPlace *lw_late_pointer_place(LwFn *f, const TtExpr *arg);
bool lw_late_pointer_open(LwFn *f, const TtExpr *arg, LwPlace *place, LwVal *out);
bool lw_pack_arg(LwFn *f, const TtArg *arg, const IrSlotTy *slot, LwVal *out);
bool lw_captured_pack(LwFn *f, IrValue *pack, const Ty *tuple, LwVal *out);

__attribute__((weak)) bool lw_is_foreign_call(LwFn *f, const TtCall *c) {
    (void)f;
    (void)c;
    return false;
}
__attribute__((weak)) bool lw_call_foreign(LwFn *f, const TtExpr *call, LwWant want, LwVal *out) {
    (void)call;
    (void)want;
    *out = lw_plain(NULL);
    return todo(f, ONE_CAP_OBJC_CALLS, "a call to C or Objective-C");
}
__attribute__((weak)) bool lw_is_late_pointer(const TtExpr *arg) {
    (void)arg;
    return false;
}
__attribute__((weak)) LwPlace *lw_late_pointer_place(LwFn *f, const TtExpr *arg) {
    (void)arg;
    todo(f, ONE_CAP_C_INTEROP, "a variable passed as a pointer");
    return NULL;
}
__attribute__((weak)) bool lw_late_pointer_open(LwFn *f, const TtExpr *arg, LwPlace *place, LwVal *out) {
    (void)arg;
    (void)place;
    *out = lw_plain(NULL);
    return todo(f, ONE_CAP_C_INTEROP, "a variable passed as a pointer");
}
__attribute__((weak)) bool lw_pack_arg(LwFn *f, const TtArg *arg, const IrSlotTy *slot, LwVal *out) {
    (void)arg;
    (void)slot;
    *out = lw_plain(NULL);
    return todo(f, ONE_CAP_PACKS, "a call with a parameter pack");
}

/* The call being prepared: one value for each parameter of the signature, without the caller's isolation. */
typedef struct Args {
    LwFn *f;
    const LwCallee *callee;
    const IrSlotTy *slots;
    uint32_t slot_count;
    LwVal *values;
    SrcLoc *places;              /* by slot; line 0: not an argument that was written */
} Args;

static bool begin_args(LwFn *f, const LwCallee *callee, Args *out) {
    const IrSig *sig = applied_sig(f, callee);
    if (!sig) return false;
    uint32_t first = sig->caller_iso ? 1u : 0u;
    *out = (Args){.f = f, .callee = callee, .slots = sig->params + first, .slot_count = sig->param_count - first};
    out->values = ONE_NEW_N(f->cx->arena, LwVal, out->slot_count + 1);
    out->places = ONE_NEW_N(f->cx->arena, SrcLoc, out->slot_count + 1);
    return true;
}

static LwVal metatype_as(LwFn *f, LwVal v, const Ty *formal, const Ty *to) {
    const TyMetaRep from = v.v->ty->meta;
    if (v.v->ty == to) return v;
    if (from == TY_META_THIN || to->meta == TY_META_THIN) return lw_plain(lw_metatype(f, formal, to));
    if (from == to->meta) return v;
    return lw_plain(irb_cast(&f->b, from == TY_META_THICK ? IR_THICK_TO_OBJC_META_OP : IR_OBJC_TO_THICK_META_OP, v.v, formal));
}

/* Metatypes differ in their representation only; for all else there are thunks. */
static bool adapt(const Args *a, LwVal *v, const Ty *formal, uint32_t param, const Ty *to) {
    LwFn *f = a->f;
    if (!v->v || v->v->ty == to) return true;
    if (ty_is(v->v->ty, TY_METATYPE) && ty_is(to, TY_METATYPE)) *v = metatype_as(f, *v, formal, to);
    if (!v->v || lw_as_self(f, v, to)) return v->v != NULL;
    *v = lw_reabstract(f, *v, formal, tl_exact(), tl_param(f->cx, a->callee->pattern, param));
    if (!v->v || v->v->ty == to) return v->v != NULL;
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "an argument has another abstraction than its parameter: %s, not %s",
                     ty_str(f->cx, v->v->ty), ty_str(f->cx, to));
}

static bool by_value(IrConv conv) {
    return conv == IR_IN_OWNED || conv == IR_IN_GUARANTEED || conv == IR_IN_TRIVIAL || conv == IR_INDIRECT_IN ||
           conv == IR_INDIRECT_IN_GUARANTEED;
}

/* Self of a method that speaks of dynamic Self keeps the type of the receiver; the signature has the class of the method. */
bool lw_fit_self(LwFn *f, LwVal *self, const Ty *formal, const IrSlotTy *slot) {
    const Ty *to = slot->ty;
    if (self->v && ty_is(self->v->ty, TY_METATYPE) && ty_is(to, TY_METATYPE)) *self = metatype_as(f, *self, formal, to);
    if (!self->v) return ty_is_void(to) || bug(f, "a method is called on nothing");
    bool is_ref = ty_is(to, TY_METATYPE) ? ty_is(self->v->ty, TY_METATYPE)
                                         : ty_is_class(f->cx, to, f->sig) && ty_is_class(f->cx, self->v->ty, f->sig);
    if (is_ref && !lw_as_self(f, self, to)) *self = lw_recast(f, *self, IR_UPCAST_OP, to);
    /* a method of (() -> Int)? sees a T?, so the function in it takes and gives its values in memory */
    if (self->v->ty != to && by_value(slot->conv) && ty_wrapped(f->cx, self->v->ty) && ty_wrapped(f->cx, to)) {
        *self = lw_to_lowered(f, *self, to);
        return self->v != NULL;
    }
    return true;
}

/* Where the declaration has a T the one slot holds the whole tuple, with the functions in it as others see them. */
static bool is_whole_tuple(const Args *a, const Ty *lowered, const Ty *formal, uint32_t param, uint32_t at) {
    if (at >= a->slot_count || !ty_is(lowered, TY_TUPLE) || !(lowered->flags & TY_HAS_LOWERED)) return false;
    const TlPattern pattern = lw_pattern_here(a->f, tl_param(a->f->cx, a->callee->pattern, param));
    return ty_is(a->slots[at].ty, TY_TUPLE) && tl_lower(a->f->cx, formal, pattern) == a->slots[at].ty;
}

static uint32_t slots_of_value(const Args *a, const Ty *lowered, const Ty *formal, uint32_t param, uint32_t at) {
    return is_whole_tuple(a, lowered, formal, param, at) ? 1 : lw_slot_count(lowered, a->slots, a->slot_count, at);
}

/* Puts a value into the slots from `at` on. `param` picks the pattern. */
static bool set_arg(Args *a, LwVal v, const Ty *formal, uint32_t param, uint32_t at, uint32_t count) {
    if (at + count > a->slot_count) return bug(a->f, "more arguments than parameters");
    const Ty *lowered = v.v ? v.v->ty : lw_type(a->f, formal);
    if (count == 1 && !ty_is(a->slots[at].ty, TY_PACK) &&
        (!ty_is(lowered, TY_TUPLE) || a->slots[at].ty == lowered || is_whole_tuple(a, lowered, formal, param, at))) {
        if (!adapt(a, &v, formal, param, a->slots[at].ty)) return false;
        a->values[at] = v;
        return true;
    }
    /* A tuple parameter can be spread across slots with a different
     * abstraction for each function. Convert the tuple before splitting it. */
    if (ty_is(lowered, TY_TUPLE) && (lowered->flags & TY_HAS_LOWERED) && ty_is(formal, TY_TUPLE)) {
        v = lw_reabstract(a->f, v, formal, tl_exact(), tl_param(a->f->cx, a->callee->pattern, param));
        if (!v.v) return false;
        lowered = v.v->ty;
    }
    uint32_t end = at;
    return lw_spread(a->f, v, lowered, a->slots, at + count, &end, a->values) &&
           (end == at + count || bug(a->f, "an argument does not fill its parameters"));
}

static LwUse use_for(IrConv conv) {
    return conv == IR_IN_OWNED || conv == IR_INDIRECT_IN ? LW_OWNED : LW_BORROWED;
}

/* Address of an immutable stored place (parameter, `let` local, or `let` stored struct field chain)
 * so an `@in_guaranteed` argument is borrowed in place instead of being loaded and spilled to a temp. */
static bool direct_addr(LwFn *f, const TtExpr *e, const Ty *want_ty, LwVal *out) {
    const Dcl *fields[16];
    uint32_t depth = 0;
    while (e) {
        if (e->kind == TT_E_LOAD) {
            if (e->as.load.hop.needed || e->as.load.can_throw || e->as.load.is_async) return false;
            e = e->as.load.place;
            continue;
        }
        if (e->kind == TT_E_MEMBER && e->as.ref.direct_storage && e->as.ref.base && e->as.ref.decl &&
            (e->as.ref.decl->flags & DCL_F_LET) && ty_is(e->as.ref.base->ty, TY_NOMINAL) &&
            e->as.ref.base->ty->as.nominal.decl->kind == DCL_STRUCT && depth < 16) {
            DclStorage st;
            if (!dcl_storage(f->cx, e->as.ref.decl, &st) || !st.stored || st.is_ref) return false;
            fields[depth++] = e->as.ref.decl;
            e = e->as.ref.base;
            continue;
        }
        break;
    }
    if (!e || e->kind != TT_E_VAR || e->lvalue || !e->as.ref.decl) return false;
    const LwVar *var = lw_var(f, e->as.ref.decl);
    if (!var || !var->addr || !var->addr->is_addr || var->uninit || var->box || var->global) return false;
    if (var->decl->kind == DCL_VAR && !(var->decl->flags & DCL_F_LET)) return false;
    if (var->decl->kind != DCL_PARAM && var->decl->kind != DCL_VAR) return false;
    IrValue *addr = var->addr;
    while (depth-- > 0) addr = irb_field(&f->b, addr, fields[depth]);
    if (!addr || !addr->is_addr || addr->ty != want_ty || ty_is(addr->ty, TY_REF)) return false;
    *out = lw_plain(addr);
    return true;
}

static bool eval_arg(Args *a, const TtExpr *e, uint32_t param, uint32_t at, uint32_t count) {
    LwFn *f = a->f;
    LwWant want = lw_want(count == 1 && at < a->slot_count ? use_for(a->slots[at].conv) : LW_BORROWED);
    const Ty *lowered = lw_type(f, e->ty);
    bool abstracted = count == 1 && at < a->slot_count && ty_is(lowered, TY_LFUNC) && a->slots[at].ty != lowered;
    if (abstracted) want.pattern = tl_param(f->cx, a->callee->pattern, param);
    LwVal v;
    if (count == 1 && at < a->slot_count && a->slots[at].conv == IR_INDIRECT_IN_GUARANTEED &&
        direct_addr(f, e, a->slots[at].ty, &v)) {
        const SrcLoc outer = f->b.loc;
        f->b.loc = e->loc;
        a->values[at] = v;
        a->places[at] = e->loc;
        f->b.loc = outer;
        return true;
    }
    if (!lw_expr(f, e, want, &v)) return false;
    const SrcLoc outer = f->b.loc;
    f->b.loc = e->loc;                                       /* what makes it fit belongs to the argument */
    const bool ok = set_arg(a, v, e->ty, param, at, count);
    for (uint32_t i = at; ok && i < at + count; i++) a->places[i] = e->loc;
    f->b.loc = outer;
    return ok;
}

/* What a local function shares with the code around it, as that code holds it. */
static bool pass_capture(LwFn *f, const TtCapture *c, const IrSlotTy *slot, LwVal *out, SrcLoc owner_loc) {
    if (c->kind == TT_CAP_METATYPE) {
        *out = lw_plain(lw_self_metatype(f));
        return lw_as_self(f, out, slot->ty) && out->v;
    }
    const LwVar *var = lw_var(f, c->var);
    if (!var) {
        if (c->var && c->var->name.len)
            return lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_CLOSURES, owner_loc.line ? owner_loc : f->b.loc,
                             "closure captures '%.*s' before it is declared", (int)c->var->name.len, c->var->name.ptr);
        return bug(f, "a local function is called where something it captures cannot be reached");
    }
    bool boxed = c->kind == TT_CAP_BOX || c->kind == TT_CAP_WEAK;
    *out = lw_plain(boxed ? var->box : var->addr ? var->addr : var->value);
    if (!out->v) return bug(f, boxed ? "a captured variable has no box" : "a captured variable has no value");
    if (ty_is(out->v->ty, TY_PACK)) return lw_captured_pack(f, out->v, slot->ty, out);
    return lw_held_as(f, out->v, slot->ty, out) || todo(f, ONE_CAP_CLOSURES, "a capture that is held in another way");
}

bool lw_pass_captures(LwFn *f, const TtBody *local, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *values) {
    if (*at > count || count - *at < local->capture_count) return bug(f, "a call with the wrong number of arguments");
    for (uint32_t i = 0; i < local->capture_count; i++, ++*at) {
        if (!pass_capture(f, &local->captures[i], &slots[*at], &values[*at], local->loc)) return false;
    }
    return true;
}

/* What the tree does not mention: the captures of a local function, the metatype of a known type. */
static bool implied_args(Args *a, const Dcl *func, uint32_t at) {
    const TtBody *local = lw_local_func(a->f, func);
    if (at > a->slot_count) return bug(a->f, "a call with the wrong number of arguments");
    if (local && !lw_pass_captures(a->f, local, a->slots, a->slot_count, &at, a->values)) return false;
    if (at == a->slot_count) return true;
    const Ty *ty = a->slots[at].ty;
    const bool member = !local && dcl_nominal(a->f->cx, func);
    if (at + 1 != a->slot_count || !member || !ty_is(ty, TY_METATYPE)) return bug(a->f, "a call with the wrong number of arguments");
    a->values[at] = lw_plain(irb_metatype(&a->f->b, ty));
    return true;
}

/* How many slots an argument fills from `at` on. That of a tuple with a parameter pack is asked of the declaration, as a pack
 * without elements leaves nothing in the type of the argument. */
static uint32_t slots_of(const Args *a, const TtCall *c, uint32_t param, uint32_t at) {
    LwFn *f = a->f;
    const DclParam *params;
    uint32_t count;
    const Dcl *decl = c->value ? NULL : c->callee.decl;
    const IrSig *sig = a->callee->sig;
    const uint32_t first = sig->param_count - a->slot_count;
    if (decl && c->callee.subs && dcl_params(f->cx, decl, &params, &count) && param < count) {
        const Ty *type = params[param].type;
        if (ty_is(type, TY_TUPLE) && (type->flags & TY_HAS_PACK)) {
            return lw_slot_count(lw_type(f, type), sig->params + first, a->slot_count, at);
        }
    }
    const Ty *formal = c->args[param].expr->ty;
    return slots_of_value(a, lw_type(f, formal), formal, param, at);
}

/* `&x`, a variable passed as a pointer, and default arguments: they come when all other values are there. */
static bool is_default(const TtArg *arg) {
    return arg->local_default || arg->expr->kind == TT_E_DEFAULT_ARG;
}

static bool is_late(const TtArg *arg) {
    if (arg->kind == TT_ARG_PACK) return false;
    return arg->expr->kind == TT_E_INOUT || is_default(arg) || lw_is_late_pointer(arg->expr);
}

/* The slots that each argument fills: from first[i] up to first[i + 1]. */
static bool lay_out(const Args *a, const TtCall *c, uint32_t *first) {
    uint32_t at = 0;
    for (uint32_t i = 0; i < c->arg_count; i++) {
        const TtExpr *e = c->args[i].expr;
        const bool one_slot = c->args[i].kind == TT_ARG_PACK || (e && e->kind == TT_E_INOUT);
        if (!e && !one_slot) return bug(a->f, "an argument is missing");
        first[i] = at;
        at += one_slot ? 1 : slots_of(a, c, i, at);
    }
    first[c->arg_count] = at;
    return true;
}

/* At its turn a place is only found: its base and indexes are evaluated. */
static LwPlace *find_place(LwFn *f, const TtExpr *e) {
    if (e->kind != TT_E_INOUT) return lw_late_pointer_place(f, e);
    return one_use(f->cx, ONE_LOWER, ONE_CAP_ACCESSORS, e->loc) ? lw_place(f, e->as.unary) : NULL;
}

/* Copy-in/copy-out writeback for ABI-safe @preconcurrency inout Sendable erasure. */
typedef struct InoutWriteback {
    IrValue *orig, *temp;
} InoutWriteback;

static void inout_writeback(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    const InoutWriteback *wb = data;
    const bool addr_only = lw_class(f, wb->orig->ty).address_only || lw_class(f, wb->temp->ty).address_only;
    if (addr_only) {
        IrValue *as_orig = irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, wb->temp, wb->orig->ty);
        irb_copy_addr(&f->b, as_orig, wb->orig, IR_F_TAKE);
    } else {
        IrValue *val = irb_load(&f->b, wb->temp, IR_F_TAKE);
        IrValue *casted = irb_cast(&f->b, IR_VALUE_CAST_OP, val, wb->orig->ty);
        irb_assign(&f->b, casted, wb->orig);
    }
}

static IrValue *inout_writeback_open(LwFn *f, IrValue *addr, const Ty *want_ty) {
    /* A generic argument can change a closure's calling convention or a
     * metatype's size. Neither change is a bitwise erasure. */
    if (addr->ty->kind == want_ty->kind && (addr->ty->flags & TY_HAS_LOWERED) && (want_ty->flags & TY_HAS_LOWERED))
        return lw_inout_temporary(f, addr, want_ty);
    const bool addr_only = lw_class(f, addr->ty).address_only || lw_class(f, want_ty).address_only;
    IrValue *temp = lw_temp(f, want_ty);
    if (addr_only) {
        IrValue *as_want = irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, addr, want_ty);
        irb_copy_addr(&f->b, as_want, temp, IR_F_INIT);
    } else {
        IrValue *old = irb_load(&f->b, addr, IR_F_COPY);
        IrValue *casted = irb_cast(&f->b, IR_VALUE_CAST_OP, old, want_ty);
        irb_store(&f->b, casted, temp, IR_F_INIT);
    }
    InoutWriteback *wb = ONE_NEW(f->cx->arena, InoutWriteback);
    *wb = (InoutWriteback){.orig = addr, .temp = temp};
    lw_push_cleanup(f, inout_writeback, wb);
    return temp;
}

/* `place` is NULL for a default argument. */
static bool late_arg(Args *a, const TtExpr *e, LwPlace *place, uint32_t param, uint32_t at, uint32_t count) {
    LwFn *f = a->f;
    if (!place) return eval_arg(a, e, param, at, count);
    if (e->kind != TT_E_INOUT) {
        LwVal pointer;
        const SrcLoc outer = f->b.loc;
        f->b.loc = e->loc;
        const bool ok = lw_late_pointer_open(f, e, place, &pointer) && set_arg(a, pointer, e->ty, param, at, count);
        f->b.loc = outer;
        return ok;
    }
    IrValue *addr = lw_place_open_at(f, place, IR_ACCESS_MODIFY, e->loc);
    if (!addr) return false;
    if (at >= a->slot_count) return bug(f, "more arguments than parameters");
    const Ty *want_ty = a->slots[at].ty;
    if (addr->ty != want_ty) addr = inout_writeback_open(f, addr, want_ty);
    if (!addr) return false;
    a->values[at] = lw_plain(addr);
    return true;
}

/* Where the text of a receiver begins. */
static SrcLoc start_of(const TtExpr *e) {
    for (;;) {
        const TtExpr *first = NULL;
        switch (e->kind) {
        case TT_E_MEMBER: first = e->as.ref.base; break;
        case TT_E_SUBSCRIPT: first = e->as.call.callee.base; break;
        case TT_E_ELEM: first = e->as.elem.base; break;
        case TT_E_FORCE: first = e->as.unary; break;
        case TT_E_CONVERT: first = e->as.convert.expr; break;
        default: break;
        }
        if (!first) return e->loc;
        e = first;
    }
}

/* `Swift._overrideLifetime(_:borrowing:/copying:/mutating:)` replaces the lifetime dependence of arg 0
 * with arg 1, so arg 0's temporaries no longer lend to the returned value. */
static bool is_override_lifetime(const Args *a, const TtCall *c) {
    const Dcl *d = !c->value ? c->callee.decl : NULL;
    return d && !c->callee.base && d->file == UINT32_MAX && c->arg_count == 2 &&
           sv_eq_cstr(d->name, "_overrideLifetime") &&
           (!d->parent || (d->parent->kind == DCL_MODULE && sv_eq_cstr(d->parent->name, "Swift"))) &&
           a->callee->sig && a->callee->sig->result_count == 1 && !ty_is_void(a->callee->sig->results[0].ty);
}

/* Self is evaluated first, then the arguments in the order of the tree. Access to places begins when these values are
 * there, so that `f(&x, g())` lets g use x: self's first, then in the order of the parameters, together with the default
 * arguments. A default argument between two `&` runs while the first is being accessed. */
static bool eval_args(Args *a, const TtCall *c, LwVal self, LwPlace *self_place) {
    LwFn *f = a->f;
    const uint32_t n = c->arg_count;
    const bool override_lifetime = is_override_lifetime(a, c);
    uint32_t *first = ONE_NEW_N(f->cx->arena, uint32_t, n + 1);
    LwPlace **places = ONE_NEW_N(f->cx->arena, LwPlace *, n + 1);
    if (!lay_out(a, c, first)) return false;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t i = c->order ? c->order[k] : k;
        if (i >= n) return bug(f, "the order of the arguments names one that does not exist");
        const TtArg *arg = &c->args[i];
        if (arg->kind == TT_ARG_PACK) {
            if (first[i] >= a->slot_count) return bug(f, "more arguments than parameters");
            if (!lw_pack_arg(f, arg, &a->slots[first[i]], &a->values[first[i]])) return false;
        } else if (!is_late(arg)) {
            const bool clear_dep = override_lifetime && i == 0;
            const LwLent dep_before = clear_dep ? lw_lent(f) : (LwLent){0};
            const LwScope dep_from = clear_dep ? lw_scope(f) : 0;
            if (!eval_arg(a, arg->expr, i, first[i], first[i + 1] - first[i])) return false;
            if (clear_dep) lw_clear_lent(f, dep_before, lw_lent(f), dep_from, lw_scope(f));
        } else if (!is_default(arg)) {
            places[i] = find_place(f, arg->expr);
            if (!places[i]) return false;
        }
    }
    if (self_place) {
        self = lw_plain(lw_place_open_at(f, self_place, IR_ACCESS_MODIFY, c->callee.base ? start_of(c->callee.base) : f->b.loc));
        if (!self.v) return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!is_late(&c->args[i])) continue;
        if (!late_arg(a, c->args[i].expr, places[i], i, first[i], first[i + 1] - first[i])) return false;
    }
    const uint32_t at = first[n];
    if (c->value) return at == a->slot_count || bug(f, "a call with the wrong number of arguments");
    if (!c->callee.base) return implied_args(a, c->callee.decl, at);
    if (at + 1 != a->slot_count) return bug(f, "a call with the wrong number of arguments");
    if (is_late_self(c->callee.base) && !lw_init_self(f, c->callee.base->ty, &self)) return false;
    a->values[at] = self;
    return lw_fit_self(f, &a->values[at], c->callee.base->ty, &a->slots[at]);
}

/* ---- The CALL node ---- */

/* A member that gives dynamic Self gives the type of its receiver, and so does an init called on a metatype, while the
 * signature has the class that declares it. */
static bool gives_self(LwFn *f, const TtRef *ref, const LwCallee *callee, const Ty *result, const Ty **by_sig) {
    const Ty *type = ref->decl ? dcl_type(f->cx, ref->decl) : NULL;
    if (!ty_known(type)) return false;
    if (!(type->flags & TY_HAS_SELF) && !(ref->decl->kind == DCL_INIT && ref->allocating)) return false;
    const IrSig *sig = applied_sig(f, callee);
    if (!sig || sig->result_count != 1 || sig->results[0].ty == result) return false;
    *by_sig = sig->results[0].ty;
    const Ty *a = ty_wrapped(f->cx, *by_sig), *b = ty_wrapped(f->cx, result);
    return !a == !b && ty_is_class(f->cx, a ? a : *by_sig, f->sig) && ty_is_class(f->cx, b ? b : result, f->sig);
}

bool lw_apply_member(LwFn *f, const TtRef *ref, const LwCallee *callee, LwVal *args, uint32_t count,
                     const TtHop *hop, bool can_throw, const Ty *formal, LwWant want, LwVal *out) {
    const Ty *result = lw_type(f, formal), *by_sig;
    if (!gives_self(f, ref, callee, result, &by_sig))
        return lw_apply(f, callee, args, count, hop, can_throw, formal, want, out);
    if (!lw_apply(f, callee, args, count, hop, can_throw, by_sig, lw_want(LW_OWNED), out)) return false;
    *out = lw_finish(f, lw_recast(f, *out, IR_UNCHECKED_REF_CAST_OP, result), want);
    return true;
}

/* A method that consumes a self which cannot be copied takes it away at once; it could not be taken from a borrowed one. */
static LwUse use_of_self(LwFn *f, const TtExpr *base, const IrSig *sig) {
    if (ty_is(base->ty, TY_METATYPE) || !sig->param_count || lw_can_copy(f, lw_type(f, base->ty))) return LW_BORROWED;
    return use_for(sig->params[sig->param_count - 1].conv);
}

/* Where the callee runs, if its declaration alone does not say it. */
static void note_place(LwFn *f, const TtCall *c, const IrValue *callee) {
    const TyFunc *type = c->value && ty_is(c->func_type, TY_FUNC) ? &c->func_type->as.func : NULL;
    const Dcl *d = c->callee.decl;
    IrRaceCall call = {.callee = callee, .to = c->hop.to,
                       .leaves = c->hop.needed && c->hop.to.kind != DCL_ISO_NONE, .is_value = type != NULL};
    /* What an actor gets from the start is its own, though its init may run anywhere. An init that hands on what it got does
     * not send it (measured). */
    if (!call.leaves && !c->callee.delegates && d && d->kind == DCL_INIT && c->callee.allocating && dcl_nominal(f->cx, d) &&
        dcl_nominal(f->cx, d)->kind == DCL_ACTOR) {
        call.to = (DclIso){.kind = DCL_ISO_SELF};
        call.leaves = true;
    }
    if (!call.leaves && !type) return;
    if (!call.leaves && type->iso == TY_ISO_GLOBAL_ACTOR) call.to = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = type->global_actor};
    else if (!call.leaves) call.to = (DclIso){.kind = type->iso == TY_ISO_NONE ? DCL_ISO_NONE : DCL_ISO_CALLER};
    ir_race_call(f->func, call);
}

static bool call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtCall *c = &e->as.call;
    if (lw_is_foreign_call(f, c)) return lw_call_foreign(f, e, want, out);
    const TtExpr *base = c->callee.base;
    TtRef ref = c->callee;
    LwCallee callee;
    LwVal self = lw_plain(NULL);
    LwPlace *self_place = NULL;
    if (c->value) {
        if (!lw_expr(f, c->value, lw_want(LW_BORROWED), &self) || !value_callee(f, self.v, &callee)) return false;
    } else {
        if (!c->callee.decl) return bug(f, "a call of nothing");
        if (base && base->lvalue) {
            self_place = lw_place(f, base);
            if (!self_place) return false;
        }
        if (!lw_describe(f, &ref, &callee)) return false;
        if (base && !base->lvalue && !is_late_self(base)) {
            const bool indirect_self = callee.sig && callee.sig->param_count &&
                                       callee.sig->params[callee.sig->param_count - 1].conv == IR_INDIRECT_IN_GUARANTEED &&
                                       direct_addr(f, base, callee.sig->params[callee.sig->param_count - 1].ty, &self);
            if (!indirect_self && !lw_expr(f, base, lw_want(use_of_self(f, base, callee.sig)), &self)) return false;
        }
    }
    Args args;
    if (!begin_args(f, &callee, &args) || !eval_args(&args, c, self, self_place)) return false;
    /* The method is looked up when the arguments are there. */
    IrValue *found_on = base && args.slot_count ? args.values[args.slot_count - 1].v : NULL;
    if (!c->value && !lw_callee(f, &ref, found_on, &callee)) return false;
    note_place(f, c, callee.func);
    callee.places = args.places;
    return lw_apply_member(f, &ref, &callee, args.values, args.slot_count, &c->hop, c->can_throw, e->ty, want, out);
}

/* The accesses and temporaries of a call end with it. A result that somebody wants lives on, so memory for it is made before. */
bool lw_expr_call(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (is_init_on_self(&e->as.call.callee)) return lw_init_call(f, e, want, out);
    const Ty *lowered = lw_lowered(f, e->ty, want.pattern);
    TlClass c = lw_class(f, lowered);
    if (!c.known) return unknown(f, one_printf(f->cx->arena, "it is not known how the result of a call is held: %s", ty_str(f->cx, lowered)));
    LwWant inner = want;
    IrValue *memory = NULL;
    if (want.use != LW_INTO) {
        memory = c.address_only ? lw_temp(f, lowered) : NULL;
        inner.use = memory ? LW_INTO : LW_OWNED;
        inner.into = memory;
    }
    LwScope scope = lw_scope(f);
    if (!call(f, e, inner, out)) return false;
    /* The last value made, so it goes first. The elements of a tuple are taken out of it and go last. */
    const bool unwanted = want.use == LW_IGNORE && !memory && !ty_is(lowered, TY_TUPLE);
    IrValue *v = memory ? memory : unwanted ? NULL : lw_forward(f, *out);
    lw_end_call(f, scope, e->ty);
    *out = !unwanted && (irb_reachable(&f->b) || !memory) ? lw_own(f, v) : lw_plain(NULL);
    if (want.use == LW_IGNORE) *out = lw_finish(f, *out, want);
    return true;
}

/* ---- Calls that no node shows ---- */

static bool is_requirement(const Dcl *d) {
    const Dcl *p = d->parent;
    if (p && (p->kind == DCL_VAR || p->kind == DCL_SUBSCRIPT)) p = p->parent;
    return p && p->kind == DCL_PROTOCOL;
}

/* `args`: one per parameter, then self if the function has an instance as self. A property means its getter. */
bool lw_call_decl(LwFn *f, const Dcl *decl, const Substs *subs, LwVal *args, uint32_t count, LwWant want, LwVal *out) {
    if (!decl) return unknown(f, "a library function that the language needs is not there");
    bool is_property = decl->kind == DCL_VAR;
    const Ty *type = dcl_type(f->cx, decl);
    TtRef ref = {.decl = is_property ? dcl_accessor(f->cx, decl, DCL_GET) : decl, .subs = subs, .allocating = true};
    if (!ty_known(type) || !ref.decl || !(is_property || ty_is(type, TY_FUNC))) {
        return unknown(f, one_printf(f->cx->arena, "the type of a library function is not known: %.*s: %s", (int)decl->name.len,
                                     decl->name.ptr, dcl_why(f->cx, decl)));
    }
    if (is_requirement(ref.decl)) {
        if (!subs || !subs->sig->conf_count) return bug(f, "a requirement is called without a conformance");
        ref.dispatch = TT_WITNESS;
        ref.conf = subs->confs[0];
    }
    const TyFunc *func = is_property ? NULL : &type->as.func;
    uint32_t param_count = func ? func->param_count : 0, at = 0;
    if (count != param_count && count != param_count + 1) return bug(f, "wrong number of arguments for a library function");
    ref.allocating = decl->kind == DCL_INIT;
    LwCallee callee;
    Args a;
    if (!lw_callee(f, &ref, NULL, &callee) || !begin_args(f, &callee, &a)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const Ty *formal = i < param_count ? ty_subst(f->cx, func->params[i].type, subs, f->sig) : NULL;
        if (!formal && args[i].v) formal = args[i].v->ty;
        if (!ty_known(formal)) return unknown(f, "the type of an argument is not known");
        const Ty *lowered = args[i].v ? args[i].v->ty : lw_type(f, formal);
        uint32_t n = args[i].v && args[i].v->is_addr && at < a.slot_count && a.slots[at].conv == IR_INDIRECT_INOUT
                   ? 1 : slots_of_value(&a, lowered, formal, i, at);
        if (!set_arg(&a, args[i], formal, i, at, n)) return false;
        at += n;
    }
    if (!implied_args(&a, ref.decl, at)) return false;
    const Ty *result = ty_subst(f->cx, func ? func->result : type, subs, f->sig);
    bool can_throw = callee.sig->error != NULL;
    return lw_apply(f, &callee, a.values, a.slot_count, NULL, can_throw, result, want, out);
}
