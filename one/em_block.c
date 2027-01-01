/*
 * em_block.c: Objective-C blocks made from Swift functions.
 *
 * A block starts on the stack: a header of 32 bytes, then what the invoke function needs, usually one thick function. Whoever
 * keeps the block copies it to the heap. The descriptor tells the runtime how: its size, helpers that copy and destroy the
 * captured value, and the types of its arguments as text.
 */
#include "em_closure.h"
#include "rec_objc.h"

#define REFUSE(e, why, i, ...) em_refuse(e, why, ONE_CAP_CLOSURES, i, __VA_ARGS__)

enum {
    HEADER = 32,                         /* isa, flags and a reserved word, invoke function, descriptor */
    HAS_COPY_DISPOSE = 1 << 25, HAS_STRET = 1 << 29, HAS_SIGNATURE = 1 << 30,
};

/* Layout of the captured value and its place behind the header; NULL: not known now. */
static const TlInfo *capture_of(OneCx *cx, const Ty *storage, const GenSig *in, uint32_t *offset) {
    const TlInfo *info = ty_is(storage, TY_BLOCK_STORAGE) ? tl_info(cx, storage->as.inner, in) : NULL;
    if (!info || !info->is.known || !info->fixed || info->align > 16) return NULL;
    *offset = (HEADER + info->align - 1) & ~(info->align - 1);
    return info;
}

/* ---- The types of a block as text ---- */

/* Adds the encoding of `t` and gives its size. */
static bool encode(OneCx *cx, SrcLoc loc, const Ty *t, OneText *out, uint32_t *size) {
    const Ty *wrapped = ty_wrapped(cx, t);
    const Ty *function = wrapped ? wrapped : t;
    *size = 8;
    if (!ty_is(function, TY_LFUNC)) {
        ObjcValue value;
        if (!objc_encode(cx, NULL, t, OBJC_FULL, out, &value)) return false;
        *size = value.size;
        return true;
    }
    const IrSig *sig = function->as.lfunc;
    if (sig->rep == IR_REP_C) {
        one_text(out, "^?");
        return true;
    }
    if (sig->rep != IR_REP_BLOCK || sig->result_count > 1)
        return one_refuse(cx, ONE_DATA, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, loc, "a Swift function as argument of a block");
    uint32_t unused;
    one_text(out, "@?<");
    if (!sig->result_count) one_text(out, "v");
    else if (!encode(cx, loc, sig->results[0].ty, out, &unused)) return false;
    one_text(out, "@?");
    for (uint32_t i = 0; i < sig->param_count; ++i)
        if (!encode(cx, loc, sig->params[i].ty, out, &unused)) return false;
    one_text(out, ">");
    return true;
}

/* Measured: result, size of all arguments, `@?0` for the block, then each argument with its offset. There are no gaps for
 * alignment, but a small number takes four bytes. */
static const char *signature(OneCx *cx, SrcLoc loc, const IrSig *sig) {
    OneText out = {.arena = cx->arena}, args = {.arena = cx->arena};
    uint32_t end = 8, size;
    if (sig->result_count > 1) {
        one_refuse(cx, ONE_DATA, ONE_WHY_UNSUPPORTED, ONE_CAP_CLOSURES, loc, "a block with several results");
        return NULL;
    }
    for (uint32_t i = 0; i < sig->param_count; ++i) {
        uint32_t start = args.count;
        if (!encode(cx, loc, sig->params[i].ty, &args, &size)) return NULL;
        bool number = args.items[start] != '{' && args.items[start] != '(';
        one_text(&args, "%u", end);
        end += number && size < 4 ? 4 : size;
    }
    if (!sig->result_count) one_text(&out, "v");
    else if (!encode(cx, loc, sig->results[0].ty, &out, &size)) return NULL;
    one_text(&out, "%u@?0%s", end, args.count ? args.items : "");
    return out.items;
}

/* ---- The descriptor ---- */

/* void copy(to, from) and void destroy(block): called by the runtime when it moves the block to the heap and when it frees
 * it. The runtime has moved all bytes before; only the captured value is ours. */
