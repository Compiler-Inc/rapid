/*
 * mem_opt.c: soundness, promotion, aliasing, refusal, and planted-bug tests
 * for one/ir_opt_mem.c (general CFG-wide Mem2Reg + recursive SROA).
 */
#include "ir_opt_mem.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

typedef struct MemCase {
    const char *name;
    const IrSig *(*sig)(World *w);
    void (*build)(World *w, IrB *b);
    void (*build_oracle)(World *w, IrB *b); /* optional pure SSA oracle */
    uint32_t tv_flags;
    bool expect_zero_allocs;
    bool expect_no_change;
    bool enable_debug_vars;
} MemCase;

typedef struct MemPlantedCase {
    const char *name;
    const IrSig *(*sig)(World *w);
    void (*build_before)(World *w, IrB *b);
    void (*build_after)(World *w, IrB *b);
    uint32_t tv_flags;
} MemPlantedCase;

static uint32_t count_alloc_stacks(const IrFunc *f) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP) n++;
        }
    }
    return n;
}

static bool has_load_after_dealloc(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_DEALLOC_STACK_OP || i->operand_count != 1) continue;
            const IrValue *slot = i->operands[0];
            for (const IrInst *u = i->next; u; u = u->next) {
                if (u->op == IR_LOAD_OP && u->operand_count == 1 && u->operands[0] == slot)
                    return true;
            }
        }
    }
    return false;
}

static uint32_t count_block_params(const IrFunc *f) {
    uint32_t n = 0;
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        n += f->blocks.items[b]->params.count;
    }
    return n;
}

static void enable_debug_vars(World *w, bool on) {
    OneOptions *opts = ONE_NEW(w->cx->arena, OneOptions);
    *opts = *w->cx->options;
    opts->debug_variables = on;
    w->cx->options = opts;
}

static IrValue *bi_add64(World *w, IrB *b, IrValue *x, IrValue *y) {
    IrValue *args[2] = {x, y};
    return irb_builtin(b, "add_Int64", NULL, w->Int64, args, 2);
}

static IrValue *bi_slt64(World *w, IrB *b, IrValue *x, IrValue *y) {
    IrValue *args[2] = {x, y};
    return irb_builtin(b, "cmp_slt_Int64", NULL, w->Int1, args, 2);
}

static IrFunc *decl_obs(World *w, const char *name, const Ty *t) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(t, IR_IN_TRIVIAL)},
    }), NULL);
}

static IrFunc *decl_take_addr(World *w, const char *name, const Ty *t) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(t, IR_INDIRECT_INOUT)},
    }), NULL);
}

/* ---- Signatures ---- */

static const IrSig *sig_i_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_c_ii_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_ii_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_c_iii_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_alias_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_INDIRECT_INOUT),
                   slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_alias_pair(World *w) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "M2RPairA", w->Int64, &f0, &f1);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(pt, IR_INDIRECT_INOUT), slot(pt, IR_INDIRECT_INOUT),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

/* ---- Positive Mem2Reg cases ---- */

static void mc_diamond_int(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt); irb_store(b, x, s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, bf); irb_store(b, y, s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_diamond_one_branch(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt); irb_store(b, y, s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_loop_acc(World *w, IrB *b) {
    IrValue *n = param(b, 0);
    IrValue *sum = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *idx = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrValue *one = irb_int(b, w->Int64, 1);
    irb_store(b, z, sum, IR_F_TRIVIAL);
    irb_store(b, z, idx, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, hdr);
    IrValue *i0 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_cond_br(b, bi_slt64(w, b, i0, n), body, exit);
    irb_at(b, body);
    IrValue *s0 = irb_load(b, sum, IR_F_TRIVIAL);
    IrValue *i1 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, s0, i1), sum, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, i1, one), idx, IR_F_TRIVIAL);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, exit);
    IrValue *res = irb_load(b, sum, IR_F_TRIVIAL);
    irb_dealloc_stack(b, idx);
    irb_dealloc_stack(b, sum);
    irb_return(b, res);
}

static void mc_loop_break_exit(World *w, IrB *b) {
    IrValue *c = param(b, 0), *a = param(b, 1), *bv = param(b, 2), *n = param(b, 3);
    IrValue *x = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *idx = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrValue *one = irb_int(b, w->Int64, 1);
    irb_store(b, a, x, IR_F_TRIVIAL);
    irb_store(b, z, idx, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *brk = irb_block(b),
            *cont = irb_block(b), *exit = irb_block(b);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, hdr);
    IrValue *iv = irb_load(b, idx, IR_F_TRIVIAL);
    irb_cond_br(b, bi_slt64(w, b, iv, n), body, exit);
    irb_at(b, body);
    irb_cond_br(b, c, brk, cont);
    irb_at(b, brk);
    irb_store(b, bv, x, IR_F_TRIVIAL);
    irb_br(b, exit, NULL, 0);
    irb_at(b, cont);
    IrValue *xv = irb_load(b, x, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, xv, one), x, IR_F_TRIVIAL);
    IrValue *iv2 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, iv2, one), idx, IR_F_TRIVIAL);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, exit);
    IrValue *res = irb_load(b, x, IR_F_TRIVIAL);
    irb_dealloc_stack(b, idx);
    irb_dealloc_stack(b, x);
    irb_return(b, res);
}

static void mc_switch_value(World *w, IrB *b) {
    IrValue *sel = param(b, 0), *x = param(b, 1);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *b0 = irb_block(b), *b1 = irb_block(b), *bd = irb_block(b), *bm = irb_block(b);
    IrCase cases[3] = {
        {.number = 0, .is_default = false},
        {.number = 1, .is_default = false},
        {.is_default = true},
    };
    IrSucc succs[3] = {
        {.block = b0, .first = 1, .count = 0},
        {.block = b1, .first = 1, .count = 0},
        {.block = bd, .first = 1, .count = 0},
    };
    (void)irb_inst(b, IR_SWITCH_VALUE_OP, &sel, 1,
                   &(IrAttrs){.cases = cases, .case_count = 3, .succs = succs, .succ_count = 3},
                   NULL, 0);
    irb_at(b, b0); irb_store(b, irb_int(b, w->Int64, 10), s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, b1); irb_store(b, bi_add64(w, b, x, irb_int(b, w->Int64, 20)), s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, bd); irb_store(b, x, s, IR_F_TRIVIAL); irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_calls_and_traps(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    (void)CALL(b, decl_obs(w, "obs_m2r", w->Int64), y);
    irb_cond_fail(b, c, "boom");
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_alias_params(World *w, IrB *b) {
    IrValue *p0 = param(b, 0), *p1 = param(b, 1), *c = param(b, 2), *v = param(b, 3);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, v, s, IR_F_TRIVIAL);
    irb_store(b, v, p0, IR_F_TRIVIAL);
    IrValue *t = irb_int(b, w->Int64, 99);
    irb_store(b, t, p1, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    IrValue *e0 = irb_load(b, p0, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, e0, irb_int(b, w->Int64, 1)), s, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_static_begin_access(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *am = irb_begin_access(b, s, IR_ACCESS_MODIFY, false);
    irb_store(b, x, am, IR_F_TRIVIAL);
    irb_end_access(b, am);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    IrValue *am2 = irb_begin_access(b, s, IR_ACCESS_MODIFY, false);
    irb_store(b, y, am2, IR_F_TRIVIAL);
    irb_end_access(b, am2);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *ar = irb_begin_access(b, s, IR_ACCESS_READ, false);
    IrValue *r = irb_load(b, ar, IR_F_TRIVIAL);
    irb_end_access(b, ar);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_dead_slot(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, x);
}

static void mc_chain_two_slots(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s1 = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *s2 = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s1, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    IrValue *v1 = irb_load(b, s1, IR_F_TRIVIAL);
    irb_store(b, v1, s2, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bf);
    irb_store(b, y, s2, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s2, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s2);
    irb_dealloc_stack(b, s1);
    irb_return(b, r);
}

static void mc_trivial_phi_elim(World *w, IrB *b) {
    IrValue *n = param(b, 0);
    IrValue *ro = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *idx = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *sum = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 7), ro, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 0), idx, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 0), sum, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, hdr);
    IrValue *i0 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_cond_br(b, bi_slt64(w, b, i0, n), body, exit);
    irb_at(b, body);
    IrValue *k = irb_load(b, ro, IR_F_TRIVIAL);
    IrValue *s0 = irb_load(b, sum, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, s0, k), sum, IR_F_TRIVIAL);
    IrValue *i1 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, i1, irb_int(b, w->Int64, 1)), idx, IR_F_TRIVIAL);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, exit);
    IrValue *res = irb_load(b, sum, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sum);
    irb_dealloc_stack(b, idx);
    irb_dealloc_stack(b, ro);
    irb_return(b, res);
}

