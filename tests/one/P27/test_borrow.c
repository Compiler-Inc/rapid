/* Follow the lifetime of one owner through a borrowed stack slot. */
#include "check.h"
#include "em.h"

#include <stdlib.h>

static bool roundtrip(IrModule *m, const char *name, const Ty *type, bool owned) {
    IrSlotTy input = {.ty = type, .conv = owned ? IR_IN_OWNED : IR_IN_TRIVIAL};
    IrSlotTy result = {.ty = type, .conv = owned ? IR_OUT_OWNED : IR_OUT_TRIVIAL};
    const IrSig *sig = ir_sig(m->cx, &(IrSig){
        .rep = IR_REP_THIN, .params = &input, .param_count = 1, .results = &result, .result_count = 1
    });
    if (!CHECK(sig)) return false;
    IrFunc *f = ir_func(m, name, IR_PUBLIC, sig, NULL);
    if (!CHECK(f)) return false;
    IrB b = ir_builder(f);
    if (!CHECK(b.block && b.block->params.count == 1)) return false;
    IrValue *source = b.block->params.items[0];
    IrValue *slot = irb_alloc_stack(&b, type, NULL);
    IrValue *args[] = {source, slot};
    IrInst *store = irb_inst(&b, IR_STORE_BORROW_OP, args, 2, NULL, NULL, 0);
    if (!CHECK(store && store->result_count == 1 && !f->refused)) return false;
    IrValue *address = store->results[0];
    if (!CHECK(address->is_addr && address->ty == type)) return false;
    IrValue *v = irb_load_borrow(&b, address);
    if (!CHECK(v && v->own == (owned ? IR_GUARANTEED : IR_NONE))) return false;
    IrValue *out = v;
    if (owned) {
        /* Move the original +1 to the result without a second retain.
         * The borrowed bits are still valid at the conversion. */
        IrInst *conv = irb_inst(&b, IR_UNCHECKED_OWNERSHIP_OP, &v, 1, &(IrAttrs){.number = IR_OWNED}, NULL, 0);
        if (!CHECK(conv && conv->result_count == 1 && !f->refused)) return false;
        out = conv->results[0];
        if (!CHECK(out->own == IR_OWNED)) return false;
    }
    irb_end_borrow(&b, v);
    irb_end_borrow(&b, address);
    irb_dealloc_stack(&b, slot);
    if (owned) irb_inst(&b, IR_END_LIFETIME_OP, &source, 1, NULL, NULL, 0);
    irb_return(&b, out);
    if (!CHECK(!f->refused && !irb_reachable(&b))) return false;
    return CHECK(ir_verify_func(m, f)) && CHECK(ir_init_pass(m, f)) && CHECK(f->stage == IR_CANONICAL);
}

static void exercise(OneCx *cx, CgModule *cg, const char *output) {
    IrModule *m = ir_module_new(cx);
    if (!CHECK(m)) return;
    if (!roundtrip(m, "borrow_object", ty_builtin(cx, "NativeObject"), true) ||
        !roundtrip(m, "borrow_word", ty_builtin(cx, "Int64"), false) ||
        !CHECK(ir_verify(m))) return;
    EmModule *em = em_module_new(cx, m, cg);
    if (!CHECK(em)) return;
    for (uint32_t j = 0; j < m->funcs.count; ++j) {
        if (!CHECK(em_function(em, m->funcs.items[j]))) return;
        arena_reset(cx->scratch);
    }
    /* The functions, and the version of the reflection records. */
    if (!CHECK(em_finish(em)) || !CHECK(em->ranges.count == m->funcs.count + 2)) return;
    const MeSec *text = me_section(em->me, em->cg->secs.text);
    CHECK(text && text->len && !text->nrels);
    CHECK(me_find_sym(em->me, "_swift_retain") < 0 && me_find_sym(em->me, "_swift_release") < 0);
    if (output) CHECK(cg_mod_write_obj(cg, output, CG_PLAT_MACOS));
}

int main(int argc, char **argv) {
    if (argc != 1 && (argc != 3 || strcmp(argv[1], "--native-only"))) return 2;
    OneCx *cx = one_test_cx("Borrow");
    CgModule *cg = calloc(1, sizeof(*cg));
    if (CHECK(cg)) {
        cg_mod_init(cg, "Borrow");
        exercise(cx, cg, argc == 3 ? argv[2] : NULL);
        cg_mod_free(cg);
    }
    free(cg);
    for (uint32_t i = 0; i < cx->refusals.count; ++i) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: %s\n", r->place, r->text);
    }
    CHECK(one_clean_since(cx, 0));
    one_test_cx_free(cx);
    return check_done("P27 borrowed storage and lifetime");
}
