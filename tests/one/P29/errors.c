#include "../P27/ir_fixture.h"

static void relay(IrModule *m, const char *name, const char *host, const Ty *word,
                  const Ty *error, bool owned, bool consuming) {
    OneCx *cx = m->cx;
    const IrSlotTy arg = {.ty = word, .conv = IR_IN_TRIVIAL};
    const IrSlotTy answer = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSlotTy failure = {.ty = error, .conv = owned ? IR_OUT_OWNED : IR_OUT_TRIVIAL};
    IrSig form = {.rep = IR_REP_THIN, .params = &arg, .param_count = 1,
                  .results = &answer, .result_count = 1, .error = &failure};
    const IrSig *sig = fx_sig(cx, &form);
    IrFunc *target = ONE_NEW(cx->arena, IrFunc);
    *target = (IrFunc){.module = m, .symbol = host, .linkage = IR_EXTERNAL, .sig = sig,
                       .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = target;
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = sig},
                           fx_fixed(8, 8));
    if (consuming) form.error = NULL;
    IrBlock *entry = function(m, name, consuming ? fx_sig(cx, &form) : sig);
    IrInst *ref = append(entry, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = target;
    IrValue *callee = value(entry, fn, ref);
    IrValue *args[] = {callee, entry->params.items[0]};
    IrInst *apply = append(entry, IR_TRY_APPLY_OP, args, 2);
    apply->at.succ_count = 2;
    apply->at.succs = ONE_NEW_N(cx->arena, IrSucc, 2);
    for (unsigned i = 0; i < 2; ++i) {
        IrBlock *dest = block(entry->func);
        *ONE_PUSH(cx->arena, &dest->preds) = entry;
        apply->at.succs[i] = (IrSucc){.block = dest, .first = 2};
        IrValue *payload = value(dest, i ? error : word, NULL);
        if (i && owned) payload->own = IR_OWNED;
        if (i && consuming) payload = literal(dest, word, "7331");
        append(dest, i && !consuming ? IR_THROW_OP : IR_RETURN_OP, &payload, 1);
    }
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("Errors");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Errors");
    IrModule m = {.cx = cx};
    const Ty *word = ty_builtin(cx, "Int64");
    const Ty *tiny = ty_builtin(cx, "Int16");
    const Ty *real = ty_builtin(cx, "FPIEEE64");
    const Ty *parts[] = {word, word, word, word, word};
    const uint32_t offsets[] = {0, 8, 16, 24, 32};
    const Ty *wide = fx_record(cx, fx_decl(cx, DCL_STRUCT, "Wide", 0, NULL), NULL, 0,
                               parts, offsets, 5, 40, 8);
    const Dcl *error = dcl_known(cx, DCL_K_ERROR);
    TlInfo info = fx_fixed(8, 8);
    info.is.single_ref = true;
    info.is.trivial = false;
    const Ty *object = fx_type(cx, (Ty){.kind = TY_EXIST, .as.exist = {
        .protos = &error, .proto_count = 1}}, info);

    relay(&m, "relay_tiny", "host_tiny", word, tiny, false, false);
    relay(&m, "relay_wide", "host_wide", word, wide, false, false);
    relay(&m, "relay_fp", "host_fp", word, real, false, false);
    relay(&m, "relay_untyped", "host_untyped", word, object, true, false);
    relay(&m, "catch_tiny", "host_catch", word, tiny, false, true);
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
