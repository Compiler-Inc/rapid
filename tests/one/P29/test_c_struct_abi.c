/* AAPCS64 @c / @block / @objc_method trivial struct ABI planning and emission tests. */
#include "check.h"
#include "abi_internal.h"
#include "em.h"

#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    char *text = size >= 0 ? calloc(1, (size_t)size + 1u) : NULL;
    rewind(f);
    if (text && fread(text, 1, (size_t)size, f) != (size_t)size) *text = 0;
    fclose(f);
    return text;
}

static const Dcl *named(const DclList *top, const char *name) {
    for (uint32_t i = 0; i < top->count; ++i)
        if (sv_eq_cstr(top->items[i]->name, name)) return top->items[i];
    printf("%s is not declared\n", name);
    exit(1);
}

static const Ty *type_named(OneCx *cx, const DclList *top, const char *name) {
    return ty_nominal(cx, named(top, name), NULL, 0);
}

static const Ty *std_type(OneCx *cx, DclKnown which) {
    const Dcl *d = dcl_known(cx, which);
    CHECK(d != NULL);
    return ty_nominal(cx, d, NULL, 0);
}

static IrSlotTy in_slot(const Ty *t) { return (IrSlotTy){.ty = t, .conv = IR_IN_TRIVIAL}; }
static IrSlotTy out_slot(const Ty *t) { return (IrSlotTy){.ty = t, .conv = IR_OUT_TRIVIAL}; }

static void spot_is(AbiSpot spot, AbiWhere where, uint32_t pos) {
    CHECK(spot.where == where);
    CHECK((where == ABI_STACK ? spot.offset : spot.reg) == pos);
}

static const AbiCall *plan_c_unary(OneCx *cx, const Ty *t) {
    IrSlotTy param = {.ty = t, .conv = IR_IN_TRIVIAL};
    IrSlotTy res = {.ty = t, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = &param, .param_count = 1,
                                           .results = &res, .result_count = 1});
    const char *why = NULL;
    const AbiCall *c = abi_plan_checked(cx, sig, NULL, NULL, &why);
    if (c) CHECK(!why);
    return c;
}

/* Emit a @c identity entry + a @c wrapper calling an external @c function for `t`. */
static void emit_roundtrip(IrModule *m, const char *name, const Ty *t) {
    OneCx *cx = m->cx;
    IrSlotTy param = {.ty = t, .conv = IR_IN_TRIVIAL};
    IrSlotTy res = {.ty = t, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = &param, .param_count = 1,
                                           .results = &res, .result_count = 1});
    IrFunc *id = ir_func(m, one_printf(cx->arena, "c_id_%s", name), IR_PUBLIC, sig, NULL);
    if (!CHECK(id)) return;
    IrB b = ir_builder(id);
    id->stage = IR_CANONICAL;
    if (!CHECK(b.block && b.block->params.count == 1)) return;
    irb_return(&b, b.block->params.items[0]);

    IrFunc *ext = ir_func(m, one_printf(cx->arena, "c_ext_%s", name), IR_EXTERNAL, sig, NULL);
    ext->is_declaration = true;
    IrFunc *call = ir_func(m, one_printf(cx->arena, "c_call_%s", name), IR_PUBLIC, sig, NULL);
    if (!CHECK(ext && call)) return;
    IrB cb = ir_builder(call);
    call->stage = IR_CANONICAL;
    if (!CHECK(cb.block && cb.block->params.count == 1)) return;
    IrValue *args[2] = {irb_func_ref(&cb, ext), cb.block->params.items[0]};
    IrInst *apply = irb_inst(&cb, IR_APPLY_OP, args, 2, NULL, NULL, 0);
    if (!CHECK(apply && apply->result_count == 1)) return;
    irb_return(&cb, apply->results[0]);
}

