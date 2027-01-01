#include "../P27/ir_fixture.h"

static IrSlotTy block_argument(OneCx *cx, IrSig invoke) {
    invoke.rep = IR_REP_BLOCK;
    Ty block_type = {.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = fx_sig(cx, &invoke)};
    TlInfo info = fx_fixed(8, 8);
    info.is.trivial = false;
    info.is.single_ref = true;
    return (IrSlotTy){.ty = fx_type(cx, block_type, info), .conv = IR_IN_GUARANTEED};
}

static IrBlock *wrapper(IrModule *m, const char *name, IrSig sig) {
    sig.rep = IR_REP_C;
    IrBlock *bb = function(m, name, fx_sig(m->cx, &sig));
    for (uint32_t j = 0; j < sig.param_count; ++j)
        if (sig.params[j].conv == IR_IN_GUARANTEED) bb->params.items[j]->own = IR_GUARANTEED;
    return bb;
}

static IrValue *invoke(IrBlock *bb, IrValue **args) {
    const IrSig *sig = args[0]->ty->as.lfunc;
    IrInst *apply = append(bb, IR_APPLY_OP, args, 1 + sig->param_count);
    return value(bb, sig->results[0].ty, apply);
}

/* Reuse the first block after a call through a different capture context. */
static void chain(IrModule *m, IrSlotTy word, IrSlotTy real) {
    IrSlotTy out = {.ty = word.ty, .conv = IR_OUT_TRIVIAL};
    IrSlotTy transform = block_argument(m->cx, (IrSig){
        .params = (IrSlotTy[]){word, real}, .param_count = 2, .results = &out, .result_count = 1});
    IrBlock *bb = wrapper(m, "probe_block_chain", (IrSig){
        .params = (IrSlotTy[]){transform, transform, word, real}, .param_count = 4,
        .results = &out, .result_count = 1});
    IrValue **p = bb->params.items;
    IrValue *a = invoke(bb, (IrValue *[]){p[0], p[2], p[3]});
    IrValue *b = invoke(bb, (IrValue *[]){p[1], a, p[3]});
    IrValue *c = invoke(bb, (IrValue *[]){p[0], b, p[3]});
    append(bb, IR_RETURN_OP, &c, 1);
}

/* The block arrives on the stack. Passing it in x0 pushes the by-value
 * record from x7 to the stack while both results use x8. */
static void record(IrModule *m, IrSlotTy word, IrSlotTy real) {
    OneCx *cx = m->cx;
    Dcl *d = fx_decl(cx, DCL_STRUCT, "Big", 0, NULL);
    const Ty *big = fx_record(cx, d, NULL, 0, NULL, NULL, 0, 24, 8);
    IrSlotTy input = {.ty = big, .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = big, .conv = IR_OUT_TRIVIAL};
    AbiForeignSlot slots[11] = {[7] = {.kind = ABI_F_RECORD}};
    AbiForeign source = {.params = slots, .result = {.kind = ABI_F_RECORD}};
    IrSlotTy fold = block_argument(cx, (IrSig){
        .params = (IrSlotTy[]){word, word, word, word, word, word, word, input, word, real},
        .param_count = 10, .results = &result, .result_count = 1, .foreign = &source});
    IrBlock *bb = wrapper(m, "probe_block_record", (IrSig){
        .params = (IrSlotTy[]){word, word, word, word, word, word, word, input, fold, word, real},
        .param_count = 11, .results = &result, .result_count = 1, .foreign = &source});
    const AbiCall *entry = abi_call(cx, bb->func->sig);
    CHECK(entry && entry->results.indirect && entry->arg_count == 12);
    CHECK(entry->args[8].temporary && entry->args[8].spots->reg == 7);
    CHECK(entry->args[9].spots->where == ABI_STACK && entry->args[9].spots->offset == 0);
    const AbiCall *plan = abi_call(cx, fold.ty->as.lfunc);
    CHECK(plan && plan->results.indirect && plan->arg_count == 12 && plan->stack_size == 16);
    const AbiArg *a = plan->args;
    CHECK(a[0].kind == ABI_ARG_RESULT_ADDRESS && a[0].spots->where == ABI_X && a[0].spots->reg == 8);
    CHECK(a[1].kind == ABI_ARG_BLOCK && a[1].spots->where == ABI_X && a[1].spots->reg == 0);
    CHECK(a[9].temporary && a[9].spots->where == ABI_STACK && a[9].spots->offset == 0);
    CHECK(a[10].spots->where == ABI_STACK && a[10].spots->offset == 8);
    CHECK(a[11].spots->where == ABI_D && a[11].spots->reg == 0);
    IrValue **p = bb->params.items;
    IrValue *args[] = {p[8], p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[9], p[10]};
    IrValue *r = invoke(bb, args);
    append(bb, IR_RETURN_OP, &r, 1);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("BlockCalls");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "BlockCalls");
    IrModule m = {.cx = cx};
    IrSlotTy word = {.ty = ty_builtin(cx, "Int64"), .conv = IR_IN_TRIVIAL};
    IrSlotTy real = {.ty = ty_builtin(cx, "FPIEEE64"), .conv = IR_IN_TRIVIAL};
    chain(&m, word, real);
    record(&m, word, real);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; ok && i < m.funcs.count; ++i) ok = em_function(em, m.funcs.items[i]);
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
