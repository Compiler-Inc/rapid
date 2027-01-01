#include "fixture.h"

static const char *printed(OneCx *cx, const AbiCall *call) {
    CHECK(call);
    OneText text = {.arena = cx->arena};
    abi_print(&text, call);
    CHECK(text.count && text.count == strlen(text.items) && text.items[text.count - 1] == '\n');
    return text.items;
}

static const char *plan_text(OneCx *cx, IrSig sig) {
    return printed(cx, abi_call(cx, fx_sig(cx, &sig)));
}

static void layout_text(OneCx *cx, const Ty *word) {
    IrSlotTy params[] = {{.ty = word, .conv = IR_IN_TRIVIAL},
                         {.ty = ty_builtin(cx, "FPIEEE32"), .conv = IR_IN_TRIVIAL}};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THIN, .params = params, .param_count = 2,
                 .results = &result, .result_count = 1};
    const char *text = plan_text(cx, sig);
    CHECK(!strcmp(text,
        "abi @thin (@trivial Builtin.Int64, @trivial Builtin.FPIEEE32) -> (@trivial Builtin.Int64)\n"
        "stack=0 convention=swift tail=none discriminator=0\n"
        "arg[0] ir[0] value param[0] Builtin.Int64 pieces=1\n"
        "  piece[0] word offset=0 size=8 width=8 at x0\n"
        "arg[1] ir[1] value param[1] Builtin.FPIEEE32 pieces=1\n"
        "  piece[0] float offset=0 size=4 width=4 at s0\n"
        "results direct size=8 align=8 slots=1 pieces=1\n"
        "  slot[0] offset=0 size=8 align=8 first=0 count=1\n"
        "  piece[0] word offset=0 size=8 width=8 at x0\n"));
    CHECK(!strcmp(text, plan_text(cx, sig)));

    IrSlotTy many[10];
    for (unsigned i = 0; i < 10; ++i) many[i] = params[0];
    many[0].ty = ty_builtin(cx, "Int128");
    many[1].ty = ty_builtin(cx, "Int1");
    text = plan_text(cx, (IrSig){.rep = IR_REP_THIN, .params = many, .param_count = 10});
    CHECK(strstr(text, "pair offset=0 size=16 width=16 at x0:x1"));
    CHECK(strstr(text, "bits=1 at x2") && strstr(text, "stack=32 "));
    CHECK(strstr(text, "at [sp+0]") && strstr(text, "at [sp+16]"));

    const Dcl *d = fx_decl(cx, DCL_STRUCT, "Wide", 0, NULL);
    const Ty *fields[] = {word, word, word, word, word};
    const uint32_t offsets[] = {0, 8, 16, 24, 32};
    const Ty *wide = fx_record(cx, d, NULL, 0, fields, offsets, 5, 40, 8);
    params[0] = (IrSlotTy){.ty = wide, .conv = IR_INDIRECT_IN};
    params[1] = (IrSlotTy){.ty = wide, .conv = IR_IN_TRIVIAL};
    result.ty = wide;
    text = plan_text(cx, sig);
    CHECK(strstr(text, "hidden result-address") && strstr(text, "at x8\n"));
    CHECK(strstr(text, "ir[0] address param[0] Wide") && strstr(text, "ir[1] address param[1] temporary Wide"));
    CHECK(strstr(text, "results indirect size=40") && strstr(text, "at memory\n"));
    result.conv = IR_INDIRECT_OUT;
    text = plan_text(cx, sig);
    CHECK(strstr(text, "ir[0] address result[0] Wide") && strstr(text, "ir[1] address param[0] Wide"));

    const Ty *byte = ty_builtin(cx, "Int8");
    IrSlotTy fixed[] = {{.ty = byte, .conv = IR_IN_TRIVIAL}, {.ty = byte, .conv = IR_IN_TRIVIAL},
                        {.ty = word, .conv = IR_IN_TRIVIAL}};
    AbiForeignSlot hints[] = {{.kind = ABI_F_SIGNED}, {.kind = ABI_F_UNSIGNED}, {.kind = ABI_F_AUTO}};
    AbiForeign foreign = {.params = hints, .variadic = true, .fixed_args = 2};
    text = plan_text(cx, (IrSig){.rep = IR_REP_C, .foreign = &foreign, .params = fixed, .param_count = 3});
    CHECK(strstr(text, "@c variadic(fixed=2)") && strstr(text, "stack=16 convention=c"));
    CHECK(strstr(text, "sext at x0") && strstr(text, "zext at x1") && strstr(text, "at [sp+0]"));
}