static const char source[] =
    "final class Box {}\n"
    "struct NonTrivial { var a: Box; var b: Box }\n"
    "struct Empty {}\n"
    "struct S1 { var a: Int8 }\n"
    "struct S2 { var a: UInt8; var b: UInt8 }\n"
    "struct S3 { var a: UInt8; var b: UInt8; var c: UInt8 }\n"
    "struct S4 { var a: Int32 }\n"
    "struct S5 { var a: UInt8; var b: UInt8; var c: UInt8; var d: UInt8; var e: UInt8 }\n"
    "struct S8 { var a: Int64 }\n"
    "struct S12 { var a: Int64; var b: Int32 }\n"
    "struct S16 { var a: Int64; var b: Int64 }\n"
    "struct S16A16 { var a: Int128 }\n"
    "struct S24 { var a: Int64; var b: Int64; var c: Int64 }\n"
    "struct S32 { var a: Int64; var b: Int64; var c: Int64; var d: Int64 }\n"
    "struct S48 { var a: Double; var b: Double; var c: Double; var d: Double; var e: Double; var f: Double }\n"
    "struct HFA1F { var a: Float }\n"
    "struct HFA2F { var a: Float; var b: Float }\n"
    "struct HFA3F { var a: Float; var b: Float; var c: Float }\n"
    "struct HFA4F { var a: Float; var b: Float; var c: Float; var d: Float }\n"
    "struct HFA5F { var a: Float; var b: Float; var c: Float; var d: Float; var e: Float }\n"
    "struct HFA1D { var a: Double }\n"
    "struct HFA2D { var a: Double; var b: Double }\n"
    "struct HFA3D { var a: Double; var b: Double; var c: Double }\n"
    "struct HFA4D { var a: Double; var b: Double; var c: Double; var d: Double }\n"
    "struct NestedHFA { var o: HFA2D; var s: HFA2D }\n"
    "struct EmptyPlusHFA { var e: Empty; var p: HFA2D }\n"
    "struct TupleHFA { var t: (Float, Float, Float) }\n"
    "struct Mixed8 { var a: Int32; var b: Float }\n"
    "struct Mixed16 { var a: Int32; var b: Float; var c: Double }\n"
    "struct Mixed24 { var a: Int64; var b: Double; var c: Int32 }\n"
    "struct Half { var v: Builtin.FPIEEE16 }\n"
    "struct HFA4H { var a: Half; var b: Half; var c: Half; var d: Half }\n"
    "struct HFA5H { var a: Half; var b: Half; var c: Half; var d: Half; var e: Half }\n"
    "struct Vec2F { var v: Builtin.Vec2xFPIEEE32 }\n"
    "struct Vec4F { var v: Builtin.Vec4xFPIEEE32 }\n"
    "struct Vec4I { var v: Builtin.Vec4xInt32 }\n"
    "struct Vec4D { var v: Builtin.Vec4xFPIEEE64 }\n"
    "struct HVA2D { var a: Vec2F; var b: Vec2F }\n"
    "struct HVA4Q { var a: Vec4F; var b: Vec4F; var c: Vec4F; var d: Vec4F }\n"
    "struct HVA5Q { var a: Vec4F; var b: Vec4F; var c: Vec4F; var d: Vec4F; var e: Vec4F }\n"
    "struct HVAMixElem { var a: Vec4F; var b: Vec4I }\n"
    "struct MixedVec { var a: Vec2F; var b: Vec4F }\n"
    "struct Vec64Double { var a: Vec2F; var b: Double }\n"
    "@_alignment(16) struct A16_I64 { var a: Int64 }\n"
    "@_alignment(16) struct A16_2I64 { var a: Int64; var b: Int64 }\n"
    "@_alignment(16) struct A16_Bool { var b: Bool }\n"
    "@_alignment(16) struct A16_Ptr { var p: UnsafeRawPointer }\n"
    "@_alignment(16) struct A16_C2 { var c: Box; var x: Int64 }\n"
    "@_alignment(16) struct A16_Empty {}\n"
    "@_alignment(16) struct A16_I8_Tail { var a: Int64; var b: Int8 }\n"
    "@_alignment(16) struct A16_5I64 { var a: Int64; var b: Int64; var c: Int64; var d: Int64; var e: Int64 }\n"
    "@_alignment(8) struct A8_I8 { var a: Int8 }\n"
    "struct OuterA16 { var tag: Int8; var inner: A16_I64 }\n"
    "struct OuterA16Tail { var x: A16_I8_Tail; var y: Int8 }\n";

