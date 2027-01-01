#include "ir_fixture.h"
#include <time.h>

static void mixed_call(IrModule *m, IrFunc *pick) {
    /* The last two flags occupy adjacent bytes before the two stack words. */
    IrSlotTy bit = pick->sig->params[0], word = pick->sig->params[1];
    IrSlotTy slots[] = {bit, word, bit, word, bit, word, bit, word, bit, bit, word, word};
    const IrSig *sig = fx_sig(m->cx, &(IrSig){.rep = IR_REP_THIN, .params = slots,
        .param_count = 12, .results = pick->sig->results, .result_count = 1});
    const AbiCall *abi = abi_call(m->cx, sig);
    const uint32_t offsets[] = {0, 1, 8, 16};
    CHECK(abi && abi->arg_count == 12 && abi->stack_size == 32);
    for (uint32_t j = 0; j < 4; ++j) {
        const AbiArg *arg = &abi->args[8 + j];
        CHECK(arg->count == 1 && arg->spots[0].where == ABI_STACK && arg->spots[0].offset == offsets[j]);
    }

    IrBlock *inner = function(m, "probe_mixed_inner", sig);
    inner->func->linkage = IR_HIDDEN;
    IrValue **p = inner->params.items;
    IrValue *flags[] = {p[0], p[2], p[4], p[6], p[8], p[9]};
    IrValue *words[] = {p[1], p[3], p[5], p[7], p[10], p[11]};
    IrValue *chosen = literal(inner, word.ty, "0");
    for (uint32_t j = 0; j < 6; ++j)
        chosen = call(inner, pick, (IrValue *[]){flags[j], words[j], chosen});
    append(inner, IR_RETURN_OP, &chosen, 1);

    IrBlock *outer = function(m, "probe_mixed", sig);
    IrValue *result = call(outer, inner->func, outer->params.items);
    append(outer, IR_RETURN_OP, &result, 1);
}

static void swap_loop(IrModule *m, const IrSig *binary, const Ty *bit) {
    IrSlotTy pair[] = {binary->results[0], binary->results[0]};
    const Ty *word = pair[0].ty;
    const IrSig *sig = fx_sig(m->cx, &(IrSig){.rep = IR_REP_THIN, .params = binary->params,
        .param_count = 2, .results = pair, .result_count = 2});
    IrBlock *entry = function(m, "probe_swap", sig);
    IrBlock *loop = block(entry->func), *done = block(entry->func);
    IrValue *again = value(loop, bit, NULL);
    IrValue *left = value(loop, word, NULL), *right = value(loop, word, NULL);
    value(done, word, NULL);
    value(done, word, NULL);
    IrValue *yes = literal(entry, bit, "1"), *no = literal(entry, bit, "0");
    branch(entry, loop, NULL, (IrValue *[]){yes, entry->params.items[0], entry->params.items[1]}, 3);
    /* Take the backedge once. Its parallel move must preserve both source words. */
    branch(loop, loop, done, (IrValue *[]){again, no, right, left, left, right}, 6);
    append(done, IR_RETURN_OP, done->params.items, 2);
}

/* Every edge uses the same destination with a different incoming value.
 * Deliberately put the default in the middle of an unsorted case list. */