/* ---- Positive Recursive SROA cases ---- */

static void mc_sroa_struct_loop(World *w, IrB *b) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "M2RPt", w->Int64, &f0, &f1);
    IrValue *n = param(b, 0);
    IrValue *s = irb_alloc_stack(b, pt, NULL);
    IrValue *idx = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *init_f[2] = {irb_int(b, w->Int64, 1), irb_int(b, w->Int64, 2)};
    irb_store(b, irb_struct(b, pt, init_f, 2), s, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 0), idx, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, hdr);
    IrValue *i0 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_cond_br(b, bi_slt64(w, b, i0, n), body, exit);
    irb_at(b, body);
    IrValue *pa = irb_field(b, s, f0);
    IrValue *pb = irb_field(b, s, f1);
    IrValue *va = irb_load(b, pa, IR_F_TRIVIAL);
    IrValue *vb = irb_load(b, pb, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, va, vb), pa, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, vb, irb_int(b, w->Int64, 1)), pb, IR_F_TRIVIAL);
    IrValue *i1 = irb_load(b, idx, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, i1, irb_int(b, w->Int64, 1)), idx, IR_F_TRIVIAL);
    irb_br(b, hdr, NULL, 0);
    irb_at(b, exit);
    IrValue *whole = irb_load(b, s, IR_F_TRIVIAL);
    IrValue *ea = irb_field(b, whole, f0);
    IrValue *eb = irb_field(b, whole, f1);
    irb_dealloc_stack(b, idx);
    irb_dealloc_stack(b, s);
    irb_return(b, bi_add64(w, b, ea, eb));
}

static void mc_project_before_write(World *w, IrB *b) {
    const Dcl *first, *second;
    const Ty *pair = tv_trivial_pair_struct(w, "Fields", w->Int64, &first, &second);
    const Ty *tuple = ty_tuple(w->cx, (TyElem[]){{.type = pair}, {.type = w->Int64}}, 2);
    IrValue *x = param(b, 0), *y = param(b, 1);
    IrValue *value = irb_struct(b, pair, (IrValue *[]){x, y}, 2);
    IrValue *addr = irb_alloc_stack(b, tuple, NULL);
    irb_store(b, irb_tuple(b, tuple, (IrValue *[]){value, y}, 2), addr, IR_F_TRIVIAL);
    IrValue *read = irb_begin_access(b, addr, IR_ACCESS_READ, false);
    IrValue *snapshot = irb_load(b, read, IR_F_TRIVIAL);
    irb_end_access(b, read);
    irb_store(b, y, irb_field(b, irb_elem(b, addr, 0), first), IR_F_TRIVIAL);
    irb_dealloc_stack(b, addr);
    irb_return(b, irb_field(b, irb_elem(b, snapshot, 0), first));
}

static void or_project_before_write(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static void mc_sroa_tuple_diamond(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    const Ty *tt = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int64}}, 2);
    IrValue *s = irb_alloc_stack(b, tt, NULL);
    IrValue *elems[2] = {x, y};
    irb_store(b, irb_tuple(b, tt, elems, 2), s, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    IrValue *p0 = irb_elem(b, s, 0);
    irb_store(b, y, p0, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *whole = irb_load(b, s, IR_F_TRIVIAL);
    IrValue *r = bi_add64(w, b, irb_elem(b, whole, 0), irb_elem(b, whole, 1));
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_sroa_nested_struct_tuple(World *w, IrB *b) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "M2RInner", w->Int64, &f0, &f1);
    const Ty *tt = ty_tuple(w->cx, (TyElem[]){{.type = pt}, {.type = w->Int64}}, 2);
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, tt, NULL);
    IrValue *pf[2] = {x, y};
    IrValue *pv = irb_struct(b, pt, pf, 2);
    IrValue *tf[2] = {pv, x};
    irb_store(b, irb_tuple(b, tt, tf, 2), s, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    IrValue *inner_addr = irb_elem(b, s, 0);
    IrValue *fa = irb_field(b, inner_addr, f0);
    irb_store(b, y, fa, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *whole = irb_load(b, s, IR_F_TRIVIAL);
    IrValue *w0 = irb_elem(b, whole, 0);
    IrValue *w1 = irb_elem(b, whole, 1);
    IrValue *sum = bi_add64(w, b, irb_field(b, w0, f0), irb_field(b, w0, f1));
    IrValue *r = bi_add64(w, b, sum, w1);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_sroa_copy_addr_alias(World *w, IrB *b) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "M2RPairA", w->Int64, &f0, &f1);
    IrValue *p0 = param(b, 0), *p1 = param(b, 1), *v = param(b, 2);
    IrValue *s = irb_alloc_stack(b, pt, NULL);
    irb_copy_addr(b, p0, s, IR_F_INIT);
    IrValue *fa = irb_field(b, s, f0);
    irb_store(b, v, fa, IR_F_TRIVIAL);
    irb_copy_addr(b, s, p1, IR_F_TAKE);
    IrValue *whole = irb_load(b, p1, IR_F_TRIVIAL);
    IrValue *r = bi_add64(w, b, irb_field(b, whole, f0), irb_field(b, whole, f1));
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_sroa_single_field_struct(World *w, IrB *b) {
    const Dcl *fv = NULL;
    const Ty *wt = tv_swift_value_struct(w, "M2RWrap", w->Int64, &fv);
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, wt, NULL);
    irb_store(b, irb_struct(b, wt, &x, 1), s, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    IrValue *fp = irb_field(b, s, fv);
    irb_store(b, y, fp, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_field(b, irb_load(b, s, IR_F_TRIVIAL), fv);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

/* Unused placeholder removed. */

/* ---- Negative refusal cases (must NOT promote) ---- */

static void mc_refuse_escaped_addr(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    (void)CALL(b, decl_take_addr(w, "esc_fn", w->Int64), s);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_refuse_load_borrow(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    IrValue *lb = irb_inst(b, IR_LOAD_BORROW_OP, &s, 1, NULL, NULL, 0)->results[0];
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_end_borrow(b, lb);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_refuse_dynamic_access(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *am = irb_begin_access(b, s, IR_ACCESS_MODIFY, true);
    irb_store(b, x, am, IR_F_TRIVIAL);
    irb_end_access(b, am);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_refuse_uninit_read(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    (void)y;
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    irb_cond_br(b, c, bt, bm);
    irb_at(b, bt);
    irb_store(b, x, s, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void mc_refuse_debug_pinned(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrScope *sc = ONE_NEW(w->cx->arena, IrScope);
    *sc = (IrScope){.var = w->a_var, .value = s, .id = b->f->scopes.count};
    *ONE_PUSH(w->cx->arena, &b->f->scopes) = sc;
    irb_store(b, x, s, IR_F_TRIVIAL);
    IrValue *r = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

/* ---- Planted-bug cases ---- */

static void pb_wrong_phi_edge_after(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrValue *p = irb_param(b, bm, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt); irb_br(b, bm, &y, 1); /* BUG: swapped x/y */
    irb_at(b, bf); irb_br(b, bm, &x, 1);
    irb_at(b, bm); irb_return(b, p);
}

static void pb_alias_reorder_before(World *w, IrB *b) {
    IrValue *p0 = param(b, 0), *p1 = param(b, 1), *c = param(b, 2), *v = param(b, 3);
    (void)c;
    irb_store(b, v, p0, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 99), p1, IR_F_TRIVIAL);
    irb_return(b, irb_load(b, p0, IR_F_TRIVIAL));
}

static void pb_alias_reorder_after(World *w, IrB *b) {
    IrValue *p0 = param(b, 0), *p1 = param(b, 1), *c = param(b, 2), *v = param(b, 3);
    (void)c;
    irb_store(b, v, p0, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 99), p1, IR_F_TRIVIAL);
    irb_return(b, v); /* BUG: ignores aliasing store via p1 */
}

static void pb_drop_trap_after(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    (void)c;
    (void)CALL(b, decl_obs(w, "obs_m2r", w->Int64), y);
    /* BUG: dropped cond_fail */
    irb_return(b, x);
}

static void pb_sroa_swap_fields_after(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    (void)c; (void)x;
    irb_return(b, bi_add64(w, b, y, y)); /* BUG: always uses y */
}

static void pb_wrong_loop_init_after(World *w, IrB *b) {
    IrValue *n = param(b, 0);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    IrValue *p_sum = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *p_idx = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *one = irb_int(b, w->Int64, 1);
    IrValue *init[2] = {one, irb_int(b, w->Int64, 0)}; /* BUG: sum starts at 1 instead of 0 */
    irb_br(b, hdr, init, 2);
    irb_at(b, hdr);
    irb_cond_br(b, bi_slt64(w, b, p_idx, n), body, exit);
    irb_at(b, body);
    IrValue *nxt[2] = {bi_add64(w, b, p_sum, p_idx), bi_add64(w, b, p_idx, one)};
    irb_br(b, hdr, nxt, 2);
    irb_at(b, exit);
    irb_return(b, p_sum);
}

static void pb_uninit_zero_after(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    (void)y;
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    IrValue *p = irb_param(b, bm, w->Int64, false, IR_NONE);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrSucc succs[2] = {
        {.block = bt, .first = 1, .count = 0},
        {.block = bm, .first = 1, .count = 1},
    };
    IrValue *cops[2] = {c, z};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bt); irb_br(b, bm, &x, 1);
    irb_at(b, bm); irb_return(b, p); /* BUG: replaces uninit read with 0 */
}

/* Pure SSA oracles for cases whose `before` uses begin_access / element_addr / copy_addr. */
static void or_static_begin_access(World *w, IrB *b) {
    (void)w;
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    IrValue *p = irb_param(b, bm, w->Int64, false, IR_NONE);
    IrSucc succs[2] = {{.block = bt, .first = 1, .count = 0}, {.block = bm, .first = 1, .count = 1}};
    IrValue *cops[2] = {c, x};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bt); irb_br(b, bm, &y, 1);
    irb_at(b, bm); irb_return(b, p);
}

static void or_sroa_struct_loop(World *w, IrB *b) {
    IrValue *n = param(b, 0);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    IrValue *pa = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *pb = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *pi = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *one = irb_int(b, w->Int64, 1);
    IrValue *init[3] = {one, irb_int(b, w->Int64, 2), irb_int(b, w->Int64, 0)};
    irb_br(b, hdr, init, 3);
    irb_at(b, hdr);
    irb_cond_br(b, bi_slt64(w, b, pi, n), body, exit);
    irb_at(b, body);
    IrValue *nxt[3] = {bi_add64(w, b, pa, pb), bi_add64(w, b, pb, one), bi_add64(w, b, pi, one)};
    irb_br(b, hdr, nxt, 3);
    irb_at(b, exit);
    irb_return(b, bi_add64(w, b, pa, pb));
}

static void or_sroa_tuple_diamond(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    IrValue *p0 = irb_param(b, bm, w->Int64, false, IR_NONE);
    IrSucc succs[2] = {{.block = bt, .first = 1, .count = 0}, {.block = bm, .first = 1, .count = 1}};
    IrValue *cops[2] = {c, x};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bt); irb_br(b, bm, &y, 1);
    irb_at(b, bm); irb_return(b, bi_add64(w, b, p0, y));
}

static void or_sroa_nested_struct_tuple(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrBlock *bt = irb_block(b), *bm = irb_block(b);
    IrValue *p0 = irb_param(b, bm, w->Int64, false, IR_NONE);
    IrSucc succs[2] = {{.block = bt, .first = 1, .count = 0}, {.block = bm, .first = 1, .count = 1}};
    IrValue *cops[2] = {c, x};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bt); irb_br(b, bm, &y, 1);
    irb_at(b, bm); irb_return(b, bi_add64(w, b, bi_add64(w, b, p0, y), x));
}

static void or_sroa_copy_addr_alias(World *w, IrB *b) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "M2RPairA", w->Int64, &f0, &f1);
    IrValue *p0 = param(b, 0), *p1 = param(b, 1), *v = param(b, 2);
    IrValue *in = irb_load(b, p0, IR_F_TRIVIAL);
    IrValue *f1v = irb_field(b, in, f1);
    IrValue *fv[2] = {v, f1v};
    irb_store(b, irb_struct(b, pt, fv, 2), p1, IR_F_TRIVIAL);
    IrValue *whole = irb_load(b, p1, IR_F_TRIVIAL);
    irb_return(b, bi_add64(w, b, irb_field(b, whole, f0), irb_field(b, whole, f1)));
}

static void mc_refuse_nontrivial_enum(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Choice, NULL);
    IrValue *ev = irb_enum(b, w->Choice, w->case_num, x);
    irb_store(b, ev, s, IR_F_INIT);
    IrCase cases[3] = {
        {.decl = w->case_none}, {.decl = w->case_one}, {.decl = w->case_num},
    };
    IrValue *sel_ops[4] = {s, irb_int(b, w->Int64, 0), irb_int(b, w->Int64, 1),
                           irb_int(b, w->Int64, 2)};
    IrValue *tag = irb_inst(b, IR_SELECT_ENUM_ADDR_OP, sel_ops, 4,
                            &(IrAttrs){.ty = w->Int64, .cases = cases, .case_count = 3},
                            NULL, 0)->results[0];
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, tag);
}

