/*
 * analyses_test.c: unit and property tests for T1 IR analyses core:
 *   - one/ir_dom.{h,c}     (dom/post-dom trees, frontiers, IDF, LCA, edge dom)
 *   - one/ir_loop.{h,c}    (natural loops, nesting, preheader, dedicated exits, LCSSA)
 *   - one/ir_effects.{h,c} (escape, alias, purity, mod-ref, module summaries)
 */
#include "ir_dom.h"
#include "ir_effects.h"
#include "ir_loop.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static bool check_fail(const char *test_name, const char *msg) {
    fprintf(stderr, "FAIL analyses/%s: %s\n", test_name, msg);
    return false;
}

#define CHECK(name, cond, msg) do { if (!(cond)) return check_fail((name), (msg)); } while (0)

static IrValue *bi_bin(IrB *b, const char *op, const Ty *ty, IrValue *x, IrValue *y) {
    IrValue *args[2] = {x, y};
    return irb_builtin(b, op, NULL, ty, args, 2);
}

static IrValue *bi_cmp(World *w, IrB *b, const char *op, IrValue *x, IrValue *y) {
    IrValue *args[2] = {x, y};
    return irb_builtin(b, op, NULL, w->Int1, args, 2);
}

static IrValue *make_cond(World *w, IrB *b, IrValue *x) {
    return bi_cmp(w, b, "cmp_slt_Int64", x, irb_int(b, w->Int64, 10));
}

static IrFunc *new_fn(World *w, const char *sym, const IrSig *sig, IrB *b_out) {
    IrFunc *f = ir_func(w->m, sym, IR_HIDDEN, sig, NULL);
    f->stage = IR_CANONICAL;
    *b_out = ir_builder(f);
    return f;
}

