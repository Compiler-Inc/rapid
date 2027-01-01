/*
 * em_box.c: heap boxes of variables, and the metadata with destroy function that boxes and closure contexts have.
 *
 * A box whose contents have a known size is allocated with a metadata record of this file. All others, and those whose
 * type depends on generic parameters, come from the runtime, which makes the record from the contents' metadata. Both
 * put the contents behind the header at their alignment.
 */
#include "em_closure.h"

bool lw_open_destroys(IrModule *m, IrFunc *f);               /* lw_ownership.c */

#define REFUSE(e, why, i, ...) em_refuse(e, why, ONE_CAP_CLOSURES, i, __VA_ARGS__)

/* ---- Functions that the emitter adds ---- */

IrSlotTy em_context_slot(OneCx *cx) {
    return (IrSlotTy){.ty = ty_builtin(cx, "Int8"), .conv = IR_INDIRECT_ALIASABLE};
}

/* Types in such a function are those that the callee declares. Their metadata lies in the context. */
static bool use_context(IrFunc *f, const AbiBox *box) {
    f->generics = box ? box->plan.callee->generics : NULL;
    if (!box || !box->generic_count) return true;
#ifdef IR_FUNC_CONTEXT
    f->context = box;
    return true;
#else
    return one_refuse(f->module->cx, ONE_EMIT, ONE_WHY_TODO, ONE_CAP_CLOSURES, f->loc, "a closure context with generic arguments");
#endif
}

bool em_add_func(EmModule *em, const char *symbol, const IrSig *sig, const AbiBox *context, SrcLoc loc, IrB *out) {
    IrFunc *f = sig ? ir_func(em->ir, symbol, IR_PRIVATE, sig, NULL) : NULL;
    if (!f) return false;
    if (!f->is_declaration)
        return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_CLOSURES, loc, "a helper function is made twice");
    f->is_thunk = true;
    f->loc = f->end = loc;
    if (!use_context(f, context)) return false;
    f->stage = IR_CANONICAL;
    *out = ir_builder(f);
    out->loc = loc;
    out->implicit = true;
    return true;
}

IrValue *em_ir_word(IrB *b, uint64_t n) { return irb_int(b, ty_builtin(b->m->cx, "Word"), (int64_t)n); }

IrValue *em_ir_at(IrB *b, IrValue *pointer, uint32_t offset) {
    IrValue *args[] = {pointer, em_ir_word(b, offset)};
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, args, 2, NULL, NULL, 0)->results[0];
}

IrValue *em_ir_addr(IrB *b, IrValue *pointer, const Ty *type) {
    return irb_cast(b, IR_POINTER_TO_ADDRESS_OP, pointer, type);
}

void em_ir_call(IrB *b, const char *function, IrValue *const *args, uint32_t count) {
    OneCx *cx = b->m->cx;
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, count);
    for (uint32_t i = 0; i < count; ++i) params[i] = (IrSlotTy){.ty = args[i]->ty, .conv = IR_IN_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = params, .param_count = count});
    IrFunc *f = ir_func(b->m, function, IR_EXTERNAL, sig, NULL);
    if (f) (void)irb_apply(b, irb_func_ref(b, f), NULL, args, count, 0);
}

/* ---- Walking through a context ---- */

static IrValue *builtin(IrB *b, const char *name, const Substs *subs, IrValue *const *args, uint32_t count) {
    return irb_builtin(b, name, subs, ty_builtin(b->m->cx, "Word"), args, count);
}

static IrValue *word_op(IrB *b, const char *name, IrValue *x, IrValue *y) {
    return builtin(b, name, NULL, (IrValue *const[]){x, y}, 2);
}

static IrValue *type_fact(IrB *b, const char *name, const Ty *type) {
    return builtin(b, name, ty_substs_plain(b->m->cx, &type, 1), NULL, 0);
}

EmWalk em_walk(IrB *b, const AbiBox *box, IrValue *context_param) {
    IrInst *i = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &context_param, 1, NULL, NULL, 0);
    return (EmWalk){.b = b, .box = box, .base = i->results[0]};
}

IrValue *em_walk_capture(EmWalk *w, uint32_t k, const Ty *type) {
    const AbiCapture *c = &w->box->captures[k];
    IrB *b = w->b;
    if (c->offset != UINT32_MAX) return em_ir_at(b, w->base, c->offset);
    if (!w->end) {
        w->end = em_ir_word(b, w->box->size);
        w->mask = em_ir_word(b, w->box->align - 1);
    }
    bool dynamic = c->kind == ABI_CAPTURE_DYNAMIC;
    const Ty *formal = dynamic ? tl_layout_type(b->m->cx, type) : NULL;
    if (dynamic && !formal) {
        one_refuse(b->m->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, b->loc, "the layout type of a capture is not known");
        return w->base;
    }
    IrValue *size = dynamic ? type_fact(b, "sizeof", formal) : em_ir_word(b, c->size);
    IrValue *align = dynamic ? type_fact(b, "alignof", formal) : em_ir_word(b, c->align);
    IrValue *less = word_op(b, "sub_Word", align, em_ir_word(b, 1));
    IrValue *clear = word_op(b, "xor_Word", less, irb_int(b, less->ty, -1));
    IrValue *start = word_op(b, "and_Word", word_op(b, "add_Word", w->end, less), clear);
    w->end = word_op(b, "add_Word", start, size);
    w->mask = word_op(b, "or_Word", w->mask, less);
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){w->base, start}, 2, NULL, NULL, 0)->results[0];
}

