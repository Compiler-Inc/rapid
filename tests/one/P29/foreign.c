#include "../P27/ir_fixture.h"

typedef struct {
    const Ty *ty;
    AbiForeignSlot source;
} Slot;

static Slot scalar(OneCx *cx, const char *name, AbiForeignKind kind) {
    return (Slot){.ty = ty_builtin(cx, name), .source = {.kind = kind}};
}

static Slot record(OneCx *cx, const char *name, uint32_t size) {
    Dcl *d = fx_decl(cx, DCL_STRUCT, name, 0, NULL);
    return (Slot){.ty = fx_record(cx, d, NULL, 0, NULL, NULL, 0, size, 8),
                  .source = {.kind = ABI_F_RECORD}};
}

/* A nonzero fixed count marks the boundary of a variadic declaration. */
static const IrSig *signature(OneCx *cx, Slot result, const Slot *args, uint32_t count, uint32_t fixed) {
    IrSlotTy *params = ONE_NEW_N(cx->arena, IrSlotTy, count);
    AbiForeignSlot *sources = ONE_NEW_N(cx->arena, AbiForeignSlot, count);
    for (uint32_t i = 0; i < count; ++i) {
        params[i] = (IrSlotTy){.ty = args[i].ty, .conv = IR_IN_TRIVIAL};
        sources[i] = args[i].source;
    }
    IrSlotTy output = {.ty = result.ty, .conv = IR_OUT_TRIVIAL};
    AbiForeign foreign = {.params = sources, .result = result.source,
                          .variadic = fixed != 0, .fixed_args = fixed};
    return fx_sig(cx, &(IrSig){.rep = IR_REP_C, .params = params, .param_count = count,
                               .results = &output, .result_count = 1, .foreign = &foreign});
}

static IrFunc *external(IrModule *m, const char *name, const IrSig *sig) {
    IrFunc *f = ONE_NEW(m->cx->arena, IrFunc);
    *f = (IrFunc){.module = m, .symbol = name, .sig = sig, .id = m->funcs.count,
                  .is_declaration = true, .linkage = IR_EXTERNAL, .stage = IR_CANONICAL};
    *ONE_PUSH(m->cx->arena, &m->funcs) = f;
    return f;
}

static const Ty *function_pointer(OneCx *cx, const IrSig *sig) {
    return fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig}, fx_fixed(8, 8));
}

static void return_value(IrBlock *bb, IrValue *result) {
    append(bb, IR_RETURN_OP, &result, 1);
}

static void narrow(IrModule *m, Slot word) {
    OneCx *cx = m->cx;
    Slot i8 = scalar(cx, "Int8", ABI_F_SIGNED), u8 = scalar(cx, "Int8", ABI_F_UNSIGNED);
    Slot i16 = scalar(cx, "Int16", ABI_F_SIGNED), u16 = scalar(cx, "Int16", ABI_F_UNSIGNED);
    Slot args[] = {i8, u8, i16, u16, word, word, word, word, i8, u8, i16, u16};
    const IrSig *sig = signature(cx, i8, args, 12, 0);
    IrFunc *host = external(m, "host_narrow", sig);
    IrBlock *inner = function(m, "narrow_inner", sig);
    inner->func->linkage = IR_HIDDEN;
    return_value(inner, call(inner, host, inner->params.items));
    IrBlock *outer = function(m, "probe_narrow", sig);
    /* Exchange both groups of four narrow arguments across the stack boundary. */
    IrValue **p = outer->params.items;
    IrValue *in[] = {p[8], p[9], p[10], p[11], p[4], p[5], p[6], p[7], p[0], p[1], p[2], p[3]};
    return_value(outer, call(outer, inner->func, in));

    const IrSig *callback = signature(cx, i16, (Slot[]){i8, u16}, 2, 0);
    Slot inputs[] = {{.ty = function_pointer(cx, callback)}, i8, u16};
    IrBlock *invoke = function(m, "probe_callback", signature(cx, i16, inputs, 3, 0));
    IrInst *apply = append(invoke, IR_APPLY_OP, invoke->params.items, 3);
    return_value(invoke, value(invoke, i16.ty, apply));
}