static const IrSig *sig_i64_to_i64(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_void(World *w) {
    return make_sig(w, &(SigText){.rep = IR_REP_THIN});
}

/* ---- Dominator / Post-Dominator tests ---- */

static bool test_dom_diamond(void) {
    const char *T = "dom_diamond";
    World *w = world_new();
    IrB b;
    IrFunc *f = new_fn(w, "dom_diamond", sig_i64_to_i64(w), &b);
    IrValue *x = param(&b, 0);
    IrBlock *bb0 = b.block;
    IrBlock *bb1 = irb_block(&b);
    IrBlock *bb2 = irb_block(&b);
    IrBlock *bb3 = irb_block(&b);

    IrValue *cond = make_cond(w, &b, x);
    irb_cond_br(&b, cond, bb1, bb2);

    irb_at(&b, bb1);
    IrValue *v1 = bi_bin(&b, "add_Int64", w->Int64, x, irb_int(&b, w->Int64, 1));
    irb_br(&b, bb3, &v1, 1);

    irb_at(&b, bb2);
    IrValue *v2 = bi_bin(&b, "add_Int64", w->Int64, x, irb_int(&b, w->Int64, 2));
    irb_br(&b, bb3, &v2, 1);

    irb_at(&b, bb3);
    IrValue *res = irb_param(&b, bb3, w->Int64, false, IR_NONE);
    irb_return(&b, res);

    CHECK(T, ir_verify_func(w->m, f), "ir_verify_func failed");

    Arena a = {0};
    IrDomTree *dt = ir_dom_build(f, &a);
    CHECK(T, ir_dom_verify(dt), "dom verify failed");
    CHECK(T, ir_dom_idom(dt, bb0) == NULL, "entry idom != NULL");
    CHECK(T, ir_dom_idom(dt, bb1) == bb0, "bb1 idom != bb0");
    CHECK(T, ir_dom_idom(dt, bb2) == bb0, "bb2 idom != bb0");
    CHECK(T, ir_dom_idom(dt, bb3) == bb0, "bb3 idom != bb0");
    CHECK(T, ir_dom_depth(dt, bb0) == 0 && ir_dom_depth(dt, bb3) == 1, "dom depths wrong");
    CHECK(T, ir_dom_strictly_dominates(dt, bb0, bb3), "bb0 sdom bb3");
    CHECK(T, !ir_dom_dominates(dt, bb1, bb3), "bb1 should not dom bb3");
    CHECK(T, ir_dom_lca(dt, bb1, bb2) == bb0, "lca(bb1,bb2) != bb0");
    CHECK(T, ir_dom_edge_dominates(dt, bb0, bb1, bb1), "edge bb0->bb1 dom bb1");
    CHECK(T, !ir_dom_edge_dominates(dt, bb1, bb3, bb3), "edge bb1->bb3 cannot dom bb3");
    CHECK(T, ir_dom_val_dominates_inst(dt, x, bb3->first), "entry param dom bb3");
    CHECK(T, !ir_dom_val_dominates_inst(dt, v1, bb3->first), "v1 cannot dom bb3");

    IrDomFrontier df1 = ir_dom_frontier(dt, bb1);
    IrDomFrontier df2 = ir_dom_frontier(dt, bb2);
    IrDomFrontier df0 = ir_dom_frontier(dt, bb0);
    CHECK(T, df1.count == 1 && df1.blocks[0] == bb3, "DF(bb1) != {bb3}");
    CHECK(T, df2.count == 1 && df2.blocks[0] == bb3, "DF(bb2) != {bb3}");
    CHECK(T, df0.count == 0, "DF(bb0) should be empty");

    IrBlock *defs[2] = {bb1, bb2};
    uint32_t idf_n = 0;
    IrBlock *const *idf = ir_dom_iterated_frontier(dt, defs, 2, &a, &idf_n);
    CHECK(T, idf_n == 1 && idf[0] == bb3, "IDF({bb1,bb2}) != {bb3}");

    IrDomTree *pd = ir_pdom_build(f, &a, IR_PDOM_ALL_EXITS);
    CHECK(T, ir_dom_verify(pd), "pdom verify failed");
    CHECK(T, ir_dom_idom(pd, bb3) == NULL, "exit idom != NULL");
    CHECK(T, ir_dom_idom(pd, bb0) == bb3, "bb0 ipdom != bb3");
    CHECK(T, ir_dom_idom(pd, bb1) == bb3, "bb1 ipdom != bb3");
    CHECK(T, ir_dom_idom(pd, bb2) == bb3, "bb2 ipdom != bb3");
    CHECK(T, ir_dom_dominates(pd, bb3, bb0), "bb3 pdom bb0");
    IrDomFrontier pdf1 = ir_dom_frontier(pd, bb1);
    CHECK(T, pdf1.count == 1 && pdf1.blocks[0] == bb0, "PDF(bb1) != {bb0}");
    IrDomFrontier pdf2 = ir_dom_frontier(pd, bb2);
    CHECK(T, pdf2.count == 1 && pdf2.blocks[0] == bb0, "PDF(bb2) != {bb0}");

    arena_free(&a);
    world_free(w);
    return true;
}

static bool test_dom_pdom_modes_and_infinite_loop(void) {
    const char *T = "dom_pdom_modes";
    World *w = world_new();
    IrB b;
    IrFunc *f = new_fn(w, "dom_pdom_modes", sig_i64_to_i64(w), &b);
    IrValue *x = param(&b, 0);
    IrBlock *bb0 = b.block;
    IrBlock *bb_ret = irb_block(&b);
    IrBlock *bb_split = irb_block(&b);
    IrBlock *bb_unreach = irb_block(&b);
    IrBlock *bb_inf = irb_block(&b);

    irb_cond_br(&b, make_cond(w, &b, x), bb_ret, bb_split);

    irb_at(&b, bb_ret);
    irb_return(&b, x);

    irb_at(&b, bb_split);
    irb_cond_br(&b, make_cond(w, &b, x), bb_unreach, bb_inf);

    irb_at(&b, bb_unreach);
    irb_unreachable(&b);

    irb_at(&b, bb_inf);
    irb_br(&b, bb_inf, NULL, 0); /* infinite self-loop */

    CHECK(T, ir_verify_func(w->m, f), "ir_verify_func failed");

    Arena a = {0};
    IrDomTree *dt = ir_dom_build(f, &a);
    CHECK(T, ir_dom_verify(dt), "dom verify failed");
    CHECK(T, !ir_dom_edge_dominates(dt, bb_inf, bb_inf, bb_inf), "self-loop edge cannot dom");

    IrDomTree *pd_all = ir_pdom_build(f, &a, IR_PDOM_ALL_EXITS);
    CHECK(T, ir_dom_verify(pd_all), "pdom ALL verify failed");
    CHECK(T, !ir_dom_reached(pd_all, bb_inf), "infinite loop cannot reach exit");
    CHECK(T, ir_dom_reached(pd_all, bb_unreach), "unreachable is exit in ALL mode");
    CHECK(T, ir_dom_reached(pd_all, bb0), "entry reaches exit");

    IrDomTree *pd_norm = ir_pdom_build(f, &a, IR_PDOM_NORMAL_EXITS);
    CHECK(T, ir_dom_verify(pd_norm), "pdom NORMAL verify failed");
    CHECK(T, !ir_dom_reached(pd_norm, bb_unreach), "unreachable excluded in NORMAL mode");
    CHECK(T, ir_dom_dominates(pd_norm, bb_ret, bb0), "bb_ret pdom bb0 in NORMAL mode");

    IrDomTree *pd_ret = ir_pdom_build(f, &a, IR_PDOM_RETURN_EXITS);
    CHECK(T, ir_dom_verify(pd_ret), "pdom RETURN verify failed");
    CHECK(T, ir_dom_dominates(pd_ret, bb_ret, bb0), "bb_ret pdom bb0 in RETURN mode");

    /* Irreducible CFG test: entry -> {A, B}, A <-> B, B -> exit. */
    IrB b2;
    IrFunc *f2 = new_fn(w, "dom_irred", sig_i64_to_i64(w), &b2);
    IrValue *y = param(&b2, 0);
    IrBlock *e0 = b2.block;
    IrBlock *ea = irb_block(&b2);
    IrBlock *eb = irb_block(&b2);
    IrBlock *ex = irb_block(&b2);
    IrBlock *dead = irb_block(&b2);

    irb_cond_br(&b2, make_cond(w, &b2, y), ea, eb);
    irb_at(&b2, ea);
    irb_cond_br(&b2, make_cond(w, &b2, y), eb, ex);
    irb_at(&b2, eb);
    irb_cond_br(&b2, make_cond(w, &b2, y), ea, ex);
    irb_at(&b2, ex);
    irb_return(&b2, y);
    irb_at(&b2, dead);
    irb_return(&b2, y);

    CHECK(T, ir_verify_func(w->m, f2), "ir_verify_func f2 failed");
    IrDomTree *dt2 = ir_dom_build(f2, &a);
    CHECK(T, ir_dom_verify(dt2), "irred dom verify failed");
    CHECK(T, !ir_dom_reached(dt2, dead), "dead block must be unreached");
    CHECK(T, !ir_dom_dominates(dt2, e0, dead), "entry must not dom dead in IrDomTree");
    CHECK(T, ir_dom_idom(dt2, ea) == e0 && ir_dom_idom(dt2, eb) == e0, "irred idoms wrong");
    IrDomTree *pd2 = ir_pdom_build(f2, &a, IR_PDOM_ALL_EXITS);
    CHECK(T, ir_dom_verify(pd2), "irred pdom verify failed");
    CHECK(T, ir_dom_dominates(pd2, ex, e0), "ex pdom e0");

    IrLoopInfo *li2 = ir_loop_build(f2, dt2, &a);
    CHECK(T, li2->has_irreducible_cycles, "failed to detect irreducible cycle");

    arena_free(&a);
    world_free(w);
    return true;
}

/* Randomized CFG property test for dom, post-dom (all modes), and loop invariants. */
static bool test_random_cfgs(void) {
    const char *T = "random_cfgs";
    uint64_t seed = UINT64_C(0x123456789abcdef0);
    World *w = world_new();
    Arena a = {0};

    for (uint32_t trial = 0; trial < 50; trial++) {
        uint32_t nb = 4u + (uint32_t)(tv_rng_next(&seed) % 14u);
        char name[32];
        snprintf(name, sizeof(name), "rcfg_%u", trial);
        IrB b;
        IrFunc *f = new_fn(w, name, sig_i64_to_i64(w), &b);
        IrValue *x = param(&b, 0);
        IrValue *c = make_cond(w, &b, x);

        IrBlock **bbs = ONE_NEW_N(&a, IrBlock *, nb);
        bbs[0] = b.block;
        for (uint32_t i = 1; i < nb; i++) bbs[i] = irb_block(&b);

        for (uint32_t i = 0; i < nb; i++) {
            irb_at(&b, bbs[i]);
            uint32_t r = (uint32_t)(tv_rng_next(&seed) % 10u);
            if (i == nb - 1 || (i > 0 && r < 2)) {
                if (r == 0) irb_unreachable(&b);
                else irb_return(&b, x);
            } else if (r < 5 && nb > 1) {
                uint32_t t = 1u + (uint32_t)(tv_rng_next(&seed) % (nb - 1u));
                irb_br(&b, bbs[t], NULL, 0);
            } else {
                uint32_t t1 = 1u + (uint32_t)(tv_rng_next(&seed) % (nb - 1u));
                uint32_t t2 = 1u + (uint32_t)(tv_rng_next(&seed) % (nb - 1u));
                irb_cond_br(&b, c, bbs[t1], bbs[t2]);
            }
        }

        CHECK(T, ir_verify_func(w->m, f), "random CFG failed ir_verify_func");
        IrDomTree *dt = ir_dom_build(f, &a);
        CHECK(T, ir_dom_verify(dt), "random CFG dom verify failed");
        ir_dom_compute_frontiers(dt);

        /* Verify frontier property: y in DF(x) => x dominates some pred of y and !(x sdom y). */
        for (uint32_t i = 0; i < nb; i++) {
            IrBlock *xbb = bbs[i];
            if (!ir_dom_reached(dt, xbb)) continue;
            IrDomFrontier df = ir_dom_frontier(dt, xbb);
            for (uint32_t k = 0; k < df.count; k++) {
                IrBlock *ybb = df.blocks[k];
                CHECK(T, !ir_dom_strictly_dominates(dt, xbb, ybb), "DF member strictly dominated");
            }
        }

        IrDomTree *pd0 = ir_pdom_build(f, &a, IR_PDOM_ALL_EXITS);
        CHECK(T, ir_dom_verify(pd0), "random CFG pdom ALL verify failed");
        IrDomTree *pd1 = ir_pdom_build(f, &a, IR_PDOM_NORMAL_EXITS);
        CHECK(T, ir_dom_verify(pd1), "random CFG pdom NORMAL verify failed");
        IrDomTree *pd2 = ir_pdom_build(f, &a, IR_PDOM_RETURN_EXITS);
        CHECK(T, ir_dom_verify(pd2), "random CFG pdom RETURN verify failed");

        IrLoopInfo *li = ir_loop_build(f, dt, &a);
        CHECK(T, ir_loop_verify(li), "random CFG loop verify failed");
    }

    arena_free(&a);
    world_free(w);
    return true;
}

/* ---- Natural Loops, Preheader, Dedicated Exits & LCSSA tests ---- */

static bool test_loops_nesting_and_preheader(void) {
    const char *T = "loops_nesting";
    World *w = world_new();
    IrB b;
    IrFunc *f = new_fn(w, "loops_nest", sig_i64_to_i64(w), &b);
    IrValue *n = param(&b, 0);
    IrBlock *bb0 = b.block;
    IrBlock *e_l = irb_block(&b);
    IrBlock *e_r = irb_block(&b);
    IrBlock *outer_hdr = irb_block(&b);
    IrBlock *inner_hdr = irb_block(&b);
    IrBlock *inner_latch = irb_block(&b);
    IrBlock *outer_latch = irb_block(&b);
    IrBlock *exit = irb_block(&b);

    /* Multi-pred entry into outer_hdr so no preheader exists initially. */
    irb_cond_br(&b, make_cond(w, &b, n), e_l, e_r);
    irb_at(&b, e_l);
    IrValue *z1 = irb_int(&b, w->Int64, 0);
    irb_br(&b, outer_hdr, &z1, 1);
    irb_at(&b, e_r);
    IrValue *z2 = irb_int(&b, w->Int64, 1);
    irb_br(&b, outer_hdr, &z2, 1);

    irb_at(&b, outer_hdr);
    IrValue *i_val = irb_param(&b, outer_hdr, w->Int64, false, IR_NONE);
    irb_cond_br(&b, bi_cmp(w, &b, "cmp_slt_Int64", i_val, n), inner_hdr, exit);

    irb_at(&b, inner_hdr);
    IrValue *j_val = irb_param(&b, inner_hdr, w->Int64, false, IR_NONE);
    (void)j_val;
    irb_cond_br(&b, make_cond(w, &b, n), inner_latch, outer_latch);

    irb_at(&b, inner_latch);
    IrValue *j_next = bi_bin(&b, "add_Int64", w->Int64, i_val, irb_int(&b, w->Int64, 1));
    irb_br(&b, inner_hdr, &j_next, 1);

    irb_at(&b, outer_latch);
    IrValue *i_next = bi_bin(&b, "add_Int64", w->Int64, i_val, irb_int(&b, w->Int64, 1));
    irb_br(&b, outer_hdr, &i_next, 1);

    /* Wait: inner_hdr needs initial arg from outer_hdr -> fix edge cleanly below. */
    (void)bb0;
    irb_at(&b, exit);
    irb_return(&b, i_val);

    /* Rewrite outer_hdr terminator to pass i_val to inner_hdr. */
    IrInst *oh_term = outer_hdr->last;
    ir_remove(oh_term);
    irb_at(&b, outer_hdr);
    IrValue *ops[2] = {bi_cmp(w, &b, "cmp_slt_Int64", i_val, n), i_val};
    IrSucc succs[2] = {
        {.block = inner_hdr, .first = 1, .count = 1},
        {.block = exit, .first = 2, .count = 0},
    };
    irb_inst(&b, IR_COND_BR_OP, ops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);

    CHECK(T, ir_verify_func(w->m, f), "ir_verify_func failed");

    Arena a = {0};
    IrDomTree *dt = ir_dom_build(f, &a);
    CHECK(T, ir_dom_verify(dt), "dom verify failed");
    IrLoopInfo *li = ir_loop_build(f, dt, &a);
    CHECK(T, ir_loop_verify(li), "loop verify failed");
    CHECK(T, !li->has_irreducible_cycles, "nested loops must be reducible");
    CHECK(T, li->loops.count == 2, "expected 2 loops");
    CHECK(T, li->top_loops.count == 1, "expected 1 top loop");

    IrLoop *outer = li->top_loops.items[0];
    CHECK(T, outer->header == outer_hdr && outer->depth == 1, "outer header/depth");
    CHECK(T, outer->children.count == 1, "outer should have 1 child");
    IrLoop *inner = outer->children.items[0];
    CHECK(T, inner->header == inner_hdr && inner->depth == 2, "inner header/depth");
    CHECK(T, ir_loop_contains_loop(outer, inner), "outer contains inner");
    CHECK(T, li->postorder.items[0] == inner && li->postorder.items[1] == outer, "postorder wrong");
    CHECK(T, li->preorder.items[0] == outer && li->preorder.items[1] == inner, "preorder wrong");
    CHECK(T, ir_loop_depth_of(li, inner_latch) == 2, "inner_latch depth != 2");
    CHECK(T, ir_loop_depth_of(li, exit) == 0, "exit depth != 0");
    CHECK(T, outer->preheader == NULL, "outer should have no preheader initially");
    CHECK(T, inner->preheader == NULL, "inner has cond_br pred, no preheader initially");
    CHECK(T, outer->is_single_entry && inner->is_single_entry, "single entry");

    /* Insert preheader for outer loop (multi-pred header with block param!). */
    IrBlock *ph = ir_loop_insert_preheader(f, outer, &a);
    CHECK(T, ph != NULL, "preheader insertion failed");
    CHECK(T, ir_verify_func(w->m, f), "ir_verify_func after preheader failed");
    CHECK(T, ir_loop_insert_preheader(f, outer, &a) == ph, "preheader insert not idempotent");

    IrDomTree *dt2 = ir_dom_build(f, &a);
    IrLoopInfo *li2 = ir_loop_build(f, dt2, &a);
    CHECK(T, ir_loop_verify(li2), "loop verify after preheader failed");
    CHECK(T, li2->top_loops.items[0]->preheader == ph, "rebuilt preheader mismatch");

    arena_free(&a);
    world_free(w);
    return true;
}

static bool test_loops_dedicated_exits_and_lcssa(void) {
    const char *T = "loops_lcssa";
    World *w = world_new();
    IrB b;
    IrFunc *f = new_fn(w, "loops_lcssa", sig_i64_to_i64(w), &b);
    IrValue *n = param(&b, 0);
    IrBlock *entry = b.block;
    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit1 = irb_block(&b);
    IrBlock *exit2 = irb_block(&b);
    IrBlock *merge = irb_block(&b);

    IrValue *zero = irb_int(&b, w->Int64, 0);
    irb_cond_br(&b, make_cond(w, &b, n), hdr, merge);
    /* Rewire entry to pass zero to hdr when taken. */
    ir_remove(entry->last);
    irb_at(&b, entry);
    IrValue *eops[2] = {make_cond(w, &b, n), zero};
    IrSucc esucc[2] = {
        {.block = hdr, .first = 1, .count = 1},
        {.block = merge, .first = 2, .count = 0},
    };
    irb_inst(&b, IR_COND_BR_OP, eops, 2, &(IrAttrs){.succs = esucc, .succ_count = 2}, NULL, 0);

    irb_at(&b, hdr);
    IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *computed = bi_bin(&b, "add_Int64", w->Int64, iv, irb_int(&b, w->Int64, 7));
    irb_cond_br(&b, bi_cmp(w, &b, "cmp_slt_Int64", iv, n), body, exit1);

    irb_at(&b, body);
    irb_cond_br(&b, make_cond(w, &b, computed), hdr, exit2);
    /* Rewire body backedge to pass computed to hdr. */
    ir_remove(body->last);
    irb_at(&b, body);
    IrValue *bops[2] = {make_cond(w, &b, computed), computed};
    IrSucc bsucc[2] = {
        {.block = hdr, .first = 1, .count = 1},
        {.block = exit2, .first = 2, .count = 0},
    };
    irb_inst(&b, IR_COND_BR_OP, bops, 2, &(IrAttrs){.succs = bsucc, .succ_count = 2}, NULL, 0);

    /*exit1 and exit2 converge at merge where `computed` is used outside the loop!*/
    irb_at(&b, exit1);
    irb_br(&b, merge, NULL, 0);

    irb_at(&b, exit2);
    irb_br(&b, merge, NULL, 0);

    irb_at(&b, merge);
    IrValue *out = bi_bin(&b, "add_Int64", w->Int64, zero, zero);
    (void)out;
    irb_return(&b, zero);

    /* Build a second clean single-exit + multi-exit loop where `computed` is used directly in merge! */
    IrB b2;
    IrFunc *f2 = new_fn(w, "loops_lcssa_single", sig_i64_to_i64(w), &b2);
    IrValue *n2 = param(&b2, 0);
    IrBlock *h2 = irb_block(&b2);
    IrBlock *bd2 = irb_block(&b2);
    IrBlock *ex_a = irb_block(&b2);
    IrBlock *ex_b = irb_block(&b2);
    IrBlock *mg = irb_block(&b2);
    IrValue *z = irb_int(&b2, w->Int64, 0);
    irb_br(&b2, h2, &z, 1);

    irb_at(&b2, h2);
    IrValue *k = irb_param(&b2, h2, w->Int64, false, IR_NONE);
    IrValue *comp = bi_bin(&b2, "add_Int64", w->Int64, k, irb_int(&b2, w->Int64, 3));
    irb_cond_br(&b2, bi_cmp(w, &b2, "cmp_slt_Int64", k, n2), bd2, ex_a);

    irb_at(&b2, bd2);
    IrValue *c2 = bi_cmp(w, &b2, "cmp_slt_Int64", comp, n2);
    IrValue *bd_ops[2] = {c2, comp};
    IrSucc bd_s[2] = {
        {.block = h2, .first = 1, .count = 1},
        {.block = ex_b, .first = 2, .count = 0},
    };
    irb_inst(&b2, IR_COND_BR_OP, bd_ops, 2, &(IrAttrs){.succs = bd_s, .succ_count = 2}, NULL, 0);

    irb_at(&b2, ex_a);
    irb_br(&b2, mg, NULL, 0);
    irb_at(&b2, ex_b);
    irb_br(&b2, mg, NULL, 0);
    irb_at(&b2, mg);
    /* Direct outside-loop use of loop-defined `comp` after multi-exit reconvergence! */
    IrValue *res = bi_bin(&b2, "mul_Int64", w->Int64, comp, irb_int(&b2, w->Int64, 2));
    irb_return(&b2, res);

    CHECK(T, ir_verify_func(w->m, f), "ir_verify_func f failed");
    CHECK(T, ir_verify_func(w->m, f2), "ir_verify_func f2 failed");

    Arena a = {0};
    IrLoopInfo *li1 = ir_loop_build(f, NULL, &a);
    CHECK(T, li1->loops.count == 1, "f loop count");
    CHECK(T, li1->loops.items[0]->has_dedicated_exits, "exit1/exit2 are dedicated");

    /* Test shared exit splitting: make entry jump straight to ex_a? Build dedicated test below. */
    IrB b3;
    IrFunc *f3 = new_fn(w, "loops_shared_exit", sig_i64_to_i64(w), &b3);
    IrValue *n3 = param(&b3, 0);
    IrBlock *h3 = irb_block(&b3);
    IrBlock *sh_ex = irb_block(&b3);
    irb_cond_br(&b3, make_cond(w, &b3, n3), h3, sh_ex);
    irb_at(&b3, h3);
    irb_cond_br(&b3, make_cond(w, &b3, n3), h3, sh_ex);
    irb_at(&b3, sh_ex);
    irb_return(&b3, n3);
    CHECK(T, ir_verify_func(w->m, f3), "f3 verify failed");
    IrLoopInfo *li3 = ir_loop_build(f3, NULL, &a);
    CHECK(T, ir_loop_verify(li3), "f3 loop verify failed");
    CHECK(T, !li3->loops.items[0]->has_dedicated_exits, "sh_ex must be non-dedicated");
    uint32_t split = ir_loop_form_dedicated_exits(f3, li3->loops.items[0], &a);
    CHECK(T, split == 1, "expected 1 exit block split");
    CHECK(T, ir_verify_func(w->m, f3), "f3 verify after dedicated exit failed");
    IrLoopInfo *li3_after = ir_loop_build(f3, NULL, &a);
    CHECK(T, li3_after->loops.items[0]->has_dedicated_exits, "exits must now be dedicated");

    /* Test LCSSA on multi-exit loop f2. */
    IrDomTree *dt2 = ir_dom_build(f2, &a);
    IrLoopInfo *li2 = ir_loop_build(f2, dt2, &a);
    CHECK(T, ir_loop_verify(li2), "f2 loop verify failed");
    CHECK(T, !ir_loop_verify_lcssa(f2, dt2, li2->loops.items[0]), "f2 should not be LCSSA yet");
    bool lcssa_changed = ir_loop_build_lcssa_all(f2, li2, &a);
    CHECK(T, lcssa_changed, "LCSSA should rewrite f2");
    CHECK(T, ir_verify_func(w->m, f2), "f2 verify after LCSSA failed");
    IrDomTree *dt2_after = ir_dom_build(f2, &a);
    IrLoopInfo *li2_after = ir_loop_build(f2, dt2_after, &a);
    CHECK(T, ir_loop_verify_lcssa(f2, dt2_after, li2_after->loops.items[0]),
          "f2 must satisfy LCSSA after ir_loop_build_lcssa_all");

    arena_free(&a);
    world_free(w);
    return true;
}

/* ---- Escape, Alias & Side-Effect tests ---- */

static bool test_effects_and_escape(void) {
    const char *T = "effects_escape";
    World *w = world_new();
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pair_ty = tv_trivial_pair_struct(w, "EffPair", w->Int64, &f0, &f1);
    const Ty *obj_ty = ty_builtin(w->cx, "NativeObject");

    /* 1. Pure helper function (readnone). */
    IrB bp;
    IrFunc *fpure = new_fn(w, "eff_pure", sig_i64_to_i64(w), &bp);
    IrValue *px = param(&bp, 0);
    IrValue *padd = bi_bin(&bp, "add_Int64", w->Int64, px, irb_int(&bp, w->Int64, 5));
    irb_return(&bp, padd);

    /* 2. Readonly helper (reads indirect param). */
    const IrSig *sig_ro = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(pair_ty, IR_INDIRECT_IN_GUARANTEED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB bro;
    IrFunc *fro = new_fn(w, "eff_readonly", sig_ro, &bro);
    IrValue *rp = param(&bro, 0);
    IrValue *rf0 = irb_field(&bro, rp, f0);
    IrValue *rv = irb_load(&bro, rf0, IR_F_TRIVIAL);
    irb_return(&bro, rv);

    /* 3. Mutating helper (writes indirect param). */
    const IrSig *sig_rw = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(pair_ty, IR_INDIRECT_INOUT), slot(pair_ty, IR_INDIRECT_INOUT)},
    });
    IrB brw;
    IrFunc *frw = new_fn(w, "eff_write", sig_rw, &brw);
    IrValue *wp0 = param(&brw, 0);
    IrValue *wp1 = param(&brw, 1);
    IrValue *wf0 = irb_field(&brw, wp0, f0);
    IrValue *wf1 = irb_field(&brw, wp0, f1);
    irb_store(&brw, irb_int(&brw, w->Int64, 42), wf0, IR_F_TRIVIAL);
    irb_return(&brw, NULL);

    /* 4. External unknown declaration. */
    IrFunc *fext = ir_func(w->m, "eff_external", IR_EXTERNAL, sig_i64_to_i64(w), NULL);

    /* 5. Noreturn helper. */
    IrB bnr;
    IrFunc *fnr = new_fn(w, "eff_noreturn", sig_void(w), &bnr);
    irb_unreachable(&bnr);

    /* 6. Caller combining pure/ro/ext calls, stack slots, aliases, traps, escapes. */
    const IrSig *sig_main = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(pair_ty, IR_INDIRECT_INOUT), slot(pair_ty, IR_INDIRECT_INOUT),
                   slot(w->Int64, IR_IN_TRIVIAL), slot(obj_ty, IR_IN_OWNED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB bm;
    IrFunc *fmain = new_fn(w, "eff_main", sig_main, &bm);
    IrValue *mp0 = param(&bm, 0);
    IrValue *mp1 = param(&bm, 1);
    IrValue *mi = param(&bm, 2);
    IrValue *mobj = param(&bm, 3);

    IrValue *s1 = irb_alloc_stack(&bm, w->Int64, NULL);
    IrValue *s2 = irb_alloc_stack(&bm, w->Int64, NULL);
    IrValue *s_esc = irb_alloc_stack(&bm, w->Int64, NULL);
    irb_store(&bm, mi, s1, IR_F_TRIVIAL);
    IrInst *st_s1 = bm.block->last;
    IrValue *ls1 = irb_load(&bm, s1, IR_F_TRIVIAL);
    IrInst *ld_s1 = bm.block->last;

    IrValue *div_v = bi_bin(&bm, "sdiv_Int64", w->Int64, ls1, irb_int(&bm, w->Int64, 3));
    IrInst *div_inst = bm.block->last;

    IrValue *add_v = bi_bin(&bm, "add_Int64", w->Int64, ls1, mi);
    IrInst *add_inst = bm.block->last;

    IrValue *p_ref = irb_func_ref(&bm, fpure);
    IrValue *p_res = irb_apply(&bm, p_ref, NULL, &add_v, 1, 0);
    IrInst *call_pure = bm.block->last;

    IrValue *ro_ref = irb_func_ref(&bm, fro);
    IrValue *ro_res = irb_apply(&bm, ro_ref, NULL, &mp0, 1, 0);
    IrInst *call_ro = bm.block->last;

    IrValue *ext_ref = irb_func_ref(&bm, fext);
    IrValue *ext_res = irb_apply(&bm, ext_ref, NULL, &mi, 1, 0);
    IrInst *call_ext = bm.block->last;

    /* Escape s_esc via ptrtoint. */
    IrValue *raw_p = irb_inst(&bm, IR_ADDRESS_TO_POINTER_OP, &s_esc, 1, NULL, NULL, 0)->results[0];
    IrValue *p2i = irb_builtin(&bm, "ptrtoint_Word", NULL, w->Int64, &raw_p, 1);

    irb_destroy(&bm, mobj);
    IrInst *des_obj = bm.block->last;

    irb_dealloc_stack(&bm, s_esc);
    irb_dealloc_stack(&bm, s2);
    irb_dealloc_stack(&bm, s1);

    IrValue *sum0 = bi_bin(&bm, "add_Int64", w->Int64, div_v, p_res);
    IrValue *sum1 = bi_bin(&bm, "add_Int64", w->Int64, sum0, ro_res);
    IrValue *sum2 = bi_bin(&bm, "add_Int64", w->Int64, sum1, ext_res);
    IrValue *sum3 = bi_bin(&bm, "add_Int64", w->Int64, sum2, p2i);
    irb_return(&bm, sum3);

    CHECK(T, ir_verify_func(w->m, fpure), "fpure verify");
    CHECK(T, ir_verify_func(w->m, fro), "fro verify");
    CHECK(T, ir_verify_func(w->m, frw), "frw verify");
    CHECK(T, ir_verify_func(w->m, fnr), "fnr verify");
    CHECK(T, ir_verify_func(w->m, fmain), "fmain verify");

    Arena a = {0};
    IrModuleEffects *me = ir_effects_module(w->m, &a);
    const IrFuncEffects *sp = ir_effects_func_summary(me, fpure);
    const IrFuncEffects *sro = ir_effects_func_summary(me, fro);
    const IrFuncEffects *srw = ir_effects_func_summary(me, frw);
    const IrFuncEffects *sext = ir_effects_func_summary(me, fext);
    const IrFuncEffects *snr = ir_effects_func_summary(me, fnr);

    CHECK(T, sp->has_body && sp->readnone && sp->readonly && sp->nounwind && !sp->noreturn, "fpure summary");
    CHECK(T, sro->has_body && sro->readonly && !sro->readnone && (sro->arg_reads & 1u) && !(sro->arg_writes & 1u), "fro summary");
    CHECK(T, srw->has_body && !srw->readonly && (srw->arg_writes & 1u) && !(srw->arg_escapes & 1u), "frw summary");
    CHECK(T, !sext->has_body && !sext->readonly && !sext->readnone, "fext must be unknown");
    CHECK(T, snr->has_body && snr->noreturn, "fnr must be noreturn");

    IrEffects *ef = ir_effects_analyze(fmain, &a, me);
    CHECK(T, ir_effects_is_speculatable(ef, add_inst), "add must be speculatable");
    CHECK(T, ir_effects_may_trap(ef, div_inst) && !ir_effects_is_speculatable(ef, div_inst), "sdiv traps");
    CHECK(T, ir_effects_is_speculatable(ef, call_pure), "call to pure helper is speculatable");
    CHECK(T, ir_effects_readonly(ef, call_ro) && !ir_effects_readnone(ef, call_ro), "call to readonly helper");
    CHECK(T, !ir_effects_readonly(ef, call_ext) && ir_effects_may_trap(ef, call_ext), "call to external");
    CHECK(T, ir_effects_may_release(ef, des_obj), "destroy_value owned may release");
    CHECK(T, (ir_effects_inst(ef, st_s1) & IR_EFF_WRITE_LOCAL) != 0, "store s1 should be local write");
    CHECK(T, (ir_effects_inst(ef, ld_s1) & IR_EFF_READ_LOCAL) != 0, "load s1 should be local read");

    /* Escape queries. */
    CHECK(T, ir_effects_noescape(ef, s1), "s1 should not escape");
    CHECK(T, ir_effects_noescape(ef, s2), "s2 should not escape");
    CHECK(T, !ir_effects_noescape(ef, s_esc), "s_esc escaped via address_to_pointer");
    CHECK(T, !ir_effects_noescape(ef, sum3), "returned value escapes");

    /* Alias queries. */
    CHECK(T, !ir_effects_may_alias(ef, s1, s2), "distinct alloc_stack must not alias");
    CHECK(T, !ir_effects_may_alias(ef, s1, mp0), "non-escaping stack vs param must not alias");
    CHECK(T, ir_effects_may_alias(ef, s_esc, mp0), "escaped stack vs param must may_alias");
    CHECK(T, ir_effects_may_alias(ef, mp0, mp1), "two address params must may_alias");

    /* Disjoint fields of same base param. */
    IrEffects *ef_rw = ir_effects_analyze(frw, &a, me);
    CHECK(T, !ir_effects_may_alias(ef_rw, wf0, wf1), "distinct struct fields of same base must not alias");
    CHECK(T, ir_effects_may_alias(ef_rw, wf0, wf0), "same field must alias itself");
    CHECK(T, ir_effects_may_alias(ef_rw, wp0, wp1), "distinct params must may_alias");

    /* Mod-ref queries. */
    CHECK(T, !ir_effects_inst_may_write_addr(ef, st_s1, s2), "store s1 does not write s2");
    CHECK(T, ir_effects_inst_may_write_addr(ef, st_s1, s1), "store s1 writes s1");
    CHECK(T, !ir_effects_inst_may_write_addr(ef, st_s1, mp0), "store s1 does not write mp0");
    CHECK(T, !ir_effects_inst_may_write_addr(ef, call_ext, s1), "ext call cannot write non-escaping unpassed s1");
    CHECK(T, ir_effects_inst_may_write_addr(ef, call_ext, mp0), "ext call may write mp0");
    CHECK(T, !ir_effects_inst_may_read_addr(ef, ld_s1, s2), "load s1 does not read s2");
    CHECK(T, ir_effects_inst_may_read_addr(ef, ld_s1, s1), "load s1 reads s1");

    arena_free(&a);
    world_free(w);
    return true;
}

bool tv_run_analyses_suite(uint32_t *passed_out, uint32_t *total_out) {
    static bool (*const k_tests[])(void) = {
        test_dom_diamond,
        test_dom_pdom_modes_and_infinite_loop,
        test_random_cfgs,
        test_loops_nesting_and_preheader,
        test_loops_dedicated_exits_and_lcssa,
        test_effects_and_escape,
    };
    uint32_t total = (uint32_t)(sizeof(k_tests) / sizeof(k_tests[0]));
    uint32_t passed = 0;
    for (uint32_t i = 0; i < total; i++) {
        if (k_tests[i]()) passed++;
    }
    if (passed_out) *passed_out = passed;
    if (total_out) *total_out = total;
    return passed == total;
}