static void check_records(OneCx *cx, const DclList *top) {
    /* 0-byte empty struct: zero pieces, zero registers, zero stack. */
    const Ty *empty = type_named(cx, top, "Empty");
    const AbiCall *c = plan_c_unary(cx, empty);
    if (CHECK(c && c->is_c && c->arg_count == 1 && !c->stack_size)) {
        CHECK(c->args[0].count == 0 && !c->args[0].temporary);
        CHECK(!c->results.indirect && c->results.size == 0 && c->results.piece_count == 0);
    }
    /* Sandwiched empty struct consumes no register. */
    const Ty *i64 = std_type(cx, DCL_K_INT64);
    IrSlotTy sand[3] = {in_slot(i64), in_slot(empty), in_slot(i64)};
    const IrSig *sand_sig = ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = sand, .param_count = 3});
    c = abi_call(cx, sand_sig);
    if (CHECK(c && c->arg_count == 3)) {
        spot_is(c->args[0].spots[0], ABI_X, 0);
        CHECK(c->args[1].count == 0);
        spot_is(c->args[2].spots[0], ABI_X, 1);
    }

    /* 1B, 2B, 3B, 4B, 5B, 8B integer composites: 1 GPR, param width=8, no sext/zext. */
    const struct { const char *name; uint8_t size, ret_width; } small[] = {
        {"S1", 1, 1}, {"S2", 2, 2}, {"S3", 3, 4}, {"S4", 4, 4}, {"S5", 5, 8}, {"S8", 8, 8}, {"Mixed8", 8, 8}
    };
    for (size_t i = 0; i < sizeof(small) / sizeof(*small); ++i) {
        c = plan_c_unary(cx, type_named(cx, top, small[i].name));
        if (!CHECK(c && c->arg_count == 1 && c->args[0].count == 1 && !c->args[0].temporary)) continue;
        const AbiPiece *ap = c->args[0].pieces, *rp = c->results.pieces;
        CHECK(ap[0].cls == ABI_WORD && ap[0].size == small[i].size && ap[0].width == 8);
        CHECK(!ap[0].sign_extend && !ap[0].zero_extend);
        spot_is(c->args[0].spots[0], ABI_X, 0);
        CHECK(!c->results.indirect && c->results.piece_count == 1 && c->results.size == small[i].size);
        CHECK(rp[0].cls == ABI_WORD && rp[0].size == small[i].size && rp[0].width == small[i].ret_width);
        spot_is(c->results.spots[0], ABI_X, 0);
    }

    /* 12B, 16B, Mixed16, HFA5H (10B): 2 GPRs (x0, x1). */
    const struct { const char *name; uint8_t size, hi; } two[] = {
        {"S12", 12, 4}, {"S16", 16, 8}, {"Mixed16", 16, 8}, {"HFA5H", 10, 2}
    };
    for (size_t i = 0; i < sizeof(two) / sizeof(*two); ++i) {
        c = plan_c_unary(cx, type_named(cx, top, two[i].name));
        if (!CHECK(c && c->arg_count == 1 && c->args[0].count == 2 && !c->args[0].temporary)) continue;
        CHECK(c->args[0].pieces[0].size == 8 && c->args[0].pieces[1].size == two[i].hi);
        spot_is(c->args[0].spots[0], ABI_X, 0);
        spot_is(c->args[0].spots[1], ABI_X, 1);
        CHECK(!c->results.indirect && c->results.piece_count == 2 && c->results.size == two[i].size);
        spot_is(c->results.spots[0], ABI_X, 0);
        spot_is(c->results.spots[1], ABI_X, 1);
    }

    /* 16B with 16-byte alignment: ABI_PAIR (x0:x1). */
    c = plan_c_unary(cx, type_named(cx, top, "S16A16"));
    if (CHECK(c && c->arg_count == 1 && c->args[0].count == 1)) {
        CHECK(c->args[0].pieces[0].cls == ABI_PAIR && c->args[0].pieces[0].size == 16);
        spot_is(c->args[0].spots[0], ABI_X, 0);
        CHECK(!c->results.indirect && c->results.piece_count == 1 && c->results.pieces[0].cls == ABI_PAIR);
        spot_is(c->results.spots[0], ABI_X, 0);
    }

    /* >16B non-HFA/HVA composites: indirect param (temporary) + indirect result in x8. */
    const struct { const char *name; uint32_t size; } big[] = {
        {"S24", 24}, {"S32", 32}, {"S48", 48}, {"HFA5F", 20}, {"Mixed24", 20},
        {"HVA5Q", 80}, {"MixedVec", 24}, {"Vec4D", 32}
    };
    for (size_t i = 0; i < sizeof(big) / sizeof(*big); ++i) {
        c = plan_c_unary(cx, type_named(cx, top, big[i].name));
        if (!CHECK(c && c->arg_count == 2)) continue;
        CHECK(c->results.indirect && !c->results.spots && c->results.size == big[i].size);
        CHECK(c->args[0].kind == ABI_ARG_RESULT_ADDRESS && c->args[0].ir_index == UINT32_MAX);
        spot_is(c->args[0].spots[0], ABI_X, 8);
        CHECK(c->args[1].kind == ABI_ARG_ADDRESS && c->args[1].temporary && c->args[1].ir_index == 0);
        spot_is(c->args[1].spots[0], ABI_X, 0);
    }

    /* Mixed 64b vector + double (16B): NOT HFA/HVA -> 2 GPRs (x0, x1). */
    c = plan_c_unary(cx, type_named(cx, top, "Vec64Double"));
    if (CHECK(c && c->arg_count == 1 && c->args[0].count == 2)) {
        CHECK(c->args[0].pieces[0].cls == ABI_WORD && c->args[0].pieces[1].cls == ABI_WORD);
        spot_is(c->args[0].spots[0], ABI_X, 0);
        spot_is(c->args[0].spots[1], ABI_X, 1);
    }
}

