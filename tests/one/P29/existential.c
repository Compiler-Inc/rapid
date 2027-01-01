#include "../P27/ir_fixture.h"

/* An ordinary protocol composition and an actor carry their class
 * bounds in the declarations. No explicit AnyObject appears in the type. */
static void relay(IrModule *m, const char *symbol, const char *callee,
                  const char *first, const char *second, unsigned words) {
    OneCx *cx = m->cx;
    const Dcl **protos = ONE_NEW_N(cx->arena, const Dcl *, 2);
    protos[0] = fx_decl(cx, DCL_PROTOCOL, first, 0, NULL);
    if (second) protos[1] = fx_decl(cx, DCL_PROTOCOL, second, 0, NULL);
    Ty t = {.kind = TY_EXIST, .as.exist = {.protos = protos, .proto_count = second ? 2 : 1}};
    TlInfo layout = fx_fixed(words * 8, 8);
    layout.is.trivial = false;
    const Ty *payload = fx_type(cx, t, layout);
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy params[] = {{.ty = payload, .conv = IR_IN_GUARANTEED}, {.ty = word, .conv = IR_IN_TRIVIAL}};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = fx_sig(cx, &(IrSig){
        .rep = IR_REP_THIN, .params = params, .param_count = 2, .results = &result, .result_count = 1
    });
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == 2 && !plan->stack_size);
    CHECK(plan->args[0].kind == ABI_ARG_VALUE && plan->args[0].count == words);
    for (unsigned j = 0; j < words; ++j) {
        const AbiSpot *p = plan->args[0].spots + j;
        CHECK(p->where == ABI_X && p->reg == j);
    }
    CHECK(plan->args[1].spots->where == ABI_X && plan->args[1].spots->reg == words);
    IrBlock *bb = function(m, symbol, sig);
    bb->params.items[0]->own = IR_GUARANTEED;
    IrFunc *target = ONE_NEW(cx->arena, IrFunc);
    *target = (IrFunc){.module = m, .symbol = callee, .sig = sig, .linkage = IR_EXTERNAL,
                       .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = target;
    IrValue *v = call(bb, target, bb->params.items);
    append(bb, IR_RETURN_OP, &v, 1);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("Existentials");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Existentials");
    IrModule m = {.cx = cx};
    relay(&m, "count_relay", "count_host", "Countable", NULL, 2);
    relay(&m, "mixed_relay", "mixed_host", "Countable", "Other", 3);
    relay(&m, "error_relay", "error_host", "Error", NULL, 1);
    relay(&m, "actor_relay", "actor_host", "Actor", NULL, 2);

    /* An opaque container remains indirect even with a known byte count. */
    TlInfo storage = fx_fixed(40, 8);
    storage.is.trivial = false;
    storage.is.address_only = true;
    const Ty *opaque = fx_type(cx, (Ty){.kind = TY_EXIST}, storage);
    const AbiPiece *pieces;
    uint32_t count;
    CHECK(!abi_explode(cx, opaque, NULL, &pieces, &count) && !pieces && !count);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL;
    for (uint32_t j = 0; ok && j < m.funcs.count; ++j) {
        ok = em_function(em, m.funcs.items[j]);
        arena_reset(cx->scratch);
    }
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