static void mc_refuse_nontrivial_struct(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Pair, NULL);
    IrValue *p0 = irb_field(b, s, w->pair_x);
    IrValue *p1 = irb_field(b, s, w->pair_y);
    IrFunc *mk = declare(w, "mk_obj_m2r", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .results = {slot(w->Obj, IR_OUT_OWNED)},
    }), NULL);
    irb_store(b, CALL0(b, mk), p0, IR_F_INIT);
    irb_store(b, CALL0(b, mk), p1, IR_F_INIT);
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, x);
}

static void mc_nested_loops(World *w, IrB *b) {
    IrValue *n = param(b, 0), *m = param(b, 1);
    IrValue *i_slot = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *j_slot = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *acc_slot = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrValue *one = irb_int(b, w->Int64, 1);
    irb_store(b, z, i_slot, IR_F_TRIVIAL);
    irb_store(b, z, acc_slot, IR_F_TRIVIAL);
    IrBlock *ohdr = irb_block(b), *obody = irb_block(b), *ihdr = irb_block(b),
            *ibody = irb_block(b), *olatch = irb_block(b), *exit = irb_block(b);
    irb_br(b, ohdr, NULL, 0);
    irb_at(b, ohdr);
    irb_cond_br(b, bi_slt64(w, b, irb_load(b, i_slot, IR_F_TRIVIAL), n), obody, exit);
    irb_at(b, obody);
    irb_store(b, z, j_slot, IR_F_TRIVIAL);
    irb_br(b, ihdr, NULL, 0);
    irb_at(b, ihdr);
    irb_cond_br(b, bi_slt64(w, b, irb_load(b, j_slot, IR_F_TRIVIAL), m), ibody, olatch);
    irb_at(b, ibody);
    IrValue *a = irb_load(b, acc_slot, IR_F_TRIVIAL);
    IrValue *iv = irb_load(b, i_slot, IR_F_TRIVIAL);
    IrValue *jv = irb_load(b, j_slot, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, a, bi_add64(w, b, iv, jv)), acc_slot, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, jv, one), j_slot, IR_F_TRIVIAL);
    irb_br(b, ihdr, NULL, 0);
    irb_at(b, olatch);
    irb_store(b, bi_add64(w, b, irb_load(b, i_slot, IR_F_TRIVIAL), one), i_slot, IR_F_TRIVIAL);
    irb_br(b, ohdr, NULL, 0);
    irb_at(b, exit);
    IrValue *res = irb_load(b, acc_slot, IR_F_TRIVIAL);
    irb_dealloc_stack(b, acc_slot);
    irb_dealloc_stack(b, j_slot);
    irb_dealloc_stack(b, i_slot);
    irb_return(b, res);
}

/* ---- Regression: single-payload enum SROA load; dealloc_stack; switch_enum ---- */

static void spe_load_switch(World *w, IrB *b, bool forward) {
    const Dcl *some_d = NULL, *none_d = NULL;
    const Ty *opt_ty = tv_trivial_opt_enum(w, "SpeOptInt", w->Int64, &some_d, &none_d);
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, opt_ty, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrBlock *bsome = irb_block(b), *bnone = irb_block(b);
    IrValue *pv = irb_param(b, bsome, w->Int64, false, IR_NONE);
    IrValue *extra = forward ? irb_param(b, bsome, w->Int64, false, IR_NONE) : NULL;
    IrValue *alt = forward ? irb_param(b, bnone, w->Int64, false, IR_NONE) : y;
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, irb_enum(b, opt_ty, some_d, x), s, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bf);
    irb_store(b, irb_enum(b, opt_ty, none_d, NULL), s, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *lv = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    IrCase cases[2] = {{.decl = some_d}, {.decl = none_d}};
    IrSucc succs[2] = {{.block = bsome, .first = 1, .count = forward},
                       {.block = bnone, .first = 1u + forward, .count = forward}};
    IrValue *args[] = {lv, y, x};
    (void)irb_inst(b, IR_SWITCH_ENUM_OP, args, forward ? 3 : 1,
                   &(IrAttrs){.cases = cases, .case_count = 2, .succs = succs, .succ_count = 2},
                   NULL, 0);
    irb_at(b, bsome);
    if (extra) pv = irb_builtin(b, "sub_Int64", NULL, w->Int64, (IrValue *[]){pv, extra}, 2);
    irb_return(b, pv);
    irb_at(b, bnone); irb_return(b, alt);
}

