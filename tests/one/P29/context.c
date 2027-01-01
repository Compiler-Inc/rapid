#include "../P27/ir_fixture.h"

static void check_entry(OneCx *cx, const IrFunc *f, const AbiCall *plain) {
    const AbiBox *box = f->context;
    uint32_t before = cx->refusals.count;
    const AbiCall *entry = abi_entry(cx, f);
    CHECK(entry && entry != plain && entry->sig == f->sig && entry->arg_count == plain->arg_count);
    CHECK(entry->generics && entry->generic_count == box->generic_count);
    uint32_t last = f->sig->param_count - 1;
    CHECK(f->sig->params[last].conv == IR_INDIRECT_ALIASABLE);
    for (uint32_t i = 0; i < box->generic_count; ++i) {
        const AbiGeneric *source = &box->generics[i], *key = &entry->generics[i];
        CHECK(key->kind == source->kind && key->index == source->index);
        CHECK(key->type == source->type && key->proto == source->proto);
        CHECK(!source->step_count && !key->of_instance && key->arg < entry->arg_count);
        const AbiArg *arg = &entry->args[key->arg];
        CHECK(arg->kind == ABI_ARG_ADDRESS && arg->index == last && arg->ir_index == last);
        CHECK(arg->count == 1 && arg->spots && arg->spots->where == ABI_X && arg->spots->reg == 20);
        CHECK(key->step_count == 1 && key->steps && key->steps->kind == ABI_STEP_CONTEXT);
        CHECK(key->steps->index == (box->generics_offset - box->header) / 8 + i);
        CHECK(key->steps->subject == UINT32_MAX);
    }

    IrFunc probe = *f;
    AbiBox bad = *box;
    probe.context = &bad;
    bad.size += 8; /* Leave room so only the alignment is wrong. */
    bad.generics_offset++;
    CHECK(!abi_entry(cx, &probe));
    bad = *box;
    bad.generics_offset = box->header - 8;
    CHECK(!abi_entry(cx, &probe));
    bad.generics_offset = box->generics_offset + 8;
    CHECK(!abi_entry(cx, &probe));
    bad.generics_offset = UINT32_MAX - 7;
    CHECK(!abi_entry(cx, &probe));

    /* An inout self still arrives by address in x20. It cannot supply a closure environment. */
    IrSig sig = *f->sig;
    IrSlotTy *slots = ONE_NEW_N(cx->arena, IrSlotTy, sig.param_count);
    memcpy(slots, sig.params, sizeof(*slots) * sig.param_count);
    slots[last].conv = IR_INDIRECT_INOUT;
    sig.params = slots;
    probe.context = box;
    probe.sig = fx_sig(cx, &sig);
    const AbiCall *inout = abi_call(cx, probe.sig);
    CHECK(inout && inout->arg_count == plain->arg_count && inout->args[last].spots->reg == 20);
    CHECK(!abi_entry(cx, &probe));
    CHECK(cx->refusals.count == before);
    CHECK(abi_call(cx, f->sig) == plain && !plain->generic_count && !plain->generics);
    CHECK(plain->args[last].kind == ABI_ARG_ADDRESS && plain->args[last].spots->reg == 20);
}

/* Specialize only the calling convention of the forwarder. The types in
 * its body still belong to the generic callee. */
