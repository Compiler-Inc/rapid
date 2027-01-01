/* Build and verify a native integer function through the public IR API. */
#include "check.h"
#include "em.h"

#include <stdlib.h>

static IrFunc *sum(IrModule *m) {
    OneCx *cx = m->cx;
    const Ty *word = ty_builtin(cx, "Int64");
    if (!CHECK(ty_is(word, TY_BUILTIN))) return NULL;
    IrSlotTy arg = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){
        .rep = IR_REP_THIN, .params = (IrSlotTy[]){arg, arg}, .param_count = 2,
        .results = &result, .result_count = 1,
    });
    if (!CHECK(sig)) return NULL;
    IrFunc *f = ir_func(m, "emit_sum", IR_PUBLIC, sig, NULL);
    if (!CHECK(f)) return NULL;
    IrB b = ir_builder(f);
    if (!CHECK(b.block && b.block->params.count == 2)) return NULL;
    IrFunc *weak = ir_func(m, "unused_optional", IR_EXTERNAL_WEAK, sig, NULL);
    if (!CHECK(weak)) return NULL;
    IrValue *unused = irb_func_ref(&b, weak);
    if (!CHECK(unused && !unused->uses)) return NULL;
    IrValue *v = irb_builtin(&b, "add_Int64", NULL, word, b.block->params.items, 2);
    if (!CHECK(v && v->ty == word && !v->is_addr)) return NULL;
    irb_return(&b, v);
    if (!CHECK(!irb_reachable(&b) && !f->refused && one_clean_since(cx, 0))) return NULL;
    if (!CHECK(ir_verify_func(m, f)) || !CHECK(ir_init_pass(m, f))) return NULL;
    if (!CHECK(f->stage == IR_CANONICAL && ir_verify(m))) return NULL;
    const TlInfo *layout = tl_info(cx, word, NULL);
    CHECK(layout && layout->is.known && layout->fixed && layout->size == 8 && layout->align == 8);
    const AbiCall *abi = abi_call(cx, sig);
    if (CHECK(abi && abi->arg_count == 2 && abi->stack_size == 0)) {
        for (uint32_t n = 0; n < 2; ++n) {
            const AbiArg *a = abi->args + n;
            CHECK(a->count == 1 && a->spots && a->spots->where == ABI_X && a->spots->reg == n);
        }
        const AbiResults *r = &abi->results;
        CHECK(!r->indirect && r->piece_count == 1 && r->spots && r->spots->where == ABI_X && r->spots->reg == 0);
    }
    arena_reset(cx->scratch);
    return f;
}

static void inspect(const EmModule *em) {
    const MeBuilder *me = em->me;
    int text = em->cg->secs.text;
    if (!CHECK(me_ok(me) && text >= 0 && text < me->nsecs)) return;
    const MeSec *s = &me->secs[text];
    if (!CHECK(s->data && s->len >= 8 && s->len % 4 == 0)) return;
    CHECK(s->nrels == 0);
    CHECK(me_find_sym(me, "_unused_optional") < 0);
    int sym = me_find_sym(me, "_emit_sum");
    /* The function, how it is left, and the version of the reflection records. */
    if (!CHECK(sym >= 0 && em->ranges.count == 3 && em->ranges.items[1].kind == EM_RANGE_DATA)) return;
    const MeSym *def = &me->syms[sym];
    CHECK(def->is_ext && !def->is_weak_def && !def->is_private_ext);
    CHECK(def->sec_idx == text && def->sec_off == 0);
    const EmRange *range = em->ranges.items;
    CHECK_STR(range->symbol, def->name);
    CHECK(range->kind == EM_RANGE_CODE && range->section == text && !range->resume);
    CHECK(range->start == 0 && range->end == s->len);
    /* ADD Xd,Xn,Xm without a shift. Register choice is up to the writer. */
    uint32_t insn = 0;
    unsigned adds = 0;
    for (size_t i = 0; i < s->len; i += 4) {
        memcpy(&insn, s->data + i, sizeof insn);
        if ((insn & 0xffe0fc00u) == 0x8b000000u) ++adds;
    }
    CHECK(adds == 1);
    CHECK(insn == 0xd65f03c0u); /* ret */
}