static void aggregates(IrModule *m, Slot word) {
    OneCx *cx = m->cx;
    Slot pair = record(cx, "Pair", 16);
    Slot args[] = {pair, word, word, word, word, word, word, word, word};
    IrBlock *small = function(m, "probe_pair", signature(cx, pair, args, 9, 0));
    /* A two-word record cannot be split between x7 and the stack. */
    Slot shifted[] = {word, word, word, word, word, word, word, pair, word};
    IrFunc *host = external(m, "host_pair", signature(cx, pair, shifted, 9, 0));
    IrValue **p = small->params.items;
    IrValue *in[] = {p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[0], p[8]};
    return_value(small, call(small, host, in));

    /* Two by-value arguments from one source need distinct temporary storage.
     * Their pointers arrive in x7 and on the stack. The return uses x8. */
    Slot big = record(cx, "Big", 24);
    Slot input[] = {word, word, word, word, word, word, word, big, word};
    IrBlock *large = function(m, "probe_big", signature(cx, big, input, 9, 0));
    Slot output[] = {word, word, word, word, word, word, word, big, big, word};
    IrFunc *copies = external(m, "host_big", signature(cx, big, output, 10, 0));
    const AbiCall *plan = abi_call(cx, copies->sig);
    CHECK(plan && plan->results.indirect && plan->arg_count == 11);
    CHECK(plan->args[0].spots[0].where == ABI_X && plan->args[0].spots[0].reg == 8);
    CHECK(plan->args[8].temporary && plan->args[9].temporary && plan->args[9].spots[0].where == ABI_STACK);
    p = large->params.items;
    IrValue *twice[] = {p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[7], p[8]};
    return_value(large, call(large, copies, twice));
}

static void homogeneous(IrModule *m, Slot word, Slot real) {
    OneCx *cx = m->cx;
    AbiPiece lanes[3];
    for (unsigned i = 0; i < 3; ++i)
        lanes[i] = (AbiPiece){.cls = ABI_FLOAT, .offset = 8 * i, .width = 8, .size = 8};
    Slot trio = record(cx, "Trio", 24);
    trio.source = (AbiForeignSlot){.kind = ABI_F_HOMOGENEOUS, .members = lanes, .member_count = 3};
    Slot args[] = {trio, real, real, real, real, real, real, real, real, word};
    IrBlock *bb = function(m, "probe_hfa", signature(cx, trio, args, 10, 0));
    Slot shifted[] = {real, real, real, real, real, real, real, trio, real, word};
    IrFunc *host = external(m, "host_hfa", signature(cx, trio, shifted, 10, 0));
    IrValue **p = bb->params.items;
    IrValue *in[] = {p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[0], p[8], p[9]};
    return_value(bb, call(bb, host, in));
}

static void variadic(IrModule *m, Slot word, Slot real) {
    OneCx *cx = m->cx;
    Slot integer = scalar(cx, "Int32", ABI_F_SIGNED);
    Slot args[] = {word, real, integer, real, integer, word, real};
    IrBlock *bb = function(m, "probe_variadic", signature(cx, word, args, 7, 0));
    /* Only the fixed arguments belong to the declaration. The call records
     * the promoted tail, whose members start at eight-byte stack offsets. */
    const IrSig *decl = signature(cx, word, args, 2, 2);
    IrInst *ref = append(bb, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = external(m, "host_variadic", decl);
    IrValue *in[8] = {value(bb, function_pointer(cx, decl), ref)};
    for (uint32_t i = 0; i < 7; ++i) in[i + 1] = bb->params.items[i];
    IrInst *apply = append(bb, IR_APPLY_OP, in, 8);
    apply->at.sig = signature(cx, word, args, 7, 2);
    return_value(bb, value(bb, word.ty, apply));
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) {
        fprintf(stderr, "usage: foreign --native-only output.o\n");
        return 2;
    }
    OneCx *cx = one_test_cx("Foreign");
    IrModule ir = {.cx = cx};
    Slot word = scalar(cx, "Int64", ABI_F_UNSIGNED), real = scalar(cx, "FPIEEE64", ABI_F_AUTO);
    narrow(&ir, word);
    aggregates(&ir, word);
    homogeneous(&ir, word, real);
    variadic(&ir, word, real);

    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cg);
    cg_mod_init(cg, "Foreign");
    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; ok && i < ir.funcs.count; ++i) ok = em_function(em, ir.funcs.items[i]);
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
