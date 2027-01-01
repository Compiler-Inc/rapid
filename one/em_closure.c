/*
 * em_closure.c: making closures, and the forwarders through which they are called.
 *
 * A closure value is a pointer to code and a context. abi_context says what lies where in the context; this file fills
 * it, and the forwarder reads it back: it takes the arguments of the closure and the context, and calls the function with
 * the captures behind the arguments.
 */
#include "em_closure.h"

/* em_pack.c */
bool em_pack_length(EmFn *e, int reg, const Ty *pack);
void em_pack_close(EmFn *e, uint32_t count);

#define REFUSE(e, why, i, ...) em_refuse(e, why, ONE_CAP_CLOSURES, i, __VA_ARGS__)

/* ---- The forwarder ---- */

typedef struct Forward {
    IrB b;
    EmWalk walk;
    const IrSig *callee;
    IrValue **args;
    uint32_t count;
    ONE_VEC(IrValue *) open;      /* borrows and stack memory that end after the call, last one first */
} Forward;

/* Its signature is that of the function without the captures. The types stay as the function declares them, for the
 * context holds the function's generic arguments and not those of whoever made the closure. */
static const IrSig *forwarder_sig(OneCx *cx, const AbiBox *box) {
    IrSig sig = *box->plan.callee;
    uint32_t count = sig.param_count - box->count;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, count + 1);
    if (count) memcpy(params, sig.params, count * sizeof *params);
    params[count] = em_context_slot(cx);
    sig.params = params;
    sig.param_count = count + 1;
    sig.rep = IR_REP_METHOD;
    sig.generics = NULL;
    sig.witness_proto = NULL;
    sig.noescape = sig.pseudogeneric = false;
    return ir_sig(cx, &sig);
}

/* A value in the context that the callee only looks at. */
static IrValue *borrow(Forward *w, IrValue *addr) {
    if (tl_class(w->b.m->cx, addr->ty, w->b.f->generics).trivial) return irb_load(&w->b, addr, IR_F_COPY);
    IrValue *v = irb_load_borrow(&w->b, addr);
    *ONE_PUSH(w->b.m->cx->arena, &w->open) = v;
    return v;
}

static IrValue *stored_address(Forward *w, IrValue *place, const Ty *type) {
    IrB *b = &w->b;
    IrValue *pointer = irb_load(b, em_ir_addr(b, place, ty_builtin(b->m->cx, "RawPointer")), IR_F_COPY);
    return em_ir_addr(b, pointer, type);
}

static bool pass_capture(Forward *w, uint32_t k) {
    IrB *b = &w->b;
    const AbiBox *box = w->walk.box;
    const IrSlotTy *slot = &w->callee->params[w->callee->param_count - box->count + k];
    IrValue *place = em_walk_capture(&w->walk, k, slot->ty);
    IrValue *addr = box->captures[k].kind == ABI_CAPTURE_ALIAS ? stored_address(w, place, slot->ty)
                                                                : em_ir_addr(b, place, slot->ty);
    IrValue *arg = NULL;
    switch (slot->conv) {
    case IR_INDIRECT_ALIASABLE: case IR_INDIRECT_IN_GUARANTEED: arg = addr; break;
    case IR_IN_TRIVIAL: case IR_IN_OWNED: arg = irb_load(b, addr, IR_F_COPY); break;
    case IR_IN_GUARANTEED: arg = borrow(w, addr); break;
    case IR_INDIRECT_IN:
        /* The function takes the value, but the closure may be called again. */
        arg = irb_alloc_stack(b, slot->ty, NULL);
        irb_copy_addr(b, addr, arg, IR_F_INIT);
        *ONE_PUSH(b->m->cx->arena, &w->open) = arg;
        break;
    default:
        return one_refuse(b->m->cx, ONE_EMIT, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, b->loc, "a capture with this convention");
    }
    w->args[w->count++] = arg;
    return true;
}

static void close_captures(Forward *w) {
    for (uint32_t i = w->open.count; i-- > 0;) {
        IrValue *v = w->open.items[i];
        if (v->is_addr) irb_dealloc_stack(&w->b, v);
        else irb_end_borrow(&w->b, v);
    }
}

