#include "../P27/ir_fixture.h"

static IrValue *invoke(IrBlock *bb, const Dcl *requirement, const Ty *fn,
                       const Substs *subs, IrValue *input) {
    IrValue *self = bb->params.items[0];
    const IrSig *sig = fn->as.lfunc;
    CHECK(subs->confs[0]->kind == CONF_ABSTRACT && subs->confs[0]->type == self->ty);
    CHECK(subs->confs[0]->proto == requirement->parent && sig->witness_proto == requirement->parent);
    IrInst *ref = append(bb, IR_WITNESS_METHOD_OP, NULL, 0);
    ref->at = (IrAttrs){.ty = self->ty, .decl = requirement, .sig = sig,
                        .confs = subs->confs, .conf_count = 1};
    IrValue *args[] = {value(bb, fn, ref), input, self};
    IrInst *apply = append(bb, IR_APPLY_OP, args, 3);
    apply->at.subs = subs;
    return value(bb, sig->results[0].ty, apply);
}

static IrFunc *witness_calls(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *t = ty_param(cx, 0, 0, false);
    const Ty *word = ty_builtin(cx, "Int64");
    Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "Transform", 0, NULL);
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = proto}, .req_count = 1, .conf_count = 1
    });
    /* The two overloads share a base name and signature. Only the declaration
     * distinguishes transform(left:) from transform(right:). */
    Dcl *left = fx_decl(cx, DCL_FUNC, "transform", 0, gen);
    Dcl *right = fx_decl(cx, DCL_FUNC, "transform", 0, gen);
    left->parent = right->parent = proto;
    DclReq *requirements = ONE_NEW_N(cx->module->arena, DclReq, 2);
    requirements[0] = (DclReq){.kind = DCL_REQ_FUNC, .decl = left};
    requirements[1] = (DclReq){.kind = DCL_REQ_FUNC, .decl = right, .has_default = true};
    fx_requirements(proto, requirements, 2);

    IrSlotTy self = {.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED};
    IrSlotTy arg = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSig *outer = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = (IrSlotTy[]){self, arg}, .param_count = 2, .results = &result, .result_count = 1});
    const IrSig *method = fx_sig(cx, &(IrSig){.rep = IR_REP_WITNESS, .generics = gen, .witness_proto = proto,
        .params = (IrSlotTy[]){arg, self}, .param_count = 2, .results = &result, .result_count = 1});
    const Substs *subs = ty_substs_identity(cx, gen);
    const AbiCall *plan = abi_call_with(cx, method, subs, gen);
    CHECK(plan && plan->arg_count == 4 && !plan->stack_size);
    CHECK(plan->args[0].spots->reg == 0 && plan->args[1].spots->reg == 20);
    CHECK(plan->args[2].kind == ABI_ARG_SELF_METADATA && plan->args[2].spots->reg == 1);
    CHECK(plan->args[3].kind == ABI_ARG_SELF_WITNESS && plan->args[3].spots->reg == 2);
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = method},
                           fx_fixed(8, 8));
    IrBlock *bb = function(m, "witness_apply", outer);
    bb->func->generics = gen;
    bb->params.items[0]->is_addr = true;
    IrValue *first = invoke(bb, right, fn, subs, bb->params.items[1]);
    IrValue *last = invoke(bb, left, fn, subs, first);
    append(bb, IR_RETURN_OP, &last, 1);
    return bb->func;
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("WitnessCalls");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "WitnessCalls");
    IrModule m = {.cx = cx};
    IrFunc *f = witness_calls(&m);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em && em_function(em, f);
    arena_reset(cx->scratch);
    ok = ok && em_finish(em);
    if (ok) {
        /* Both calls go through the table supplied by the caller. */
        const MeSec *text = &cg->me.secs[cg->secs.text];
        unsigned calls = 0;
        for (size_t i = 0; i + 4 <= text->len; i += 4) {
            uint32_t op;
            memcpy(&op, text->data + i, sizeof op);
            if ((op & 0xfffffc1fu) == 0xd63f0000u) ++calls; /* blr */
        }
        CHECK(calls == 2 && text->nrels == 0);
        ok = cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    }
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