static void check_hfa_hva(OneCx *cx, const DclList *top) {
    const struct { const char *name; AbiClass cls; uint8_t width, count; } cases[] = {
        {"HFA1F", ABI_FLOAT, 4, 1}, {"HFA2F", ABI_FLOAT, 4, 2},
        {"HFA3F", ABI_FLOAT, 4, 3}, {"HFA4F", ABI_FLOAT, 4, 4},
        {"HFA1D", ABI_FLOAT, 8, 1}, {"HFA2D", ABI_FLOAT, 8, 2},
        {"HFA3D", ABI_FLOAT, 8, 3}, {"HFA4D", ABI_FLOAT, 8, 4},
        {"NestedHFA", ABI_FLOAT, 8, 4}, {"EmptyPlusHFA", ABI_FLOAT, 8, 2},
        {"TupleHFA", ABI_FLOAT, 4, 3}, {"HFA4H", ABI_FLOAT, 2, 4},
        {"HVA2D", ABI_VECTOR, 8, 2}, {"HVA4Q", ABI_VECTOR, 16, 4},
        {"HVAMixElem", ABI_VECTOR, 16, 2}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const AbiCall *c = plan_c_unary(cx, type_named(cx, top, cases[i].name));
        if (!CHECK(c && c->arg_count == 1 && c->args[0].count == cases[i].count && !c->args[0].temporary)) continue;
        CHECK(!c->results.indirect && c->results.piece_count == cases[i].count);
        for (uint32_t k = 0; k < cases[i].count; ++k) {
            CHECK(c->args[0].pieces[k].cls == cases[i].cls);
            CHECK(c->args[0].pieces[k].offset == k * cases[i].width);
            CHECK(c->args[0].pieces[k].size == cases[i].width && c->args[0].pieces[k].width == cases[i].width);
            spot_is(c->args[0].spots[k], ABI_D, k);
            spot_is(c->results.spots[k], ABI_D, k);
        }
    }
}