static IrValue *function_to_call(Forward *w, const char *symbol) {
    IrB *b = &w->b;
    const AbiBox *box = w->walk.box;
    if (box->plan.dynamic_callee) {
        IrValue *place = em_ir_at(b, w->walk.base, box->code_offset);
        return borrow(w, em_ir_addr(b, place, ty_lfunc(b->m->cx, w->callee)));
    }
    IrFunc *f = ir_func(b->m, symbol, IR_EXTERNAL, w->callee, NULL);
    return f ? irb_func_ref(b, f) : NULL;
}

static void call_and_return(Forward *w, IrValue *callee) {
    IrB *b = &w->b;
    const IrSig *sig = w->callee;
    const Substs *subs = sig->generics ? ty_substs_identity(b->m->cx, sig->generics) : NULL;
    uint32_t flags = sig->async ? IR_F_AWAIT : 0;
    if (!sig->error) {
        IrValue **all = ONE_NEW_N(b->m->cx->arena, IrValue *, w->count + 1);
        all[0] = callee;
        memcpy(all + 1, w->args, w->count * sizeof *all);
        IrInst *call = irb_inst(b, IR_APPLY_OP, all, w->count + 1, &(IrAttrs){.subs = subs, .flags = flags}, NULL, 0);
        close_captures(w);
        irb_return_all(b, call->results, call->result_count);
        return;
    }
    IrBlock *normal = irb_block(b), *failed = irb_block(b);
    ONE_VEC(IrValue *) results = {0};
    for (uint32_t i = 0; i < sig->result_count; ++i) {
        const IrSlotTy *slot = &sig->results[i];
        if (ir_conv_is_addr(slot->conv)) continue;
        *ONE_PUSH(b->m->cx->arena, &results) =
            irb_param(b, normal, slot->ty, false, slot->conv == IR_OUT_OWNED ? IR_OWNED : IR_NONE);
    }
    bool in_memory = ir_sig_error_addr(sig);
    IrOwn own = sig->error->conv == IR_OUT_OWNED ? IR_OWNED : IR_NONE;
    IrValue *error = in_memory ? NULL : irb_param(b, failed, sig->error->ty, false, own);
    irb_try_apply(b, callee, subs, w->args, w->count, flags, normal, failed);
    irb_at(b, normal);
    close_captures(w);
    irb_return_all(b, results.items, results.count);
    irb_at(b, failed);
    close_captures(w);
    irb_throw(b, error);
}

bool em_write_partial_apply(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    const AbiBox *box = item->key.context;
    uint32_t mark = one_mark(cx);
    Forward w = {.callee = box->plan.callee};
    if (!em_add_func(em, item->symbol, forwarder_sig(cx, box), box, item->loc, &w.b)) return false;
    const IrBlock *entry = w.b.block;
    uint32_t taken = entry->params.count - 1;        /* the last one is the context */
    w.args = ONE_NEW_N(cx->arena, IrValue *, taken + box->count);
    for (; w.count < taken; ++w.count) w.args[w.count] = entry->params.items[w.count];
    w.walk = em_walk(&w.b, box, entry->params.items[taken]);
    IrValue *callee = function_to_call(&w, item->key.text);
    if (!callee) return false;
    for (uint32_t k = 0; k < box->count; ++k)
        if (!pass_capture(&w, k)) return false;
    call_and_return(&w, callee);
    return one_clean_since(cx, mark);
}

/* ---- partial_apply ---- */

typedef struct Make {
    EmFn *e;
    const IrInst *i;
    const AbiBox *box;
    const IrValue *result;
    int context, end, other;      /* held registers: the context; bytes used so far; a mask, later an address */
} Make;

static uint32_t reg3(uint32_t op, int d, int n, int m) { return op | (uint32_t)m << 16 | (uint32_t)n << 5 | (uint32_t)d; }
#define ADD(d, n, m) reg3(0x8B000000u, d, n, m)
#define BIC(d, n, m) reg3(0x8A200000u, d, n, m)
#define ORR(d, n, m) reg3(0xAA000000u, d, n, m)

static uint32_t first_dynamic(const AbiBox *box) {
    uint32_t k = 0;
    while (k < box->count && box->captures[k].offset != UINT32_MAX) ++k;
    return k;
}