static void mc_spe_load_dealloc_switch(World *w, IrB *b) {
    spe_load_switch(w, b, false);
}

static void mc_spe_forward_edges(World *w, IrB *b) {
    spe_load_switch(w, b, true);
}

static void mc_spe_load_dealloc_copy(World *w, IrB *b) {
    const Dcl *some_d = NULL, *none_d = NULL;
    const Ty *opt_ty = tv_trivial_opt_enum(w, "SpeOptInt2", w->Int64, &some_d, &none_d);
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s2 = irb_alloc_stack(b, opt_ty, NULL);
    IrValue *s1 = irb_alloc_stack(b, opt_ty, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrBlock *bsome = irb_block(b), *bnone = irb_block(b);
    IrValue *pv = irb_param(b, bsome, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, irb_enum(b, opt_ty, some_d, x), s1, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bf);
    irb_store(b, irb_enum(b, opt_ty, none_d, NULL), s1, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *v1 = irb_load(b, s1, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s1);
    irb_store(b, v1, s2, IR_F_TRIVIAL);
    IrValue *v2 = irb_load(b, s2, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s2);
    IrCase cases[2] = {{.decl = some_d}, {.decl = none_d}};
    IrSucc succs[2] = {{.block = bsome, .first = 1, .count = 0},
                       {.block = bnone, .first = 1, .count = 0}};
    (void)irb_inst(b, IR_SWITCH_ENUM_OP, &v2, 1,
                   &(IrAttrs){.cases = cases, .case_count = 2, .succs = succs, .succ_count = 2},
                   NULL, 0);
    irb_at(b, bsome); irb_return(b, pv);
    irb_at(b, bnone); irb_return(b, y);
}

/* ---- Regression: mem2reg preserving existing block params on multi-pred targets ---- */

static void mc_m2r_existing_param_multipred(World *w, IrB *b) {
    IrValue *c = param(b, 0), *a = param(b, 1), *bv = param(b, 2), *n = param(b, 3);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrValue *existing = irb_param(b, bm, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, a, s, IR_F_TRIVIAL);
    irb_br(b, bm, &bv, 1);
    irb_at(b, bf);
    irb_store(b, n, s, IR_F_TRIVIAL);
    irb_br(b, bm, &a, 1);
    irb_at(b, bm);
    IrValue *lv = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, bi_add64(w, b, existing, lv));
}

static void mc_m2r_existing_param_loop(World *w, IrB *b) {
    IrValue *n = param(b, 0);
    IrValue *acc = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 0), acc, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit_bb = irb_block(b);
    IrValue *idx = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *z = irb_int(b, w->Int64, 0);
    irb_br(b, hdr, &z, 1);
    irb_at(b, hdr);
    irb_cond_br(b, bi_slt64(w, b, idx, n), body, exit_bb);
    irb_at(b, body);
    IrValue *cur = irb_load(b, acc, IR_F_TRIVIAL);
    irb_store(b, bi_add64(w, b, cur, idx), acc, IR_F_TRIVIAL);
    IrValue *nxt = bi_add64(w, b, idx, irb_int(b, w->Int64, 1));
    irb_br(b, hdr, &nxt, 1);
    irb_at(b, exit_bb);
    IrValue *res = irb_load(b, acc, IR_F_TRIVIAL);
    irb_dealloc_stack(b, acc);
    irb_return(b, res);
}

static void mc_m2r_existing_condbr_multipred(World *w, IrB *b) {
    IrValue *c = param(b, 0), *a = param(b, 1), *bv = param(b, 2), *n = param(b, 3);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, a, s, IR_F_TRIVIAL);
    IrBlock *bf = irb_block(b), *bm = irb_block(b);
    IrValue *existing = irb_param(b, bm, w->Int64, false, IR_NONE);
    IrSucc succs[2] = {{.block = bm, .first = 1, .count = 1},
                       {.block = bf, .first = 2, .count = 0}};
    IrValue *cops[2] = {c, bv};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bf);
    irb_store(b, n, s, IR_F_TRIVIAL);
    irb_br(b, bm, &a, 1);
    irb_at(b, bm);
    IrValue *lv = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, bi_add64(w, b, existing, lv));
}

static void mc_m2r_existing_param_implicit_switch(World *w, IrB *b) {
    const Dcl *some_d = NULL, *none_d = NULL;
    const Ty *opt_ty = tv_trivial_opt_enum(w, "M2RImpOpt", w->Int64, &some_d, &none_d);
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    IrBlock *b0 = irb_block(b), *b1 = irb_block(b), *bm = irb_block(b);
    IrValue *existing = irb_param(b, bm, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, b0, b1);
    irb_at(b, b0);
    IrValue *opt = irb_enum(b, opt_ty, some_d, x);
    IrBlock *bnone = irb_block(b);
    IrCase cases[2] = {{.decl = some_d}, {.decl = none_d}};
    IrSucc succs[2] = {{.block = bm, .first = 1, .count = 0},
                       {.block = bnone, .first = 1, .count = 0}};
    (void)irb_inst(b, IR_SWITCH_ENUM_OP, &opt, 1,
                   &(IrAttrs){.cases = cases, .case_count = 2, .succs = succs, .succ_count = 2},
                   NULL, 0);
    irb_at(b, bnone);
    irb_dealloc_stack(b, s);
    irb_return(b, y);
    irb_at(b, b1);
    irb_store(b, y, s, IR_F_TRIVIAL);
    irb_br(b, bm, &y, 1);
    irb_at(b, bm);
    IrValue *lv = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, bi_add64(w, b, existing, lv));
}

static void mc_m2r_existing_param_trivial_drop(World *w, IrB *b) {
    /* Multi-pred merge block with existing param `existing` AND a promoted slot
     * whose phi turns out trivial (both preds store `a`), verifying
     * remove_block_param_and_edges preserves `existing` on every edge. */
    IrValue *c = param(b, 0), *a = param(b, 1), *bv = param(b, 2), *n = param(b, 3);
    (void)n;
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrValue *existing = irb_param(b, bm, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, a, s, IR_F_TRIVIAL);
    irb_br(b, bm, &bv, 1);
    irb_at(b, bf);
    irb_store(b, a, s, IR_F_TRIVIAL);
    irb_br(b, bm, &a, 1);
    irb_at(b, bm);
    IrValue *lv = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, bi_add64(w, b, existing, lv));
}

static void pb_spe_load_after_dealloc_after(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1), *y = param(b, 2);
    IrValue *ts = irb_alloc_stack(b, w->Int1, NULL);
    IrValue *ps = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bm = irb_block(b);
    IrBlock *bsome = irb_block(b), *bnone = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, x, ps, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int1, 0), ts, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bf);
    irb_store(b, irb_int(b, w->Int64, 0), ps, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int1, 1), ts, IR_F_TRIVIAL);
    irb_br(b, bm, NULL, 0);
    irb_at(b, bm);
    IrValue *lt = irb_load(b, ts, IR_F_TRIVIAL);
    IrValue *lp = irb_load(b, ps, IR_F_TRIVIAL);
    irb_dealloc_stack(b, ps);
    irb_dealloc_stack(b, ts);
    IrValue *pv = irb_param(b, bsome, w->Int64, false, IR_NONE);
    IrSucc succs[2] = {{.block = bsome, .first = 1, .count = 1},
                       {.block = bnone, .first = 2, .count = 0}}; /* BUG: swapped arms! */
    IrValue *cops[2] = {lt, lp};
    (void)irb_inst(b, IR_COND_BR_OP, cops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    irb_at(b, bsome); irb_return(b, pv);
    irb_at(b, bnone); irb_return(b, y);
}