static void check_spills_and_conventions(OneCx *cx, const DclList *top) {
    const Ty *i64 = std_type(cx, DCL_K_INT64), *dbl = std_type(cx, DCL_K_DOUBLE);
    const Ty *s16 = type_named(cx, top, "S16"), *hfa2d = type_named(cx, top, "HFA2D");
    const Ty *s24 = type_named(cx, top, "S24"), *s4 = type_named(cx, top, "S4");

    /* 7 words + S16 + word: S16 cannot split across x7/stack, exhausts x bank, spills to [sp+0], [sp+8]. */
    IrSlotTy gp[9];
    for (unsigned i = 0; i < 7; ++i) gp[i] = in_slot(i64);
    gp[7] = in_slot(s16);
    gp[8] = in_slot(i64);
    const AbiCall *c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = gp, .param_count = 9}));
    if (CHECK(c && c->stack_size == 32 && c->args[7].count == 2)) {
        spot_is(c->args[7].spots[0], ABI_STACK, 0);
        spot_is(c->args[7].spots[1], ABI_STACK, 8);
        spot_is(c->args[8].spots[0], ABI_STACK, 16);
    }

    /* 8 words + S4 + S4: 4B C composite structs take 8B slots on the stack (not 4B). */
    IrSlotTy st4[10];
    for (unsigned i = 0; i < 8; ++i) st4[i] = in_slot(i64);
    st4[8] = st4[9] = in_slot(s4);
    c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = st4, .param_count = 10}));
    if (CHECK(c && c->stack_size == 16)) {
        spot_is(c->args[8].spots[0], ABI_STACK, 0);
        spot_is(c->args[9].spots[0], ABI_STACK, 8);
    }

    /* 7 doubles + HFA2D + double: HFA2D spills to [sp+0], [sp+8]; trailing double at [sp+16]. */
    IrSlotTy fp[9];
    for (unsigned i = 0; i < 7; ++i) fp[i] = in_slot(dbl);
    fp[7] = in_slot(hfa2d);
    fp[8] = in_slot(dbl);
    c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = fp, .param_count = 9}));
    if (CHECK(c && c->stack_size == 32 && c->args[7].count == 2)) {
        spot_is(c->args[7].spots[0], ABI_STACK, 0);
        spot_is(c->args[7].spots[1], ABI_STACK, 8);
        spot_is(c->args[8].spots[0], ABI_STACK, 16);
    }

    /* @block and @objc_method with 24B indirect struct result & param. */
    IrSlotTy bp = in_slot(s24), br = out_slot(s24);
    c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_BLOCK, .params = &bp, .param_count = 1,
                                         .results = &br, .result_count = 1}));
    if (CHECK(c && c->arg_count == 3 && c->results.indirect)) {
        CHECK(c->args[0].kind == ABI_ARG_RESULT_ADDRESS);
        spot_is(c->args[0].spots[0], ABI_X, 8);
        CHECK(c->args[1].kind == ABI_ARG_BLOCK);
        spot_is(c->args[1].spots[0], ABI_X, 0);
        CHECK(c->args[2].kind == ABI_ARG_ADDRESS && c->args[2].temporary);
        spot_is(c->args[2].spots[0], ABI_X, 1);
    }

    IrSlotTy mp[2] = {in_slot(s24), in_slot(ty_builtin(cx, "RawPointer"))};
    c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_OBJC_METHOD, .params = mp, .param_count = 2,
                                         .results = &br, .result_count = 1}));
    if (CHECK(c && c->arg_count == 4 && c->results.indirect)) {
        spot_is(c->args[0].spots[0], ABI_X, 8); /* result address */
        spot_is(c->args[1].spots[0], ABI_X, 0); /* self */
        spot_is(c->args[2].spots[0], ABI_X, 1); /* _cmd */
        CHECK(c->args[3].temporary);
        spot_is(c->args[3].spots[0], ABI_X, 2); /* s24 indirect */
    }

    /* Known stdlib narrow scalars with ABI_F_AUTO retain scalar extension and stack width. */
    const Ty *si8 = std_type(cx, DCL_K_INT8), *su8 = std_type(cx, DCL_K_UINT8);
    const Ty *si16 = std_type(cx, DCL_K_INT16), *su16 = std_type(cx, DCL_K_UINT16);
    IrSlotTy narrow[4] = {in_slot(si8), in_slot(su8), in_slot(si16), in_slot(su16)};
    IrSlotTy narrow_res = out_slot(si8);
    c = abi_call(cx, ir_sig(cx, &(IrSig){.rep = IR_REP_C, .params = narrow, .param_count = 4,
                                         .results = &narrow_res, .result_count = 1}));
    if (CHECK(c && c->arg_count == 4)) {
        CHECK(c->args[0].pieces[0].sign_extend && c->args[0].pieces[0].width == 1);
        CHECK(c->args[1].pieces[0].zero_extend && c->args[1].pieces[0].width == 1);
        CHECK(c->args[2].pieces[0].sign_extend && c->args[2].pieces[0].width == 2);
        CHECK(c->args[3].pieces[0].zero_extend && c->args[3].pieces[0].width == 2);
        CHECK(c->results.pieces[0].sign_extend && c->results.pieces[0].width == 1);
    }

    /* Negative checks: bare Builtin.Int8 without signedness & non-trivial multi-field struct stay rejected. */
    CHECK(!plan_c_unary(cx, ty_builtin(cx, "Int8")));
    CHECK(!plan_c_unary(cx, type_named(cx, top, "NonTrivial")));
}