/* Moves `end` up to the alignment of capture k. Leaves the size in x0 and the alignment minus one in x1. */
static bool round_up(Make *m, uint32_t k) {
    EmFn *e = m->e;
    const AbiCapture *c = &m->box->captures[k];
    if (c->kind == ABI_CAPTURE_DYNAMIC) {
        const Ty *formal = tl_layout_type(e->cx, c->type);
        if (!formal) return REFUSE(e, ONE_WHY_UNKNOWN, m->i, "the layout type of a capture is not known");
        if (!em_size_align(e, 0, 1, formal)) return false;
        em_word(e, me_sub_imm(1, 1, 1));
    } else {
        em_const(e, 0, c->size);
        em_const(e, 1, c->align - 1);
    }
    em_word(e, ADD(m->end, m->end, 1));
    em_word(e, BIC(m->end, m->end, 1));
    return true;
}

/* The size of the whole context in x1 and its alignment minus one in x2. */
static bool measure(Make *m) {
    EmFn *e = m->e;
    const AbiBox *box = m->box;
    uint32_t mask = box->align - 1;
    if (mask < EM_HEAP_MASK) mask = EM_HEAP_MASK;
    if (box->fixed) {
        em_const(e, 1, box->size);
        em_const(e, 2, mask);
        return true;
    }
    em_const(e, m->end, box->size);
    em_const(e, m->other, mask);
    for (uint32_t k = first_dynamic(box); k < box->count; ++k) {
        if (!round_up(m, k)) return false;
        em_word(e, ADD(m->end, m->end, 0));
        em_word(e, ORR(m->other, m->other, 1));
    }
    em_mov(e, 1, m->end);
    em_mov(e, 2, m->other);
    return true;
}

static bool allocate(Make *m) {
    EmFn *e = m->e;
    if (m->box->plan.on_stack) {
        em_lea(e, m->context, em_slot(e, e->plan->owners[m->result->id]));
        return em_ok(e);
    }
    if (!measure(m)) return false;
    const char *metadata = rq_context(e->cx, m->box, m->i->loc);
    if (!metadata) return false;
    em_symbol(e, 0, metadata, true);
    em_word(e, me_add_imm(0, 0, EM_METADATA_POINT));
    em_runtime(e, "swift_allocObject");
    em_mov(e, m->context, 0);
    return true;
}

static EmMem in_context(const Make *m, uint32_t offset) { return (EmMem){(uint8_t)m->context, offset}; }

/* x0 = an argument for a parameter pack. The array for a call lies on the stack; one that the context keeps comes from the
 * store of the runtime, unless somebody else keeps it as long as a context on the stack. */
static bool pack_generic(Make *m, const AbiArg *arg) {
    EmFn *e = m->e;
    uint32_t opened = 0;
    if (!em_pack_argument(e, 0, arg, &opened)) return false;
    if (arg->kind == ABI_ARG_PACK_LENGTH || (m->box->plan.on_stack && !opened)) return em_ok(e);
    if (!em_pack_length(e, 1, arg->type)) return false;
    em_runtime(e, arg->kind == ABI_ARG_METADATA_PACK ? "swift_allocateMetadataPack" : "swift_allocateWitnessTablePack");
    em_pack_close(e, opened);
    return em_ok(e);
}

/* What the function is told about its parameters, in the order of box->generics. */
static bool store_generics(Make *m) {
    EmFn *e = m->e;
    const AbiBox *box = m->box;
    const Substs *subs = box->plan.subs;
    if (!box->generic_count) return true;
    if (!subs) return REFUSE(e, ONE_WHY_BUG, m->i, "a generic function is captured without its arguments");
    uint32_t req = 0, conf = 0;
    for (uint32_t g = 0; g < box->generic_count; ++g) {
        const AbiGeneric *key = &box->generics[g];
        AbiArg arg = {.kind = key->kind};
        if (key->proto) {
            /* Substs has one conformance for each requirement that demands one. */
            for (; req < key->index; ++req) conf += subs->sig->reqs[req].kind == GEN_CONFORMS;
            arg.conf = subs->confs[conf];
            arg.type = arg.conf->type;
        } else {
            arg.type = ty_subst(e->cx, key->type, subs, e->f->generics);
        }
        const bool pack = key->kind == ABI_ARG_PACK_LENGTH || key->kind == ABI_ARG_METADATA_PACK || key->kind == ABI_ARG_WITNESS_PACK;
        if (pack ? !pack_generic(m, &arg) : !em_generic_argument(e, 0, &arg)) return false;
        em_store(e, 0, in_context(m, box->generics_offset + 8 * g), 8);
    }
    return true;
}

