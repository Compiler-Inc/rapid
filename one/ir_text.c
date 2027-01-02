/* Expose an immutable text view's contiguous bytes. Leave transcoding
 * and indirect representations to the original collection operation. */
#include "ir_sequence.h"
#include "tl.h"

static bool frozen(OneCx *cx, const Ty *ty, const Dcl *text, unsigned size) {
    if (!ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || d->image != text->image || !(d->flags & DCL_F_FROZEN) ||
        dcl_module_of(d) != dcl_module_of(text)) return false;
    const TlInfo *t = tl_info(cx, ty, NULL);
    return t && t->fixed && !t->is.address_only && t->size == size && t->align == 8;
}

static const Ty *single(OneCx *cx, const Ty *ty) {
    DclList fields;
    if (!dcl_fields(cx, ty_decl(ty), &fields) || fields.count != 1) return NULL;
    return tl_field_type(cx, ty, fields.items[0], NULL);
}

/* Require the same storage as a string and an actual byte witness.
 * Several views have the same representation but different elements. */
bool ir_text_byte_view(OneCx *cx, const Ty *view, bool *sliced) {
    if (!ty_is(view, TY_NOMINAL) || view->as.nominal.arg_count || !ty_decl(view) ||
        !ty_decl(view)->image) return false;
    const Dcl *owner = dcl_nominal(cx, ty_decl(view));
    const Dcl *text = dcl_known(cx, DCL_K_STRING);
    if (!text || !text->image || !owner) return false;
    bool slice = dcl_is_known(cx, owner, DCL_K_SUBSTRING);
    if ((!slice && owner != text) || !frozen(cx, view, text, slice ? 32 : 16)) return false;
    const Dcl *seq = dcl_known(cx, DCL_K_SEQUENCE);
    DclList primary;
    const Conf *conf = NULL;
    if (!seq || ty_conforms(cx, view, seq, NULL, &conf) != TY_YES || !conf || !conf->stated ||
        conf->stated->retroactive || !conf->stated->where || conf->stated->where->image != text->image ||
        !dcl_primary(cx, seq, &primary) || primary.count != 1) return false;
    const Ty *element = ty_witness_type(cx, conf, primary.items[0], NULL);
    if (!element || !dcl_is_known(cx, ty_decl(element), DCL_K_UINT8) ||
        single(cx, element) != ty_builtin(cx, "Int8")) return false;
    if (slice) {
        const Ty *range = single(cx, view);
        DclList fields;
        if (!frozen(cx, range, text, 32) || !dcl_fields(cx, ty_decl(range), &fields) ||
            fields.count != 3) return false;
        for (uint32_t k = 0; k < 3; ++k) {
            uint32_t offset;
            if (!tl_field_offset(cx, range, fields.items[k], k, NULL, &offset) || offset != k * 8)
                return false;
        }
        const Ty *idx = tl_field_type(cx, range, fields.items[0], NULL);
        if (!frozen(cx, idx, text, 8) || dcl_nominal(cx, ty_decl(idx)) != text ||
            idx != tl_field_type(cx, range, fields.items[1], NULL)) return false;
        view = tl_field_type(cx, range, fields.items[2], NULL);
        if (!frozen(cx, view, text, 16) || dcl_nominal(cx, ty_decl(view)) != text) return false;
    }
    const Ty *guts = single(cx, view);
    if (!frozen(cx, guts, text, 16) || single(cx, ty_nominal(cx, text, NULL, 0)) != guts) return false;
    const Ty *object = single(cx, guts);
    DclList parts;
    if (!frozen(cx, object, text, 16) || !dcl_fields(cx, ty_decl(object), &parts) || parts.count != 2 ||
        !dcl_is_known(cx, ty_decl(tl_field_type(cx, object, parts.items[0], NULL)), DCL_K_UINT64) ||
        tl_field_type(cx, object, parts.items[1], NULL) != ty_builtin(cx, "BridgeObject")) return false;
    *sliced = slice;
    return true;
}

/* An owned text value immediately discarded after the byte-view getter
 * can transfer its storage instead. The receiver and result must wrap
 * the same payload, including both indices for a slice. */
void ir_text_forward_owner(OneCx *cx, IrInst *use, IrValue *slot, bool sliced) {
    const IrInst *store = ir_sequence_writer(use, slot);
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_INIT ||
        store->operands[1] != slot) return;
    IrValue *view = store->operands[0];
    IrInst *get = view->def;
    if (!get || get->op != IR_APPLY_OP || get->operand_count != 2 || get->at.flags || get->at.sig ||
        get->at.subs || get->result_count != 1 || view->own != IR_OWNED || view->uses != 1) return;
    const IrInst *ref = get->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *owner = dcl_nominal(cx, ty_decl(view->ty));
    if (!fn || fn->refused || fn->context || fn->is_dynamic_replaceable || !fn->decl ||
        fn->decl->kind != DCL_ACCESSOR ||
        fn->decl->acc != DCL_GET || !owner || fn->decl->image != owner->image ||
        dcl_module_of(fn->decl) != dcl_module_of(owner) || dcl_nominal(cx, fn->decl) != owner ||
        !fn->sig || fn->sig->error || fn->sig->async || fn->sig->coro != IR_CORO_NONE ||
        fn->sig->param_count != 1 || fn->sig->params[0].conv != IR_IN_GUARANTEED) return;
    IrValue *input = get->operands[1];
    IrInst *destroy = get->next;
    if (input->own != IR_OWNED || input->uses != 2 || input->is_addr || ty_decl(input->ty) != owner ||
        !destroy || destroy->op != IR_DESTROY_VALUE_OP || destroy->operands[0] != input ||
        !frozen(cx, input->ty, owner, sliced ? 32 : 16)) return;
    const Ty *from = single(cx, input->ty), *to = single(cx, view->ty);
    if (sliced) {
        if (!frozen(cx, from, owner, 32) || ty_decl(from) != ty_decl(to) ||
            from->as.nominal.arg_count != 1 ||
            !dcl_is_known(cx, ty_decl(from->as.nominal.args[0]), DCL_K_STRING)) return;
    } else if (from != to) return;
    ir_remove(destroy);
    --get->operands[0]->uses;
    get->op = IR_VALUE_CAST_OP;
    get->at = (IrAttrs){.ty = view->ty};
    get->operands[0] = input;
    get->operand_count = 1;
}