static void check_aligned_structs(OneCx *cx, const DclList *top) {
    const struct { const char *name; uint32_t size, stride, align; bool trivial; uint64_t xi; } cases[] = {
        {"A16_I64", 8, 16, 16, true, 0},
        {"A16_2I64", 16, 16, 16, true, 0},
        {"A16_Bool", 1, 16, 16, true, 254},
        {"A16_Ptr", 8, 16, 16, true, 1},
        {"A16_C2", 16, 16, 16, false, 0x7FFFFFFFu},
        {"A16_Empty", 0, 1, 16, true, 0},
        {"A16_I8_Tail", 9, 16, 16, true, 0},
        {"A16_5I64", 40, 48, 16, true, 0},
        {"A8_I8", 1, 8, 8, true, 0},
        {"OuterA16", 24, 32, 16, true, 0},
        {"OuterA16Tail", 10, 16, 16, true, 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const Ty *t = type_named(cx, top, cases[i].name);
        const TlInfo *info = tl_info(cx, t, NULL);
        if (!CHECK(info && info->is.known && info->fixed)) continue;
        CHECK(info->size == cases[i].size);
        CHECK(info->stride == cases[i].stride);
        CHECK(info->align == cases[i].align);
        CHECK(info->is.trivial == cases[i].trivial);
        CHECK(info->extra_inhabitants == cases[i].xi);

        /* Swift @method taking and returning `t` as self/result. */
        IrSlotTy p = {.ty = t, .conv = cases[i].trivial ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
        IrSlotTy r = {.ty = t, .conv = cases[i].trivial ? IR_OUT_TRIVIAL : IR_OUT_OWNED};
        const IrSig *msig = ir_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = &p, .param_count = 1,
                                                .results = &r, .result_count = 1});
        const char *why = NULL;
        const AbiCall *mc = abi_plan_checked(cx, msig, NULL, NULL, &why);
        CHECK(mc != NULL && !why);
        if (mc && cases[i].size > 32) CHECK(mc->results.indirect);
    }

    uint32_t off = 0;
    CHECK(tl_field_offset(cx, type_named(cx, top, "OuterA16"), NULL, 1, NULL, &off) && off == 16);
    CHECK(tl_field_offset(cx, type_named(cx, top, "OuterA16Tail"), NULL, 1, NULL, &off) && off == 9);

    /* @c ABI for 16B @_alignment(16) struct uses ABI_PAIR (x0:x1); 40B uses indirect. */
    const AbiCall *c = plan_c_unary(cx, type_named(cx, top, "A16_2I64"));
    if (CHECK(c && c->arg_count == 1 && c->args[0].count == 1)) {
        CHECK(c->args[0].pieces[0].cls == ABI_PAIR && c->args[0].pieces[0].size == 16);
        spot_is(c->args[0].spots[0], ABI_X, 0);
    }
    c = plan_c_unary(cx, type_named(cx, top, "A16_5I64"));
    CHECK(c && c->results.indirect && c->arg_count == 2);
}

