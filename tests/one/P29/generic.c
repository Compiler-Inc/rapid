#include "../P27/ir_fixture.h"

/* Reverse the two substitutions as well as the values. Merely preserving
 * the incoming hidden registers cannot satisfy the caller. */
static void pair(IrModule *m, const Dcl *proto, bool spilled) {
    OneCx *cx = m->cx;
    Arena *a = cx->arena;
    const Ty *t = ty_param(cx, 0, 0, false), *u = ty_param(cx, 0, 1, false);
    const Ty *word = ty_builtin(cx, "Int64");
    GenReq reqs[] = {{.kind = GEN_CONFORMS, .subject = t, .proto = proto},
                     {.kind = GEN_CONFORMS, .subject = u, .proto = proto}};
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = (GenParam[2]){{0}}, .param_count = 2, .depth_counts = &(uint32_t){2}, .depth_count = 1,
        .reqs = reqs, .req_count = 2, .conf_count = 2
    });
    IrSlotTy params[9] = {{.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED},
                          {.ty = u, .conv = IR_INDIRECT_IN_GUARANTEED}};
    for (unsigned j = 2; j < 9; ++j) params[j] = (IrSlotTy){.ty = word, .conv = IR_IN_TRIVIAL};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = params, .param_count = spilled ? 9 : 2,
        .results = &(IrSlotTy){.ty = word, .conv = IR_OUT_TRIVIAL}, .result_count = 1});
    IrBlock *entry = function(m, spilled ? "pair_stack" : "pair_registers", sig);
    IrFunc *host = ONE_NEW(a, IrFunc);
    *host = (IrFunc){.module = m, .symbol = spilled ? "stack_host" : "register_host",
                     .sig = sig, .linkage = IR_EXTERNAL, .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(a, &m->funcs) = host;
    IrValue **args = ONE_NEW_N(a, IrValue *, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; ++i)
        args[i] = entry->params.items[i < 2 ? 1 - i : i];
    IrValue *answer = call(entry, host, args);
    const Substs *identity = ty_substs_identity(cx, gen);
    Substs *subs = ONE_NEW(a, Substs);
    const Ty **types = ONE_NEW_N(a, const Ty *, 2);
    const Conf **confs = ONE_NEW_N(a, const Conf *, 2);
    types[0] = u;
    types[1] = t;
    confs[0] = identity->confs[1];
    confs[1] = identity->confs[0];
    *subs = (Substs){.sig = gen, .types = types, .confs = confs};
    answer->def->at.subs = subs;
    append(entry, IR_RETURN_OP, &answer, 1);
}

static void indirect_result(IrModule *m, const Dcl *proto) {
    OneCx *cx = m->cx;
    const Ty *t = ty_param(cx, 0, 0, false);
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = proto}, .req_count = 1, .conf_count = 1
    });
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = &(IrSlotTy){.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED}, .param_count = 1,
        .results = &(IrSlotTy){.ty = t, .conv = IR_INDIRECT_OUT}, .result_count = 1});
    IrBlock *bb = function(m, "generic_copy", sig);
    IrFunc *host = ONE_NEW(cx->arena, IrFunc);
    *host = (IrFunc){.module = m, .symbol = "copy_host", .sig = sig, .linkage = IR_EXTERNAL,
                     .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = host;
    IrInst *ref = append(bb, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = host;
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig},
                           fx_fixed(8, 8));
    IrValue *args[] = {value(bb, fn, ref), bb->params.items[0], bb->params.items[1]};
    append(bb, IR_APPLY_OP, args, 3)->at.subs = ty_substs_identity(cx, gen);
    append(bb, IR_RETURN_OP, NULL, 0);
}

/* Pass just the second formal to a generic Swift function. The hidden
 * arguments must be recovered in the wrapper's generic environment. */