static const MemCase k_cases[] = {
    {"m2r_diamond_int", sig_c_ii_i, mc_diamond_int, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_diamond_one_branch", sig_c_ii_i, mc_diamond_one_branch, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_loop_acc", sig_i_i, mc_loop_acc, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_loop_break_exit", sig_c_iii_i, mc_loop_break_exit, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_nested_loops", sig_ii_i, mc_nested_loops, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_switch_value", sig_ii_i, mc_switch_value, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_calls_and_traps", sig_c_ii_i, mc_calls_and_traps, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_alias_params", sig_alias_i, mc_alias_params, NULL, TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS, true, false, false},
    {"m2r_static_begin_access", sig_c_ii_i, mc_static_begin_access, or_static_begin_access, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_dead_slot", sig_i_i, mc_dead_slot, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_chain_two_slots", sig_c_ii_i, mc_chain_two_slots, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_trivial_phi_elim", sig_i_i, mc_trivial_phi_elim, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"sroa_struct_loop", sig_i_i, mc_sroa_struct_loop, or_sroa_struct_loop, TV_F_OPT_DEFAULT, true, false, false},
    {"sroa_tuple_diamond", sig_c_ii_i, mc_sroa_tuple_diamond, or_sroa_tuple_diamond, TV_F_OPT_DEFAULT, true, false, false},
    {"project_before_write", sig_ii_i, mc_project_before_write, or_project_before_write, TV_F_OPT_DEFAULT, true, false, false},
    {"sroa_nested_struct_tuple", sig_c_ii_i, mc_sroa_nested_struct_tuple, or_sroa_nested_struct_tuple, TV_F_OPT_DEFAULT, true, false, false},
    {"sroa_copy_addr_alias", sig_alias_pair, mc_sroa_copy_addr_alias, or_sroa_copy_addr_alias, TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS, true, false, false},
    {"sroa_single_field_struct", sig_c_ii_i, mc_sroa_single_field_struct, or_static_begin_access, TV_F_OPT_DEFAULT, true, false, false},
    {"spe_load_dealloc_switch", sig_c_ii_i, mc_spe_load_dealloc_switch, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"spe_forward_edges", sig_c_ii_i, mc_spe_forward_edges, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"spe_load_dealloc_copy", sig_c_ii_i, mc_spe_load_dealloc_copy, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_existing_param_multipred", sig_c_iii_i, mc_m2r_existing_param_multipred, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_existing_param_loop", sig_i_i, mc_m2r_existing_param_loop, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_existing_condbr_multipred", sig_c_iii_i, mc_m2r_existing_condbr_multipred, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_existing_param_implicit_switch", sig_c_ii_i, mc_m2r_existing_param_implicit_switch, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_existing_param_trivial_drop", sig_c_iii_i, mc_m2r_existing_param_trivial_drop, NULL, TV_F_OPT_DEFAULT, true, false, false},
    {"m2r_refuse_nontrivial_enum", sig_i_i, mc_refuse_nontrivial_enum, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_nontrivial_struct", sig_i_i, mc_refuse_nontrivial_struct, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_escaped_addr", sig_i_i, mc_refuse_escaped_addr, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_load_borrow", sig_i_i, mc_refuse_load_borrow, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_dynamic_access", sig_i_i, mc_refuse_dynamic_access, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_uninit_read", sig_c_ii_i, mc_refuse_uninit_read, NULL, TV_F_OPT_DEFAULT, false, true, false},
    {"m2r_refuse_debug_pinned", sig_i_i, mc_refuse_debug_pinned, NULL, TV_F_OPT_DEFAULT, false, true, true},
};

static const MemPlantedCase k_planted[] = {
    {"pb_m2r_wrong_phi_edge", sig_c_ii_i, mc_diamond_int, pb_wrong_phi_edge_after, TV_F_OPT_DEFAULT},
    {"pb_m2r_alias_reorder", sig_alias_i, pb_alias_reorder_before, pb_alias_reorder_after, TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS},
    {"pb_m2r_drop_trap", sig_c_ii_i, mc_calls_and_traps, pb_drop_trap_after, TV_F_OPT_DEFAULT},
    {"pb_sroa_swap_fields", sig_c_ii_i, mc_sroa_tuple_diamond, pb_sroa_swap_fields_after, TV_F_OPT_DEFAULT},
    {"pb_m2r_wrong_loop_init", sig_i_i, mc_loop_acc, pb_wrong_loop_init_after, TV_F_OPT_DEFAULT},
    {"pb_m2r_uninit_zero", sig_c_ii_i, mc_refuse_uninit_read, pb_uninit_zero_after, TV_F_OPT_DEFAULT},
    {"pb_spe_load_after_dealloc", sig_c_ii_i, mc_spe_load_dealloc_switch, pb_spe_load_after_dealloc_after, TV_F_OPT_DEFAULT},
};

/* ---- P1 & mixed-aggregate SROA targeted regression tests ---- */

static bool test_aggregate_edges(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int64}}, 2);
    IrFunc *fn[2];
    IrBlock *join = NULL;
    for (unsigned k = 0; k < 2; ++k) {
        IrB b = begin(w, k ? "split" : "original", sig_c_iii_i(w), NULL);
        fn[k] = b.f;
        b.f->stage = IR_CANONICAL;
        IrValue *x = param(&b, 1), *y = param(&b, 2), *z = param(&b, 3);
        IrValue *left = irb_tuple(&b, pair, (IrValue *[]){x, z}, 2);
        IrValue *right = irb_tuple(&b, pair, (IrValue *[]){y, z}, 2);
        join = irb_block(&b);
        IrSucc edges[] = {{join, 1, 2}, {join, 3, 2}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){param(&b, 0), left, y, right, x}, 5,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, join);
        IrValue *agg = irb_param(&b, join, pair, false, IR_NONE);
        IrValue *other = irb_param(&b, join, w->Int64, false, IR_NONE);
        IrValue *sum = bi_add64(w, &b, irb_elem(&b, agg, 0), irb_elem(&b, agg, 1));
        irb_return(&b, irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){sum, other}, 2));
    }
    Arena a; arena_init(&a, 16384);
    bool ok = ir_verify_func(w->m, fn[0]) && ir_verify_func(w->m, fn[1]) &&
              ir_opt_mem_split_values(w->m, fn[1], &a) && ir_verify_func(w->m, fn[1]) &&
              join->params.count == 2 && join->params.items[0]->ty == w->Int64 &&
              join->params.items[1]->ty == w->Int64 && !ir_opt_mem_split_values(w->m, fn[1], &a) &&
              tv_validate_with(w, fn[0], fn[1], 64, 64, 9347, TV_F_OPT_DEFAULT).ok;
    arena_free(&a);
    world_free(w);
    return ok;
}

static bool test_projected_borrow(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Obj}, {.type = w->Int64}}, 2);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(pair, IR_INDIRECT_IN_GUARANTEED), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    Arena a; arena_init(&a, 16384);
    bool ok = true;
    for (unsigned whole = 0; whole < 2; ++whole) {
        IrB b = begin(w, whole ? "whole" : "projected", sig, NULL);
        b.f->stage = IR_CANONICAL;
        IrValue *v = irb_load_borrow(&b, param(&b, 0));
        IrValue *n = irb_elem(&b, v, 1);
        if (whole) irb_inst(&b, IR_FIX_LIFETIME_OP, &v, 1, NULL, NULL, 0);
        IrBlock *paths[] = {irb_block(&b), irb_block(&b)};
        irb_cond_br(&b, param(&b, 1), paths[0], paths[1]);
        for (unsigned j = 0; j < 2; ++j) {
            irb_at(&b, paths[j]);
            IrValue *obj = irb_elem(&b, v, 0);
            irb_inst(&b, IR_FIX_LIFETIME_OP, &obj, 1, NULL, NULL, 0);
            irb_end_borrow(&b, v);
            irb_return(&b, n);
        }
        ok &= ir_verify_func(w->m, b.f) && ir_opt_mem_split_values(w->m, b.f, &a) == !whole &&
              ir_verify_func(w->m, b.f) && !!v->def->block == !!whole;
        if (!ok || whole) continue;
        IrValue *obj = paths[0]->first->operands[0];
        ok &= obj->ty == w->Obj && obj->def->op == IR_LOAD_BORROW_OP;
        for (unsigned j = 0; j < 2; ++j) {
            IrInst *ret = paths[j]->last;
            ok &= ret->operands[0]->def->op == IR_LOAD_OP && ret->operands[0]->ty == w->Int64 &&
                  ret->prev->op == IR_END_BORROW_OP && ret->prev->operands[0] == obj &&
                  paths[j]->first->operands[0] == obj;
        }
    }
    arena_free(&a);
    world_free(w);
    return ok;
}