void em_walk_end(EmWalk *w, IrValue **size, IrValue **mask) {
    uint32_t least = w->box->align - 1 > EM_HEAP_MASK ? w->box->align - 1 : EM_HEAP_MASK;
    *size = w->end ? w->end : em_ir_word(w->b, w->box->size);
    *mask = w->mask ? word_op(w->b, "or_Word", w->mask, em_ir_word(w->b, EM_HEAP_MASK)) : em_ir_word(w->b, least);
}

/* ---- Records ---- */

void em_record_begin(EmModule *em, const char *symbol, uint32_t *start) {
    int section = em->cg->secs.data_const;
    MeSec *s = me_section(em->me, section);
    uint32_t before = s ? (uint32_t)s->len : 0;
    me_align(em->me, section, 3);
    *start = s ? (uint32_t)s->len : 0;
    if (*start != before)
        (void)em_range(em, (EmRange){.kind = EM_RANGE_PAD, .section = section, .start = before, .end = *start});
    me_def_here(em->me, one_printf(em->cx->arena, "_%s", symbol), section, false, false, false);
}

bool em_record_end(EmModule *em, const char *symbol, uint32_t start) {
    int section = em->cg->secs.data_const;
    MeSec *s = me_section(em->me, section);
    if (!s) return false;
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .start = start, .end = (uint32_t)s->len,
                                  .symbol = one_printf(em->cx->arena, "_%s", symbol)});
}

/* Measured: destroy function, no witness table, kind 0x400, offset of the contents, reflection record. The runtime reads
 * the first and the third; the last is for debuggers and may be missing. */
static bool write_metadata(EmModule *em, const char *symbol, const char *destroy) {
    int section = em->cg->secs.data_const;
    uint32_t start;
    em_record_begin(em, symbol, &start);
    me_emit_ptr(em->me, section, one_printf(em->cx->arena, "_%s", destroy));
    me_emit_u64(em->me, section, 0);
    me_emit_u64(em->me, section, 0x400);
    me_emit_u64(em->me, section, EM_OBJECT_HEADER);
    me_emit_u64(em->me, section, 0);
    return em_record_end(em, symbol, start);
}

/* ---- Destroy functions ---- */

static void destroy_at(IrB *b, const GenSig *in, IrValue *pointer, const Ty *type) {
    if (!tl_class(b->m->cx, type, in).trivial) irb_destroy_addr(b, em_ir_addr(b, pointer, type));
}

/* The type under which a capture is destroyed. What depends on the parameters of the function that made the closure means
 * nothing here; the parameter's declared type does, since the context holds the callee's generic arguments. */
static const Ty *destroyed_type(const AbiBox *box, uint32_t k) {
    const Ty *type = box->captures[k].type;
    const IrSig *callee = box->plan.callee;
    return ty_is_dependent(type) && callee->generics ? callee->params[callee->param_count - box->count + k].ty : type;
}

static void destroy_context(IrB *b, const AbiBox *box, IrValue *param) {
    OneCx *cx = b->m->cx;
    const GenSig *in = b->f->generics;
    EmWalk w = em_walk(b, box, param);
    if (box->isolation_offset != UINT32_MAX) {
        /* An Optional<any Actor>: the actor, maybe null, and its witness table. */
        const Ty *object = ty_exist(cx, NULL, 0, NULL, true, NULL, 0);
        destroy_at(b, in, em_ir_at(b, w.base, box->isolation_offset), object);
    }
    if (box->plan.dynamic_callee)
        destroy_at(b, in, em_ir_at(b, w.base, box->code_offset), ty_lfunc(cx, box->plan.callee));
    for (uint32_t k = 0; k < box->count; ++k) {
        const Ty *type = destroyed_type(box, k);
        IrValue *place = em_walk_capture(&w, k, type);
        if (box->captures[k].kind != ABI_CAPTURE_ALIAS) destroy_at(b, in, place, type);
    }
    IrValue *args[3] = {w.base};
    em_walk_end(&w, &args[1], &args[2]);
    em_ir_call(b, "swift_deallocObject", args, 3);
}

typedef struct Box { uint32_t offset, size, mask; } Box;

/* A reference to an object of a class that a type parameter stands for: what is in the box is held as any object is, so
 * boxes of all such types share one record. Other types are as they are. */
static const Ty *boxed_type(OneCx *cx, const Ty *type) {
    if (!ty_is(type, TY_REF) || !ty_is_dependent(type)) return type;
    const Ty *to = type->as.ref.type, *in = ty_wrapped(cx, to), *object = in ? in : to;
    if (ty_is(object, TY_EXIST)) return type;                /* its witness tables are in the box too */
    const Ty *any = ty_exist(cx, NULL, 0, NULL, true, NULL, 0);
    return ty_ref(cx, type->as.ref.kind, in ? ty_optional(cx, any) : any);
}

