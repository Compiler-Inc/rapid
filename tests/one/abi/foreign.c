#include "fixture.h"

static IrSlotTy scalar(const Ty *ty) {
    return (IrSlotTy){.ty = ty, .conv = IR_IN_TRIVIAL};
}

static const Ty *record_type(OneCx *cx, const char *name, uint32_t size, uint32_t align) {
    return fx_record(cx, fx_decl(cx, DCL_STRUCT, name, 0, NULL), NULL, 0, NULL, NULL, 0, size, align);
}

static void at(AbiSpot spot, AbiWhere where, uint32_t n) {
    CHECK(spot.where == where && (where == ABI_STACK ? spot.offset : spot.reg) == n);
}

static void narrow(OneCx *cx) {
    const Ty *byte = ty_builtin(cx, "Int8"), *half = ty_builtin(cx, "Int16");
    IrSlotTy args[12];
    AbiForeignSlot facts[12] = {0};
    for (unsigned i = 0; i < 12; ++i) {
        args[i] = scalar((i & 2) ? half : byte);
        facts[i].kind = i % 2 ? ABI_F_UNSIGNED : ABI_F_SIGNED;
    }
    args[11] = scalar(ty_builtin(cx, "Int32"));
    AbiForeign f = {.params = facts, .result = {.kind = ABI_F_SIGNED}};
    IrSlotTy out = {.ty = byte, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_C, .params = args, .param_count = 12,
                 .results = &out, .result_count = 1, .foreign = &f};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->is_c && c->stack_size == 16 && c->arg_count == 12);
    for (unsigned i = 0; i < 8; ++i) {
        at(c->args[i].spots[0], ABI_X, i);
        CHECK(c->args[i].pieces[0].sign_extend == (i % 2 == 0));
        CHECK(c->args[i].pieces[0].zero_extend == (i % 2 == 1));
    }
    at(c->args[8].spots[0], ABI_STACK, 0);
    at(c->args[9].spots[0], ABI_STACK, 1);
    at(c->args[10].spots[0], ABI_STACK, 2);
    at(c->args[11].spots[0], ABI_STACK, 4);
    CHECK(c->results.pieces[0].sign_extend && !c->args[11].pieces[0].zero_extend);
    facts[0].kind = ABI_F_AUTO;
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));
    args[0] = scalar(ty_builtin(cx, "Int1"));
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->args[0].pieces[0].bits == 1 && c->args[0].pieces[0].zero_extend);
}

static void aggregates(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *mix = record_type(cx, "Mixed", 12, 8);
    const Ty *large = record_type(cx, "Large", 24, 8);
    IrSlotTy args[10];
    AbiForeignSlot facts[10] = {0};
    for (unsigned i = 0; i < 10; ++i) args[i] = scalar(word);
    args[7] = scalar(mix);
    facts[7].kind = ABI_F_RECORD;
    AbiForeign f = {.params = facts, .result = {.kind = ABI_F_RECORD}};
    IrSlotTy out = {.ty = mix, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_C, .params = args, .param_count = 9,
                 .results = &out, .result_count = 1, .foreign = &f};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->stack_size == 32 && c->results.piece_count == 2);
    at(c->results.spots[1], ABI_X, 1);
    CHECK(c->args[7].count == 2 && c->args[7].pieces[1].size == 4);
    at(c->args[7].spots[0], ABI_STACK, 0);
    at(c->args[7].spots[1], ABI_STACK, 8);
    at(c->args[8].spots[0], ABI_STACK, 16);

    args[7] = scalar(word);
    facts[7].kind = ABI_F_AUTO;
    args[8] = scalar(record_type(cx, "Three", 3, 1));
    facts[8].kind = ABI_F_RECORD;
    sig.param_count = 10;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->args[8].pieces[0].size == 3 && c->args[8].pieces[0].width == 8);
    at(c->args[9].spots[0], ABI_STACK, 8);

    args[0] = scalar(large);
    facts[0].kind = ABI_F_RECORD;
    out.ty = large;
    sig.param_count = 2;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->results.indirect && !c->results.spots && c->results.size == 24);
    CHECK(c->args[0].kind == ABI_ARG_RESULT_ADDRESS && c->args[0].ir_index == UINT32_MAX);
    at(c->args[0].spots[0], ABI_X, 8);
    CHECK(c->args[1].kind == ABI_ARG_ADDRESS && c->args[1].temporary && !c->args[1].ir_index);
    at(c->args[1].spots[0], ABI_X, 0);
    at(c->args[2].spots[0], ABI_X, 1);
    out.conv = IR_INDIRECT_OUT;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->args[0].kind == ABI_ARG_ADDRESS && c->args[0].ir_index == 0);
    CHECK(c->args[1].ir_index == 1 && c->args[2].ir_index == 2);
}