static void integer_switch(IrModule *m, const IrSlotTy *result, bool narrow) {
    Arena *a = m->cx->arena;
    IrSlotTy p = {.ty = ty_builtin(m->cx, narrow ? "Int8" : "Int64"), .conv = IR_IN_TRIVIAL};
    const IrSig *sig = fx_sig(m->cx, &(IrSig){.rep = IR_REP_THIN, .params = &p,
        .param_count = 1, .results = result, .result_count = 1});
    IrBlock *bb = function(m, narrow ? "probe_byte" : "probe_word", sig);
    IrBlock *dest = block(bb->func);
    IrValue *out = value(dest, result->ty, NULL);
    append(dest, IR_RETURN_OP, &out, 1);
    const uint64_t numbers[] = {255, 1, 0, 177, 7, 128, 35, 0, 2, 250, 10, 127, 85, 14,
                                UINT64_C(0x8000000000000000), UINT64_MAX, 4095, 4096, UINT64_C(0xdecafbad87654321)};
    uint32_t count = narrow ? 14 : (uint32_t)(sizeof numbers / sizeof numbers[0]);
    IrCase *cases = ONE_NEW_N(a, IrCase, count);
    IrSucc *edges = ONE_NEW_N(a, IrSucc, count);
    IrValue **args = ONE_NEW_N(a, IrValue *, count + 1);
    args[0] = bb->params.items[0];
    for (uint32_t n = 0; n < count; ++n) {
        args[n + 1] = literal(bb, result->ty, one_printf(a, "%u", n + 1));
        cases[n] = (IrCase){.number = numbers[n], .is_default = n == 2};
        edges[n] = (IrSucc){.block = dest, .first = n + 1, .count = 1};
        *ONE_PUSH(a, &dest->preds) = bb;
    }
    IrInst *sw = append(bb, IR_SWITCH_VALUE_OP, args, count + 1);
    sw->at = (IrAttrs){.cases = cases, .case_count = count, .succs = edges, .succ_count = count};
}

static void large_frame(IrModule *m, const IrSlotTy *result) {
    OneCx *cx = m->cx;
    const IrSig *sig = fx_sig(cx, &(IrSig){.rep = IR_REP_THIN, .results = result, .result_count = 1});
    IrBlock *bb = function(m, "probe_frame", sig);
    /* Place every live scalar beyond the immediate frame offset range. */
    Dcl *pad = fx_decl(cx, DCL_STRUCT, "Padding", 0, NULL);
    IrValue *space = stack_slot(bb, fx_record(cx, pad, NULL, 0, NULL, NULL, 0, 20 * 1024, 16));
    Dcl *dynamic = fx_decl(cx, DCL_STRUCT, "Overaligned", 0, NULL);
    IrValue *aligned = stack_slot(bb, fx_record(cx, dynamic, NULL, 0, NULL, NULL, 0, 128, 64));
    IrValue *slot = stack_slot(bb, result->ty);
    IrValue *bits = literal(bb, result->ty, "1311768467463790320");
    IrInst *begin = append(bb, IR_BEGIN_ACCESS_OP, &slot, 1);
    begin->at.flags = IR_F_DYNAMIC;
    begin->at.number = IR_ACCESS_INIT;
    IrValue *access = value(bb, result->ty, begin);
    access->is_addr = true;
    append(bb, IR_STORE_OP, (IrValue *[]){bits, access}, 2)->at.flags = IR_F_TRIVIAL;
    append(bb, IR_END_ACCESS_OP, &access, 1);
    IrInst *load = append(bb, IR_LOAD_OP, &slot, 1);
    load->at.flags = IR_F_TRIVIAL;
    IrValue *readback = value(bb, result->ty, load);
    append(bb, IR_DEALLOC_STACK_OP, &slot, 1);
    append(bb, IR_DEALLOC_STACK_OP, &aligned, 1);
    append(bb, IR_DEALLOC_STACK_OP, &space, 1);
    append(bb, IR_RETURN_OP, &readback, 1);
}

static void far_branch(IrModule *m, const IrSlotTy *bit, const IrSlotTy *word) {
    const IrSig *sig = fx_sig(m->cx, &(IrSig){.rep = IR_REP_THIN, .params = bit,
        .param_count = 1, .results = word, .result_count = 1});
    IrBlock *entry = function(m, "probe_far", sig);
    IrBlock *long_path = block(entry->func), *short_path = block(entry->func);
    branch(entry, long_path, short_path, entry->params.items, 1);
    /* Force the second edge to cross the conditional branch range. */
    IrValue *last = NULL;
    for (unsigned i = 0; i < 45000; ++i)
        last = literal(long_path, word->ty, "1311768467463790320");
    append(long_path, IR_RETURN_OP, &last, 1);
    IrValue *short_value = literal(short_path, word->ty, "-22");
    append(short_path, IR_RETURN_OP, &short_value, 1);
}

