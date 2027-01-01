#include "fixture.h"

static void fixed_contexts(OneCx *cx) {
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy slots[] = {
        {.ty = word, .conv = IR_IN_TRIVIAL},
        {.ty = ty_builtin(cx, "Int8"), .conv = IR_IN_TRIVIAL},
        {.ty = word, .conv = IR_IN_TRIVIAL},
        {.ty = ty_builtin(cx, "Int16"), .conv = IR_IN_TRIVIAL}
    };
    AbiContext p = {
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .params = slots, .param_count = 4}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .params = slots, .param_count = 1}),
        .capture_count = 3
    };
    const AbiBox *b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->header == 16 && b->align == 8 && b->size == 34);
    CHECK(b->code_offset == UINT32_MAX && b->context_offset == UINT32_MAX);
    CHECK(b->isolation_offset == UINT32_MAX && !b->generic_count && b->count == 3);
    CHECK(b->captures[0].type == slots[1].ty && b->captures[0].offset == 16);
    CHECK(b->captures[1].offset == 24 && b->captures[2].offset == 32);
    CHECK(b->captures[2].kind == ABI_CAPTURE_VALUE && b->captures[2].size == 2);
    p.capture_count = 5;
    CHECK(!abi_context(cx, &p) && b->plan.capture_count == 3);
    p.capture_count = 2;
    CHECK(!abi_context(cx, &p));
    p.capture_count = 3;
    p.on_stack = true;
    CHECK(!abi_context(cx, &p));
    p.closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .noescape = true,
                                     .params = slots, .param_count = 1});
    b = abi_context(cx, &p);
    CHECK(b && b->size == 34 && b->align == 16 && b->captures[1].offset == 24);

    const Dcl *stamp = fx_decl(cx, DCL_CLASS, "Stamp", 0, NULL);
    slots[0] = (IrSlotTy){.ty = ty_nominal(cx, stamp, NULL, 0), .conv = IR_IN_GUARANTEED};
    slots[1] = slots[2];
    p = (AbiContext){
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .params = slots, .param_count = 2}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK}),
        .capture_count = 2
    };
    b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->size == 32 && b->captures[0].type == slots[0].ty);
    CHECK(b->captures[0].kind == ABI_CAPTURE_VALUE && b->captures[1].offset == 24);

    Ty huge = {.kind = TY_NOMINAL, .as.nominal.decl = fx_decl(cx, DCL_STRUCT, "Huge", 0, NULL)};
    slots[0] = (IrSlotTy){.ty = fx_type(cx, huge, fx_fixed(UINT32_MAX - 15, 8)),
                          .conv = IR_INDIRECT_IN};
    p.callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .params = slots, .param_count = 1});
    p.capture_count = 1;
    CHECK(!abi_context(cx, &p));
}

static void callable_contexts(OneCx *cx) {
    IrSlotTy word = {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL};
    AbiContext p = {
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .params = &word, .param_count = 1}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK}),
        .capture_count = 1, .dynamic_callee = true
    };
    const AbiBox *b = abi_context(cx, &p);
    CHECK(b && b->code_offset == 16 && b->context_offset == UINT32_MAX);
    CHECK(b->captures[0].offset == 24 && b->size == 32);
    p.callee = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .params = &word, .param_count = 1});
    b = abi_context(cx, &p);
    CHECK(b && b->code_offset == 16 && b->context_offset == 24);
    CHECK(b->captures[0].offset == 32 && b->size == 40);

    p.isolated_any = true;
    CHECK(!abi_context(cx, &p));
    p.closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .async = true, .erased_iso = true});
    p.callee = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .async = true, .params = &word, .param_count = 1});
    b = abi_context(cx, &p);
    CHECK(b && b->header == 16 && b->isolation_offset == 16);
    CHECK(b->code_offset == 32 && b->context_offset == 40 && b->captures[0].offset == 48);
    CHECK(b->size == 56);
    p.dynamic_callee = false;
    p.capture_count = 0;
    p.callee = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .async = true});
    b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->isolation_offset == 16 && b->size == 32 && !b->count);
}

/* <let N: Int, each T: Compare>: N, the length, the pack and that of its tables, then the capture. */
static void pack_contexts(OneCx *cx) {
    const Ty *t = ty_param(cx, 0, 1, true);
    GenReq req = {.kind = GEN_CONFORMS, .subject = t, .proto = fx_decl(cx, DCL_PROTOCOL, "Compare", 0, NULL)};
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{.is_value = true}, {.is_pack = true}},
        .param_count = 2, .depth_count = 1, .depth_counts = &(uint32_t){2},
        .reqs = &req, .req_count = 1, .conf_count = 1});
    IrSlotTy slot = {.ty = ty_builtin(cx, "Int16"), .conv = IR_IN_TRIVIAL};
    AbiContext p = {
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .generics = gen, .params = &slot, .param_count = 1}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK}),
        .capture_count = 1, .in = gen, .subs = ty_substs_identity(cx, gen)
    };
    const AbiBox *b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->generics_offset == 16 && b->generic_count == 4 && b->size == 50);
    CHECK(b->generics[0].kind == ABI_ARG_PACK_LENGTH && b->generics[1].kind == ABI_ARG_GENERIC_VALUE);
    CHECK(b->generics[2].kind == ABI_ARG_METADATA_PACK && b->generics[3].kind == ABI_ARG_WITNESS_PACK);
    CHECK(b->captures[0].offset == 48);
}