static bool write_helper(EmModule *em, const RqItem *item, const char *symbol, uint32_t offset, bool copies) {
    OneCx *cx = em->cx;
    IrSlotTy pointer = {.ty = ty_builtin(cx, "RawPointer"), .conv = IR_IN_TRIVIAL};
    IrSlotTy params[] = {pointer, pointer};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = params, .param_count = copies ? 2 : 1});
    IrB b;
    if (!em_add_func(em, symbol, sig, NULL, item->loc, &b)) return false;
    b.f->generics = item->key.sig;
    const Ty *type = item->key.type->as.inner;
    IrValue *const *entry = b.block->params.items;
    IrValue *own = em_ir_addr(&b, em_ir_at(&b, entry[0], offset), type);
    if (copies) irb_copy_addr(&b, em_ir_addr(&b, em_ir_at(&b, entry[1], offset), type), own, IR_F_INIT);
    else irb_destroy_addr(&b, own);
    irb_return(&b, NULL);
    return true;
}

bool em_write_block_descriptor(EmModule *em, RqItem *item) {
    OneCx *cx = em->cx;
    uint32_t mark = one_mark(cx), offset = 0;
    const TlInfo *info = capture_of(cx, item->key.type, item->key.sig, &offset);
    if (!info) return one_refuse(cx, ONE_DATA, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, item->loc, "the layout of a block is not known");
    const char *types = signature(cx, item->loc, item->key.from);
    if (!types) return false;
    const char *copy = one_printf(cx->arena, "%s.copy", item->symbol);
    const char *destroy = one_printf(cx->arena, "%s.destroy", item->symbol);
    bool helpers = !info->is.trivial;
    if (helpers && (!write_helper(em, item, copy, offset, true) || !write_helper(em, item, destroy, offset, false))) return false;

    char text[CG_SYM_CAP];
    int section = em->cg->secs.data_const;
    uint32_t start;
    cg_emit_cstring(em->cg, types, strlen(types), text, sizeof text);
    em_record_begin(em, item->symbol, &start);
    me_emit_u64(em->me, section, 0);
    me_emit_u64(em->me, section, offset + info->size);
    if (helpers) {
        me_emit_ptr(em->me, section, one_printf(cx->arena, "_%s", copy));
        me_emit_ptr(em->me, section, one_printf(cx->arena, "_%s", destroy));
    }
    me_emit_ptr(em->me, section, text);
    return em_record_end(em, item->symbol, start) && one_clean_since(cx, mark);
}

/* ---- Handlers ---- */

bool em_op_project_block_storage(EmFn *e, const IrInst *i) {
    uint32_t offset = 0;
    if (!capture_of(e->cx, i->operands[0]->ty, e->f->generics, &offset))
        return REFUSE(e, ONE_WHY_UNKNOWN, i, "the layout of a block is not known");
    em_get_addr(e, 9, i->operands[0]);
    em_lea(e, 9, (EmMem){9, offset});
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_init_block_storage_header(EmFn *e, const IrInst *i) {
    const IrValue *storage = i->operands[0], *invoke = i->operands[1];
    uint32_t offset = 0;
    const TlInfo *info = capture_of(e->cx, storage->ty, e->f->generics, &offset);
    if (!info) return REFUSE(e, ONE_WHY_UNKNOWN, i, "the layout of a block is not known");
    if (!ty_is(invoke->ty, TY_LFUNC) || invoke->ty->as.lfunc->generics)
        return REFUSE(e, ONE_WHY_UNSUPPORTED, i, "a block whose invoke function needs generic arguments");
    const AbiCall *call = abi_call(e->cx, i->at.sig);
    const char *descriptor = call ? rq_block_descriptor(e->cx, storage->ty, i->at.sig, e->f->generics, i->loc) : NULL;
    if (!descriptor) return em_ok(e) ? REFUSE(e, ONE_WHY_UNKNOWN, i, "the calling convention of a block is not known") : false;
    /* A result in memory is written either by the invoke function itself or, if it returns a value, by its epilogue. */
    bool in_memory = call->results.indirect || ir_sig_indirect_results(i->at.sig);
    uint32_t flags = HAS_SIGNATURE | (info->is.trivial ? 0u : HAS_COPY_DISPOSE) | (in_memory ? HAS_STRET : 0u);
    em_get_addr(e, 9, storage);
    em_symbol(e, 10, "_NSConcreteStackBlock", false);
    em_store(e, 10, (EmMem){9, 0}, 8);
    em_const(e, 10, flags);
    em_store(e, 10, (EmMem){9, 8}, 8);
    em_get(e, 10, invoke);
    em_store(e, 10, (EmMem){9, 16}, 8);
    em_symbol(e, 10, descriptor, true);
    em_store(e, 10, (EmMem){9, 24}, 8);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_copy_block(EmFn *e, const IrInst *i) {
    em_get(e, 0, i->operands[0]);
    em_runtime(e, "_Block_copy");
    em_put(e, 0, i->results[0]);
    return em_ok(e);
}
