#include "../P27/ir_fixture.h"

/* Prefix contributes a stored property and an allocating initializer
 * before Root adds its type argument and protocol witness. */
static const RtDecl module = {.kind = RT_DECL_MODULE, .name = "CallLayout", .access = RT_ACCESS_PUBLIC};
static const RtDecl token = {.kind = RT_DECL_CLASS, .origin = RT_ORIGIN_MODULE, .access = RT_ACCESS_PUBLIC,
                             .parent = &module, .name = "Token", .is_final = true};
static const RtType token_type = {.kind = RT_TY_NOMINAL, .decl = &token};
static const RtField field = {.name = "token", .type = &token_type};
static const RtMethod initializer = {.kind = RT_M_INIT, .symbol = "_$s10CallLayout6PrefixCACycfC",
                                     .descriptor = "_$s10CallLayout6PrefixCACycfCTq"};
static const RtDecl prefix = {.kind = RT_DECL_CLASS, .origin = RT_ORIGIN_MODULE, .access = RT_ACCESS_OPEN,
    .parent = &module, .name = "Prefix", .fields = &field, .nfields = 1, .methods = &initializer, .nmethods = 1};
static const RtType parent = {.kind = RT_TY_NOMINAL, .decl = &prefix};
static const RtDecl check = {.kind = RT_DECL_PROTOCOL, .origin = RT_ORIGIN_MODULE, .access = RT_ACCESS_PUBLIC,
                             .parent = &module, .name = "Check"};
static const RtType parameter = {.kind = RT_TY_PARAM, .depth = 0, .index = 0};
static const RtRequirement bound = {.kind = RT_REQ_CONFORMS, .subject = &parameter, .proto = &check};
static const unsigned arity = 1;
static const RtDecl root = {.kind = RT_DECL_CLASS, .origin = RT_ORIGIN_MODULE, .access = RT_ACCESS_OPEN,
    .parent = &module, .name = "Root", .superclass = &parent,
    .sig = {.params_per_depth = &arity, .ndepths = 1, .reqs = &bound, .nreqs = 1}};

static const Dcl *module_decl, *prefix_decl, *root_decl, *check_decl;

const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d) {
    (void)cx;
    if (d == root_decl) return &root;
    if (d == prefix_decl) return &prefix;
    if (d == check_decl) return &check;
    return d == module_decl ? &module : NULL;
}

static IrFunc *callback(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *t = ty_param(cx, 0, 0, false);
    module_decl = fx_decl(cx, DCL_MODULE, module.name, 0, NULL);
    Dcl *base = fx_decl(cx, DCL_CLASS, prefix.name, 0, NULL);
    Dcl *proto = fx_decl(cx, DCL_PROTOCOL, check.name, 0, NULL);
    const GenSig *gen = fx_gen(cx, &(GenSig){.params = &(GenParam){0}, .param_count = 1,
        .depth_counts = &(uint32_t){1}, .depth_count = 1, .req_count = 1, .conf_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = proto}});
    Dcl *cls = fx_decl(cx, DCL_CLASS, root.name, 0, gen);
    cls->parent = base->parent = proto->parent = module_decl;
    cls->access = base->access = DCL_OPEN;
    proto->access = DCL_PUBLIC;
    fx_bound(cls, ty_nominal(cx, base, NULL, 0));
    root_decl = cls;
    prefix_decl = base;
    check_decl = proto;

    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = &(IrSlotTy){.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED}, .param_count = 1,
        .results = &(IrSlotTy){.ty = ty_builtin(cx, "Int64"), .conv = IR_OUT_TRIVIAL}, .result_count = 1});
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == 3 && plan->args[0].kind == ABI_ARG_ADDRESS);
    CHECK(plan->args[1].kind == ABI_ARG_METADATA && plan->args[1].type == t);
    CHECK(plan->args[2].kind == ABI_ARG_WITNESS && plan->args[2].conf && plan->args[2].conf->proto == proto);
    for (uint32_t i = 0; i < plan->arg_count; ++i)
        CHECK(plan->args[i].spots->where == ABI_X && plan->args[i].spots->reg == i);
    IrFunc *host = ONE_NEW(cx->arena, IrFunc);
    *host = (IrFunc){.module = m, .symbol = "class_key_host", .linkage = IR_EXTERNAL,
                     .is_declaration = true, .sig = sig, .generics = gen, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = host;
    return host;
}

static void forward(IrModule *m, IrFunc *host, bool metatype) {
    OneCx *cx = m->cx;
    const Ty *t = host->sig->params[0].ty;
    const Ty *object = ty_nominal(cx, root_decl, &t, 1);
    IrSlotTy source = {.ty = metatype ? fx_meta(cx, object, TY_META_THICK) : object,
                       .conv = metatype ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = host->generics,
        .params = (IrSlotTy[]){source, host->sig->params[0]}, .param_count = 2,
        .results = host->sig->results, .result_count = 1});
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == 2 && plan->generic_count == 2);
    CHECK(plan->args[0].kind == ABI_ARG_VALUE && plan->args[1].kind == ABI_ARG_ADDRESS);
    for (uint32_t i = 0; i < 2; ++i) {
        CHECK(plan->args[i].spots->where == ABI_X && plan->args[i].spots->reg == i);
        const AbiGeneric *key = &plan->generics[i];
        CHECK(key->kind == (i ? ABI_ARG_WITNESS : ABI_ARG_METADATA) && key->type == t);
        CHECK(key->proto == (i ? check_decl : NULL) && key->arg == 0 && key->of_instance == !metatype);
        CHECK(key->step_count == 1 && key->steps && key->steps->owner == root_decl && key->steps->index == i);
        CHECK(key->steps->kind == (i ? ABI_STEP_CONF_ARG : ABI_STEP_TYPE_ARG));
    }
    IrBlock *bb = function(m, metatype ? "class_key_metatype" : "class_key_object", sig);
    if (!metatype) bb->params.items[0]->own = IR_GUARANTEED;
    IrValue *result = call(bb, host, &bb->params.items[1]);
    result->def->at.subs = ty_substs_identity(cx, sig->generics);
    append(bb, IR_RETURN_OP, &result, 1);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx(module.name);
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, module.name);
    IrModule m = {.cx = cx};
    IrFunc *host = callback(&m);
    forward(&m, host, false);
    forward(&m, host, true);

    EmModule *em = em_module_new(cx, &m, cg);
    CHECK(em && em->rt && rt_key_arguments(&root.sig) == 2);
    const RtClassMembers *base = rt_class_members(em->rt, &prefix);
    const RtClassMembers *layout = rt_class_members(em->rt, &root);
    CHECK(base && base->fixed && base->end > base->generic_args);
    CHECK(layout && layout->fixed && layout->generic_args == base->end);
    bool ok = true;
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