/* Whether the contents have one size everywhere, and where they lie then. Every user of a box asks this, so that all
 * agree: it looks at the type alone. */
static bool fixed_box(OneCx *cx, const Ty *type, const GenSig *in, Box *out, bool *known) {
    type = boxed_type(cx, type);
    const TlInfo *info = tl_info(cx, type, in);
    *known = info && info->is.known;
    if (!*known || !info->fixed || ty_is_dependent(type)) return false;
    uint32_t mask = info->align ? info->align - 1 : 0;
    out->offset = (EM_OBJECT_HEADER + mask) & ~mask;
    out->size = out->offset + info->size;
    out->mask = mask > EM_HEAP_MASK ? mask : EM_HEAP_MASK;
    return true;
}

bool em_fixed_box_offset(EmFn *e, const Ty *type, uint32_t *out_offset) {
    Box box;
    bool known;
    if (!fixed_box(e->cx, type, e->f->generics, &box, &known) || !known) return false;
    if (out_offset) *out_offset = box.offset;
    return true;
}

static bool destroy_box(IrB *b, const Ty *type, IrValue *param) {
    Box box;
    bool known;
    if (!fixed_box(b->m->cx, type, b->f->generics, &box, &known)) return false;
    IrValue *base = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &param, 1, NULL, NULL, 0)->results[0];
    destroy_at(b, b->f->generics, em_ir_at(b, base, box.offset), type);
    em_ir_call(b, "swift_deallocObject", (IrValue *const[]){base, em_ir_word(b, box.size), em_ir_word(b, box.mask)}, 3);
    return true;
}

bool em_write_box(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    const AbiBox *context = item->key.context;
    const char *destroy = one_printf(cx->arena, "%s.destroy", item->symbol);
    IrSlotTy self = em_context_slot(cx);
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = &self, .param_count = 1});
    uint32_t mark = one_mark(cx);
    IrB b;
    if (!em_add_func(em, destroy, sig, context, item->loc, &b)) return false;
    IrValue *param = b.block->params.items[0];
    if (context) destroy_context(&b, context, param);
    else if (!destroy_box(&b, item->key.type, param))
        return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_CLOSURES, item->loc, "a box of unknown size has no record of its own");
    irb_return(&b, NULL);
    if (!lw_open_destroys(em->ir, b.f)) return false;
    return one_clean_since(cx, mark) && write_metadata(em, item->symbol, destroy);
}

/* ---- Handlers ---- */

void em_mov(EmFn *e, int to, int from) {
    if (to != from) em_word(e, me_mov_x(to, from));
}

/* The answer for operand and contents type of the three box ops; false after a refusal. */
static bool box_of(EmFn *e, const IrInst *i, Box *box, bool *fixed) {
    bool known;
    *fixed = fixed_box(e->cx, i->at.ty, e->f->generics, box, &known);
    return known || REFUSE(e, ONE_WHY_UNKNOWN, i, "the layout of a captured variable is not known");
}

bool em_op_alloc_box(EmFn *e, const IrInst *i) {
    Box box;
    bool fixed;
    if (!box_of(e, i, &box, &fixed)) return false;
    if (fixed) {
        const char *metadata = rq_box(e->cx, boxed_type(e->cx, i->at.ty), NULL, i->loc);
        if (!metadata) return false;
        em_symbol(e, 0, metadata, true);
        em_word(e, me_add_imm(0, 0, EM_METADATA_POINT));
        em_const(e, 1, box.size);
        em_const(e, 2, box.mask);
        em_runtime(e, "swift_allocObject");
    } else {
        const Ty *formal = tl_layout_type(e->cx, i->at.ty);
        if (!formal) return REFUSE(e, ONE_WHY_UNKNOWN, i, "the layout type of a captured variable is not known");
        if (!em_metadata(e, 0, formal)) return false;
        em_runtime(e, "swift_allocBox");                     /* x0: the box, x1: its contents */
    }
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_project_box(EmFn *e, const IrInst *i) {
    if (e->plan->fast_tail) return em_ok(e);
    Box box;
    bool fixed;
    if (!box_of(e, i, &box, &fixed)) return false;
    em_get(e, 0, i->operands[0]);
    if (fixed) em_lea(e, 0, (EmMem){0, box.offset});
    else em_runtime(e, "swift_projectBox");
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}

bool em_op_dealloc_box(EmFn *e, const IrInst *i) {
    Box box;
    bool fixed;
    if (!box_of(e, i, &box, &fixed)) return false;
    em_get(e, 0, i->operands[0]);
    if (fixed) {
        em_const(e, 1, box.size);
        em_const(e, 2, box.mask);
    }
    em_runtime(e, fixed ? "swift_deallocUninitializedObject" : "swift_deallocBox");
    return em_ok(e);
}