static bool test_projection_barriers(void) {
    enum { LOCAL, WRITE, CALL, BRANCH, LOOP, READ_LOOP, CALL_LOOP };
    bool ok = true;
    for (unsigned mode = LOCAL; mode <= CALL_LOOP; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Obj}, {.type = w->Int64}}, 2);
        IrB b = begin(w, "reads", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(pair, IR_INDIRECT_INOUT), slot(w->Int1, IR_IN_TRIVIAL),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        }), NULL);
        b.f->stage = IR_CANONICAL;
        IrValue *base = param(&b, 0), *flag = param(&b, 1), *x = param(&b, 2);
        IrValue *field = irb_elem(&b, base, 1);
        IrValue *a = irb_load(&b, field, IR_F_TRIVIAL);
        IrBlock *write = NULL;
        if (mode == LOCAL) {
            IrValue *temp = irb_alloc_stack(&b, w->Int64, NULL);
            irb_store(&b, x, temp, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, temp);
        } else if (mode == CALL) {
            (void)CALL(&b, decl_take_addr(w, "update", pair), base);
        } else if (mode == WRITE) {
            irb_store(&b, x, field, IR_F_TRIVIAL);
        } else {
            write = irb_block(&b);
            IrBlock *read = irb_block(&b);
            if (mode >= LOOP) irb_br(&b, read, NULL, 0);
            else irb_cond_br(&b, flag, write, read);
            irb_at(&b, write);
            if (mode == CALL_LOOP) (void)CALL(&b, decl_take_addr(w, "update", pair), base);
            else if (mode != READ_LOOP) irb_store(&b, x, field, IR_F_TRIVIAL);
            irb_br(&b, read, NULL, 0);
            irb_at(&b, read);
        }
        IrValue *z = irb_load(&b, irb_elem(&b, base, 1), IR_F_TRIVIAL);
        if (mode >= LOOP) {
            IrBlock *done = irb_block(&b);
            irb_cond_br(&b, bi_slt64(w, &b, z, x), write, done);
            irb_at(&b, done);
        }
        irb_return(&b, bi_add64(w, &b, a, z));
        ok &= ir_verify_func(w->m, b.f) && ir_opt_finish_projections(w->m, b.f) &&
              ir_verify_func(w->m, b.f) && (z->def->block == NULL) == (mode == LOCAL || mode == READ_LOOP);
        world_free(w);
    }
    return ok;
}

static bool test_repeated_choice(void) {
    enum { SAME, DIFFERENT, TRAP };
    bool ok = true;
    for (unsigned mode = SAME; mode <= TRAP; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrFunc *fn[2];
        IrInst *second[2] = {0};
        for (unsigned copy = 0; copy < 2; ++copy) {
            IrB b = begin(w, copy ? "fold" : "original", sig_c_iii_i(w), NULL);
            fn[copy] = b.f;
            b.f->stage = IR_CANONICAL;
            IrValue *flag = param(&b, 0), *x = param(&b, 1), *y = param(&b, 2), *z = param(&b, 3);
            IrValue *values[2];
            for (unsigned pass = 0; pass < 2; ++pass) {
                IrBlock *left = irb_block(&b), *right = irb_block(&b), *join = irb_block(&b);
                IrBlock *head = b.block;
                irb_cond_br(&b, flag, left, right);
                if (pass) second[copy] = head->last;
                irb_at(&b, left);
                if (pass && mode == TRAP) irb_cond_fail(&b, bi_slt64(w, &b, x, y), "order");
                IrValue *l = bi_add64(w, &b, pass && mode == DIFFERENT ? z : x, y);
                irb_br(&b, join, &l, 1);
                irb_at(&b, right);
                IrValue *r = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){x, z}, 2);
                irb_br(&b, join, &r, 1);
                irb_at(&b, join);
                values[pass] = irb_param(&b, join, w->Int64, false, IR_NONE);
            }
            irb_return(&b, bi_add64(w, &b, values[0], values[1]));
        }
        ok &= ir_verify_func(w->m, fn[0]) && ir_verify_func(w->m, fn[1]) &&
              ir_opt_finish_projections(w->m, fn[1]) && ir_verify_func(w->m, fn[1]) &&
              (second[1]->block == NULL) == (mode == SAME) &&
              tv_validate_with(w, fn[0], fn[1], 64, 64, 3742, TV_F_OPT_DEFAULT).ok;
        if (mode == SAME) {
            /* Changing which value a repeated test selects must still fail. */
            IrSucc *arms = second[0]->at.succs;
            IrSucc tmp = arms[0];
            arms[0] = arms[1];
            arms[1] = tmp;
            ok &= ir_verify_func(w->m, fn[0]) &&
                  !tv_check_sym_with(w, fn[0], fn[1], 64, 4, TV_F_OPT_DEFAULT).ok;
        }
        world_free(w);
    }
    return ok;
}

static bool test_projected_offsets(void) {
    bool ok = true;
    for (unsigned dynamic = 0; dynamic < 2; ++dynamic) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Obj}, {.type = w->Int64}}, 2);
        IrB b = begin(w, "offsets", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Pointer, IR_IN_TRIVIAL), slot(w->Word, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        }), NULL);
        b.f->stage = IR_CANONICAL;
        IrValue *p = param(&b, 0), *n = dynamic ? param(&b, 1) : irb_int(&b, w->Word, 16);
        IrValue *start = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){p, n}, 2, NULL, NULL, 0)->results[0];
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, start, pair);
        IrValue *obj = irb_load_borrow(&b, irb_elem(&b, base, 0));
        IrValue *field = irb_elem(&b, base, 1);
        IrValue *v = irb_load(&b, field, IR_F_TRIVIAL);
        irb_inst(&b, IR_FIX_LIFETIME_OP, &obj, 1, NULL, NULL, 0);
        irb_end_borrow(&b, obj);
        irb_return(&b, v);
        ok &= ir_verify_func(w->m, b.f) && ir_opt_finish_projections(w->m, b.f) && ir_verify_func(w->m, b.f);
        IrValue *addr = v->def->operands[0];
        if (dynamic) ok &= addr == field;
        else {
            IrInst *d = addr->def;
            uint64_t offset;
            ok &= d && d->op == IR_POINTER_TO_ADDRESS_OP && d->operands[0]->def &&
                  d->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                  d->operands[0]->def->operands[0] == p &&
                  ir_opt_integer_literal(d->operands[0]->def->operands[1], &offset, NULL) && offset == 24;
        }
        world_free(w);
    }
    return ok;
}

static bool test_pointer_round_trip(void) {
    bool ok = true;
    for (unsigned mode = 0; mode < 3; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *raw = ty_builtin(w->cx, "RawPointer");
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *result = mode == 1 ? ty_builtin(w->cx, "Int32") : w->Int64;
        IrB b = begin(w, "pointer_round_trip", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(raw, IR_IN_TRIVIAL), slot(word, IR_IN_TRIVIAL)},
            .results = {slot(result, IR_OUT_TRIVIAL)},
        }), NULL);
        b.f->stage = IR_CANONICAL;
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, param(&b, 0), w->Int64);
        IrValue *addr = mode == 2 ? base :
            irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *[]){base, param(&b, 1)}, 2, NULL, NULL, 0)->results[0];
        IrValue *ptr = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
        IrValue *cast = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, result);
        IrValue *v = irb_load(&b, cast, IR_F_TRIVIAL);
        irb_return(&b, v);
        ok &= ir_verify_func(w->m, b.f) && ir_opt_finish_projections(w->m, b.f) &&
              ir_verify_func(w->m, b.f) && v->def->operands[0] == (mode == 1 ? cast : addr);
        world_free(w);
    }
    return ok;
}

static bool test_projected_tag(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Dcl *some, *none;
    const Ty *opt = tv_trivial_opt_enum(w, "Maybe", w->Int64, &some, &none);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = opt}, {.type = w->Int64}}, 2);
    IrB b = begin(w, "projected_tag", sig_i_i(w), NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *x = param(&b, 0);
    IrValue *p = irb_alloc_stack(&b, pair, NULL);
    IrValue *tag = irb_elem(&b, p, 0);
    irb_store(&b, irb_enum(&b, opt, some, x), tag, IR_F_TRIVIAL);
    IrValue *fallback = irb_elem(&b, p, 1);
    irb_store(&b, irb_int(&b, w->Int64, 0), fallback, IR_F_TRIVIAL);
    IrBlock *yes = irb_block(&b), *no = irb_block(&b);
    IrCase cases[] = {{.decl = some}, {.decl = none}};
    IrSucc dests[] = {{.block = yes, .first = 1}, {.block = no, .first = 1}};
    irb_inst(&b, IR_SWITCH_ENUM_ADDR_OP, &tag, 1,
             &(IrAttrs){.cases = cases, .case_count = 2, .succs = dests, .succ_count = 2}, NULL, 0);
    irb_at(&b, yes);
    IrValue *addr = irb_inst(&b, IR_ENUM_DATA_ADDR_OP, &tag, 1,
                             &(IrAttrs){.decl = some}, NULL, 0)->results[0];
    IrValue *payload = irb_load(&b, addr, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, p);
    irb_return(&b, payload);
    irb_at(&b, no);
    IrValue *other = irb_load(&b, fallback, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, p);
    irb_return(&b, other);
    Arena arena; arena_init(&arena, 16384);
    bool ok = ir_verify_func(w->m, b.f) && ir_opt_mem_pass(w->m, b.f, &arena) &&
              ir_verify_func(w->m, b.f) && !count_alloc_stacks(b.f) && yes->last->operands[0] == x;
    arena_free(&arena);
    world_free(w);
    return ok;
}