static void floating_groups(OneCx *cx) {
    const Ty *d = ty_builtin(cx, "FPIEEE64");
    IrSlotTy args[10];
    AbiForeignSlot facts[10] = {0};
    AbiPiece lanes[3];
    for (uint32_t i = 0; i < 3; ++i)
        lanes[i] = (AbiPiece){.cls = ABI_FLOAT, .offset = 4 * i, .size = 4, .width = 4};
    AbiForeignSlot group = {.kind = ABI_F_HOMOGENEOUS, .members = lanes, .member_count = 3};
    for (unsigned i = 0; i < 7; ++i) args[i] = scalar(d);
    args[7] = scalar(record_type(cx, "Trio", 12, 4));
    facts[7] = group;
    args[8] = scalar(ty_builtin(cx, "FPIEEE32"));
    args[9] = scalar(ty_builtin(cx, "Int64"));
    AbiForeign f = {.params = facts, .result = group};
    IrSlotTy out = {.ty = args[7].ty, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_C, .params = args, .param_count = 10,
                 .results = &out, .result_count = 1, .foreign = &f};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->results.piece_count == 3 && c->stack_size == 16);
    for (unsigned i = 0; i < 3; ++i) {
        at(c->results.spots[i], ABI_D, i);
        at(c->args[7].spots[i], ABI_STACK, 4 * i);
    }
    at(c->args[8].spots[0], ABI_STACK, 12);
    at(c->args[9].spots[0], ABI_X, 0);

    for (unsigned i = 0; i < 3; ++i) {
        lanes[i].offset = 8 * i;
        lanes[i].width = lanes[i].size = 8;
    }
    out.ty = record_type(cx, "WideTrio", 24, 8);
    args[0] = scalar(out.ty);
    facts[0] = group;
    sig.param_count = 2;
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && !c->results.indirect && c->args[0].count == 3);
    at(c->args[0].spots[2], ABI_D, 2);
    at(c->args[1].spots[0], ABI_D, 3);
    lanes[1].offset = 9;
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));

    for (unsigned i = 0; i < 2; ++i)
        lanes[i] = (AbiPiece){.cls = ABI_VECTOR, .offset = i * 16, .width = 16, .size = 16};
    group.member_count = 2;
    out.ty = record_type(cx, "VectorPair", 32, 16);
    f.result = facts[0] = group;
    args[0] = scalar(out.ty);
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->results.piece_count == 2 && !c->results.indirect);
    at(c->results.spots[1], ABI_D, 1);
    at(c->args[1].spots[0], ABI_D, 2);
}