static void effects_text(OneCx *cx, const Ty *word) {
    IrSlotTy error = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THIN, .async = true, .error = &error};
    const char *text = plan_text(cx, sig);
    CHECK(strstr(text, "async throws(@trivial Builtin.Int64)") && strstr(text, "hidden async-context"));
    CHECK(strstr(text, "status=nonzero at x20\nerror direct size=8"));
    CHECK(strstr(text, "resume context=x22 continuation=[x22+8] source=async-descriptor"));
    sig.async = false;
    error.conv = IR_INDIRECT_OUT;
    text = plan_text(cx, sig);
    CHECK(strstr(text, "ir[0] error-address error[0]") && strstr(text, "status=nonzero at x21"));
    text = plan_text(cx, (IrSig){.rep = IR_REP_THIN, .coro = IR_CORO_YIELD_ONCE,
                                 .yields = &(IrSlotTy){.ty = word, .conv = IR_INDIRECT_INOUT}, .yield_count = 1});
    CHECK(strstr(text, "hidden coroutine-buffer") && strstr(text, "yields direct"));
    CHECK(strstr(text, "resume context=x0 continuation=x0 source=fixed size=32 align=8") &&
          strstr(text, "at x1\n"));
}

static void generic_text(OneCx *cx, const Ty *word) {
    const Ty *t = ty_param(cx, 0, 0, false);
    Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "Readable", 0, NULL);
    const GenSig *g = fx_gen(cx, &(GenSig){
        .depth_counts = &(uint32_t){1}, .depth_count = 1, .params = &(GenParam){0}, .param_count = 1,
        .reqs = &(GenReq){.subject = t, .proto = proto}, .req_count = 1, .conf_count = 1
    });
    Dcl *node = fx_decl(cx, DCL_CLASS, "Node", 0, g);
    const Ty *bound = ty_nominal(cx, node, &t, 1);
    IrSlotTy param = {.ty = bound, .conv = IR_IN_GUARANTEED};
    IrSig sig = {.rep = IR_REP_THIN, .generics = g, .params = &param, .param_count = 1};
    const char *text = plan_text(cx, sig);
    CHECK(strstr(text, "<$0_0 where $0_0: Readable>") && strstr(text, "type t0 = Node<$0_0>"));
    CHECK(strstr(text, "key[0] metadata param[0] $0_0 <- arg[0].metadata -> type-arg(Node, 0)"));
    CHECK(strstr(text, "key[1] witness requirement[0] $0_0: Readable <- arg[0].metadata -> conf-arg(Node, 1)"));

    param = (IrSlotTy){.ty = t, .conv = IR_INDIRECT_IN};
    const Ty *actual = ty_nominal(cx, node, &word, 1);
    const Substs *subs = ty_nominal_substs(cx, actual, NULL);
    text = printed(cx, abi_call_with(cx, fx_sig(cx, &sig), subs, NULL));
    CHECK(strstr(text, "applied @thin (@in Builtin.Int64)") &&
          strstr(text, "hidden metadata key[0] Builtin.Int64"));
    CHECK(strstr(text, "hidden witness key[1] Builtin.Int64: Readable"));
}

void abi_test_printing(OneCx *cx) {
    OneText text = {.arena = cx->arena};
    abi_print(&text, NULL);
    CHECK(!strcmp(text.items, "abi unavailable\n"));
    const Ty *word = ty_builtin(cx, "Int64");
    layout_text(cx, word);
    effects_text(cx, word);
    generic_text(cx, word);

    /* The type graph is linear despite the repeated element at every depth. */
    const Ty *tree = word;
    for (unsigned i = 0; i < 128; ++i) {
        TyElem *elems = ONE_NEW_N(cx->module->arena, TyElem, 2);
        elems[0].type = elems[1].type = tree;
        tree = fx_type(cx, (Ty){.kind = TY_TUPLE, .as.tuple = {elems, 2}}, fx_fixed(8, 8));
    }
    IrSlotTy arg = {.ty = tree, .conv = IR_INDIRECT_IN_GUARANTEED};
    const char *dump = plan_text(cx, (IrSig){.rep = IR_REP_THIN, .params = &arg, .param_count = 1});
    CHECK(strstr(dump, "type t0 = (t1, t1)\n") && strstr(dump, "type t127 = (Builtin.Int64, Builtin.Int64)\n"));
    CHECK(strlen(dump) < 8192);
}