static bool store_capture(Make *m, uint32_t k, const IrValue *v) {
    EmFn *e = m->e;
    const AbiCapture *c = &m->box->captures[k];
    EmMem to = in_context(m, c->offset);
    bool unknown = c->offset == UINT32_MAX;
    if (unknown) {
        if (!round_up(m, k)) return false;
        /* The value may need two registers that survive calls, so `end` leads to the capture until it is stored. */
        em_word(e, ADD(m->end, m->end, m->context));
        to = (EmMem){(uint8_t)m->end, 0};
    }
    if (c->kind == ABI_CAPTURE_ALIAS) {
        em_get_addr(e, 9, v);
        em_store(e, 9, to, 8);
    } else if (!v->is_addr) {
        em_copy_bytes(e, to, em_home(e, v), c->size);
    } else {
        em_get_addr(e, m->other, v);
        if (!em_value_op(e, EM_TAKE, c->type, to, (EmMem){(uint8_t)m->other, 0})) return false;
    }
    if (!unknown) return true;
    em_word(e, reg3(0xCB000000u, m->end, m->end, m->context));     /* sub: a distance again */
    if (c->kind != ABI_CAPTURE_DYNAMIC) em_const(e, 0, c->size);
    else if (!em_size_align(e, 0, 1, tl_layout_type(e->cx, c->type))) return false;
    em_word(e, ADD(m->end, m->end, 0));
    return true;
}

/* Unlike a capture, the callee and the isolation stay with whoever has them: a closure on the heap needs its own copy. */
static bool store_borrowed(Make *m, uint32_t offset, const IrValue *v) {
    EmValueOp op = m->box->plan.on_stack ? EM_TAKE : EM_COPY;
    return em_value_op(m->e, op, v->ty, in_context(m, offset), em_home(m->e, v));
}

static bool fill(Make *m) {
    EmFn *e = m->e;
    const IrInst *i = m->i;
    const AbiBox *box = m->box;
    uint32_t next = 1;
    if (box->plan.isolated_any && !store_borrowed(m, box->isolation_offset, i->operands[next++])) return false;
    if (!store_generics(m)) return false;
    if (box->plan.dynamic_callee && !store_borrowed(m, box->code_offset, i->operands[0])) return false;
    if (!box->fixed) em_const(e, m->end, box->size);
    for (uint32_t k = 0; k < box->count; ++k)
        if (!store_capture(m, k, i->operands[next + k])) return false;
    return true;
}

static void put_function(EmFn *e, const IrValue *result, int code, int context) {
    EmMem home = em_home(e, result);
    em_store(e, code, home, 8);
    em_store(e, context, em_at(home, 8), 8);
}

/* A heap context is left out if nothing is in it that anybody reads or destroys. */
static bool needs_context(EmFn *e, const AbiBox *box) {
    if (box->plan.on_stack || !box->fixed || box->size > box->header) return true;
    for (uint32_t k = 0; k < box->count; ++k)
        if (!tl_class(e->cx, box->captures[k].type, box->plan.in).trivial) return true;
    return false;
}

static const char *known_callee(const IrInst *i) {
    const IrInst *def = i->operands[0]->def;
    return def && def->op == IR_FUNCTION_REF_OP ? def->at.func->symbol : NULL;
}