static void fixtures(IrModule *m, bool external) {
    OneCx *cx = m->cx;
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy args[] = {{.ty = ty_builtin(cx, "Int1"), .conv = IR_IN_TRIVIAL},
                       {.ty = word, .conv = IR_IN_TRIVIAL}, {.ty = word, .conv = IR_IN_TRIVIAL}};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    IrSig sig = {.rep = IR_REP_THIN, .params = args + 1, .param_count = 2,
                 .results = &result, .result_count = 1};
    const IrSig *binary = fx_sig(cx, &sig);
    IrBlock *sum = function(m, "probe_sum", binary);
    IrValue *total;
    if (external) {
        IrFunc *host = ONE_NEW(cx->arena, IrFunc);
        *host = (IrFunc){.module = m, .symbol = "host_add", .linkage = IR_EXTERNAL,
                         .sig = binary, .is_declaration = true, .id = m->funcs.count};
        *ONE_PUSH(cx->arena, &m->funcs) = host;
        total = call(sum, host, sum->params.items);
    } else {
        IrInst *add = append(sum, IR_BUILTIN_OP, sum->params.items, 2);
        add->at.text = sv_from_cstr("add_Int64");
        add->at.ty = word;
        total = value(sum, word, add);
    }
    append(sum, IR_RETURN_OP, &total, 1);

    IrBlock *caller = function(m, "probe_call", binary);
    IrValue *answer = call(caller, sum->func, caller->params.items);
    append(caller, IR_RETURN_OP, &answer, 1);

    sig.params = args;
    sig.param_count = 3;
    IrBlock *pick = function(m, "probe_pick", fx_sig(cx, &sig));
    IrBlock *dest[2];
    for (uint32_t j = 0; j < 2; ++j) {
        dest[j] = block(pick->func);
        IrValue *selected = value(dest[j], word, NULL);
        append(dest[j], IR_RETURN_OP, &selected, 1);
    }
    branch(pick, dest[0], dest[1], pick->params.items, 3);
    mixed_call(m, pick->func);
    swap_loop(m, binary, args[0].ty);
    integer_switch(m, &result, true);
    integer_switch(m, &result, false);
    large_frame(m, &result);
    far_branch(m, args, &result);
}

int main(int argc, char **argv) {
    bool external = argc == 3 && !strcmp(argv[1], "--external-call");
    if (!external && (argc != 3 || strcmp(argv[1], "--native-only"))) {
        fprintf(stderr, "usage: run (--native-only|--external-call) output.o\n");
        return 2;
    }
    OneCx *cx = one_test_cx("Frames");
    OneOptions options = *cx->options;
    options.debug_lines = options.debug_variables = true;
    cx->options = &options;
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "Frames");
    IrModule ir = {.cx = cx};
    fixtures(&ir, external);
    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    struct timespec start, end;
    timespec_get(&start, TIME_UTC);
    for (uint32_t n = 0; ok && n < ir.funcs.count; ++n)
        ok = em_function(em, ir.funcs.items[n]);
    timespec_get(&end, TIME_UTC);
    double us = 1e6 * (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) * .001;
    if (ok) {
        const EmRange *last = &em->ranges.items[em->ranges.count - 1];
        CHECK(last->end - last->start > 1048576);
        printf("emission %.0f us for %u functions including a %u-byte branch fixture\n",
               us, em->ranges.count, last->end - last->start);
    }
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t n = 0; n < cx->refusals.count; ++n)
        fprintf(stderr, "%s %s\n", cx->refusals.items[n].place, cx->refusals.items[n].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