static void weak_call(void) {
    OneCx *cx = one_test_cx("WeakCall");
    CgModule *cg = calloc(1, sizeof(*cg));
    if (!CHECK(cg)) { one_test_cx_free(cx); return; }
    cg_mod_init(cg, "WeakCall");
    IrModule *m = ir_module_new(cx);
    const Ty *word = ty_builtin(cx, "Int64");
    IrSlotTy result = {.ty = word, .conv = IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(cx, &(IrSig){.rep = IR_REP_THIN, .results = &result, .result_count = 1});
    IrFunc *callee = ir_func(m, "used_optional", IR_EXTERNAL_WEAK, sig, NULL);
    IrFunc *f = ir_func(m, "weak_call", IR_PUBLIC, sig, NULL);
    if (CHECK(callee && f)) {
        IrB b = ir_builder(f);
        IrValue *ref = irb_func_ref(&b, callee);
        IrValue *v = irb_apply(&b, ref, NULL, NULL, 0, 0);
        irb_return(&b, v);
        if (CHECK(ref && ref->uses == 1 && ir_init_pass(m, f) && ir_verify(m))) {
            EmModule *em = em_module_new(cx, m, cg);
            if (CHECK(em && one_clean_since(cx, 0))) {
                CHECK(em_function(em, f) && one_clean_since(cx, 0));    /* gate.c makes the import weak */
                CHECK(me_find_sym(&cg->me, "_used_optional") >= 0);
            }
        }
    }
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
}

/* Feed integers.ir on stdin to check the parser and verifier against the
 * same instructions, then link the object with the separate caller. */
static void from_text(OneCx *cx, CgModule *cg, const char *path) {
    OneText input = {.arena = cx->arena};
    char line[1024];
    while (fgets(line, sizeof line, stdin)) one_text(&input, "%s", line);
    if (!CHECK(!ferror(stdin) && input.count)) return;
    const char *why = NULL;
    IrModule *m = ir_parse(cx, input.items, &why);
    if (!CHECK(m)) {
        fprintf(stderr, "%s\n", why ? why : "invalid IR");
        return;
    }
    if (!CHECK(m->funcs.count == 3 && !m->globals.count) || !CHECK(ir_verify(m))) return;
    EmModule *em = em_module_new(cx, m, cg);
    if (!CHECK(em)) return;
    for (uint32_t j = 0; j < m->funcs.count; ++j) {
        IrFunc *f = m->funcs.items[j];
        if (!CHECK(f->stage == IR_CANONICAL) || !CHECK(em_function(em, f))) return;
        arena_reset(cx->scratch);
    }
    if (!CHECK(em_finish(em)) || !CHECK(em->ranges.count == 5) ||
        !CHECK(!rq_count(cx->requests)) || !CHECK(one_clean_since(cx, 0))) return;
    CHECK(cg_mod_write_obj(cg, path, CG_PLAT_MACOS));
}

int main(int argc, char **argv) {
    if (argc != 1 && (argc != 3 || strcmp(argv[1], "--native-only"))) return 2;
    OneCx *cx = one_test_cx("Emit");
    CgModule *cg = calloc(1, sizeof(*cg));
    if (CHECK(cg)) {
        cg_mod_init(cg, "Emit");
        if (argc == 3) from_text(cx, cg, argv[2]);
        else {
            IrModule *m = ir_module_new(cx);
            IrFunc *f = CHECK(m) ? sum(m) : NULL;
            EmModule *em = f ? em_module_new(cx, m, cg) : NULL;
            if (CHECK(em) && CHECK(em_function(em, f))) {
                arena_reset(cx->scratch);
                if (CHECK(em_finish(em))) inspect(em);
            }
        }
        cg_mod_free(cg);
    }
    free(cg);
    for (uint32_t i = 0; i < cx->refusals.count; ++i) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: %s\n", r->place, r->text);
    }
    CHECK(one_clean_since(cx, 0));
    one_test_cx_free(cx);
    if (argc == 1) weak_call();
    return check_done("P27 verified integer emission");
}