static void generic_contexts(OneCx *cx) {
    const Ty *t = ty_param(cx, 0, 0, false);
    const Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "Compare", 0, NULL);
    GenReq req = {.kind = GEN_CONFORMS, .subject = t, .proto = proto};
    GenSig s = {.params = &(GenParam){0}, .param_count = 1, .depth_count = 1,
                .depth_counts = &(uint32_t){1}, .reqs = &req, .req_count = 1, .conf_count = 1};
    const GenSig *gen = fx_gen(cx, &s);
    IrSlotTy slots[] = {
        {.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED},
        {.ty = t, .conv = IR_INDIRECT_IN},
        {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL}
    };
    AbiContext p = {
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .generics = gen,
                                      .params = slots, .param_count = 3}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK}),
        .capture_count = 3, .in = gen, .subs = ty_substs_identity(cx, gen)
    };
    const AbiBox *b = abi_context(cx, &p);
    CHECK(b && !b->fixed && b->generics_offset == 16 && b->generic_count == 2);
    CHECK(b->generics[0].kind == ABI_ARG_METADATA && b->generics[0].type == t);
    CHECK(b->generics[1].kind == ABI_ARG_WITNESS && b->generics[1].proto == proto);
    CHECK(b->size == 32 && b->align == 8 && b->captures[0].kind == ABI_CAPTURE_DYNAMIC);
    CHECK(b->captures[1].kind == ABI_CAPTURE_DYNAMIC && b->captures[1].type == t);
    CHECK(b->captures[2].kind == ABI_CAPTURE_VALUE && b->captures[2].size == 8);
    /* Run the suffix with a type of size 19 and alignment 16. */
    uint32_t cursor = b->size;
    for (uint32_t i = 0; i < b->count; ++i) {
        const AbiCapture *c = &b->captures[i];
        CHECK(c->offset == UINT32_MAX);
        uint32_t a = c->kind == ABI_CAPTURE_DYNAMIC ? 16 : c->align;
        cursor = ((cursor + a - 1) & ~(a - 1)) + (c->kind == ABI_CAPTURE_DYNAMIC ? 19 : c->size);
    }
    CHECK(cursor == 96);

    p.on_stack = true;
    p.closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .noescape = true});
    b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->size == 56 && b->align == 16);
    CHECK(b->captures[0].kind == ABI_CAPTURE_ALIAS && b->captures[0].offset == 32);
    CHECK(b->captures[1].kind == ABI_CAPTURE_ALIAS && b->captures[2].offset == 48);

    s.reqs = NULL;
    s.req_count = s.conf_count = 0;
    gen = fx_gen(cx, &s);
    const Ty **types = ONE_NEW_N(cx->module->arena, const Ty *, 1);
    types[0] = ty_builtin(cx, "Int16");
    Substs *subs = ONE_NEW(cx->module->arena, Substs);
    subs->sig = gen;
    subs->types = types;
    p = (AbiContext){
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .generics = gen,
                                      .params = slots, .param_count = 1}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .erased_iso = true}),
        .capture_count = 1, .isolated_any = true, .subs = subs
    };
    b = abi_context(cx, &p);
    CHECK(b && b->fixed && b->isolation_offset == 16 && b->generics_offset == 32);
    CHECK(b->captures[0].kind == ABI_CAPTURE_VALUE && b->captures[0].type == types[0]);
    CHECK(b->captures[0].offset == 40 && b->size == 42);
}

void abi_test_contexts(OneCx *cx) {
    CHECK(!abi_context(cx, NULL) && !abi_context(cx, &(AbiContext){0}));
    fixed_contexts(cx);
    callable_contexts(cx);
    generic_contexts(cx);
    pack_contexts(cx);

    uint32_t count = 1025;
    IrSlotTy *slots = ONE_NEW_N(cx->arena, IrSlotTy, count);
    const Ty *byte = ty_builtin(cx, "Int8");
    for (uint32_t i = 0; i < count; ++i)
        slots[i] = (IrSlotTy){.ty = byte, .conv = IR_IN_TRIVIAL};
    slots[0].conv = IR_INDIRECT_ALIASABLE;
    AbiContext p = {
        .callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .params = slots, .param_count = count}),
        .closure = fx_sig(cx, &(IrSig){.rep = IR_REP_THICK, .noescape = true}),
        .capture_count = count, .on_stack = true
    };
    const AbiBox *b = abi_context(cx, &p);
    CHECK(b && b->count == count && b->captures[0].kind == ABI_CAPTURE_ALIAS);
    CHECK(b->captures[0].size == 8 && b->captures[count - 1].offset == 1047 && b->size == 1048);
    slots[0].conv = IR_INDIRECT_INOUT;
    p.callee = fx_sig(cx, &(IrSig){.rep = IR_REP_CLOSURE, .params = slots, .param_count = 1});
    p.capture_count = 1;
    CHECK(!abi_context(cx, &p));
}