static void variadic(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *d = ty_builtin(cx, "FPIEEE64");
    const Ty *i32 = ty_builtin(cx, "Int32"), *pair = ty_builtin(cx, "Int128");
    IrSlotTy args[] = {scalar(word), scalar(d), scalar(i32), scalar(d), scalar(i32), scalar(pair)};
    IrSig sig = {.rep = IR_REP_C, .params = args, .param_count = 6};
    const IrSig *s = fx_sig(cx, &sig);
    const AbiCall *c = abi_foreign_call(cx, s, true, 2);
    CHECK(c && c->stack_size == 48);
    at(c->args[0].spots[0], ABI_X, 0);
    at(c->args[1].spots[0], ABI_D, 0);
    at(c->args[2].spots[0], ABI_STACK, 0);
    at(c->args[3].spots[0], ABI_STACK, 8);
    at(c->args[4].spots[0], ABI_STACK, 16);
    at(c->args[5].spots[0], ABI_STACK, 32);
    CHECK(c->args[5].pieces[0].cls == ABI_PAIR);
    CHECK(!abi_foreign_call(cx, s, true, 7));
    c = abi_call(cx, s);
    CHECK(c && !c->stack_size);
    at(c->args[5].spots[0], ABI_X, 3);
    args[2] = scalar(ty_builtin(cx, "FPIEEE32"));
    CHECK(!abi_foreign_call(cx, fx_sig(cx, &sig), true, 2));

    IrSlotTy many[11];
    AbiForeignSlot facts[11] = {0};
    for (unsigned i = 0; i < 11; ++i) many[i] = scalar(word);
    many[8] = scalar(ty_builtin(cx, "Int8"));
    facts[8].kind = ABI_F_UNSIGNED;
    many[9] = scalar(record_type(cx, "Aligned", 16, 16));
    facts[9].kind = ABI_F_RECORD;
    sig = (IrSig){.rep = IR_REP_C, .params = many, .param_count = 11,
                  .foreign = &(AbiForeign){.params = facts}};
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->args[9].pieces[0].cls == ABI_PAIR);
    at(c->args[9].spots[0], ABI_STACK, 16);
    at(c->args[10].spots[0], ABI_STACK, 32);
    facts[9].kind = ABI_F_AUTO;
    many[9] = scalar(i32);
    c = abi_foreign_call(cx, fx_sig(cx, &sig), true, 9);
    CHECK(c && c->stack_size == 32);
    at(c->args[9].spots[0], ABI_STACK, 8);
    at(c->args[10].spots[0], ABI_STACK, 16);
}

/* A packed pair of 16-byte vectors: aligned on the stack as a named argument, not as an unnamed one. */
static void packed_vectors(OneCx *cx) {
    const AbiPiece lanes[] = {{.size = 16, .width = 16, .cls = ABI_VECTOR},
                              {.offset = 16, .size = 16, .width = 16, .cls = ABI_VECTOR}};
    IrSlotTy args[] = {scalar(ty_builtin(cx, "Int64")), scalar(ty_builtin(cx, "Int64")),
                       scalar(record_type(cx, "PackedVectors", 32, 1)), scalar(ty_builtin(cx, "Int64"))};
    AbiForeignSlot facts[4] = {{0}, {0}, {ABI_F_HOMOGENEOUS, lanes, 2}, {0}};
    IrSig sig = {.rep = IR_REP_C, .params = args, .param_count = 4, .foreign = &(AbiForeign){.params = facts}};
    const AbiCall *c = abi_foreign_call(cx, fx_sig(cx, &sig), true, 1);
    CHECK(c && c->stack_size == 48);
    at(c->args[2].spots[0], ABI_STACK, 8);
    at(c->args[2].spots[1], ABI_STACK, 24);
    at(c->args[3].spots[0], ABI_STACK, 40);
    IrSlotTy named[9];
    AbiForeignSlot kinds[9] = {{0}};
    for (unsigned i = 0; i < 8; ++i) named[i] = scalar(ty_builtin(cx, "FPIEEE64"));
    named[8] = args[2];
    kinds[8] = facts[2];
    sig = (IrSig){.rep = IR_REP_C, .params = named, .param_count = 9, .foreign = &(AbiForeign){.params = kinds}};
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->stack_size == 32);
    at(c->args[8].spots[0], ABI_STACK, 0);
}

static void autoreleased_results(OneCx *cx) {
    Dcl *token = fx_decl(cx, DCL_CLASS, "Token", DCL_F_OBJC, NULL);
    IrSlotTy out = {.ty = ty_nominal(cx, token, NULL, 0), .conv = IR_OUT_AUTORELEASED};
    IrSig sig = {.rep = IR_REP_C, .results = &out, .result_count = 1};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->results.piece_count == 1);
    at(c->results.spots[0], ABI_X, 0);

    /* All three occupy x0, but only the object permits the ARC handshake. */
    out.ty = ty_builtin(cx, "Int64");
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));
    out.ty = ty_builtin(cx, "RawPointer");
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));
    out.conv = IR_OUT_TRIVIAL;
    CHECK(abi_call(cx, fx_sig(cx, &sig)));
}