static IrValue *offset(IrB *b, IrValue *ptr, IrValue *n) {
    return irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){ptr, n}, 2, NULL, NULL, 0)->results[0];
}

static IrValue *word(IrB *b, IrValue *ptr, int off) {
    const Ty *i64 = ty_builtin(b->m->cx, "Int64");
    if (off) ptr = offset(b, ptr, irb_int(b, i64, off));
    return irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, ptr, i64), IR_F_TRIVIAL);
}

static IrValue *binary(IrB *b, const char *op, const Ty *ty, IrValue *x, IrValue *y) {
    return irb_builtin(b, op, NULL, ty, (IrValue *[]){x, y}, 2);
}

static IrValue *mask(IrB *b, IrValue *x, int64_t bits) {
    return binary(b, "and_Int64", x->ty, x, irb_int(b, x->ty, bits));
}

/* Indices use the high 48 bits for the offset. Exclude nonzero
 * transcoding offsets and require the UTF-8 encoding bit on both. */
IrValue *ir_text_byte_bounds(IrB *b, IrValue *start, IrValue *end, IrValue *size,
                             IrValue **first, IrValue **length) {
    const Ty *i64 = size->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrValue *shift = irb_int(b, i64, 16);
    IrValue *lo = binary(b, "lshr_Int64", i64, start, shift);
    IrValue *hi = binary(b, "lshr_Int64", i64, end, shift);
    IrValue *four = irb_int(b, i64, 4);
    IrValue *left = binary(b, "cmp_eq_Int64", bit, mask(b, start, 0xc004), four);
    IrValue *right = binary(b, "cmp_eq_Int64", bit, mask(b, end, 0xc004), four);
    IrValue *direct = binary(b, "and_Int1", bit, left, right);
    IrValue *ordered = binary(b, "cmp_ule_Int64", bit, lo, hi);
    IrValue *inside = binary(b, "cmp_ule_Int64", bit, hi, size);
    *first = lo;
    *length = binary(b, "sub_Int64", i64, hi, lo);
    return binary(b, "and_Int1", bit, direct, binary(b, "and_Int1", bit, ordered, inside));
}

IrValue *ir_text_bytes(IrB *b, IrValue *view, bool sliced, IrBlock *slow, IrValue **count) {
    const Ty *i64 = ty_builtin(b->m->cx, "Int64"), *bit = ty_builtin(b->m->cx, "Int1");
    const Ty *raw = ty_builtin(b->m->cx, "RawPointer");
    IrValue *base = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &view, 1, NULL, NULL, 0)->results[0];
    IrValue *guts = sliced ? offset(b, base, irb_int(b, i64, 16)) : base;
    IrValue *flags = word(b, guts, 0), *object = word(b, guts, 8);
    IrValue *zero = irb_int(b, i64, 0);
    IrBlock *small = irb_block(b), *check = irb_block(b), *tail = irb_block(b), *span = irb_block(b);
    IrValue *is_small = mask(b, object, 0x2000000000000000);
    irb_cond_br(b, binary(b, "cmp_ne_Int64", bit, is_small, zero), small, check);

    /* Inline payloads occupy the first fifteen bytes of the base string. */
    irb_at(b, small);
    IrValue *last = binary(b, "lshr_Int64", i64, object, irb_int(b, i64, 56));
    IrValue *n = mask(b, last, 15);
    irb_br(b, span, (IrValue *[]){guts, n}, 2);

    /* Only native and immortal tail storage have a fixed payload offset.
     * Shared and foreign storage still need the collection implementation. */
    irb_at(b, check);
    IrValue *native = binary(b, "cmp_eq_Int64", bit, mask(b, object, 0x7000000000000000), zero);
    IrValue *has_tail = binary(b, "cmp_ne_Int64", bit, mask(b, flags, 0x1000000000000000), zero);
    irb_cond_br(b, binary(b, "and_Int1", bit, native, has_tail), tail, slow);
    irb_at(b, tail);
    IrValue *address = mask(b, object, 0x0fffffffffffffff);
    IrValue *ptr = irb_builtin(b, "inttoptr_RawPointer", NULL, raw, &address, 1);
    IrValue *data = offset(b, ptr, irb_int(b, i64, 32));
    n = mask(b, flags, 0x0000ffffffffffff);
    irb_br(b, span, (IrValue *[]){data, n}, 2);

    irb_at(b, span);
    data = irb_param(b, span, raw, false, IR_NONE);
    *count = irb_param(b, span, i64, false, IR_NONE);
    if (sliced) {
        IrBlock *valid = irb_block(b);
        IrValue *start = word(b, base, 0), *end = word(b, base, 8), *lo;
        IrValue *ok = ir_text_byte_bounds(b, start, end, *count, &lo, count);
        irb_cond_br(b, ok, valid, slow);
        irb_at(b, valid);
        data = offset(b, data, lo);
    }
    return data;
}
