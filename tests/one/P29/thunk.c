#include "../P27/ir_fixture.h"

/* These are the signature and linkage queries for the two declarations
 * of this IR input. The request queue emits the actual dispatch code. */
static const Dcl *methods[2];
static const IrSig *signatures[2];

const IrSig *tl_sig_of(OneCx *cx, TlFuncRef ref) {
    (void)cx;
    for (unsigned i = 0; i < 2; ++i)
        if (ref.decl == methods[i] && ref.entry == TL_ENTRY_SELF) return signatures[i];
    return NULL;
}

bool sym_link(OneCx *cx, TlFuncRef ref, SymLink *out) {
    (void)cx;
    if (ref.entry != TL_ENTRY_DISPATCH || (ref.decl != methods[0] && ref.decl != methods[1])) return false;
    *out = (SymLink){.defined_here = true, .linkage = IR_PUBLIC};
    return true;
}

const char *sym_dispatch_thunk(OneCx *cx, const Dcl *d, bool allocating) {
    (void)cx;
    CHECK(!allocating);
    return d == methods[0] ? "dispatch_short" : d == methods[1] ? "dispatch_long" : NULL;
}

static void add_caller(IrModule *m, const GenSig *gen, const Substs *subs, unsigned n) {
    OneCx *cx = m->cx;
    const Ty *word = ty_builtin(cx, "Int64"), *t = subs->types[0];
    IrSlotTy params[9];
    for (unsigned j = 0; j < 8; ++j) params[j] = (IrSlotTy){.conv = IR_IN_TRIVIAL, .ty = word};
    params[8] = (IrSlotTy){.conv = IR_INDIRECT_IN_GUARANTEED, .ty = t};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .generics = gen, .params = n ? params : params + 7,
               .param_count = n ? 9 : 2, .results = &result, .result_count = 1};
    IrBlock *bb = function(m, n ? "through_stack" : "through_registers", fx_sig(cx, &s));
    s.rep = IR_REP_WITNESS;
    s.witness_proto = subs->confs[0]->proto;
    signatures[n] = fx_sig(cx, &s);
    const AbiCall *plan = abi_call(cx, signatures[n]);
    CHECK(plan && plan->arg_count == s.param_count + 2);
    const AbiArg *table = plan->args + plan->arg_count - 1;
    CHECK(table->kind == ABI_ARG_SELF_WITNESS);
    CHECK(n ? table->spots->where == ABI_STACK && table->spots->offset == 8
            : table->spots->where == ABI_X && table->spots->reg == 2);
    IrInst *ref = append(bb, IR_WITNESS_METHOD_OP, NULL, 0);
    ref->at = (IrAttrs){.ty = t, .decl = methods[n], .sig = signatures[n],
                        .confs = subs->confs, .conf_count = 1};
    const Ty *fn = fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED,
                                    .as.lfunc = signatures[n]}, fx_fixed(8, 8));
    IrValue *args[10] = {value(bb, fn, ref)};
    for (uint32_t j = 0; j < s.param_count; ++j) args[j + 1] = bb->params.items[j];
    IrInst *apply = append(bb, IR_APPLY_OP, args, s.param_count + 1);
    apply->at.subs = subs;
    IrValue *out = value(bb, word, apply);
    append(bb, IR_RETURN_OP, &out, 1);
}

int main(int argc, char **argv) {
    if (argc != 3 || strcmp(argv[1], "--native-only")) return 2;
    OneCx *cx = one_test_cx("Dispatch");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Dispatch");
    IrModule m = {.cx = cx};
    Dcl *p = fx_decl(cx, DCL_PROTOCOL, "Fold", DCL_F_RESILIENT, NULL);
    const Ty *t = ty_param(cx, 0, 0, false);
    const GenSig *gen = fx_gen(cx, &(GenSig){
        .params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1,
        .reqs = &(GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = p}, .req_count = 1, .conf_count = 1
    });
    const Substs *subs = ty_substs_identity(cx, gen);
    DclReq reqs[2];
    for (unsigned i = 0; i < 2; ++i) {
        Dcl *method = fx_decl(cx, DCL_FUNC, "combine", 0, gen);
        method->parent = p;
        methods[i] = method;
        reqs[i] = (DclReq){.kind = DCL_REQ_FUNC, .decl = method};
        add_caller(&m, gen, subs, i);
    }
    fx_requirements(p, reqs, 2);
    EmModule *em = em_module_new(cx, &m, cg);
    bool ok = em != NULL, more = false;
    for (uint32_t j = 0; ok && j < m.funcs.count; ++j) {
        ok = em_function(em, m.funcs.items[j]);
        arena_reset(cx->scratch);
    }
    ok = ok && rq_run_write(em, &more) && !more && em_finish(em);
    if (ok) {
        CHECK(rq_count(cx->requests) == 2 && em->ranges.count == 5);
        for (unsigned j = 0; j < 2; ++j) {
            const RqItem *item = rq_item(cx->requests, j);
            CHECK(item->state == RQ_DONE && item->key.decl == methods[j]);
            const EmRange *code = &em->ranges.items[2 + j];
            CHECK(code->kind == EM_RANGE_CODE && code->end - code->start == (j ? 12u : 8u));
            uint32_t last;
            memcpy(&last, cg->me.secs[code->section].data + code->end - 4, 4);
            CHECK(last == 0xd61f0120u);
        }
        ok = cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    }
    for (uint32_t j = 0; j < cx->refusals.count; ++j)
        fprintf(stderr, "%s %s\n", cx->refusals.items[j].place, cx->refusals.items[j].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