const AbiBox *em_closure_context(EmFn *e, const IrInst *i) {
    const IrValue *callee = i->operands[0];
    bool isolated = (i->at.flags & IR_F_ISOLATED_ANY) != 0;
    if (!ty_is(callee->ty, TY_LFUNC)) {
        REFUSE(e, ONE_WHY_BUG, i, "a closure is made of something that is no function");
        return NULL;
    }
    AbiContext plan = {
        .callee = callee->ty->as.lfunc, .closure = i->at.sig, .subs = i->at.subs, .in = e->f->generics,
        .capture_count = i->operand_count - (isolated ? 2 : 1), .dynamic_callee = !known_callee(i),
        .on_stack = (i->at.flags & IR_F_ON_STACK) != 0, .isolated_any = isolated,
    };
    const AbiBox *box = abi_context(e->cx, &plan);
    if (!box) REFUSE(e, ONE_WHY_UNKNOWN, i, "the layout of a closure context is not known");
    if (box && box->plan.on_stack && !box->fixed) {
        REFUSE(e, ONE_WHY_BUG, i, "a closure on the stack holds a value instead of its address");
        return NULL;
    }
    return box;
}

bool em_op_partial_apply(EmFn *e, const IrInst *i) {
    const AbiBox *box = em_closure_context(e, i);
    if (!box) return false;
    if (box->plan.on_stack && (!e->plan->owners || !e->plan->owners[i->results[0]->id]))
        return REFUSE(e, ONE_WHY_TODO, i, "the frame has no room for a closure on the stack");
    const char *code = rq_partial_apply(e->cx, known_callee(i), box, i->loc);
    if (code && box->plan.closure->async) code = sym_async_pointer(e->cx, code);
    if (!code) return em_ok(e) ? REFUSE(e, ONE_WHY_UNKNOWN, i, "the symbol of a closure is not known") : false;

    Make m = {.e = e, .i = i, .box = box, .result = i->results[0], .context = 31};
    if (needs_context(e, box)) {
        m.context = em_hold(e);
        m.other = em_hold(e);
        m.end = box->fixed ? m.other : em_hold(e);
        if (!em_ok(e) || !allocate(&m) || !fill(&m)) return false;
    }
    em_symbol(e, 9, code, true);
    if (m.context == 31) {
        m.context = 10;
        em_const(e, 10, 0);
    }
    put_function(e, m.result, 9, m.context);
    return em_ok(e);
}

/* ---- Function values ---- */

bool em_op_thin_to_thick(EmFn *e, const IrInst *i) {
    em_get(e, 9, i->operands[0]);
    em_const(e, 10, 0);
    put_function(e, i->results[0], 9, 10);
    return em_ok(e);
}

/* Both sides are the same bits: the types differ in what the language knows about them. */
static bool same_bits(EmFn *e, const IrInst *i) {
    const IrValue *from = i->operands[0], *to = i->results[0];
    uint32_t size = e->homes[from->id].size;
    if (size != e->homes[to->id].size) return REFUSE(e, ONE_WHY_BUG, i, "a function is converted to one of another size");
    em_copy_bytes(e, em_home(e, to), em_home(e, from), size);
    return em_ok(e);
}
bool em_op_convert_function(EmFn *e, const IrInst *i) { return same_bits(e, i); }
bool em_op_convert_escape_to_noescape(EmFn *e, const IrInst *i) { return same_bits(e, i); }

/* bool swift_isEscapingClosureAtFileLocation(context, file, length, line, column, kind): prints where and why if somebody
 * still has the closure. The context is released after the question. */
bool em_op_destroy_not_escaped_closure(EmFn *e, const IrInst *i) {
    OneCx *cx = e->cx;
    const char *path = cx->file != ONE_NO_FILE ? cx->module->files[cx->file].path : "";
    char name[CG_SYM_CAP];
    cg_emit_cstring(e->em->cg, path, strlen(path), name, sizeof name);
    EmMem context = em_at(em_home(e, i->operands[0]), 8);
    em_load(e, 0, context, 8);
    me_emit_adr_sym(e->em->me, e->em->cg->secs.text, 1, name);
    em_const(e, 2, strlen(path));
    em_const(e, 3, i->loc.line);
    em_const(e, 4, i->loc.col);
    em_const(e, 5, i->at.number);
    em_runtime(e, "swift_isEscapingClosureAtFileLocation");
    em_put(e, 0, i->results[0]);
    em_load(e, 0, context, 8);
    em_runtime(e, "swift_release");
    return em_ok(e);
}