static void check_emit(OneCx *cx, const DclList *top, const char *out_obj) {
    IrModule *ir = ir_module_new(cx);
    const char *names[] = {
        "Empty", "S1", "S2", "S3", "S4", "S5", "S8", "S12", "S16", "S16A16",
        "S24", "S32", "S48", "HFA1F", "HFA2F", "HFA3F", "HFA4F", "HFA5F",
        "HFA1D", "HFA2D", "HFA3D", "HFA4D", "NestedHFA", "EmptyPlusHFA",
        "TupleHFA", "Mixed8", "Mixed16", "Mixed24", "HFA4H", "HFA5H",
        "HVA2D", "HVA4Q", "HVA5Q", "HVAMixElem", "MixedVec", "Vec64Double",
        "A16_I64", "A16_2I64", "A16_Bool", "A16_Ptr", "A16_Empty", "A16_I8_Tail", "A16_5I64", "A8_I8"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        emit_roundtrip(ir, names[i], type_named(cx, top, names[i]));

    CgModule *cg = calloc(1, sizeof(*cg));
    if (!CHECK(cg)) return;
    cg_mod_init(cg, "CStructABI");
    EmModule *em = em_module_new(cx, ir, cg);
    bool ok = CHECK(em != NULL);
    for (uint32_t i = 0; ok && i < ir->funcs.count; ++i) ok = em_function(em, ir->funcs.items[i]);
    ok = ok && em_finish(em);
    if (ok && out_obj) ok = cg_mod_write_obj(cg, out_obj, CG_PLAT_MACOS);
    CHECK(ok && cx->refusals.count == 0);
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        printf("refusal: %s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
}

int main(int argc, char **argv) {
    const char *out_obj = argc == 3 && !strcmp(argv[1], "--write") ? argv[2] : NULL;
    OneCx *cx = one_test_cx("CStructABI");
    const char *why = NULL;
    char *library = slurp("tests/one/prelude.swift");
    SourceFile *file = library && dcl_add_prelude(cx, library, strlen(library), &why)
                           ? one_parse_decls(cx, sv_from_cstr(source), &why) : NULL;
    DclList top;
    if (!file || !dcl_add_source(cx, file, 0) || !dcl_top_level(cx, 0, &top)) {
        printf("declarations failed: %s\n", why ? why : "unknown");
        free(library);
        one_test_cx_free(cx);
        return 1;
    }
    check_records(cx, &top);
    check_hfa_hva(cx, &top);
    check_spills_and_conventions(cx, &top);
    check_aligned_structs(cx, &top);
    check_emit(cx, &top, out_obj);
    CHECK(one_clean_since(cx, 0));
    one_test_cx_free(cx);
    free(library);
    return check_done("C struct ABI");
}