static void forward_second(IrBlock *bb, const char *name, IrSlotTy param, const Substs *subs) {
    IrModule *m = bb->func->module;
    OneCx *cx = m->cx;
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = subs->sig,
        .params = &param, .param_count = 1, .results = bb->func->sig->results, .result_count = 1});
    IrFunc *host = ONE_NEW(cx->arena, IrFunc);
    *host = (IrFunc){.module = m, .symbol = name, .sig = sig, .generics = sig->generics,
                     .linkage = IR_EXTERNAL, .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = host;
    IrValue *answer = call(bb, host, &bb->params.items[1]);
    answer->def->at.subs = subs;
    append(bb, IR_RETURN_OP, &answer, 1);
}

static void recover_value(IrModule *m, const Dcl *proto) {
    OneCx *cx = m->cx;
    const Ty *t = ty_param(cx, 0, 0, false);
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = proto}, .req_count = 1, .conf_count = 1
    });
    const Dcl *ref = fx_decl(cx, DCL_CLASS, "RefCell", 0, gen);
    const Dcl *cell = fx_decl(cx, DCL_STRUCT, "ValueCell", 0, gen);
    IrSlotTy params[] = {
        {.ty = ty_nominal(cx, ref, &t, 1), .conv = IR_IN_GUARANTEED},
        {.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED},
        {.ty = ty_nominal(cx, cell, &t, 1), .conv = IR_INDIRECT_IN_GUARANTEED}
    };
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .generics = gen,
        .params = params, .param_count = 3, .result_count = 1,
        .results = &(IrSlotTy){.ty = ty_builtin(cx, "Int64"), .conv = IR_OUT_TRIVIAL}});
    IrBlock *bb = function(m, "recover_value", sig);
    bb->params.items[0]->own = IR_GUARANTEED;
    forward_second(bb, "value_host", params[1], ty_substs_identity(cx, gen));
}

static void second_pack(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *a = ty_param(cx, 0, 0, true), *b = ty_param(cx, 0, 1, true);
    GenParam packs[] = {{.is_pack = true}, {.is_pack = true}};
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = packs, .param_count = 2, .depth_counts = &(uint32_t){2}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_SAME_SHAPE, .subject = a, .type = b}, .req_count = 1
    });
    /* The pair expansion forces a common length. Its second component
     * also arrives as a separate pack, with its own metadata vector. */
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, 2);
    elems[0].type = a;
    elems[1].type = b;
    TlInfo info = {.is = {.known = true, .address_only = true, .copyable = true}};
    const Ty *tuple = fx_type(cx, (Ty){.kind = TY_TUPLE, .flags = TY_HAS_PARAM | TY_HAS_PACK,
                                       .as.tuple = {elems, 2}}, info);
    const Ty *pairs = fx_type(cx, (Ty){.kind = TY_PACK_EXPANSION, .flags = tuple->flags,
                                       .as.inner = tuple}, info);
    IrSlotTy params[] = {{.ty = pairs, .conv = IR_PACK_GUARANTEED},
                         {.ty = b, .conv = IR_PACK_GUARANTEED}};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = params, .param_count = 2, .result_count = 1,
        .results = &(IrSlotTy){.ty = ty_builtin(cx, "Int64"), .conv = IR_OUT_TRIVIAL}});
    IrBlock *bb = function(m, "second_pack", sig);
    const GenSig *single = fx_gen(cx, &(GenSig){
        .params = packs, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1
    });
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, 1);
    types[0] = b;
    Substs *subs = ONE_NEW(cx->arena, Substs);
    *subs = (Substs){.sig = single, .types = types};
    forward_second(bb, "pack_host", (IrSlotTy){.ty = a, .conv = IR_PACK_GUARANTEED}, subs);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("GenericCalls");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "GenericCalls");
    IrModule m = {.cx = cx};
    Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "Checked", 0, NULL);
    pair(&m, proto, false);
    pair(&m, proto, true);
    indirect_result(&m, proto);
    recover_value(&m, proto);
    second_pack(&m);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; ok && i < m.funcs.count; ++i) {
        ok = em_function(em, m.funcs.items[i]);
        arena_reset(cx->scratch);
    }
    ok = ok && em_finish(em) && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i)
        fprintf(stderr, "%s %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