static const AbiBox *forwarder(IrModule *m, IrFunc *host, bool isolated) {
    OneCx *cx = m->cx;
    const IrSig *target = host->sig;
    const GenSig *gen = target->generics;
    const Substs *subs = ty_substs_identity(cx, gen);
    IrSig closure = *target;
    closure.rep = IR_REP_THICK;
    closure.generics = NULL;
    closure.noescape = true;
    closure.erased_iso = isolated;
    const AbiBox *box = abi_context(cx, &(AbiContext){
        .callee = target, .closure = fx_sig(cx, &closure), .subs = subs, .in = gen,
        .on_stack = true, .isolated_any = isolated
    });
    CHECK(box && box->fixed && !box->count && box->generic_count == 2);
    CHECK(box->generics[0].kind == ABI_ARG_METADATA && box->generics[0].type == subs->types[0]);
    CHECK(box->generics[1].kind == ABI_ARG_WITNESS && box->generics[1].proto == subs->confs[0]->proto);
    CHECK(box->generics_offset == box->header + (isolated ? 16 : 0));
    CHECK(box->size == box->generics_offset + 8 * box->generic_count && box->align == 16);

    IrSlotTy slots[] = {target->params[0], target->params[1],
                        {.ty = ty_builtin(cx, "Int8"), .conv = IR_INDIRECT_ALIASABLE}};
    IrSig method = *target;
    method.params = slots;
    method.param_count = 3;
    method.rep = IR_REP_METHOD;
    method.generics = NULL;
    const IrSig *sig = fx_sig(cx, &method);
    const AbiCall *plan = abi_call(cx, sig);
    CHECK(plan && plan->arg_count == 3 && !plan->generic_count);
    CHECK(plan->args[2].kind == ABI_ARG_ADDRESS && plan->args[2].spots->where == ABI_X);
    CHECK(plan->args[2].spots->reg == 20);
    IrBlock *thunk = function(m, isolated ? "context_forward_isolated" : "context_forward", sig);
    thunk->func->linkage = IR_PRIVATE;
    thunk->func->is_thunk = true;
    thunk->func->context = box;
    thunk->func->generics = box->plan.callee->generics;
    thunk->params.items[0]->is_addr = thunk->params.items[2]->is_addr = true;
    IrValue *result = call(thunk, host, thunk->params.items);
    result->def->at.subs = subs;
    append(thunk, IR_RETURN_OP, &result, 1);
    check_entry(cx, thunk->func, plan);

    /* The entry gets the context in x2, displacing the incoming generic
     * arguments. The host must receive metadata in x2 and the table in x3. */
    slots[2].conv = IR_INDIRECT_INOUT;
    IrSig entry = *target;
    entry.params = slots;
    entry.param_count = 3;
    const IrSig *outer = fx_sig(cx, &entry);
    const AbiCall *incoming = abi_call(cx, outer);
    CHECK(incoming && incoming->arg_count == 5 && incoming->args[2].spots->reg == 2);
    CHECK(incoming->args[3].spots->reg == 3 && incoming->args[4].spots->reg == 4);
    const AbiCall *outgoing = abi_call_with(cx, target, subs, gen);
    CHECK(outgoing && outgoing->arg_count == 4 && outgoing->args[2].kind == ABI_ARG_METADATA);
    CHECK(outgoing->args[3].kind == ABI_ARG_WITNESS && outgoing->args[2].spots->reg == 2 &&
          outgoing->args[3].spots->reg == 3);
    IrBlock *bb = function(m, isolated ? "context_isolated" : "context_plain", outer);
    bb->func->generics = gen;
    bb->params.items[0]->is_addr = bb->params.items[2]->is_addr = true;
    result = call(bb, thunk->func, bb->params.items);
    append(bb, IR_RETURN_OP, &result, 1);
    CHECK(abi_entry(cx, bb->func) == incoming);
    return box;
}

static void contexts(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *t = ty_param(cx, 0, 0, false);
    const Ty *word = ty_builtin(cx, "Int64");
    const Dcl *proto = fx_decl(cx, DCL_PROTOCOL, "ContextSample", 0, NULL);
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = proto}, .req_count = 1, .conf_count = 1
    });
    IrSlotTy out = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSlotTy params[] = {{.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED}, {.ty = word, .conv = IR_IN_TRIVIAL}};
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .generics = gen,
        .params = params, .param_count = 2, .results = &out, .result_count = 1});
    IrFunc *host = ONE_NEW(cx->arena, IrFunc);
    *host = (IrFunc){.module = m, .symbol = "context_host", .linkage = IR_EXTERNAL,
                     .sig = sig, .generics = gen, .is_declaration = true, .id = m->funcs.count};
    *ONE_PUSH(cx->arena, &m->funcs) = host;
    const AbiBox *plain = forwarder(m, host, false);
    const AbiBox *isolated = forwarder(m, host, true);

    /* Give the client the exact offsets used by these two forwarders. */
    const IrSig *pair = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN,
        .results = (IrSlotTy[]){out, out}, .result_count = 2});
    IrBlock *layout = function(m, "context_offsets", pair);
    IrValue *a = literal(layout, word, one_printf(cx->arena, "%u", plain->generics_offset));
    IrValue *b = literal(layout, word, one_printf(cx->arena, "%u", isolated->generics_offset));
    append(layout, IR_RETURN_OP, (IrValue *[]){a, b}, 2);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("ContextCalls");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "ContextCalls");
    IrModule m = {.cx = cx};
    contexts(&m);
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