static bool test_neg_non_entry_block_param_ptr(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *pair_ty = ty_tuple(w->cx, (const TyElem[]){
        {.type = w->Int64}, {.type = w->Int64},
    }, 2);
    const Ty *outer_ty = ty_tuple(w->cx, (const TyElem[]){
        {.type = pair_ty}, {.type = pair_ty},
    }, 2);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(outer_ty, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "non_entry_bp_alias", sig, NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *flag = b.block->params.items[0];
    IrValue *v_in = b.block->params.items[1];
    IrValue *outer = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                              &(IrAttrs){.ty = outer_ty}, NULL, 0)->results[0];
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){v_in, outer}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *e0_ad = irb_inst(&b, IR_TUPLE_ELEMENT_ADDR_OP, &outer, 1,
                              &(IrAttrs){.index = 0}, NULL, 0)->results[0];
    IrValue *e1_ad = irb_inst(&b, IR_TUPLE_ELEMENT_ADDR_OP, &outer, 1,
                              &(IrAttrs){.index = 1}, NULL, 0)->results[0];
    IrValue *c9 = irb_int(&b, w->Int64, 9);
    IrValue *p99 = irb_inst(&b, IR_TUPLE_OP, (IrValue *const[]){c9, c9}, 2,
                            &(IrAttrs){.ty = pair_ty}, NULL, 0)->results[0];
    IrBlock *left = irb_block(&b);
    IrBlock *right = irb_block(&b);
    IrBlock *merge = irb_block(&b);
    IrValue *p = irb_param(&b, merge, pair_ty, true, IR_NONE);
    irb_cond_br(&b, flag, left, right);
    irb_at(&b, left);
    irb_br(&b, merge, &e0_ad, 1);
    irb_at(&b, right);
    irb_br(&b, merge, &e1_ad, 1);
    irb_at(&b, merge);
    /* Load 16-byte tuple through non-entry block param `p`, store to `e0_ad`
     * (which `p` may alias!), then extract element 0 and 1. */
    IrValue *ld = irb_inst(&b, IR_LOAD_OP, &p, 1,
                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){p99, e0_ad}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *e0 = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &ld, 1,
                           &(IrAttrs){.index = 0}, NULL, 0)->results[0];
    IrValue *e1 = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &ld, 1,
                           &(IrAttrs){.index = 1}, NULL, 0)->results[0];
    IrValue *sum = bi_add64(w, &b, e0, e1);
    irb_inst(&b, IR_DEALLOC_STACK_OP, &outer, 1, NULL, NULL, 0);
    irb_return(&b, sum);

    bool ok = ir_verify_func(w->m, b.f);
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_mem_pass(w->m, b.f, &a);
    arena_free(&a);
    ok = ok && ir_verify_func(w->m, b.f);
    /* Neither tuple element load may be sunk past the aliasing store to `e0_ad`. */
    bool saw_store = false;
    bool load_after_store = false;
    for (const IrInst *i = merge->first; i; i = i->next) {
        if (i->op == IR_STORE_OP) saw_store = true;
        if (saw_store && i->op == IR_LOAD_OP) load_after_store = true;
    }
    ok = ok && saw_store && !load_after_store;
    world_free(w);
    return ok;
}

static bool test_mixed_aggregate_inout_sroa(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    /* Reuse World.Trio: mixed struct { a: Obj, b: Obj, n: Int64, t: (Obj, Obj) } */
    const Ty *s_ty = w->Trio;
    const Dcl *f_owned = w->trio_fields[0];
    const Dcl *f_cursor = w->trio_fields[2];
    IrFunc *bump_owned = declare(w, "bump_owned", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Obj, IR_INDIRECT_INOUT)},
    }), NULL);

    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(s_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "mixed_sroa_loop", sig, NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *self = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrValue *z = irb_int(&b, w->Int64, 0);
    IrValue *one = irb_int(&b, w->Int64, 1);
    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    irb_br(&b, hdr, &z, 1);

    irb_at(&b, hdr);
    IrValue *cond = bi_slt64(w, &b, iv, n);
    irb_cond_br(&b, cond, body, exit_bb);

    irb_at(&b, body);
    IrValue *own_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                               &(IrAttrs){.decl = f_owned}, NULL, 0)->results[0];
    IrValue *fref = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                             &(IrAttrs){.func = bump_owned}, NULL, 0)->results[0];
    irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){fref, own_ad}, 2, NULL, NULL, 0);
    IrValue *cur_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                               &(IrAttrs){.decl = f_cursor}, NULL, 0)->results[0];
    IrValue *cur_v = irb_inst(&b, IR_LOAD_OP, &cur_ad, 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cur_n = bi_add64(w, &b, cur_v, one);
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){cur_n, cur_ad}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *iv_n = bi_add64(w, &b, iv, one);
    irb_br(&b, hdr, &iv_n, 1);

    irb_at(&b, exit_bb);
    IrValue *cur_ea = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                               &(IrAttrs){.decl = f_cursor}, NULL, 0)->results[0];
    IrValue *cur_ev = irb_inst(&b, IR_LOAD_OP, &cur_ea, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    irb_return(&b, cur_ev);

    bool ok = ir_verify_func(w->m, b.f);
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_mem_pass(w->m, b.f, &a);
    arena_free(&a);
    ok = ok && ch && ir_verify_func(w->m, b.f);
    /* Verify loop body no longer loads or stores self.n! */
    uint32_t body_loads = 0, body_stores = 0;
    for (const IrInst *i = body->first; i; i = i->next) {
        if (i->op == IR_LOAD_OP) body_loads++;
        if (i->op == IR_STORE_OP) body_stores++;
    }
    /* And second run must be idempotent (return false — guaranteed termination!). */
    Arena a2; arena_init(&a2, 64u * 1024u);
    bool ch2 = ir_opt_mem_pass(w->m, b.f, &a2);
    arena_free(&a2);
    ok = ok && body_loads == 0u && body_stores == 0u && !ch2;
    world_free(w);
    return ok;
}

static bool test_mem2reg_try_apply_per_edge(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    IrFunc *may_fail = declare(w, "may_fail_step", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(w->Error, IR_OUT_OWNED),
    }), NULL);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(w->Error, IR_OUT_OWNED),
    });
    IrB b = begin(w, "m2r_try_apply_edge", sig, NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *flag = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrValue *acc = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                            &(IrAttrs){.ty = w->Int64}, NULL, 0)->results[0];
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){x, acc}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrBlock *then_bb = irb_block(&b);
    IrBlock *else_bb = irb_block(&b);
    IrBlock *join_bb = irb_block(&b);
    IrBlock *err_bb = irb_block(&b);
    IrBlock *ok_bb = irb_block(&b);
    irb_cond_br(&b, flag, then_bb, else_bb);

    irb_at(&b, then_bb);
    IrValue *one = irb_int(&b, w->Int64, 1);
    IrValue *x1 = bi_add64(w, &b, x, one);
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){x1, acc}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&b, join_bb, NULL, 0);

    irb_at(&b, else_bb);
    IrValue *two = irb_int(&b, w->Int64, 2);
    IrValue *x2 = bi_add64(w, &b, x, two);
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){x2, acc}, 2,
             &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&b, join_bb, NULL, 0);

    irb_at(&b, join_bb);
    IrValue *cur = irb_inst(&b, IR_LOAD_OP, &acc, 1,
                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *fref = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                             &(IrAttrs){.func = may_fail}, NULL, 0)->results[0];
    IrValue *okv = irb_param(&b, ok_bb, w->Int64, false, IR_NONE);
    IrValue *errv = irb_param(&b, err_bb, w->Error, false, IR_OWNED);
    irb_try_apply(&b, fref, NULL, &cur, 1, 0, ok_bb, err_bb);

    irb_at(&b, ok_bb);
    irb_inst(&b, IR_DEALLOC_STACK_OP, &acc, 1, NULL, NULL, 0);
    irb_return(&b, okv);

    irb_at(&b, err_bb);
    irb_inst(&b, IR_DEALLOC_STACK_OP, &acc, 1, NULL, NULL, 0);
    irb_inst(&b, IR_THROW_OP, &errv, 1, NULL, NULL, 0);

    bool ok = ir_verify_func(w->m, b.f);
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_mem_pass(w->m, b.f, &a);
    arena_free(&a);
    ok = ok && ch && ir_verify_func(w->m, b.f) && count_alloc_stacks(b.f) == 0u;
    world_free(w);
    return ok;
}