static void receivers(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64"), *ptr = ty_builtin(cx, "RawPointer");
    IrSlotTy args[] = {scalar(word), scalar(ty_builtin(cx, "FPIEEE64")), scalar(ptr)};
    IrSig sig = {.rep = IR_REP_OBJC_METHOD, .params = args, .param_count = 3};
    const AbiCall *c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 4 && c->args[0].index == 2 && c->args[0].ir_index == 2);
    CHECK(c->args[1].kind == ABI_ARG_SELECTOR && c->args[1].ir_index == UINT32_MAX);
    at(c->args[0].spots[0], ABI_X, 0);
    at(c->args[1].spots[0], ABI_X, 1);
    at(c->args[2].spots[0], ABI_X, 2);
    at(c->args[3].spots[0], ABI_D, 0);
    sig.foreign = &(AbiForeign){.variadic = true, .fixed_args = 2};
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->stack_size == 16);
    at(c->args[3].spots[0], ABI_STACK, 0);
    sig = (IrSig){.rep = IR_REP_BLOCK, .params = args, .param_count = 2};
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 3 && c->args[0].kind == ABI_ARG_BLOCK);
    at(c->args[0].spots[0], ABI_X, 0);
    at(c->args[1].spots[0], ABI_X, 1);
    at(c->args[2].spots[0], ABI_D, 0);
    sig.rep = IR_REP_C;
    args[0] = (IrSlotTy){.ty = fx_type(cx, (Ty){.kind = TY_BLOCK_STORAGE}, fx_fixed(48, 8)),
                         .conv = IR_INDIRECT_ALIASABLE};
    args[1] = scalar(word);
    c = abi_call(cx, fx_sig(cx, &sig));
    CHECK(c && c->arg_count == 2 && c->args[0].kind == ABI_ARG_ADDRESS);
    at(c->args[0].spots[0], ABI_X, 0);
    at(c->args[1].spots[0], ABI_X, 1);
    sig.rep = IR_REP_BLOCK;
    CHECK(!abi_call(cx, fx_sig(cx, &sig)));
}

static void generic_objc_scope(OneCx *cx) {
    /* For a generic @objc_method entry (subs == NULL), plan() clears b->in.
     * Classification must consult sig->generics via abi_scope(b). */
    const Ty *t = ty_param(cx, 0, 0, false);
    const GenParam param = {0};
    const GenReq req = {.kind = GEN_ANY_OBJECT, .subject = t};
    const uint32_t counts[] = {1};
    const GenSig *gen = fx_gen(cx, &(GenSig){.params = &param, .param_count = 1,
                                             .reqs = &req, .req_count = 1,
                                             .depth_counts = counts, .depth_count = 1});
    Dcl *cls = fx_decl(cx, DCL_CLASS, "GenericHolder", DCL_F_OBJC, gen);
    const Ty *holder = ty_nominal(cx, cls, &t, 1);
    fx_one_word(holder);
    IrSlotTy params[] = {{.ty = holder, .conv = IR_IN_OWNED}};
    IrSlotTy out = {.ty = t, .conv = IR_OUT_OWNED};
    IrSig sig = {.rep = IR_REP_OBJC_METHOD, .generics = gen,
                 .params = params, .param_count = 1,
                 .results = &out, .result_count = 1};
    const AbiCall *c = abi_call_with(cx, fx_sig(cx, &sig), NULL, gen);
    CHECK(c && c->is_c && c->results.piece_count == 1);
    at(c->results.spots[0], ABI_X, 0);
}

void abi_test_foreign(OneCx *cx) {
    narrow(cx);
    aggregates(cx);
    floating_groups(cx);
    variadic(cx);
    packed_vectors(cx);
    autoreleased_results(cx);
    receivers(cx);
    generic_objc_scope(cx);
}
