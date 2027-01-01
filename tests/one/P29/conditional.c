#include "../P27/ir_fixture.h"

/* Pair itself has two unconstrained parameters. Only its conformance to
 * Provider supplies the two tables needed by the generic callback. */
static IrFunc *callback(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *types[] = {ty_param(cx, 0, 0, false), ty_param(cx, 0, 1, false)};
    const Dcl *left = fx_decl(cx, DCL_PROTOCOL, "Left", 0, NULL);
    const Dcl *right = fx_decl(cx, DCL_PROTOCOL, "Right", 0, NULL);
    GenSig pair = {.params = (GenParam[2]){{0}}, .param_count = 2,
                   .depth_counts = &(uint32_t){2}, .depth_count = 1};
    const Dcl *decl = fx_decl(cx, DCL_STRUCT, "Pair", 0, fx_gen(cx, &pair));
    const Ty *value = ty_nominal(cx, decl, types, 2);
    const Ty *word = ty_builtin(cx, "Int64");
    GenReq reqs[] = {{.kind = GEN_CONFORMS, .subject = types[0], .proto = left},
                     {.kind = GEN_CONFORMS, .subject = types[1], .proto = right}};
    GenSig constrained = pair;
    constrained.reqs = reqs;
    constrained.req_count = constrained.conf_count = 2;
    IrSlotTy args[] = {{.ty = value, .conv = IR_INDIRECT_IN_GUARANTEED},
                       {.ty = word, .conv = IR_IN_TRIVIAL}};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = fx_gen(cx, &constrained),
        .params = args, .param_count = 2, .results = &(IrSlotTy){.ty = word, .conv = IR_OUT_TRIVIAL},
        .result_count = 1});
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == 6 && !plan->stack_size);
    for (uint32_t i = 0; i < 2; ++i) {
        const AbiArg *meta = &plan->args[2 + i], *table = &plan->args[4 + i];
        CHECK(meta->kind == ABI_ARG_METADATA && meta->type == types[i] && meta->spots->reg == 2 + i);
        CHECK(table->kind == ABI_ARG_WITNESS && table->conf && table->conf->proto == reqs[i].proto);
        CHECK(table->type == types[i] && table->spots->reg == 4 + i);
    }
    fx_conditions(decl, sig->generics);
    IrFunc *host = ONE_NEW(cx->arena, IrFunc);
    *host = (IrFunc){.module = m, .symbol = "conditional_host", .sig = sig, .generics = sig->generics,
                     .linkage = IR_EXTERNAL, .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = host;
    return host;
}

static void forward(IrModule *m, IrFunc *host, const Dcl *provider, bool spilled) {
    OneCx *cx = m->cx;
    uint32_t words = spilled ? 7 : 1;
    IrSlotTy params[8];
    for (uint32_t i = 0; i < words; ++i) params[i] = host->sig->params[1];
    params[words] = host->sig->params[0];
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_WITNESS, .witness_proto = provider,
        .generics = host->generics, .params = params, .param_count = words + 1,
        .results = host->sig->results, .result_count = 1});
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == words + 3 && plan->generic_count == 4);
    const AbiArg *self = &plan->args[words], *meta = self + 1, *table = self + 2;
    CHECK(self->kind == ABI_ARG_ADDRESS && self->spots->where == ABI_X && self->spots->reg == 20);
    CHECK(meta->kind == ABI_ARG_SELF_METADATA && meta->spots->where == ABI_X && meta->spots->reg == words);
    CHECK(table->kind == ABI_ARG_SELF_WITNESS && table->ir_index == UINT32_MAX);
    if (spilled) {
        CHECK(plan->stack_size == 16 && table->spots->where == ABI_STACK && table->spots->offset == 0);
    } else {
        CHECK(!plan->stack_size && table->spots->where == ABI_X && table->spots->reg == 2);
    }
    for (uint32_t i = 0; i < 2; ++i) {
        const AbiGeneric *type = &plan->generics[i], *condition = &plan->generics[2 + i];
        const GenReq *req = &sig->generics->reqs[i];
        CHECK(type->kind == ABI_ARG_METADATA && type->type == req->subject && type->arg == words + 1);
        CHECK(type->step_count == 1 && type->steps->kind == ABI_STEP_TYPE_ARG && type->steps->index == i);
        CHECK(type->steps->owner == params[words].ty->as.nominal.decl && !type->of_instance);
        CHECK(condition->kind == ABI_ARG_WITNESS && condition->type == req->subject && condition->proto == req->proto);
        CHECK(condition->arg == words + 2 && !condition->of_instance && condition->step_count == 1);
        CHECK(condition->steps->kind == ABI_STEP_COND_CONF && condition->steps->owner == provider);
        CHECK(condition->steps->index == i && condition->steps->subject == UINT32_MAX);
    }

    IrBlock *bb = function(m, spilled ? "conditional_stack" : "conditional_registers", sig);
    IrValue **p = bb->params.items;
    IrValue *answer = call(bb, host, (IrValue *[]){p[words], p[words - 1]});
    answer->def->at.subs = ty_substs_identity(cx, sig->generics);
    append(bb, IR_RETURN_OP, &answer, 1);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("CallLayout");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "CallLayout");
    IrModule m = {.cx = cx};
    const Dcl *provider = fx_decl(cx, DCL_PROTOCOL, "Provider", 0, NULL);
    IrFunc *host = callback(&m);
    forward(&m, host, provider, false);
    forward(&m, host, provider, true);

    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; ok && i < m.funcs.count; ++i) {
        ok = em_function(em, m.funcs.items[i]);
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