bool tv_run_mem_opt_suite(TvArrayOptStats *stats) {
    memset(stats, 0, sizeof(*stats));
    bool all_ok = true;
    uint32_t ncases = (uint32_t)(sizeof(k_cases) / sizeof(k_cases[0]));
    stats->hand_total = ncases;

    for (uint32_t k = 0; k < ncases; k++) {
        const MemCase *mc = &k_cases[k];
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        enable_debug_vars(w, mc->enable_debug_vars);
        const IrSig *sig = mc->sig(w);

        IrB b0 = begin(w, "before", sig, NULL);
        if (mc->build_oracle) mc->build_oracle(w, &b0);
        else mc->build(w, &b0);
        b0.f->stage = IR_CANONICAL;

        IrB b1 = begin(w, "after", sig, NULL);
        mc->build(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL mem_opt %s: initial verify failed\n", mc->name);
            print_refusals(w, 0);
            world_free(w);
            all_ok = false;
            continue;
        }

        Arena a;
        arena_init(&a, 64u * 1024u);
        bool ch = ir_opt_mem_pass(w->m, b1.f, &a);
        bool ch2 = ir_opt_mem_pass(w->m, b1.f, &a);
        arena_free(&a);

        if (!ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL mem_opt %s: post-opt verify failed\n", mc->name);
            print_refusals(w, 0);
            world_free(w);
            all_ok = false;
            continue;
        }

        uint32_t allocs_after = count_alloc_stacks(b1.f);
        bool shape_ok = true;
        if (mc->expect_zero_allocs && allocs_after != 0) {
            fprintf(stderr, "FAIL mem_opt %s: expected 0 alloc_stack, got %u\n",
                    mc->name, allocs_after);
            shape_ok = false;
        }
        if (mc->expect_no_change && ch) {
            fprintf(stderr, "FAIL mem_opt %s: expected refusal, but pass modified IR\n",
                    mc->name);
            shape_ok = false;
        }
        if (ch2) {
            fprintf(stderr, "FAIL mem_opt %s: not idempotent on second run\n", mc->name);
            shape_ok = false;
        }
        if (strcmp(mc->name, "m2r_trivial_phi_elim") == 0 && count_block_params(b1.f) > 2) {
            fprintf(stderr, "FAIL mem_opt %s: expected trivial phi eliminated, got %u params\n",
                    mc->name, count_block_params(b1.f));
            shape_ok = false;
        }
        if (mc->build == mc_spe_forward_edges) {
            for (uint32_t j = 0; j < b1.f->blocks.count; ++j)
                if (b1.f->blocks.items[j]->last->op == IR_SWITCH_ENUM_OP) shape_ok = false;
        }
        if ((strcmp(mc->name, "spe_load_dealloc_switch") == 0 ||
             mc->build == mc_spe_forward_edges ||
             strcmp(mc->name, "spe_load_dealloc_copy") == 0) &&
            has_load_after_dealloc(b1.f)) {
            fprintf(stderr, "FAIL mem_opt %s: load emitted after dealloc_stack\n", mc->name);
            shape_ok = false;
        }
        if ((strcmp(mc->name, "m2r_existing_param_multipred") == 0 ||
             strcmp(mc->name, "m2r_existing_param_loop") == 0 ||
             strcmp(mc->name, "m2r_existing_condbr_multipred") == 0 ||
             strcmp(mc->name, "m2r_existing_param_implicit_switch") == 0) &&
            count_block_params(b1.f) < 2) {
            fprintf(stderr, "FAIL mem_opt %s: existing block param dropped (%u params)\n",
                    mc->name, count_block_params(b1.f));
            shape_ok = false;
        }
        if (strcmp(mc->name, "m2r_existing_param_trivial_drop") == 0 &&
            count_block_params(b1.f) != 1) {
            fprintf(stderr, "FAIL mem_opt %s: expected 1 block param after trivial drop, got %u\n",
                    mc->name, count_block_params(b1.f));
            shape_ok = false;
        }

        if (strcmp(mc->name, "m2r_existing_param_implicit_switch") == 0) {
            /* Verify exact CFG edge counts directly: TV's IR_SWITCH_ENUM_OP
             * evaluator only populates params[0], not explicit edge args. */
            uint32_t bm_params = 0;
            bool edges_ok = true;
            for (uint32_t b = 0; b < b1.f->blocks.count; b++) {
                const IrBlock *blk = b1.f->blocks.items[b];
                if (blk->params.count == 2) bm_params = blk->params.count;
                if (!blk->last) continue;
                if (blk->last->op == IR_SWITCH_ENUM_OP &&
                    blk->last->at.succs[0].count != 1)
                    edges_ok = false;
                if (blk->last->op == IR_BR_OP &&
                    blk->last->at.succs[0].block->params.count == 2 &&
                    blk->last->at.succs[0].count != 2)
                    edges_ok = false;
            }
            if (bm_params != 2 || !edges_ok) {
                fprintf(stderr, "FAIL mem_opt %s: bad params/edges (bm_params=%u edges_ok=%d)\n",
                        mc->name, bm_params, (int)edges_ok);
                shape_ok = false;
            }
            if (shape_ok) stats->hand_passed++;
            else all_ok = false;
            world_free(w);
            continue;
        }

        TvResult r = tv_validate_with(w, b0.f, b1.f, 128, 32,
                                      UINT64_C(0xb1470200) + k, mc->tv_flags);
        if (!r.ok) {
            fprintf(stderr, "FAIL mem_opt %s: TV failed: %s\n", mc->name, r.why);
            shape_ok = false;
        }

        if (shape_ok) stats->hand_passed++;
        else all_ok = false;
        world_free(w);
    }

    uint32_t nplanted = (uint32_t)(sizeof(k_planted) / sizeof(k_planted[0]));
    stats->planted_total = nplanted;
    for (uint32_t k = 0; k < nplanted; k++) {
        const MemPlantedCase *pc = &k_planted[k];
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const IrSig *sig = pc->sig(w);

        IrB b0 = begin(w, "before", sig, NULL);
        pc->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;

        IrB b1 = begin(w, "after", sig, NULL);
        pc->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL mem_opt planted %s: verify failed\n", pc->name);
            print_refusals(w, 0);
            world_free(w);
            all_ok = false;
            continue;
        }

        TvResult r = tv_validate_with(w, b0.f, b1.f, 128, 32,
                                      UINT64_C(0xb1470300) + k, pc->tv_flags);
        if (!r.ok) {
            stats->planted_rejected++;
        } else {
            fprintf(stderr, "FAIL mem_opt planted %s: unsound transform NOT rejected!\n",
                    pc->name);
            all_ok = false;
        }
        world_free(w);
    }

    /* Run targeted P1 & mixed-aggregate SROA regressions. */
    struct { const char *name; bool (*fn)(void); } extra[] = {
        {"aggregate_edges", test_aggregate_edges},
        {"projected_borrow", test_projected_borrow},
        {"projection_barriers", test_projection_barriers},
        {"repeated_choice", test_repeated_choice},
        {"projected_offsets", test_projected_offsets},
        {"pointer_round_trip", test_pointer_round_trip},
        {"projected_tag", test_projected_tag},
        {"non_entry_block_param_ptr", test_neg_non_entry_block_param_ptr},
        {"mixed_aggregate_inout_sroa", test_mixed_aggregate_inout_sroa},
        {"mem2reg_try_apply_per_edge", test_mem2reg_try_apply_per_edge},
    };
    uint32_t nextra = (uint32_t)(sizeof(extra) / sizeof(extra[0]));
    stats->hand_total += nextra;
    for (uint32_t k = 0; k < nextra; k++) {
        if (extra[k].fn()) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL mem_opt extra %s\n", extra[k].name);
            all_ok = false;
        }
    }

    return all_ok;
}
