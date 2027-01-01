/*
 * array_opt.c: hand-crafted soundness and planted-bug tests for one/ir_opt_array.c.
 *
 * Exercises checked contiguous-buffer lowering (getter direct/indirect-fused,
 * modify, setter, count) and loop-invariant hoisting (read-only multi-array and
 * unaliased mutable array) plus negative tests proving unsound transformations
 * are refused (aliasing copy in mut loop, unknown call in mut loop, overwrite
 * in loop, non-disjoint store, owned array arg, non-trivial element, bad layout).
 */
#include "ir_opt_array.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

typedef struct ArrEnv {
    const Ty *arr_ty;
    const Ty *elem_ty;
    const Ty *int_ty;
    const Ty *bridge_ty;
    const Ty *raw_ptr_ty;
    const Dcl *f_buf;
    const Dcl *f_stor;
    const Dcl *f_raw;
    const Dcl *f_int_val;
} ArrEnv;

/* Construct Swift.Array<elem_ty> -> _ArrayBuffer -> _BridgeStorage -> BridgeObject. */
static ArrEnv make_arr_env(World *w, const char *elem_name, const Ty *elem_ty) {
    ArrEnv e = {0};
    e.elem_ty = elem_ty;
    e.int_ty = tv_swift_value_struct(w, "Int", w->Int64, &e.f_int_val);
    e.bridge_ty = ty_builtin(w->cx, "BridgeObject");
    e.raw_ptr_ty = ty_builtin(w->cx, "RawPointer");

    e.arr_ty = tv_swift_array_type(w, elem_ty, &e.f_buf, &e.f_stor, &e.f_raw);
    (void)elem_name;
    return e;
}

/* Note: P08/world.c's stub tl_class classifies only NativeObject as managed,
 * so Array<T> carries IR_IN_TRIVIAL in these unit tests while keeping the
 * exact Swift.Array -> _ArrayBuffer -> _BridgeStorage -> BridgeObject chain. */
static IrFunc *decl_arr_get_dir(World *w, const ArrEnv *e) {
    return declare(w, "$sSayxSicig", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .params = {slot(e->int_ty, IR_IN_TRIVIAL), slot(e->arr_ty, IR_IN_TRIVIAL)},
        .results = {slot(e->elem_ty, IR_OUT_TRIVIAL)}
    }), NULL);
}

static IrFunc *decl_arr_get_ind(World *w, const ArrEnv *e) {
    return declare(w, "$sSayxSicig", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .params = {slot(e->elem_ty, IR_INDIRECT_OUT), slot(e->int_ty, IR_IN_TRIVIAL),
                   slot(e->arr_ty, IR_IN_TRIVIAL)}
    }), NULL);
}

static IrFunc *decl_arr_set(World *w, const ArrEnv *e) {
    return declare(w, "$sSayxSicis", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .params = {slot(e->elem_ty, IR_IN_TRIVIAL), slot(e->int_ty, IR_IN_TRIVIAL),
                   slot(e->arr_ty, IR_INDIRECT_INOUT)}
    }), NULL);
}

static IrFunc *decl_arr_modify(World *w, const ArrEnv *e) {
    return declare(w, "$sSayxSiciM", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .coro = IR_CORO_YIELD_ONCE,
        .params = {slot(e->int_ty, IR_IN_TRIVIAL), slot(e->arr_ty, IR_INDIRECT_INOUT)},
        .yields = {slot(e->elem_ty, IR_INDIRECT_INOUT)}
    }), NULL);
}

static IrFunc *decl_arr_count(World *w, const ArrEnv *e) {
    return declare(w, "$sSa5countSivg", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .params = {slot(e->arr_ty, IR_IN_TRIVIAL)},
        .results = {slot(e->int_ty, IR_OUT_TRIVIAL)}
    }), NULL);
}

static IrFunc *decl_obs_void(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
}

static uint32_t count_op(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == op) n++;
    return n;
}

static uint32_t count_builtin(const IrFunc *f, const char *name) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name)) n++;
    return n;
}

static uint32_t count_int_lit_text(const IrFunc *f, const char *text) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_INTEGER_LITERAL_OP && sv_eq_cstr(i->at.text, text)) n++;
    return n;
}

static uint32_t count_callee(const IrFunc *f, const char *sym) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if ((i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) &&
                i->operand_count >= 1 && i->operands[0]->def &&
                i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func &&
                i->operands[0]->def->at.func->symbol &&
                strcmp(i->operands[0]->def->at.func->symbol, sym) == 0) {
                n++;
            }
        }
    return n;
}

static bool run_opt(World *w, IrFunc *f, Arena *a) {
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [pre-verify fail in %s: %u refusals: %s]\n",
                f->symbol, w->cx->refusals.count,
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    (void)ir_opt_array_pass(w->m, f, a);
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [post-verify fail in %s: %u refusals: %s]\n",
                f->symbol, w->cx->refusals.count,
                w->cx->refusals.count ? w->cx->refusals.items[w->cx->refusals.count - 1].text : "");
        return false;
    }
    return true;
}

static bool check_case(bool cond, const char *name, TvArrayOptStats *st, bool is_planted) {
    if (is_planted) {
        st->planted_total++;
        if (cond) st->planted_rejected++;
        else fprintf(stderr, "FAIL array_opt planted: %s\n", name);
    } else {
        st->hand_total++;
        if (cond) st->hand_passed++;
        else fprintf(stderr, "FAIL array_opt hand: %s\n", name);
    }
    return cond;
}

bool tv_run_array_opt_suite(TvArrayOptStats *stats) {
    memset(stats, 0, sizeof *stats);
    bool ok = true;

    /* 1. Direct Array<Int>.subscript.getter */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_get_dir", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, get), NULL,
                               (IrValue *[]){b.block->params.items[1], b.block->params.items[0]}, 2, 0);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                    count_builtin(b.f, "cmp_sge_Int64") == 0 &&
                    count_int_lit_text(b.f, "-4611686018427387903") == 1 &&
                    count_int_lit_text(b.f, "1152921504606846968") == 1 &&
                    count_int_lit_text(b.f, "16") == 1 &&
                    count_int_lit_text(b.f, "32") == 1 &&
                    count_callee(b.f, "$sSayxSicig") == 1; /* slow path kept */
        ok &= check_case(pass, "arr_get_direct_int", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 2. Indirect-out Array<Int>.subscript.getter fused with immediate load */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_ind(w, &e);
        IrB b = begin(w, "arr_get_ind", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, e.elem_ty, NULL);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL,
                        (IrValue *[]){tmp, b.block->params.items[1], b.block->params.items[0]}, 3, 0);
        IrValue *v = irb_load(&b, tmp, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, v);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                    count_callee(b.f, "$sSayxSicig") == 1;
        ok &= check_case(pass, "arr_get_indirect_fused", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 3. Array<Double> and Array<UInt8> getters */
    {
        const char *names[2] = {"Double", "UInt8"};
        const char *bis[2] = {"FPIEEE64", "Int8"};
        for (int k = 0; k < 2; k++) {
            World *w = world_new();
            Arena a; arena_init(&a, 32 * 1024);
            const Ty *et = tv_swift_value_struct(w, names[k], ty_builtin(w->cx, bis[k]), NULL);
            ArrEnv e = make_arr_env(w, names[k], et);
            IrFunc *get = decl_arr_get_dir(w, &e);
            IrB b = begin(w, "arr_get_elem", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
                .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
            }), NULL);
            IrValue *r = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                   (IrValue *[]){b.block->params.items[1], b.block->params.items[0]}, 2, 0);
            irb_return(&b, r);
            bool pass = run_opt(w, b.f, &a) &&
                        count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                        count_op(b.f, IR_COND_FAIL_OP) == 1;
            ok &= check_case(pass, k == 0 ? "arr_get_double" : "arr_get_uint8", stats, false);
            arena_free(&a);
            world_free(w);
        }
    }

    /* 4. Array<Int>.subscript.modify (simple begin_apply -> store -> end_apply) */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_modify", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.elem_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        irb_store(&b, b.block->params.items[2], ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_modify_simple", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 5. Array<Int>.subscript.setter */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *set = decl_arr_set(w, &e);
        IrB b = begin(w, "arr_set", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.elem_ty, IR_IN_TRIVIAL)}
        }), NULL);
        (void)irb_apply(&b, irb_func_ref(&b, set), NULL,
                        (IrValue *[]){b.block->params.items[2], b.block->params.items[1],
                                      b.block->params.items[0]}, 3, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_callee(b.f, "$sSayxSicis") == 1;
        ok &= check_case(pass, "arr_setter_trivial", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 6. Array<Int>.count.getter */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_count", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.int_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, cnt), NULL, &b.block->params.items[0], 1, 0);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_int_lit_text(b.f, "16") == 1 &&
                    count_int_lit_text(b.f, "-4611686018427387903") == 1 &&
                    count_callee(b.f, "$sSa5countSivg") == 1;
        ok &= check_case(pass, "arr_count_getter", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 7. Loop-invariant read-only hoisting for two distinct arrays */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_loop_ro", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_IN_TRIVIAL),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *a0 = b.block->params.items[0];
        IrValue *a1 = b.block->params.items[1];
        IrValue *n = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0), irb_int(&b, w->Int64, 0)}, 2);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrValue *v0 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){idx_s, a0}, 2, 0);
        IrValue *v1 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){idx_s, a1}, 2, 0);
        IrValue *x0 = irb_field(&b, v0, e.f_int_val);
        IrValue *x1 = irb_field(&b, v1, e.f_int_val);
        IrValue *s0 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x0, x1}, 2);
        IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){acc, s0}, 2);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);
        irb_at(&b, exit_bb);
        irb_return(&b, acc);
        /* Full loop versioning: 2 hoisted nonnative checks (one per array in preheader),
         * 2 fast index_addr, 2 cond_fail, zero ptrtoint fallbacks inside the loop. */
        bool pass = run_opt(w, b.f, &a) &&
                    count_int_lit_text(b.f, "-4611686018427387903") == 2 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 2 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 2 &&
                    count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "arr_loop_hoist_readonly", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 8. Loop-invariant mutable array hoisting (is_unique hoisted to preheader) */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_loop_mut", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), idx_s, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, idx_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        /* Loop versioning emits 1 hoisted is_unique check, 1 strength-reduced
         * index_raw_pointer in the call-free fast loop, 1 cond_fail, and 0 ptrtoint_Int64. */
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_RAW_POINTER_OP) >= 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_builtin(b.f, "ptrtoint_Int64") == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1; /* only in untouched slow loop */
        ok &= check_case(pass, "arr_loop_hoist_mutable", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 9. Hand: concrete fixed-layout non-trivial Array<Obj> getter lowers with native guard + load [copy] */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        ArrEnv e = make_arr_env(w, "Obj", w->Obj);
        IrFunc *get = declare(w, "$sSayxSicig", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Obj, IR_OUT_OWNED)}
        }), NULL);
        IrB b = begin(w, "arr_nontrivial", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Obj, IR_OUT_OWNED)}
        }), NULL);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, get), NULL,
                               (IrValue *[]){b.block->params.items[1], b.block->params.items[0]}, 2, 0);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_INDEX_ADDR_OP) >= 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) >= 1 &&
                    count_callee(b.f, "$sSayxSicig") == 1;
        ok &= check_case(pass, "nontrivial_elem_lowered", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 10. Planted negative: mutable loop with aliasing copy `b = a` MUST NOT hoist */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_alias_mut_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrValue *alias_slot = irb_alloc_stack(&b, e.arr_ty, NULL);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        /* Create an alias copy of arr_a inside the loop! */
        IrValue *cp = irb_load(&b, arr_a, IR_F_COPY);
        irb_store(&b, cp, alias_slot, IR_F_INIT);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), idx_s, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, idx_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_destroy_addr(&b, alias_slot);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_dealloc_stack(&b, alias_slot);
        irb_return(&b, NULL);
        /* Hoisting MUST NOT fire (no ptrtoint_Int64 from hoisted slow_bb). */
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "no_hoist_alias_copy_in_mut_loop", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 11. Planted negative: mutable loop with unseen call MUST NOT hoist */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrFunc *obs = decl_obs_void(w, "obs_may_share");
        IrB b = begin(w, "arr_call_mut_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        (void)irb_apply(&b, irb_func_ref(&b, obs), NULL, NULL, 0, 0);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), idx_s, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, idx_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "no_hoist_call_in_mut_loop", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 12. Planted negative: read-only loop overwriting array slot MUST NOT hoist */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_overwrite_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.arr_ty, IR_IN_TRIVIAL),
                       slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *other = b.block->params.items[1];
        IrValue *n = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrValue *lv = irb_load(&b, arr_a, IR_F_COPY);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){idx_s, lv}, 2, 0);
        irb_destroy(&b, lv);
        IrValue *oc = irb_copy(&b, other);
        irb_store(&b, oc, arr_a, IR_F_ASSIGN);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "no_hoist_overwrite_in_loop", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 13. Planted negative: modify with extra escaping use of elem_addr MUST NOT rewrite */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_mod_complex", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.elem_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *old_v = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        irb_store(&b, b.block->params.items[2], ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, old_v);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 0 &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0;
        ok &= check_case(pass, "skip_complex_modify", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 14. Planted negative: non-disjoint unknown store in mutable loop MUST NOT hoist */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_nondisjoint_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *other_p = b.block->params.items[1];
        IrValue *n = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *ov = irb_load(&b, other_p, IR_F_TRIVIAL);
        irb_store(&b, ov, other_p, IR_F_TRIVIAL);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), idx_s, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, idx_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "no_hoist_nondisjoint_store", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 15. Hand: Stage 0 inlines a small read-only throws-typed Array helper called nothrow */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        /* Build helper(arr, idx) -> Int marked throws (no throw op in body). */
        IrB hb = begin(w, "arr_helper_ro", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .error = slot(w->Obj, IR_OUT_OWNED),
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *hr = irb_apply(&hb, irb_func_ref(&hb, get), NULL,
                                (IrValue *[]){hb.block->params.items[1], hb.block->params.items[0]}, 2, 0);
        irb_return(&hb, hr);
        hb.f->stage = IR_CANONICAL;

        IrB b = begin(w, "arr_inline_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_v = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        (void)irb_apply(&b, irb_func_ref(&b, hb.f), NULL, (IrValue *[]){arr_v, idx_s}, 2, IR_F_NOTHROW);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "arr_helper_ro") == 0 &&
                    count_op(b.f, IR_INDEX_RAW_POINTER_OP) >= 1;
        ok &= check_case(pass, "arr_inline_helper_in_loop", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 16. Hand: Swift.Bool short-circuit join threading + guarded ssub safe lowering */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Dcl *f_bool_val = NULL;
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, &f_bool_val);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_thread_and_bce", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *gap_p = b.block->params.items[1];
        IrValue *gap_slot = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *j_slot = irb_alloc_stack(&b, e.int_ty, NULL);
        irb_store(&b, gap_p, gap_slot, IR_F_TRIVIAL);
        irb_store(&b, gap_p, j_slot, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *rhs = irb_block(&b), *shrt = irb_block(&b);
        IrBlock *join = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *g0 = irb_field(&b, irb_load(&b, gap_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *gt0 = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1,
                                   (IrValue *[]){g0, irb_int(&b, w->Int64, 0)}, 2);
        irb_cond_br(&b, gt0, hdr, exit_bb);
        irb_at(&b, hdr);
        IrValue *jv = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *gv = irb_field(&b, irb_load(&b, gap_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *ge = irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){jv, gv}, 2);
        IrValue *ge_b = irb_struct(&b, bool_ty, &ge, 1);
        irb_cond_br(&b, ge, rhs, shrt);
        irb_at(&b, rhs);
        IrValue *t1 = irb_int(&b, w->Int1, 1);
        IrValue *tb = irb_struct(&b, bool_ty, &t1, 1);
        irb_br(&b, join, &tb, 1);
        irb_at(&b, shrt);
        irb_br(&b, join, &ge_b, 1);
        irb_at(&b, join);
        IrValue *jp = irb_param(&b, join, bool_ty, false, IR_NONE);
        irb_cond_br(&b, irb_field(&b, jp, f_bool_val), body, exit_bb);
        irb_at(&b, body);
        IrValue *j1 = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *g1 = irb_field(&b, irb_load(&b, gap_slot, IR_F_TRIVIAL), e.f_int_val);
        const TyElem tup_e[2] = {{.type = w->Int64}, {.type = w->Int1}};
        const Ty *tup_ty = ty_tuple(w->cx, tup_e, 2);
        IrValue *sub_t = irb_builtin(&b, "ssub_with_overflow_Int64", NULL, tup_ty,
                                     (IrValue *[]){j1, g1, irb_int(&b, w->Int1, 1)}, 3);
        IrValue *sub_v = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &sub_t, 1,
                                  &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *sub_o = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &sub_t, 1,
                                  &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, sub_o, "Arithmetic overflow");
        IrValue *sub_s = irb_struct(&b, e.int_ty, &sub_v, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), sub_s, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, sub_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_store(&b, sub_s, j_slot, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit_bb);
        irb_dealloc_stack(&b, j_slot);
        irb_dealloc_stack(&b, gap_slot);
        irb_return(&b, NULL);
        /* Fast loop must replace guarded ssub_with_overflow with plain sub_Int64! */
        bool ok_opt = run_opt(w, b.f, &a);
        uint32_t n_sub = count_builtin(b.f, "sub_Int64");
        uint32_t n_uniq = count_op(b.f, IR_IS_UNIQUE_OP);
        bool pass = ok_opt && n_sub >= 1 && n_uniq == 1;
        if (!pass) fprintf(stderr, "  [debug #16: ok_opt=%d n_sub=%u n_uniq=%u]\n", ok_opt, n_sub, n_uniq);
        ok &= check_case(pass, "arr_thread_bool_join_safe_ssub", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 17. Planted negative: unguarded `while j >= 0 { j -= gap; a[j] = 0 }` MUST keep bounds check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_unguarded_neg_sub", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *gap_slot = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *j_slot = irb_alloc_stack(&b, e.int_ty, NULL);
        irb_store(&b, b.block->params.items[1], gap_slot, IR_F_TRIVIAL);
        irb_store(&b, b.block->params.items[2], j_slot, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *g0 = irb_field(&b, irb_load(&b, gap_slot, IR_F_TRIVIAL), e.f_int_val);
        irb_cond_br(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1,
                                    (IrValue *[]){g0, irb_int(&b, w->Int64, 0)}, 2), hdr, exit_bb);
        irb_at(&b, hdr);
        IrValue *jv = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e.f_int_val);
        irb_cond_br(&b, irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1,
                                    (IrValue *[]){jv, irb_int(&b, w->Int64, 0)}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *j1 = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *g1 = irb_field(&b, irb_load(&b, gap_slot, IR_F_TRIVIAL), e.f_int_val);
        IrValue *jn = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){j1, g1}, 2);
        IrValue *js = irb_struct(&b, e.int_ty, &jn, 1);
        irb_store(&b, js, j_slot, IR_F_TRIVIAL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), js, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, js, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit_bb);
        irb_dealloc_stack(&b, j_slot);
        irb_dealloc_stack(&b, gap_slot);
        irb_return(&b, NULL);
        /* Bounds check MUST survive because j -= gap can go negative! */
        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_uge_Int64") >= 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) >= 1;
        ok &= check_case(pass, "keep_bounds_check_unguarded_neg_sub", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 18. Planted negative: throwing helper called WITHOUT IR_F_NOTHROW MUST NOT inline */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB hb = begin(w, "arr_helper_throws", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .error = slot(w->Obj, IR_OUT_OWNED),
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *hr = irb_apply(&hb, irb_func_ref(&hb, get), NULL,
                                (IrValue *[]){hb.block->params.items[1], hb.block->params.items[0]}, 2, 0);
        irb_return(&hb, hr);
        hb.f->stage = IR_CANONICAL;

        IrB b = begin(w, "arr_no_inline_throws", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .error = slot(w->Obj, IR_OUT_OWNED),
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_v = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrBlock *norm_bb = irb_block(&b), *err_bb = irb_block(&b);
        (void)irb_param(&b, norm_bb, e.elem_ty, false, IR_NONE);
        irb_try_apply(&b, irb_func_ref(&b, hb.f), NULL,
                      (IrValue *[]){arr_v, idx_s}, 2, 0, norm_bb, err_bb);
        irb_at(&b, err_bb);
        IrValue *ev = irb_param(&b, err_bb, w->Obj, false, IR_OWNED);
        irb_inst(&b, IR_THROW_OP, &ev, 1, NULL, NULL, 0);
        irb_at(&b, norm_bb);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_callee(b.f, "arr_helper_throws") == 1;
        ok &= check_case(pass, "no_inline_throws_without_nothrow", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 19. Hand: Array<UInt8>.append fast path (unique + cap check + store + count+1) */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *u8_ty = tv_swift_value_struct(w, "UInt8", ty_builtin(w->cx, "Int8"), NULL);
        ArrEnv e = make_arr_env(w, "UInt8", u8_ty);
        IrFunc *app = declare(w, "$sSa6appendyyxnF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.elem_ty, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrB b = begin(w, "arr_append_u8", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.elem_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, e.elem_ty, NULL);
        irb_store(&b, b.block->params.items[1], tmp, IR_F_TRIVIAL);
        (void)irb_apply(&b, irb_func_ref(&b, app), NULL,
                        (IrValue *[]){tmp, b.block->params.items[0]}, 2, 0);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_builtin(b.f, "lshr_Int64") == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_int_lit_text(b.f, "24") == 1 &&
                    count_callee(b.f, "$sSa6appendyyxnF") == 1;
        ok &= check_case(pass, "arr_append_uint8_fastpath", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 20. Hand: Array<Int>.removeLast fast path */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *rl = declare(w, "$sSmsSKRzrlE10removeLast7ElementSTQzyF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.elem_ty, IR_INDIRECT_OUT), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrB b = begin(w, "arr_removelast_int", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, e.elem_ty, NULL);
        (void)irb_apply(&b, irb_func_ref(&b, rl), NULL,
                        (IrValue *[]){tmp, b.block->params.items[0]}, 2, 0);
        IrValue *v = irb_load(&b, tmp, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, v);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_builtin(b.f, "cmp_sle_Int64") == 1 &&
                    count_builtin(b.f, "sub_Int64") == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_callee(b.f, "$sSmsSKRzrlE10removeLast7ElementSTQzyF") == 1;
        ok &= check_case(pass, "arr_removelast_int_fastpath", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 21. Hand: Array<Int>.isEmpty fast path */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *ie = declare(w, "$sSlsE7isEmptySbvg", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_isempty_int", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, ie), NULL,
                               &b.block->params.items[0], 1, 0);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_int_lit_text(b.f, "16") == 1 &&
                    count_builtin(b.f, "cmp_eq_Int64") == 2 && /* null check + count==0 */
                    count_callee(b.f, "$sSlsE7isEmptySbvg") == 1;
        ok &= check_case(pass, "arr_isempty_int_fastpath", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 22. Hand: concrete fixed-layout non-trivial Array<Obj>.append lowers with native guard + is_unique + copy_addr */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        ArrEnv e = make_arr_env(w, "Obj", w->Obj);
        IrFunc *app = declare(w, "$sSa6appendyyxnF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(w->Obj, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrB b = begin(w, "arr_append_obj", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Obj, IR_INDIRECT_IN)}
        }), NULL);
        (void)irb_apply(&b, irb_func_ref(&b, app), NULL,
                        (IrValue *[]){b.block->params.items[1], b.block->params.items[0]}, 2, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) >= 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) >= 1 &&
                    count_op(b.f, IR_COPY_ADDR_OP) >= 1 &&
                    count_callee(b.f, "$sSa6appendyyxnF") == 1;
        ok &= check_case(pass, "nontrivial_append_lowered", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 23. Hand: struct-field Array hoisting (self.items in mutable loop) */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Dcl *f_items = NULL;
        const Ty *holder_ty = tv_swift_value_struct(w, "Holder", e.arr_ty, &f_items);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_struct_field_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(holder_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *h_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){i, n}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *items_a = irb_field(&b, h_a, f_items);
        IrValue *idx_s = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), idx_s, items_a}, 3, NULL, NULL, 0);
        irb_store(&b, idx_s, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                  (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_RAW_POINTER_OP) >= 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1; /* slow loop only */
        ok &= check_case(pass, "arr_loop_hoist_struct_field", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 24. Hand: Array<Int>.sort(by:) inline stable merge sort with pure comparator */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Dcl *f_bool = NULL;
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, &f_bool);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        (void)f_bool;

        IrB cb = begin(w, "cmp_int_lt", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.elem_ty, IR_INDIRECT_IN_GUARANTEED),
                       slot(e.elem_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *lv = irb_field(&cb, irb_load(&cb, cb.block->params.items[0], IR_F_TRIVIAL), e.f_int_val);
        IrValue *rv = irb_field(&cb, irb_load(&cb, cb.block->params.items[1], IR_F_TRIVIAL), e.f_int_val);
        IrValue *lt = irb_builtin(&cb, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){lv, rv}, 2);
        irb_return(&cb, irb_struct(&cb, bool_ty, &lt, 1));
        cb.f->stage = IR_CANONICAL;

        const IrSig *thick_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THICK,
            .params = {slot(e.elem_ty, IR_INDIRECT_IN_GUARANTEED),
                       slot(e.elem_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        });
        const Ty *thick_cmp = ty_lfunc(w->cx, thick_sig);
        IrFunc *sort_fn = declare(w, "$sSMsSkRzrlE4sort2byySb7ElementSTQz_ADtKXE_tKF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(thick_cmp, IR_IN_GUARANTEED), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);

        IrB b = begin(w, "arr_sort_int", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrValue *c_ref = irb_func_ref(&b, cb.f);
        IrValue *c_thick = irb_inst(&b, IR_THIN_TO_THICK_OP, &c_ref, 1,
                                    &(IrAttrs){.sig = thick_sig}, NULL, 0)->results[0];
        (void)irb_apply(&b, irb_func_ref(&b, sort_fn), NULL,
                        (IrValue *[]){c_thick, b.block->params.items[0]}, 2, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "malloc") == 1 &&
                    count_callee(b.f, "free") == 1 &&
                    count_callee(b.f, "cmp_int_lt") == 0 && /* comparator inlined! */
                    count_callee(b.f, "$sSMsSkRzrlE4sort2byySb7ElementSTQz_ADtKXE_tKF") == 1;
        ok &= check_case(pass, "arr_sort_by_stable_merge_inlined", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 25. Hand: var a: [Int] = []; a.reserveCapacity(n) lowered to direct alloc */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *alloc_fn = declare(w, "$ss27_allocateUninitializedArrayySayxG_BptBwlF", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Word, IR_IN_TRIVIAL)},
            .results = {slot(e.arr_ty, IR_OUT_TRIVIAL), slot(e.raw_ptr_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrFunc *rsv_fn = declare(w, "$sSa15reserveCapacityyySiF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrB b = begin(w, "arr_empty_reserve", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.arr_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *slot_a = irb_alloc_stack(&b, e.arr_ty, NULL);
        IrInst *alloc0 = irb_inst(&b, IR_APPLY_OP,
                                  (IrValue *[]){irb_func_ref(&b, alloc_fn), irb_int(&b, w->Word, 0)},
                                  2, NULL, NULL, 0);
        irb_store(&b, alloc0->results[0], slot_a, IR_F_INIT);
        (void)irb_apply(&b, irb_func_ref(&b, rsv_fn), NULL,
                        (IrValue *[]){b.block->params.items[0], slot_a}, 2, 0);
        IrValue *res = irb_load(&b, slot_a, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, slot_a);
        irb_return(&b, res);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$sSa15reserveCapacityyySiF") == 0 &&
                    count_callee(b.f, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 2;
        ok &= check_case(pass, "arr_empty_reserve_direct", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 26. Planted: skip reserveCapacity when initial array count != 0 */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *alloc_fn = declare(w, "$ss27_allocateUninitializedArrayySayxG_BptBwlF", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Word, IR_IN_TRIVIAL)},
            .results = {slot(e.arr_ty, IR_OUT_TRIVIAL), slot(e.raw_ptr_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrFunc *rsv_fn = declare(w, "$sSa15reserveCapacityyySiF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrB b = begin(w, "arr_nonempty_reserve", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.arr_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *slot_a = irb_alloc_stack(&b, e.arr_ty, NULL);
        IrInst *alloc3 = irb_inst(&b, IR_APPLY_OP,
                                  (IrValue *[]){irb_func_ref(&b, alloc_fn), irb_int(&b, w->Word, 3)},
                                  2, NULL, NULL, 0);
        irb_store(&b, alloc3->results[0], slot_a, IR_F_INIT);
        (void)irb_apply(&b, irb_func_ref(&b, rsv_fn), NULL,
                        (IrValue *[]){b.block->params.items[0], slot_a}, 2, 0);
        IrValue *res = irb_load(&b, slot_a, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, slot_a);
        irb_return(&b, res);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$sSa15reserveCapacityyySiF") == 1 &&
                    count_callee(b.f, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 1;
        ok &= check_case(pass, "skip_nonempty_reserve", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 27. Hand: UInt64.&>>= in loop lowered to lshr_Int64 */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *u64_f = NULL;
        const Ty *u64_ty = tv_swift_value_struct(w, "UInt64", w->Int64, &u64_f);
        const Ty *meta_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, u64_ty), TY_META_THIN);
        IrFunc *shr_fn = declare(w, "$ss6UInt64V4aggeoiyyABz_ABtFZ", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(u64_ty, IR_INDIRECT_INOUT), slot(u64_ty, IR_IN_TRIVIAL),
                       slot(meta_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "u64_shr_assign_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(u64_ty, IR_IN_TRIVIAL)},
            .results = {slot(u64_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *x_slot = irb_alloc_stack(&b, u64_ty, NULL);
        irb_store(&b, b.block->params.items[0], x_slot, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, hdr);
        IrValue *cur = irb_field(&b, irb_load(&b, x_slot, IR_F_TRIVIAL), u64_f);
        irb_cond_br(&b, irb_builtin(&b, "cmp_ugt_Int64", NULL, w->Int1,
                                    (IrValue *[]){cur, irb_int(&b, w->Int64, 0)}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *sh = irb_struct(&b, u64_ty, (IrValue *[]){irb_int(&b, w->Int64, 7)}, 1);
        IrValue *mt = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                               &(IrAttrs){.ty = meta_ty, .number = TY_META_THIN}, NULL, 0)->results[0];
        (void)irb_apply(&b, irb_func_ref(&b, shr_fn), NULL,
                        (IrValue *[]){x_slot, sh, mt}, 3, 0);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit_bb);
        IrValue *out = irb_load(&b, x_slot, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, x_slot);
        irb_return(&b, out);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$ss6UInt64V4aggeoiyyABz_ABtFZ") == 0 &&
                    count_builtin(b.f, "lshr_Int64") == 1;
        ok &= check_case(pass, "u64_shr_assign_lowered", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 28. Hand: Int./= 2 on provably non-negative slot lowered to lshr_Int64 */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *int_f = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &int_f);
        const Ty *meta_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, int_ty), TY_META_THIN);
        IrFunc *div_fn = declare(w, "$sSi2deoiyySiz_SitFZ", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_INDIRECT_INOUT), slot(int_ty, IR_IN_TRIVIAL),
                       slot(meta_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "int_div2_nonneg_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_IN_TRIVIAL)},
            .results = {slot(int_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *g_slot = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, b.block->params.items[0], g_slot, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, hdr);
        IrValue *cur = irb_field(&b, irb_load(&b, g_slot, IR_F_TRIVIAL), int_f);
        irb_cond_br(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1,
                                    (IrValue *[]){cur, irb_int(&b, w->Int64, 0)}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *two = irb_struct(&b, int_ty, (IrValue *[]){irb_int(&b, w->Int64, 2)}, 1);
        IrValue *mt = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                               &(IrAttrs){.ty = meta_ty, .number = TY_META_THIN}, NULL, 0)->results[0];
        (void)irb_apply(&b, irb_func_ref(&b, div_fn), NULL,
                        (IrValue *[]){g_slot, two, mt}, 3, 0);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit_bb);
        IrValue *out = irb_load(&b, g_slot, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, g_slot);
        irb_return(&b, out);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$sSi2deoiyySiz_SitFZ") == 0 &&
                    count_builtin(b.f, "lshr_Int64") == 1;
        ok &= check_case(pass, "int_div2_nonneg_lowered", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 29. Planted: Int./= 2 on unguarded (possibly negative) slot is NOT lowered */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *int_f = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &int_f);
        const Ty *meta_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, int_ty), TY_META_THIN);
        IrFunc *div_fn = declare(w, "$sSi2deoiyySiz_SitFZ", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_INDIRECT_INOUT), slot(int_ty, IR_IN_TRIVIAL),
                       slot(meta_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "int_div2_signed_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_IN_TRIVIAL)},
            .results = {slot(int_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *g_slot = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, b.block->params.items[0], g_slot, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, hdr);
        IrValue *cur = irb_field(&b, irb_load(&b, g_slot, IR_F_TRIVIAL), int_f);
        irb_cond_br(&b, irb_builtin(&b, "cmp_ne_Int64", NULL, w->Int1,
                                    (IrValue *[]){cur, irb_int(&b, w->Int64, 0)}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *two = irb_struct(&b, int_ty, (IrValue *[]){irb_int(&b, w->Int64, 2)}, 1);
        IrValue *mt = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                               &(IrAttrs){.ty = meta_ty, .number = TY_META_THIN}, NULL, 0)->results[0];
        (void)irb_apply(&b, irb_func_ref(&b, div_fn), NULL,
                        (IrValue *[]){g_slot, two, mt}, 3, 0);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit_bb);
        IrValue *out = irb_load(&b, g_slot, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, g_slot);
        irb_return(&b, out);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$sSi2deoiyySiz_SitFZ") == 1 &&
                    count_builtin(b.f, "lshr_Int64") == 0;
        ok &= check_case(pass, "skip_signed_int_div2", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 30. Hand: mutable @inout array loop with sdiv_Int64 still versions cleanly */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_mut_loop_sdiv", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, &n, 1);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1,
                                    (IrValue *[]){i, irb_int(&b, w->Int64, 0)}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *p = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64,
                                 (IrValue *[]){i, irb_int(&b, w->Int64, 2)}, 2);
        IrValue *ps = irb_struct(&b, e.int_ty, &p, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), ps, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, ps, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_br(&b, hdr, &p, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_builtin(b.f, "ptrtoint_Int64") == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_mut_loop_sdiv_versions", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 31. Hand: mutable loop with exclusive break-exit dealloc_stack block still versions */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_mut_loop_cleanup_exit", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *brk = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0)}, 1);
        irb_at(&b, hdr);
        IrValue *tmp = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, i, tmp, IR_F_TRIVIAL);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_br(&b, cond, body, brk);
        irb_at(&b, body);
        IrValue *iv = irb_load(&b, tmp, IR_F_TRIVIAL);
        IrValue *is = irb_struct(&b, e.int_ty, &iv, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), is, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, is, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_dealloc_stack(&b, tmp);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                  (IrValue *[]){iv, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &ni, 1);
        irb_at(&b, brk);
        irb_dealloc_stack(&b, tmp);
        irb_br(&b, exit_bb, NULL, 0);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_builtin(b.f, "ptrtoint_Int64") == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_mut_loop_cleanup_exit_versions", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 32. Hand: straight-line Array.subscript.getter calls share ONE native check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_coalesce_reads", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *v0 = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){b.block->params.items[1], arr}, 2, 0);
        IrValue *v1 = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){b.block->params.items[2], arr}, 2, 0);
        IrValue *v2 = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){b.block->params.items[3], arr}, 2, 0);
        IrValue *x0 = irb_field(&b, v0, e.f_int_val);
        IrValue *x1 = irb_field(&b, v1, e.f_int_val);
        IrValue *x2 = irb_field(&b, v2, e.f_int_val);
        IrValue *s0 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x0, x1}, 2);
        IrValue *s1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){s0, x2}, 2);
        irb_return(&b, s1);
        bool pass = run_opt(w, b.f, &a) &&
                    count_int_lit_text(b.f, "-4611686018427387903") == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 3 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 3;
        ok &= check_case(pass, "arr_coalesce_straight_reads", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 33. Planted negative: non-disjoint store between Array reads MUST NOT share native check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_no_coalesce_alias_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr_p = b.block->params.items[0];
        IrValue *other_p = b.block->params.items[1];
        IrValue *idx = b.block->params.items[2];
        IrValue *a0 = irb_load(&b, arr_p, IR_F_TRIVIAL);
        IrValue *v0 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){idx, a0}, 2, 0);
        IrValue *ov = irb_load(&b, other_p, IR_F_TRIVIAL);
        irb_store(&b, ov, other_p, IR_F_TRIVIAL);
        IrValue *a1 = irb_load(&b, arr_p, IR_F_TRIVIAL);
        IrValue *v1 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){idx, a1}, 2, 0);
        IrValue *x0 = irb_field(&b, v0, e.f_int_val);
        IrValue *x1 = irb_field(&b, v1, e.f_int_val);
        irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x0, x1}, 2));
        bool pass = run_opt(w, b.f, &a) &&
                    count_int_lit_text(b.f, "-4611686018427387903") == 2;
        ok &= check_case(pass, "no_coalesce_reads_across_alias_store", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 34. Hand: consecutive cursor-advancing Array reads collapse to ONE upfront range check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_bulk_cursor_reads", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_p = b.block->params.items[1];
        IrValue *i0 = irb_load(&b, idx_p, IR_F_TRIVIAL);
        IrValue *v0 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){i0, arr}, 2, 0);
        IrValue *i0w = irb_field(&b, i0, e.f_int_val);
        IrValue *i1w = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){i0w, irb_int(&b, w->Int64, 1)}, 2);
        IrValue *i1 = irb_struct(&b, e.int_ty, &i1w, 1);
        irb_store(&b, i1, idx_p, IR_F_TRIVIAL);
        IrValue *i1l = irb_load(&b, idx_p, IR_F_TRIVIAL);
        IrValue *v1 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){i1l, arr}, 2, 0);
        IrValue *x0 = irb_field(&b, v0, e.f_int_val);
        IrValue *x1 = irb_field(&b, v1, e.f_int_val);
        irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x0, x1}, 2));
        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_ule_Int64") == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 2 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 0;
        ok &= check_case(pass, "arr_bulk_cursor_reads_single_check", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 35. Planted negative: non-constant cursor update between reads MUST NOT emit bulk range check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_no_bulk_dyn_cursor", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT),
                       slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_p = b.block->params.items[1];
        IrValue *step = b.block->params.items[2];
        IrValue *i0 = irb_load(&b, idx_p, IR_F_TRIVIAL);
        IrValue *v0 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){i0, arr}, 2, 0);
        irb_store(&b, step, idx_p, IR_F_TRIVIAL);
        IrValue *i1 = irb_load(&b, idx_p, IR_F_TRIVIAL);
        IrValue *v1 = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){i1, arr}, 2, 0);
        IrValue *x0 = irb_field(&b, v0, e.f_int_val);
        IrValue *x1 = irb_field(&b, v1, e.f_int_val);
        irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x0, x1}, 2));
        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_ule_Int64") == 0 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 2;
        ok &= check_case(pass, "no_bulk_reads_dynamic_cursor", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 36. Hand: short-circuit Bool.&& join forwarding false edge eliminates inner bounds check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Dcl *f_b = NULL;
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, &f_b);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_bce_and_join", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *c67 = irb_int(&b, w->Int64, 67);
        IrValue *i_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *m_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *t_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, irb_struct(&b, e.int_ty, &zero, 1), i_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, &zero, 1), m_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrBlock *outer_exit = irb_block(&b);
        IrBlock *outer_chk = irb_block(&b);
        IrBlock *hdr = irb_block(&b);
        IrBlock *hdr_m = irb_block(&b);
        IrBlock *t_arm = irb_block(&b);
        IrBlock *f_arm = irb_block(&b);
        IrBlock *f_arm_m = irb_block(&b);
        IrBlock *join_m = irb_block(&b);
        IrBlock *join = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, outer_chk, NULL, 0);

        irb_at(&b, outer_chk);
        IrValue *i0 = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *i_pos = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){i0, zero}, 2);
        IrBlock *outer_chk2 = irb_block(&b);
        irb_cond_br(&b, i_pos, outer_chk2, outer_exit);
        irb_at(&b, outer_chk2);
        IrValue *i_lt_n = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i0, nv}, 2);
        irb_cond_br(&b, i_lt_n, hdr, outer_exit);
        irb_at(&b, outer_exit);
        irb_br(&b, exit, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *mv = irb_field(&b, irb_load(&b, m_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *i_ok = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, nv}, 2);
        irb_cond_br(&b, i_ok, hdr_m, f_arm);

        irb_at(&b, hdr_m);
        IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv, mv}, 2);
        IrValue *c_lt = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){sum, nv}, 2);
        irb_cond_br(&b, c_lt, t_arm, f_arm_m);

        irb_at(&b, t_arm);
        IrValue *mv2 = irb_field(&b, irb_load(&b, m_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *c_m = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){mv2, c67}, 2);
        irb_br(&b, join_m, (IrValue *[]){irb_struct(&b, bool_ty, &c_m, 1)}, 1);

        irb_at(&b, f_arm_m);
        irb_br(&b, join_m, (IrValue *[]){irb_struct(&b, bool_ty, &c_lt, 1)}, 1);

        IrValue *jm = irb_param(&b, join_m, bool_ty, false, IR_NONE);
        irb_at(&b, join_m);
        irb_br(&b, join, &jm, 1);

        irb_at(&b, f_arm);
        irb_br(&b, join, (IrValue *[]){irb_struct(&b, bool_ty, &i_ok, 1)}, 1);

        IrValue *jp = irb_param(&b, join, bool_ty, false, IR_NONE);
        irb_at(&b, join);
        irb_cond_br(&b, irb_field(&b, jp, f_b), body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *mvb = irb_field(&b, irb_load(&b, m_sl, IR_F_TRIVIAL), e.f_int_val);
        irb_store(&b, irb_struct(&b, e.int_ty, &mvb, 1), t_sl, IR_F_TRIVIAL);
        IrValue *tvb = irb_field(&b, irb_load(&b, t_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *idxw = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ivb, tvb}, 2);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &idxw, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ac, el}, 2),
                  acc_sl, IR_F_TRIVIAL);
        IrValue *ovf = irb_builtin(&b, "sadd_with_overflow_Int64", NULL,
                                   ty_tuple(w->cx, (const TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2),
                                   (IrValue *[]){mvb, one, irb_int(&b, w->Int1, 1)}, 3);
        IrValue *mn = irb_elem(&b, ovf, 0);
        irb_inst(&b, IR_COND_FAIL_OP, (IrValue *[]){irb_elem(&b, ovf, 1)}, 1, NULL, NULL, 0);
        irb_store(&b, irb_struct(&b, e.int_ty, &mn, 1), m_sl, IR_F_TRIVIAL);
        (void)lim;
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, t_sl);
        irb_dealloc_stack(&b, m_sl);
        irb_dealloc_stack(&b, i_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_uge_Int64") == 0;
        ok &= check_case(pass, "arr_bce_and_join", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 37. Planted negative: Bool.||-like join forwarding true edge MUST keep bounds check */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Dcl *f_b = NULL;
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, &f_b);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_no_bce_or_join", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *t_one = irb_int(&b, w->Int1, 1);
        IrValue *i_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *m_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, irb_struct(&b, e.int_ty, &zero, 1), i_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, &zero, 1), m_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrBlock *outer_exit = irb_block(&b);
        IrBlock *outer_chk = irb_block(&b);
        IrBlock *hdr = irb_block(&b);
        IrBlock *t_arm = irb_block(&b);
        IrBlock *f_arm = irb_block(&b);
        IrBlock *join = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, outer_chk, NULL, 0);

        irb_at(&b, outer_chk);
        IrValue *i0 = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *i_pos = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){i0, zero}, 2);
        IrBlock *outer_chk2 = irb_block(&b);
        irb_cond_br(&b, i_pos, outer_chk2, outer_exit);
        irb_at(&b, outer_chk2);
        IrValue *i_lt_n = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i0, nv}, 2);
        irb_cond_br(&b, i_lt_n, hdr, outer_exit);
        irb_at(&b, outer_exit);
        irb_br(&b, exit, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *mv = irb_field(&b, irb_load(&b, m_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv, mv}, 2);
        IrValue *c_lt = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){sum, nv}, 2);
        irb_cond_br(&b, c_lt, t_arm, f_arm);

        irb_at(&b, t_arm);
        irb_br(&b, join, (IrValue *[]){irb_struct(&b, bool_ty, &t_one, 1)}, 1);

        irb_at(&b, f_arm);
        irb_br(&b, join, (IrValue *[]){irb_struct(&b, bool_ty, &t_one, 1)}, 1);

        IrValue *jp = irb_param(&b, join, bool_ty, false, IR_NONE);
        irb_at(&b, join);
        irb_cond_br(&b, irb_field(&b, jp, f_b), body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *mvb = irb_field(&b, irb_load(&b, m_sl, IR_F_TRIVIAL), e.f_int_val);
        IrValue *idxw = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ivb, mvb}, 2);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &idxw, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ac, el}, 2),
                  acc_sl, IR_F_TRIVIAL);
        IrValue *mn = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){mvb, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &mn, 1), m_sl, IR_F_TRIVIAL);
        IrValue *cont = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){mn, lim}, 2);
        irb_cond_br(&b, cont, hdr, exit);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, m_sl);
        irb_dealloc_stack(&b, i_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_uge_Int64") >= 1;
        ok &= check_case(pass, "no_bce_or_join", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 38. Hand: inout Int cursor incremented by +1 under idx < buf.count gets
     *     a preheader `idx >= 0` guard and eliminates inner `cmp_uge_Int64`. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_inout_cursor_nonneg", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, nv}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &ivb, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ac, el}, 2),
                  acc_sl, IR_F_TRIVIAL);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ivb, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &inext, 1), idx_addr, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_sge_Int64") >= 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 0;
        ok &= check_case(pass, "arr_inout_cursor_nonneg", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 39. Planted negative: inout Int cursor decremented in loop MUST keep `cmp_uge_Int64`. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_no_inout_cursor_dec", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, nv}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &ivb, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ac, el}, 2),
                  acc_sl, IR_F_TRIVIAL);
        IrValue *inext = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){ivb, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &inext, 1), idx_addr, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_uge_Int64") >= 1;
        ok &= check_case(pass, "no_inout_cursor_dec", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 40. Consecutive hoisted reads at `cursor` and `cursor + 1` in a loop collapse
     * to a single overflow-safe bulk bounds check (`cmp_ule` + `sub` + `cmp_uge`). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrFunc *sink = ir_func(w->m, "$s4test4sinkyySizF", IR_EXTERNAL,
                               make_sig(w, &(SigText){
                                   .rep = IR_REP_THIN,
                                   .params = {slot(e.int_ty, IR_INDIRECT_INOUT)},
                               }), NULL);
        sink->is_declaration = true;
        IrB b = begin(w, "arr_bulk_hoisted_reads", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *n_lim = b.block->params.items[2];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *two = irb_int(&b, w->Int64, 2);
        IrValue *j_sl = irb_alloc_stack(&b, w->Int64, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        IrValue *out_sl = irb_alloc_stack(&b, e.int_ty, NULL);
        irb_store(&b, zero, j_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *jv = irb_load(&b, j_sl, IR_F_TRIVIAL);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){jv, n_lim}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *iv0 = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *e0 = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &iv0, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *iv1_raw = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *iv1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv1_raw, one}, 2);
        IrValue *e1 = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &iv1, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){e0, e1}, 2);
        IrValue *ivn = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL),
                                                          e.f_int_val), two}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &ivn, 1), idx_addr, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, &sum, 1), out_sl, IR_F_TRIVIAL);
        irb_apply(&b, irb_func_ref(&b, sink), NULL, &out_sl, 1, 0);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                  (IrValue *[]){ac, irb_field(&b, irb_load(&b, out_sl, IR_F_TRIVIAL),
                                                              e.f_int_val)}, 2),
                  acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){jv, one}, 2),
                  j_sl, IR_F_TRIVIAL);
        (void)cnt;
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, out_sl);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, j_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_ule_Int64") >= 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1;
        ok &= check_case(pass, "arr_bulk_hoisted_reads", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 41. Planted negative: opaque call between two cursor reads prevents bulk folding. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *poke = ir_func(w->m, "$s4test4pokeyySizF", IR_EXTERNAL,
                               make_sig(w, &(SigText){
                                   .rep = IR_REP_THIN,
                                   .params = {slot(e.int_ty, IR_INDIRECT_INOUT)},
                               }), NULL);
        poke->is_declaration = true;
        IrB b = begin(w, "arr_no_bulk_across_call", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *n_lim = b.block->params.items[2];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *j_sl = irb_alloc_stack(&b, w->Int64, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, zero, j_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *jv = irb_load(&b, j_sl, IR_F_TRIVIAL);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){jv, n_lim}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *iv0 = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *e0 = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &iv0, 1), arr},
                                              2, 0), e.f_int_val);
        irb_apply(&b, irb_func_ref(&b, poke), NULL, &idx_addr, 1, 0);
        IrValue *iv1_raw = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *iv1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv1_raw, one}, 2);
        IrValue *e1 = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &iv1, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){e0, e1}, 2);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ac, sum}, 2),
                  acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){jv, one}, 2),
                  j_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, j_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_ule_Int64") == 0;
        ok &= check_case(pass, "no_bulk_across_call", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 42. Dominator-based cursor nonneg preservation: inout Int cursor incremented
     * in a 2-pred join block inside `while idx < arr.count` still eliminates `cmp_uge_Int64`. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrB b = begin(w, "arr_cursor_join_inc_nonneg", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *c9 = irb_int(&b, w->Int64, 9);
        IrValue *c32 = irb_int(&b, w->Int64, 32);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *chk2 = irb_block(&b);
        IrBlock *inc = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, nv}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &ivb, 1), arr},
                                              2, 0), e.f_int_val);
        IrValue *is_tab = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){el, c9}, 2);
        irb_cond_br(&b, is_tab, inc, chk2);

        irb_at(&b, chk2);
        IrValue *is_sp = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){el, c32}, 2);
        irb_cond_br(&b, is_sp, inc, exit);

        irb_at(&b, inc);
        IrValue *ivi = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ivi, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &inext, 1), idx_addr, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_return(&b, zero);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_sge_Int64") >= 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 0;
        ok &= check_case(pass, "arr_cursor_join_inc_nonneg", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 43. Planted negative: opaque call in loop MUST keep `cmp_uge_Int64` on inout cursor. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *cnt = decl_arr_count(w, &e);
        IrFunc *poke = declare(w, "$s4test7poke_cpyySizF", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.int_ty, IR_INDIRECT_INOUT)},
        }), NULL);
        IrB b = begin(w, "arr_no_cursor_join_across_call", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_addr = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *c9 = irb_int(&b, w->Int64, 9);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *inc = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *nv = irb_field(&b, irb_apply(&b, irb_func_ref(&b, cnt), NULL, &arr, 1, 0),
                                e.f_int_val);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, nv}, 2);
        irb_cond_br(&b, cond, body, exit);

        irb_at(&b, body);
        IrValue *ivb = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *el = irb_field(&b, irb_apply(&b, irb_func_ref(&b, get), NULL,
                                              (IrValue *[]){irb_struct(&b, e.int_ty, &ivb, 1), arr},
                                              2, 0), e.f_int_val);
        irb_apply(&b, irb_func_ref(&b, poke), NULL, &idx_addr, 1, 0);
        IrValue *is_tab = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){el, c9}, 2);
        irb_cond_br(&b, is_tab, inc, exit);

        irb_at(&b, inc);
        IrValue *ivi = irb_field(&b, irb_load(&b, idx_addr, IR_F_TRIVIAL), e.f_int_val);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){ivi, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &inext, 1), idx_addr, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_return(&b, zero);

        bool pass = run_opt(w, b.f, &a) &&
                    count_builtin(b.f, "cmp_uge_Int64") >= 1;
        ok &= check_case(pass, "no_cursor_join_across_call", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 44. Constant-trip-count (k = 0..4) loop with a specialized Array.append diamond
     * unrolls into a coalesced bulk capacity check (`cmp_uge_Word`). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, &f_buf, &f_sto, &f_raw);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrB b = begin(w, "arr_unroll_const_append_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_INOUT), slot(i64, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *val0 = b.block->params.items[1];
        IrValue *k_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *v_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *zero64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *four64 = irb_int(&b, i64, 4);
        IrValue *zero_w = irb_int(&b, word, 0);
        IrValue *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16);
        IrValue *off24_w = irb_int(&b, word, 24);
        IrValue *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), k_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, int_ty, &val0, 1), v_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *chk = irb_block(&b);
        IrBlock *fast = irb_block(&b);
        IrBlock *slow = irb_block(&b);
        IrBlock *cont = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *kh = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){kh, four64}, 2);
        irb_cond_br(&b, hc, body, exit);

        irb_at(&b, body);
        IrValue *app_ref = irb_func_ref(&b, app_fn);
        IrValue *el_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *cv = irb_load(&b, v_sl, IR_F_TRIVIAL);
        irb_store(&b, cv, el_sl, IR_F_TRIVIAL);
        IrValue *bf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
        IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
        IrValue *ht = irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2);
        IrValue *nl = irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2);
        IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){ht, nl}, 2);
        irb_cond_br(&b, nn, slow, chk);

        irb_at(&b, chk);
        IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
        IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
        IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
        IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cap_b = irb_load(&b, kad, IR_F_TRIVIAL);
        IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word, (IrValue *[]){cap_b, one_w}, 2);
        IrValue *lt_cap = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
        IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
        IrValue *ok_f = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){lt_cap, iu}, 2);
        irb_cond_br(&b, ok_f, fast, slow);

        irb_at(&b, fast);
        IrValue *ev = irb_load(&b, el_sl, IR_F_TRIVIAL);
        IrValue *eoff = irb_builtin(&b, "add_Word", NULL, word,
                                    (IrValue *[]){irb_builtin(&b, "mul_Word", NULL, word,
                                                              (IrValue *[]){cnt_v, irb_int(&b, word, 8)}, 2),
                                                  off32_w}, 2);
        IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, eoff}, 2, NULL, NULL, 0)->results[0];
        IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        irb_store(&b, ev, ead, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, slow);
        irb_apply(&b, app_ref, NULL, (IrValue *[]){el_sl, arr}, 2, 0);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, cont);
        irb_dealloc_stack(&b, el_sl);
        IrValue *kv = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *kn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){kv, one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &kn, 1), k_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_dealloc_stack(&b, v_sl);
        irb_dealloc_stack(&b, k_sl);
        irb_return(&b, NULL);

        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_builtin(b.f, "cmp_slt_Int64") == 0 &&
                    count_callee(b.f, "$sSa6appendyyxnF") >= 4;
        ok &= check_case(pass, "arr_unroll_const_append_loop", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 45. Loop containing a no-uniq Array.append diamond and a separate
     * uniquely-referenced append site caches `(base_ptr, count, cap)` and
     * defers header count syncs to slow paths and loop exits. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, &f_buf, &f_sto, &f_raw);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrB b = begin(w, "arr_nounique_buf_slots_defer_sync", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_INOUT), slot(i64, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = b.block->params.items[1];
        IrValue *k_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *zero64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0);
        IrValue *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16);
        IrValue *off24_w = irb_int(&b, word, 24);
        IrValue *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), k_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *chk = irb_block(&b);
        IrBlock *fast = irb_block(&b);
        IrBlock *slow = irb_block(&b);
        IrBlock *cont = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *kh = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){kh, lim}, 2);
        irb_cond_br(&b, hc, body, exit);

        irb_at(&b, body);
        IrValue *el_sl = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, irb_struct(&b, int_ty, &kh, 1), el_sl, IR_F_TRIVIAL);
        IrValue *bf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
        IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
        IrValue *ht = irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2);
        IrValue *nl = irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2);
        IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){ht, nl}, 2);
        irb_cond_br(&b, nn, slow, chk);

        irb_at(&b, chk);
        IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
        IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
        IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
        IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cap_b = irb_load(&b, kad, IR_F_TRIVIAL);
        IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word, (IrValue *[]){cap_b, one_w}, 2);
        IrValue *lt_cap = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
        IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
        IrValue *ok_f = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){lt_cap, iu}, 2);
        irb_cond_br(&b, ok_f, fast, slow);

        irb_at(&b, fast);
        IrValue *ev = irb_load(&b, el_sl, IR_F_TRIVIAL);
        IrValue *eoff = irb_builtin(&b, "add_Word", NULL, word,
                                    (IrValue *[]){irb_builtin(&b, "mul_Word", NULL, word,
                                                              (IrValue *[]){cnt_v, irb_int(&b, word, 8)}, 2),
                                                  off32_w}, 2);
        IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, eoff}, 2, NULL, NULL, 0)->results[0];
        IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        irb_store(&b, ev, ead, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, slow);
        irb_apply(&b, irb_func_ref(&b, app_fn), NULL, (IrValue *[]){el_sl, arr}, 2, 0);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, cont);
        irb_dealloc_stack(&b, el_sl);
        IrValue *kn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){kh, one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &kn, 1), k_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_dealloc_stack(&b, k_sl);
        irb_return(&b, NULL);

        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f);
        /* The original `fast` block must no longer store directly to `*(bp + 16)`
         * because the header count sync is deferred to slow/exit paths. */
        bool fast_stores_hdr = false;
        for (IrInst *ci = fast->first; ci && !fast_stores_hdr; ci = ci->next) {
            if (ci->op == IR_STORE_OP && ci->operand_count == 2 &&
                ci->operands[1]->def && ci->operands[1]->def->op == IR_POINTER_TO_ADDRESS_OP)
                fast_stores_hdr = true;
        }
        /* The fast element store stays in `fast`, so check specifically for offset 16. */
        fast_stores_hdr = false;
        for (IrInst *ci = fast->first; ci && !fast_stores_hdr; ci = ci->next) {
            if (ci->op == IR_STORE_OP && ci->operand_count == 2 &&
                ci->operands[1]->def && ci->operands[1]->def->op == IR_POINTER_TO_ADDRESS_OP &&
                ci->operands[1]->def->operands[0]->def &&
                ci->operands[1]->def->operands[0]->def->op == IR_INDEX_RAW_POINTER_OP &&
                ci->operands[1]->def->operands[0]->def->operands[1]->def &&
                ci->operands[1]->def->operands[0]->def->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                ci->operands[1]->def->operands[0]->def->operands[1]->def->at.number == 16)
                fast_stores_hdr = true;
        }
        ok &= check_case(pass && !fast_stores_hdr, "arr_nounique_buf_slots_defer_sync", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 46. Single-block constant-trip-count (k = 0..4) Array read loop unrolls
     * straight-line and drops its loop header comparison. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, NULL, NULL, NULL);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        IrFunc *get_fn = declare(w, "$sSayxSicig",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_IN_TRIVIAL), slot(arr_ty, IR_IN_TRIVIAL)},
                                     .results = {slot(int_ty, IR_OUT_TRIVIAL)},
                                 }), NULL);
        IrB b = begin(w, "arr_unroll_const_read_loop", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_IN_TRIVIAL), slot(int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_p = b.block->params.items[1];
        IrValue *k_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *zero64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *four64 = irb_int(&b, i64, 4);
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), k_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *kh = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){kh, four64}, 2);
        irb_cond_br(&b, hc, body, exit);

        irb_at(&b, body);
        IrValue *cur_idx = irb_load(&b, idx_p, IR_F_TRIVIAL);
        IrValue *el = irb_apply(&b, irb_func_ref(&b, get_fn), NULL, (IrValue *[]){cur_idx, arr}, 2, 0);
        IrValue *el_i = irb_field(&b, el, f_int_val);
        IrValue *ac_i = irb_field(&b, irb_load(&b, acc_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *ac_n = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){ac_i, el_i}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &ac_n, 1), acc_sl, IR_F_TRIVIAL);
        IrValue *idx_n = irb_builtin(&b, "add_Int64", NULL, i64,
                                     (IrValue *[]){irb_field(&b, cur_idx, f_int_val), one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &idx_n, 1), idx_p, IR_F_TRIVIAL);
        IrValue *kv = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *kn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){kv, one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &kn, 1), k_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_field(&b, irb_load(&b, acc_sl, IR_F_TRIVIAL), f_int_val);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, k_sl);
        irb_return(&b, res);

        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_builtin(b.f, "cmp_slt_Int64") == 0;
        ok &= check_case(pass, "arr_unroll_const_read_loop", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 47. Bulk cursor-advancing reads coalesce intermediate cursor stores into
     * a single final store at the end of the checked fast block. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_bulk_reads_defer_cursor_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *idx_p = b.block->params.items[1];
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *sum = irb_int(&b, w->Int64, 0);
        for (int step = 0; step < 3; step++) {
            IrValue *ic = irb_load(&b, idx_p, IR_F_TRIVIAL);
            IrValue *vc = irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){ic, arr}, 2, 0);
            IrValue *iw = irb_field(&b, ic, e.f_int_val);
            IrValue *nw = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iw, one}, 2);
            irb_store(&b, irb_struct(&b, e.int_ty, &nw, 1), idx_p, IR_F_TRIVIAL);
            sum = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){sum, irb_field(&b, vc, e.f_int_val)}, 2);
        }
        irb_return(&b, sum);
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f);
        /* Count stores to `idx_p` in the single-pred block containing `IR_INDEX_ADDR_OP`. */
        uint32_t fast_idx_stores = 0;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            IrBlock *bb = b.f->blocks.items[bi];
            bool has_ia = false;
            uint32_t nst = 0;
            for (const IrInst *ci = bb->first; ci; ci = ci->next) {
                if (ci->op == IR_INDEX_ADDR_OP) has_ia = true;
                if (ci->op == IR_STORE_OP && ci->operand_count == 2 && ci->operands[1] == idx_p)
                    nst++;
            }
            if (has_ia) fast_idx_stores += nst;
        }
        ok &= check_case(pass && fast_idx_stores == 1, "arr_bulk_reads_defer_cursor_store", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 48. Coalesced straight-line Array.append chain inside a loop promotes
     * `(base_ptr, count, cap)` into loop-carried slots and defers the header
     * count store out of the coalesced fast path. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, &f_buf, &f_sto, &f_raw);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrB b = begin(w, "arr_coal_buf_slots_defer_sync", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_INOUT), slot(i64, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = b.block->params.items[1];
        IrValue *k_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *zero64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0);
        IrValue *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16);
        IrValue *off24_w = irb_int(&b, word, 24);
        IrValue *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), k_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *b0 = irb_block(&b);
        IrBlock *chk0 = irb_block(&b);
        IrBlock *fast0 = irb_block(&b);
        IrBlock *slow0 = irb_block(&b);
        IrBlock *b1 = irb_block(&b);
        IrBlock *chk1 = irb_block(&b);
        IrBlock *fast1 = irb_block(&b);
        IrBlock *slow1 = irb_block(&b);
        IrBlock *cont = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *kh = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){kh, lim}, 2);
        irb_cond_br(&b, hc, b0, exit);

        IrBlock *ents[2] = {b0, b1};
        IrBlock *chks[2] = {chk0, chk1};
        IrBlock *fasts[2] = {fast0, fast1};
        IrBlock *slows[2] = {slow0, slow1};
        IrBlock *nexts[2] = {b1, cont};
        for (int s = 0; s < 2; s++) {
            irb_at(&b, ents[s]);
            IrValue *el_sl = irb_alloc_stack(&b, int_ty, NULL);
            irb_store(&b, irb_struct(&b, int_ty, &kh, 1), el_sl, IR_F_TRIVIAL);
            IrValue *bf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
            IrValue *st = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
            IrValue *rw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
            IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
            IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
            IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
            IrValue *ht = irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2);
            IrValue *nl = irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2);
            IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){ht, nl}, 2);
            irb_cond_br(&b, nn, slows[s], chks[s]);

            irb_at(&b, chks[s]);
            IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
            IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
            IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
            IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *cap_b = irb_load(&b, kad, IR_F_TRIVIAL);
            IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word, (IrValue *[]){cap_b, one_w}, 2);
            IrValue *lt_cap = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
            IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
            IrValue *ok_f = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){lt_cap, iu}, 2);
            irb_cond_br(&b, ok_f, fasts[s], slows[s]);

            irb_at(&b, fasts[s]);
            IrValue *ev = irb_load(&b, el_sl, IR_F_TRIVIAL);
            IrValue *eoff = irb_builtin(&b, "add_Word", NULL, word,
                                        (IrValue *[]){irb_builtin(&b, "mul_Word", NULL, word,
                                                                  (IrValue *[]){cnt_v, irb_int(&b, word, 8)}, 2),
                                                      off32_w}, 2);
            IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, eoff}, 2, NULL, NULL, 0)->results[0];
            IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
            irb_store(&b, ev, ead, IR_F_TRIVIAL);
            irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
            irb_br(&b, nexts[s], NULL, 0);

            irb_at(&b, slows[s]);
            irb_apply(&b, irb_func_ref(&b, app_fn), NULL, (IrValue *[]){el_sl, arr}, 2, 0);
            irb_br(&b, nexts[s], NULL, 0);

            irb_at(&b, nexts[s]);
            irb_dealloc_stack(&b, el_sl);
        }

        irb_at(&b, cont);
        IrValue *kn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){kh, one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &kn, 1), k_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_dealloc_stack(&b, k_sl);
        irb_return(&b, NULL);

        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f);
        /* The coalesced fast path (the block with >=2 element stores) must NOT
         * store directly to `*(bp + 16)`. */
        bool saw_coal_fast = false;
        bool coal_stores_hdr = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            IrBlock *bb = b.f->blocks.items[bi];
            uint32_t elem_stores = 0;
            bool hdr_store = false;
            for (const IrInst *ci = bb->first; ci; ci = ci->next) {
                if (ci->op == IR_STORE_OP && ci->operand_count == 2 &&
                    ci->operands[1]->def && ci->operands[1]->def->op == IR_POINTER_TO_ADDRESS_OP) {
                    const IrInst *rp_i = ci->operands[1]->def->operands[0]->def;
                    if (rp_i && rp_i->op == IR_INDEX_RAW_POINTER_OP && rp_i->operand_count == 2 &&
                        rp_i->operands[1]->def && rp_i->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                        rp_i->operands[1]->def->at.number == 16)
                        hdr_store = true;
                    else
                        elem_stores++;
                }
            }
            if (elem_stores >= 2) {
                saw_coal_fast = true;
                if (hdr_store) coal_stores_hdr = true;
            }
        }
        ok &= check_case(pass && saw_coal_fast && !coal_stores_hdr,
                         "arr_coal_buf_slots_defer_sync", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 49. Loop exiting via switch_enum with a single append diamond still
     * enables deferred count sync (no per-iteration `*(bp + 16)` store). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, &f_buf, &f_sto, &f_raw);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");

        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);

        IrB b = begin(w, "arr_switch_enum_defer_sync", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_INOUT), slot(i64, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = b.block->params.items[1];
        IrValue *zero64 = irb_int(&b, i64, 0);
        IrValue *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0);
        IrValue *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16);
        IrValue *off24_w = irb_int(&b, word, 24);
        IrValue *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *k_sl = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, irb_struct(&b, int_ty, &zero64, 1), k_sl, IR_F_TRIVIAL);

        IrBlock *hdr = irb_block(&b);
        IrBlock *mk_some = irb_block(&b);
        IrBlock *mk_none = irb_block(&b);
        IrBlock *sw_bb = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *chk = irb_block(&b);
        IrBlock *fast = irb_block(&b);
        IrBlock *slow = irb_block(&b);
        IrBlock *cont = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        IrValue *opt_p = irb_param(&b, sw_bb, w->Choice, false, IR_NONE);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *kh = irb_field(&b, irb_load(&b, k_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){kh, lim}, 2);
        irb_cond_br(&b, hc, mk_some, mk_none);

        irb_at(&b, mk_some);
        IrValue *s_opt = irb_inst(&b, IR_ENUM_OP, &kh, 1,
                                  &(IrAttrs){.ty = w->Choice, .decl = w->case_num}, NULL, 0)->results[0];
        irb_br(&b, sw_bb, &s_opt, 1);

        irb_at(&b, mk_none);
        IrValue *n_opt = irb_inst(&b, IR_ENUM_OP, NULL, 0,
                                  &(IrAttrs){.ty = w->Choice, .decl = w->case_none}, NULL, 0)->results[0];
        irb_br(&b, sw_bb, &n_opt, 1);

        irb_at(&b, sw_bb);
        IrBlock *one_bb = irb_block(&b);
        (void)irb_param(&b, body, i64, false, IR_NONE);
        (void)irb_param(&b, one_bb, w->Obj, false, IR_NONE);
        IrCase sw_cases[3] = {{.decl = w->case_num}, {.decl = w->case_none}, {.decl = w->case_one}};
        IrBlock *sw_blks[3] = {body, exit, one_bb};
        irb_switch_enum(&b, opt_p, sw_cases, sw_blks, 3);
        irb_at(&b, one_bb);
        irb_br(&b, exit, NULL, 0);

        irb_at(&b, body);
        IrValue *el_sl = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, irb_struct(&b, int_ty, &kh, 1), el_sl, IR_F_TRIVIAL);
        IrValue *bf = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
        IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
        IrValue *ht = irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2);
        IrValue *nl = irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2);
        IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){ht, nl}, 2);
        irb_cond_br(&b, nn, slow, chk);

        irb_at(&b, chk);
        IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
        IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
        IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
        IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cap_b = irb_load(&b, kad, IR_F_TRIVIAL);
        IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word, (IrValue *[]){cap_b, one_w}, 2);
        IrValue *lt_cap = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
        IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
        IrValue *ok_f = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){lt_cap, iu}, 2);
        irb_cond_br(&b, ok_f, fast, slow);

        irb_at(&b, fast);
        IrValue *ev = irb_load(&b, el_sl, IR_F_TRIVIAL);
        IrValue *eoff = irb_builtin(&b, "add_Word", NULL, word,
                                    (IrValue *[]){irb_builtin(&b, "mul_Word", NULL, word,
                                                              (IrValue *[]){cnt_v, irb_int(&b, word, 8)}, 2),
                                                  off32_w}, 2);
        IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, eoff}, 2, NULL, NULL, 0)->results[0];
        IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        irb_store(&b, ev, ead, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, slow);
        irb_apply(&b, irb_func_ref(&b, app_fn), NULL, (IrValue *[]){el_sl, arr}, 2, 0);
        irb_br(&b, cont, NULL, 0);

        irb_at(&b, cont);
        irb_dealloc_stack(&b, el_sl);
        IrValue *kn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){kh, one64}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &kn, 1), k_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        irb_dealloc_stack(&b, k_sl);
        irb_return(&b, NULL);

        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f);
        bool saw_fast = false, fast_stores_hdr = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            IrBlock *bb = b.f->blocks.items[bi];
            bool has_elem = false, has_hdr = false;
            for (const IrInst *ci = bb->first; ci; ci = ci->next) {
                if (ci->op == IR_STORE_OP && ci->operand_count == 2 &&
                    ci->operands[1]->def && ci->operands[1]->def->op == IR_POINTER_TO_ADDRESS_OP) {
                    const IrInst *rp_i = ci->operands[1]->def->operands[0]->def;
                    if (rp_i && rp_i->op == IR_INDEX_RAW_POINTER_OP && rp_i->operand_count == 2 &&
                        rp_i->operands[1]->def && rp_i->operands[1]->def->op == IR_INTEGER_LITERAL_OP &&
                        rp_i->operands[1]->def->at.number == 16)
                        has_hdr = true;
                    else
                        has_elem = true;
                }
            }
            if (has_elem) {
                saw_fast = true;
                if (has_hdr) fast_stores_hdr = true;
            }
        }
        ok &= check_case(pass && saw_fast && !fast_stores_hdr,
                         "arr_switch_enum_defer_sync", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Non-Int (Int32) inout Array loop calling pure Int32./ still hoists is_unique. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *bi32 = ty_builtin(w->cx, "Int32");
        const Ty *i32_ty = tv_swift_value_struct(w, "Int32", bi32, NULL);
        ArrEnv e = make_arr_env(w, "Int32", i32_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrFunc *div32 = declare(w, "$ss5Int32V1doiyA2B_ABtFZ", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i32_ty, IR_IN_TRIVIAL), slot(i32_ty, IR_IN_TRIVIAL)},
            .results = {slot(i32_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_hoist_int32_pure_div", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(i32_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrValue *val = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){i, n}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *q = irb_apply(&b, irb_func_ref(&b, div32), NULL, (IrValue *[]){val, val}, 2, 0);
        IrValue *is = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), is, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, q, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                     (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &inext, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_hoist_int32_pure_div", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: unknown call inside mutable Int32 Array loop must NOT hoist is_unique. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *bi32 = ty_builtin(w->cx, "Int32");
        const Ty *i32_ty = tv_swift_value_struct(w, "Int32", bi32, NULL);
        ArrEnv e = make_arr_env(w, "Int32", i32_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrFunc *unk = declare(w, "$s4Main7unknownys5Int32VADF", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i32_ty, IR_IN_TRIVIAL)},
            .results = {slot(i32_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_refuse_int32_unknown_call", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(i32_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrValue *val = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){i, n}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *q = irb_apply(&b, irb_func_ref(&b, unk), NULL, &val, 1, 0);
        IrValue *is = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), is, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, q, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                     (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &inext, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool ok_run = run_opt(w, b.f, &a) && ir_verify_func(w->m, b.f);
        /* Loop must NOT have been versioned: only one loop header with backedge,
         * and the single modify site's is_unique lives inside the loop (not hoisted). */
        uint32_t uniq_in_body = 0;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            IrBlock *bb = b.f->blocks.items[bi];
            bool has_unk = false;
            for (const IrInst *ci = bb->first; ci; ci = ci->next)
                if (ci->op == IR_APPLY_OP && ci->operands[0]->def &&
                    ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ci->operands[0]->def->at.func == unk)
                    has_unk = true;
            if (has_unk && bi + 2 < b.f->blocks.count) {
                for (uint32_t k = bi; k < b.f->blocks.count; k++)
                    for (const IrInst *ci = b.f->blocks.items[k]->first; ci; ci = ci->next)
                        if (ci->op == IR_IS_UNIQUE_OP) uniq_in_body++;
                break;
            }
        }
        bool pass = ok_run && count_op(b.f, IR_IS_UNIQUE_OP) == 1 && uniq_in_body == 1;
        ok &= check_case(pass, "arr_refuse_int32_unknown_call", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Non-Int (Float) inout Array loop calling Float._builtinFloatLiteral hoists is_unique. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *f32_ty = tv_swift_value_struct(w, "Float", ty_builtin(w->cx, "FPIEEE32"), NULL);
        const Ty *fp64_ty = ty_builtin(w->cx, "FPIEEE64");
        ArrEnv e = make_arr_env(w, "Float", f32_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrFunc *flit = declare(w, "$sSf20_builtinFloatLiteralSfBf64__tcfC", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(fp64_ty, IR_IN_TRIVIAL)},
            .results = {slot(f32_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_hoist_float_literal_pure", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(fp64_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr_a = b.block->params.items[0];
        IrValue *n = b.block->params.items[1];
        IrValue *fpv = b.block->params.items[2];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *i = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){i, n}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *fv = irb_apply(&b, irb_func_ref(&b, flit), NULL, &fpv, 1, 0);
        IrValue *is = irb_struct(&b, e.int_ty, &i, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), is, arr_a}, 3, NULL, NULL, 0);
        irb_store(&b, fv, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *inext = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                     (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, &inext, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_hoist_float_literal_pure", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 2D stencil nested loop over [Int32] hoists ALL 10 bounds checks + is_unique out of inner loop. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *bi32 = ty_builtin(w->cx, "Int32");
        const Dcl *i32_fld = NULL;
        const Ty *i32_ty = tv_swift_value_struct(w, "Int32", bi32, &i32_fld);
        ArrEnv e = make_arr_env(w, "Int32", i32_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_stencil_2d_bce", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(bi32, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *src = b.block->params.items[0];
        IrValue *dst = b.block->params.items[1];
        IrValue *W = b.block->params.items[2];
        IrValue *H = b.block->params.items[3];
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *y_hi = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){H, one}, 2);
        IrValue *x_hi = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){W, one}, 2);
        IrValue *z32 = irb_int(&b, bi32, 0);
        IrValue *acc_sl = irb_alloc_stack(&b, bi32, NULL);
        irb_store(&b, z32, acc_sl, IR_F_TRIVIAL);
        IrBlock *y_hdr = irb_block(&b), *y_body = irb_block(&b);
        IrBlock *x_hdr = irb_block(&b), *x_body = irb_block(&b);
        IrBlock *y_latch = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *y = irb_param(&b, y_hdr, w->Int64, false, IR_NONE);
        irb_br(&b, y_hdr, &one, 1);

        irb_at(&b, y_hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){y, y_hi}, 2), y_body, exit_bb);

        irb_at(&b, y_body);
        IrValue *row = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){y, W}, 2);
        IrValue *x = irb_param(&b, x_hdr, w->Int64, false, IR_NONE);
        irb_br(&b, x_hdr, &one, 1);

        irb_at(&b, x_hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){x, x_hi}, 2), x_body, y_latch);

        irb_at(&b, x_body);
        IrValue *idx = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){row, x}, 2);
        IrValue *idx_m = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){idx, W}, 2);
        IrValue *idx_p = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){idx, W}, 2);
        IrValue *offs[9] = {
            irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){idx_m, one}, 2),
            idx_m,
            irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){idx_m, one}, 2),
            irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){idx, one}, 2),
            idx,
            irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){idx, one}, 2),
            irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){idx_p, one}, 2),
            idx_p,
            irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){idx_p, one}, 2),
        };
        IrValue *sum = z32;
        for (int k = 0; k < 9; k++) {
            IrValue *es = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                    (IrValue *[]){irb_struct(&b, e.int_ty, &offs[k], 1), src}, 2, 0);
            IrValue *ev = irb_field(&b, es, i32_fld);
            sum = irb_builtin(&b, "add_Int32", NULL, bi32, (IrValue *[]){sum, ev}, 2);
        }
        IrValue *sv = irb_struct(&b, i32_ty, &sum, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod),
                                            irb_struct(&b, e.int_ty, &idx, 1), dst},
                              3, NULL, NULL, 0);
        irb_store(&b, sv, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *cur_acc = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        IrValue *acc_n = irb_builtin(&b, "add_Int32", NULL, bi32, (IrValue *[]){cur_acc, sum}, 2);
        irb_store(&b, acc_n, acc_sl, IR_F_TRIVIAL);
        IrValue *x_n = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x, one}, 2);
        irb_br(&b, x_hdr, &x_n, 1);

        irb_at(&b, y_latch);
        IrValue *y_n = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){y, one}, 2);
        irb_br(&b, y_hdr, &y_n, 1);

        irb_at(&b, exit_bb);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 0 &&
                    count_callee(b.f, "$sSayxSicig") == 9 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_stencil_2d_bce", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: non-affine dynamic index in 2D stencil keeps src bounds checks. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *bi32 = ty_builtin(w->cx, "Int32");
        const Dcl *i32_fld = NULL;
        const Ty *i32_ty = tv_swift_value_struct(w, "Int32", bi32, &i32_fld);
        ArrEnv e = make_arr_env(w, "Int32", i32_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_stencil_2d_dyn_refused", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(bi32, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *src = b.block->params.items[0];
        IrValue *dst = b.block->params.items[1];
        IrValue *W = b.block->params.items[2];
        IrValue *H = b.block->params.items[3];
        IrValue *dyn = b.block->params.items[4];
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *y_hi = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){H, one}, 2);
        IrValue *x_hi = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){W, one}, 2);
        IrValue *z32 = irb_int(&b, bi32, 0);
        IrValue *acc_sl = irb_alloc_stack(&b, bi32, NULL);
        irb_store(&b, z32, acc_sl, IR_F_TRIVIAL);
        IrBlock *y_hdr = irb_block(&b), *y_body = irb_block(&b);
        IrBlock *x_hdr = irb_block(&b), *x_body = irb_block(&b);
        IrBlock *y_latch = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *y = irb_param(&b, y_hdr, w->Int64, false, IR_NONE);
        irb_br(&b, y_hdr, &one, 1);
        irb_at(&b, y_hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){y, y_hi}, 2), y_body, exit_bb);
        irb_at(&b, y_body);
        IrValue *row = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){y, W}, 2);
        IrValue *x = irb_param(&b, x_hdr, w->Int64, false, IR_NONE);
        irb_br(&b, x_hdr, &one, 1);
        irb_at(&b, x_hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){x, x_hi}, 2), x_body, y_latch);
        irb_at(&b, x_body);
        IrValue *idx = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){row, x}, 2);
        IrValue *d_idx = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){idx, dyn}, 2);
        IrValue *e0 = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){irb_struct(&b, e.int_ty, &idx, 1), src}, 2, 0);
        IrValue *e1 = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){irb_struct(&b, e.int_ty, &d_idx, 1), src}, 2, 0);
        IrValue *sum = irb_builtin(&b, "add_Int32", NULL, bi32,
                                   (IrValue *[]){irb_field(&b, e0, i32_fld),
                                                 irb_field(&b, e1, i32_fld)}, 2);
        IrValue *sv = irb_struct(&b, i32_ty, &sum, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod),
                                            irb_struct(&b, e.int_ty, &idx, 1), dst},
                              3, NULL, NULL, 0);
        irb_store(&b, sv, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        IrValue *cur_acc = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int32", NULL, bi32, (IrValue *[]){cur_acc, sum}, 2),
                  acc_sl, IR_F_TRIVIAL);
        irb_br(&b, x_hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                    (IrValue *[]){x, one}, 2)}, 1);
        irb_at(&b, y_latch);
        irb_br(&b, y_hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                    (IrValue *[]){y, one}, 2)}, 1);
        irb_at(&b, exit_bb);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);

        bool pass = run_opt(w, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) >= 2; /* src checks NOT eliminated */
        ok &= check_case(pass, "arr_stencil_2d_dyn_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: thread_bool_joins must not delete a Bool join block when its
     * block parameter has another use outside the join block (otherwise that
     * downstream use becomes a dangling reference to a removed block param). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *i64_fld = NULL;
        const Ty *i64_ty = tv_swift_value_struct(w, "Int64", w->Int64, &i64_fld);
        const Dcl *bool_fld = NULL;
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, &bool_fld);
        ArrEnv e = make_arr_env(w, "Int64", i64_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_thread_bool_join_multiuse", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(i64_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *n_v = b.block->params.items[1];
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *ten = irb_int(&b, w->Int64, 10);
        IrValue *twenty = irb_int(&b, w->Int64, 20);
        IrValue *b_true = irb_struct(&b, bool_ty, (IrValue *[]){irb_int(&b, w->Int1, 1)}, 1);

        IrBlock *hdr = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrBlock *body = irb_block(&b);
        IrBlock *p_a = irb_block(&b);
        IrBlock *p_b = irb_block(&b);
        IrBlock *jb = irb_block(&b);
        IrValue *jp = irb_param(&b, jb, bool_ty, false, IR_NONE);
        IrBlock *t_bb = irb_block(&b);
        IrBlock *f_bb = irb_block(&b);
        IrBlock *latch = irb_block(&b);
        IrValue *nacc = irb_param(&b, latch, w->Int64, false, IR_NONE);
        IrBlock *exit_bb = irb_block(&b);

        irb_br(&b, hdr, (IrValue *[]){zero, zero}, 2);

        irb_at(&b, hdr);
        IrValue *lim = irb_field(&b, n_v, e.f_int_val);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2),
                    body, exit_bb);

        irb_at(&b, body);
        IrValue *el = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                (IrValue *[]){irb_struct(&b, e.int_ty, &iv, 1), arr}, 2, 0);
        IrValue *ev = irb_field(&b, el, i64_fld);
        IrValue *is10 = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1,
                                    (IrValue *[]){ev, ten}, 2);
        irb_cond_br(&b, is10, p_a, p_b);

        irb_at(&b, p_a);
        irb_br(&b, jb, &b_true, 1);

        irb_at(&b, p_b);
        IrValue *is20 = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1,
                                    (IrValue *[]){ev, twenty}, 2);
        irb_br(&b, jb, (IrValue *[]){irb_struct(&b, bool_ty, &is20, 1)}, 1);

        /* jb uses jp once via struct_extract + cond_br; t_bb uses jp a second time. */
        irb_at(&b, jb);
        IrValue *jbit = irb_field(&b, jp, bool_fld);
        irb_cond_br(&b, jbit, t_bb, f_bb);

        irb_at(&b, t_bb);
        IrValue *jp_again = irb_field(&b, jp, bool_fld);
        IrValue *add_v = irb_builtin(&b, "zext_Int1_Int64", NULL, w->Int64, &jp_again, 1);
        IrValue *t_acc = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                     (IrValue *[]){acc, add_v}, 2);
        irb_br(&b, latch, &t_acc, 1);

        irb_at(&b, f_bb);
        irb_br(&b, latch, &acc, 1);

        irb_at(&b, latch);
        IrValue *niv = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *[]){niv, nacc}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, irb_struct(&b, i64_ty, &acc, 1));

        bool opt_ok = run_opt(w, b.f, &a);
        bool ver_ok = ir_verify_func(w->m, b.f);
        bool no_dead_param = true;
        for (uint32_t bi = 0; bi < b.f->blocks.count && no_dead_param; bi++) {
            const IrBlock *bb = b.f->blocks.items[bi];
            for (const IrInst *it = bb->first; it && no_dead_param; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    const IrValue *op = it->operands[k];
                    if (op && !op->def && op->block) {
                        bool live = false;
                        for (uint32_t b2 = 0; b2 < b.f->blocks.count; b2++) {
                            if (b.f->blocks.items[b2] == op->block) { live = true; break; }
                        }
                        if (!live) no_dead_param = false;
                    }
                }
            }
        }
        ok &= check_case(opt_ok && ver_ok && no_dead_param,
                         "arr_thread_bool_join_multiuse_param", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: Array<Int>.swapAt fast path checks native + unique + both bounds. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *sw = ir_func(w->m, "$sSMsE6swapAtyy5IndexQz_ACtF", IR_EXTERNAL,
                             make_sig(w, &(SigText){
                                 .rep = IR_REP_METHOD,
                                 .params = {slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED),
                                            slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED),
                                            slot(e.arr_ty, IR_INDIRECT_INOUT)}
                             }), NULL);
        sw->is_declaration = true;
        IrB b = begin(w, "arr_swapat_fastpath", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *ia = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *ja = irb_alloc_stack(&b, e.int_ty, NULL);
        irb_store(&b, b.block->params.items[1], ia, IR_F_TRIVIAL);
        irb_store(&b, b.block->params.items[2], ja, IR_F_TRIVIAL);
        (void)irb_apply(&b, irb_func_ref(&b, sw), NULL,
                        (IrValue *[]){ia, ja, b.block->params.items[0]}, 3, 0);
        irb_dealloc_stack(&b, ja);
        irb_dealloc_stack(&b, ia);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 2 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 2 &&
                    count_callee(b.f, "$sSMsE6swapAtyy5IndexQz_ACtF") == 1; /* slow path kept */
        ok &= check_case(pass, "arr_swapat_fastpath", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: loop versioning hoists is_unique across Array<Int>.swapAt in a loop. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *sw = ir_func(w->m, "$sSMsE6swapAtyy5IndexQz_ACtF", IR_EXTERNAL,
                             make_sig(w, &(SigText){
                                 .rep = IR_REP_METHOD,
                                 .params = {slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED),
                                            slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED),
                                            slot(e.arr_ty, IR_INDIRECT_INOUT)}
                             }), NULL);
        sw->is_declaration = true;
        IrB b = begin(w, "arr_swapat_loop_hoist", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = irb_field(&b, b.block->params.items[1], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *ia = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *ja = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        irb_store(&b, iv_s, ia, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, &zero, 1), ja, IR_F_TRIVIAL);
        (void)irb_apply(&b, irb_func_ref(&b, sw), NULL,
                        (IrValue *[]){ia, ja, arr}, 3, 0);
        irb_dealloc_stack(&b, ja);
        irb_dealloc_stack(&b, ia);
        IrValue *niv = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){iv, one}, 2);
        irb_br(&b, hdr, &niv, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_callee(b.f, "$sSMsE6swapAtyy5IndexQz_ACtF") == 1;
        ok &= check_case(pass, "arr_swapat_loop_hoist", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: RMW modify (`counts[b] &+= 1`) versions loop & hoists is_unique. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_modify_hoist", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *arr = b.block->params.items[0];
        IrValue *lim = irb_field(&b, b.block->params.items[1], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), iv_s, arr}, 3,
                              &(IrAttrs){0}, NULL, 0);
        IrValue *cur = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        IrValue *cv = irb_field(&b, cur, e.f_int_val);
        IrValue *nv = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                  (IrValue *[]){cv, one}, 2);
        irb_store(&b, irb_struct(&b, e.int_ty, &nv, 1), ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, &(IrAttrs){0}, NULL, 0);
        IrValue *niv = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){iv, one}, 2);
        irb_br(&b, hdr, &niv, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1; /* slow path only */
        ok &= check_case(pass, "arr_rmw_modify_hoist", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: non-escaping constant array literal is promoted to inline lookup. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Ty *raw_ty = ty_builtin(w->cx, "RawPointer");
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrFunc *alloc_u = ir_func(w->m, "$ss27_allocateUninitializedArrayySayxG_BptBwlF",
                                  IR_EXTERNAL,
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(w->Int64, IR_IN_TRIVIAL)},
                                      .results = {slot(e.arr_ty, IR_OUT_TRIVIAL),
                                                  slot(raw_ty, IR_OUT_TRIVIAL)}
                                  }), NULL);
        alloc_u->is_declaration = true;
        IrFunc *fin_u = ir_func(w->m, "$ss27_finalizeUninitializedArrayySayxGABnlF",
                                IR_EXTERNAL,
                                make_sig(w, &(SigText){
                                    .rep = IR_REP_THIN,
                                    .params = {slot(e.arr_ty, IR_IN_TRIVIAL)},
                                    .results = {slot(e.arr_ty, IR_OUT_TRIVIAL)}
                                }), NULL);
        fin_u->is_declaration = true;
        IrB b = begin(w, "arr_const_lit_promote", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.int_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrInst *al = irb_inst(&b, IR_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, alloc_u), irb_int(&b, w->Int64, 4)},
                              2, &(IrAttrs){0}, NULL, 0);
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, al->results[1], e.int_ty);
        const int64_t vals[4] = {1, -1, 0, 0};
        for (int k = 0; k < 4; k++) {
            IrValue *ad = (k == 0) ? base : irb_index_addr(&b, base, irb_int(&b, w->Int64, k));
            irb_store(&b, irb_struct(&b, e.int_ty, (IrValue *[]){irb_int(&b, w->Int64, vals[k])}, 1),
                      ad, IR_F_TRIVIAL);
        }
        IrValue *arr = irb_apply(&b, irb_func_ref(&b, fin_u), NULL, &al->results[0], 1, 0);
        IrValue *res = irb_apply(&b, irb_func_ref(&b, get), NULL,
                                 (IrValue *[]){b.block->params.items[0], arr}, 2, 0);
        irb_return(&b, res);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 0 &&
                    count_callee(b.f, "$ss27_finalizeUninitializedArrayySayxGABnlF") == 0 &&
                    count_callee(b.f, "$sSayxSicig") == 0 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1 &&
                    count_builtin(b.f, "cmp_uge_Int64") == 1;
        ok &= check_case(pass, "arr_const_lit_promote", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: escaping constant array literal must NOT be eliminated. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Ty *raw_ty = ty_builtin(w->cx, "RawPointer");
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *alloc_u = ir_func(w->m, "$ss27_allocateUninitializedArrayySayxG_BptBwlF",
                                  IR_EXTERNAL,
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(w->Int64, IR_IN_TRIVIAL)},
                                      .results = {slot(e.arr_ty, IR_OUT_TRIVIAL),
                                                  slot(raw_ty, IR_OUT_TRIVIAL)}
                                  }), NULL);
        alloc_u->is_declaration = true;
        IrFunc *fin_u = ir_func(w->m, "$ss27_finalizeUninitializedArrayySayxGABnlF",
                                IR_EXTERNAL,
                                make_sig(w, &(SigText){
                                    .rep = IR_REP_THIN,
                                    .params = {slot(e.arr_ty, IR_IN_TRIVIAL)},
                                    .results = {slot(e.arr_ty, IR_OUT_TRIVIAL)}
                                }), NULL);
        fin_u->is_declaration = true;
        IrB b = begin(w, "arr_const_lit_escape_refused", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .results = {slot(e.arr_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrInst *al = irb_inst(&b, IR_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, alloc_u), irb_int(&b, w->Int64, 2)},
                              2, &(IrAttrs){0}, NULL, 0);
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, al->results[1], e.int_ty);
        irb_store(&b, irb_struct(&b, e.int_ty, (IrValue *[]){irb_int(&b, w->Int64, 7)}, 1),
                  base, IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, (IrValue *[]){irb_int(&b, w->Int64, 9)}, 1),
                  irb_index_addr(&b, base, irb_int(&b, w->Int64, 1)), IR_F_TRIVIAL);
        IrValue *arr = irb_apply(&b, irb_func_ref(&b, fin_u), NULL, &al->results[0], 1, 0);
        irb_return(&b, arr);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$ss27_allocateUninitializedArrayySayxG_BptBwlF") == 1 &&
                    count_callee(b.f, "$ss27_finalizeUninitializedArrayySayxGABnlF") == 1;
        ok &= check_case(pass, "arr_const_lit_escape_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: Int./= 2 must NOT become lshr_Int64 after an inout call mutates the slot. */
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SIZE);
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Ty *meta_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, int_ty), TY_META_THIN);
        IrFunc *div_eq = ir_func(w->m, "$sSi2deoiyySiz_SitFZ", IR_EXTERNAL,
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_THIN,
                                     .params = {slot(int_ty, IR_INDIRECT_INOUT),
                                                slot(int_ty, IR_IN_TRIVIAL),
                                                slot(meta_ty, IR_IN_TRIVIAL)},
                                 }), NULL);
        div_eq->is_declaration = true;
        IrFunc *mutate = ir_func(w->m, "arr_test_mutate_int", IR_EXTERNAL,
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_THIN,
                                     .params = {slot(int_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        mutate->is_declaration = true;
        IrB b = begin(w, "arr_pow2_div_after_inout_refused", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_IN_TRIVIAL)},
            .results = {slot(int_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *slot_v = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, b.block->params.items[0], slot_v, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b), *tb = irb_block(&b), *ex = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, hdr);
        IrValue *cur = irb_load(&b, slot_v, IR_F_TRIVIAL);
        IrValue *raw = irb_field(&b, cur, f_int_val);
        IrValue *cmp = irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1,
                                   (IrValue *[]){raw, irb_int(&b, w->Int64, 0)}, 2);
        irb_cond_br(&b, cmp, tb, ex);
        irb_at(&b, tb);
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, mutate), slot_v},
                       2, &(IrAttrs){0}, NULL, 0);
        IrValue *two = irb_struct(&b, int_ty, (IrValue *[]){irb_int(&b, w->Int64, 2)}, 1);
        IrValue *mt = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                               &(IrAttrs){.ty = meta_ty, .number = TY_META_THIN}, NULL, 0)->results[0];
        (void)irb_inst(&b, IR_APPLY_OP,
                       (IrValue *[]){irb_func_ref(&b, div_eq), slot_v, two, mt},
                       4, &(IrAttrs){0}, NULL, 0);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, ex);
        IrValue *res = irb_load(&b, slot_v, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, slot_v);
        irb_return(&b, res);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "$sSi2deoiyySiz_SitFZ") == 1 &&
                    count_builtin(b.f, "lshr_Int64") == 0;
        ok &= check_case(pass, "arr_pow2_div_after_inout_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: RMW modify region with barrier builtin MUST NOT lower. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_reject_barrier_builtin", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *cur = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        (void)irb_inst(&b, IR_BUILTIN_OP, NULL, 0,
                       &(IrAttrs){.text = sv_from_cstr("fence_seqcst")}, NULL, 0);
        irb_store(&b, cur, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_rmw_reject_barrier_builtin", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: RMW modify region with destroy_addr MUST NOT lower. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_reject_destroy_addr", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, e.int_ty, NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *cur = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        irb_store(&b, irb_struct(&b, e.int_ty, (IrValue *[]){irb_field(&b, cur, e.f_int_val)}, 1),
                  ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_DESTROY_ADDR_OP, &tmp, 1, NULL, NULL, 0);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_rmw_reject_destroy_addr", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: RMW modify region closing an external begin_access token MUST NOT lower. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_reject_external_end_access", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *ext_slot = irb_alloc_stack(&b, e.int_ty, NULL);
        IrValue *ext_ba = irb_inst(&b, IR_BEGIN_ACCESS_OP, &ext_slot, 1,
                                   &(IrAttrs){.number = IR_ACCESS_READ}, NULL, 0)->results[0];
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *cur = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        irb_store(&b, cur, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_ACCESS_OP, &ext_ba, 1, NULL, NULL, 0);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_dealloc_stack(&b, ext_slot);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_rmw_reject_external_end_access", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: loop storing to ancestor struct field MUST NOT hoist nested Array. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Dcl *f_items = NULL, *f_sub = NULL;
        const Ty *inner_ty = tv_swift_value_struct(w, "Inner", e.arr_ty, &f_items);
        const Ty *outer_ty = tv_swift_value_struct(w, "Outer", inner_ty, &f_sub);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_no_hoist_struct_ancestor_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(outer_ty, IR_INDIRECT_INOUT), slot(inner_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *outer = b.block->params.items[0];
        IrValue *repl = b.block->params.items[1];
        IrValue *lim = irb_field(&b, b.block->params.items[2], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2), body, ex);
        irb_at(&b, body);
        IrValue *sub_a = irb_field(&b, outer, f_sub);
        IrValue *items_a = irb_field(&b, sub_a, f_items);
        IrValue *arr_v = irb_load(&b, items_a, IR_F_TRIVIAL);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){iv_s, arr_v}, 2, 0);
        irb_store(&b, repl, sub_a, IR_F_TRIVIAL); /* overwrites ancestor! */
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                  (IrValue *[]){iv, one}, 2)}, 1);
        irb_at(&b, ex);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "arr_no_hoist_struct_ancestor_store", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: loop storing to descendant field of Array MUST NOT hoist. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Dcl *f_items = NULL;
        const Ty *outer_ty = tv_swift_value_struct(w, "Holder", e.arr_ty, &f_items);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_no_hoist_struct_descendant_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(outer_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *outer = b.block->params.items[0];
        IrValue *lim = irb_field(&b, b.block->params.items[1], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2), body, ex);
        irb_at(&b, body);
        IrValue *items_a = irb_field(&b, outer, f_items);
        IrValue *arr_v = irb_load(&b, items_a, IR_F_TRIVIAL);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){iv_s, arr_v}, 2, 0);
        /* Overwrite descendant `_buffer` inside `items`. */
        IrValue *buf_a = irb_field(&b, items_a, e.f_buf);
        IrValue *buf_v = irb_load(&b, buf_a, IR_F_TRIVIAL);
        irb_store(&b, buf_v, buf_a, IR_F_TRIVIAL);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                  (IrValue *[]){iv, one}, 2)}, 1);
        irb_at(&b, ex);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "arr_no_hoist_struct_descendant_store", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: loop storing to potentially aliased param's same field MUST NOT hoist. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Dcl *f_items = NULL;
        const Ty *outer_ty = tv_swift_value_struct(w, "PairBox", e.arr_ty, &f_items);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_no_hoist_aliased_struct_field_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(outer_ty, IR_INDIRECT_INOUT), slot(outer_ty, IR_INDIRECT_INOUT),
                       slot(e.arr_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *p0 = b.block->params.items[0];
        IrValue *p1 = b.block->params.items[1];
        IrValue *repl = b.block->params.items[2];
        IrValue *lim = irb_field(&b, b.block->params.items[3], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2), body, ex);
        irb_at(&b, body);
        IrValue *items0 = irb_field(&b, p0, f_items);
        IrValue *arr_v = irb_load(&b, items0, IR_F_TRIVIAL);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){iv_s, arr_v}, 2, 0);
        IrValue *items1 = irb_field(&b, p1, f_items);
        irb_store(&b, repl, items1, IR_F_TRIVIAL);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                  (IrValue *[]){iv, one}, 2)}, 1);
        irb_at(&b, ex);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) && count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "arr_no_hoist_aliased_struct_field_store", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Positive: single-site struct-field mutation with nested begin_access lowers. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Dcl *f_prev = NULL;
        const Ty *node_ty = tv_swift_value_struct(w, "Vec4", int_ty, &f_prev);
        ArrEnv e = make_arr_env(w, "Vec4", node_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_struct_field_access_single", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *acc = irb_inst(&b, IR_BEGIN_ACCESS_OP, &ba->results[0], 1,
                                &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *f_ad = irb_field(&b, acc, f_prev);
        irb_store(&b, b.block->params.items[2], f_ad, IR_F_TRIVIAL);
        irb_inst(&b, IR_END_ACCESS_OP, &acc, 1, NULL, NULL, 0);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1; /* slow path only */
        ok &= check_case(pass, "arr_rmw_struct_field_access_single", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Positive: single-site struct-field mutation lowers via unified ArrMutRegion. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Dcl *f_prev = NULL;
        const Ty *node_ty = tv_swift_value_struct(w, "Vec4", int_ty, &f_prev);
        ArrEnv e = make_arr_env(w, "Vec4", node_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_struct_field_single", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *f_ad = irb_field(&b, ba->results[0], f_prev);
        irb_store(&b, b.block->params.items[2], f_ad, IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_op(b.f, IR_INDEX_ADDR_OP) == 1 &&
                    count_callee(b.f, "$sSayxSiciM") == 1; /* slow path only */
        ok &= check_case(pass, "arr_rmw_struct_field_single", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: rejected RMW modify with barrier builtin inside loop MUST NOT
     * exempt its instructions from invariance checks on a sibling Array. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrFunc *get = decl_arr_get_dir(w, &e);
        IrB b = begin(w, "arr_rmw_bad_root_no_exempt", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.arr_ty, IR_INDIRECT_INOUT),
                       slot(e.int_ty, IR_IN_TRIVIAL)}
        }), NULL);
        IrValue *mut_a = b.block->params.items[0];
        IrValue *ro_a = b.block->params.items[1];
        IrValue *lim = irb_field(&b, b.block->params.items[2], e.f_int_val);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, &zero, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1,
                                    (IrValue *[]){iv, lim}, 2), body, ex);
        irb_at(&b, body);
        IrValue *iv_s = irb_struct(&b, e.int_ty, &iv, 1);
        IrValue *ro_val = irb_load(&b, ro_a, IR_F_TRIVIAL);
        (void)irb_apply(&b, irb_func_ref(&b, get), NULL, (IrValue *[]){iv_s, ro_val}, 2, 0);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), iv_s, mut_a}, 3, NULL, NULL, 0);
        IrValue *cur = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
        (void)irb_inst(&b, IR_BUILTIN_OP, NULL, 0,
                       &(IrAttrs){.text = sv_from_cstr("fence_seqcst")}, NULL, 0);
        irb_store(&b, cur, ba->results[0], IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                                  (IrValue *[]){iv, one}, 2)}, 1);
        irb_at(&b, ex);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1 &&
                    count_builtin(b.f, "ptrtoint_Int64") == 0;
        ok &= check_case(pass, "arr_rmw_bad_root_no_exempt", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: derived struct_element_addr converted to raw pointer MUST NOT lower. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Dcl *f_val = NULL;
        const Ty *node_ty = tv_swift_value_struct(w, "Vec4", int_ty, &f_val);
        ArrEnv e = make_arr_env(w, "Vec4", node_ty);
        IrFunc *mod = decl_arr_modify(w, &e);
        IrB b = begin(w, "arr_rmw_reject_derived_addr_escape", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        }), NULL);
        IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP,
                              (IrValue *[]){irb_func_ref(&b, mod), b.block->params.items[1],
                                            b.block->params.items[0]}, 3, NULL, NULL, 0);
        IrValue *f_ad = irb_field(&b, ba->results[0], f_val);
        IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &f_ad, 1, NULL, NULL, 0)->results[0];
        IrValue *pi = irb_builtin(&b, "ptrtoint_Int64", NULL, w->Int64, &rp, 1);
        irb_store(&b, b.block->params.items[2], f_ad, IR_F_TRIVIAL);
        irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
        irb_return(&b, pi);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSayxSiciM") == 1;
        ok &= check_case(pass, "arr_rmw_reject_derived_addr_escape", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Array.removeLast direct symbol ($sSa10removeLastxyF) checked fast path. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *rl = declare(w, "$sSa10removeLastxyF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_removelast_direct_sym", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, rl), NULL,
                               &b.block->params.items[0], 1, 0);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 1 &&
                    count_builtin(b.f, "cmp_sle_Int64") == 1 &&
                    count_builtin(b.f, "sub_Int64") == 1 &&
                    count_callee(b.f, "$sSa10removeLastxyF") == 1;
        ok &= check_case(pass, "arr_removelast_direct_sym_fastpath", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* -Osize keeps inline append / removeLast / IndexingIterator.next fast paths off. */
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SIZE);
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *app = declare(w, "$sSa6appendyyxnF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.elem_ty, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)}
        }), NULL);
        IrFunc *rl = declare(w, "$sSa10removeLastxyF", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_osize_skip_inline", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_INOUT), slot(e.elem_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *el = irb_alloc_stack(&b, e.elem_ty, NULL);
        irb_store(&b, b.block->params.items[1], el, IR_F_TRIVIAL);
        (void)irb_apply(&b, irb_func_ref(&b, app), NULL,
                        (IrValue *[]){el, b.block->params.items[0]}, 2, 0);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, rl), NULL,
                               &b.block->params.items[0], 1, 0);
        irb_dealloc_stack(&b, el);
        irb_return(&b, r);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "$sSa6appendyyxnF") == 1 &&
                    count_callee(b.f, "$sSa10removeLastxyF") == 1;
        ok &= check_case(pass, "arr_osize_skips_append_removelast", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Array.isEmpty unwraps read-only load [copy] -> copy_value -> store [init] %tmp. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        const Ty *bool_ty = tv_swift_value_struct(w, "Bool", w->Int1, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        IrFunc *ie = declare(w, "$sSlsE7isEmptySbvg", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(e.arr_ty, IR_INDIRECT_IN)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "arr_isempty_unwrap_copy_temp", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_INDIRECT_IN)},
            .results = {slot(bool_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, e.arr_ty, NULL);
        IrInst *lv_i = irb_inst(&b, IR_LOAD_OP, &b.block->params.items[0], 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *lv = lv_i->results[0];
        lv->own = IR_OWNED;
        IrValue *cv = irb_inst(&b, IR_COPY_VALUE_OP, &lv, 1, NULL, NULL, 0)->results[0];
        IrInst *st_i = irb_inst(&b, IR_STORE_OP, (IrValue *const[]){cv, tmp}, 2,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *r = irb_apply(&b, irb_func_ref(&b, ie), NULL, &tmp, 1, 0);
        irb_inst(&b, IR_DESTROY_ADDR_OP, &tmp, 1, NULL, NULL, 0);
        irb_dealloc_stack(&b, tmp);
        irb_inst(&b, IR_DESTROY_VALUE_OP, &lv, 1, NULL, NULL, 0);
        irb_return(&b, r);
        /* P08's stub tl_class treats BridgeObject as trivial, so flip the load/store
         * flags after ir_build checks them; post-verify still proves the lowered IR
         * is valid with zero temp copy/destroy/alloc_stack left. */
        lv_i->at.flags = IR_F_COPY;
        st_i->at.flags = IR_F_INIT;
        b.f->stage = IR_CANONICAL;
        bool pass = ir_opt_array_pass(w->m, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_op(b.f, IR_COPY_VALUE_OP) == 0 &&
                    count_op(b.f, IR_DESTROY_VALUE_OP) == 0 &&
                    count_op(b.f, IR_ALLOC_STACK_OP) == 0 &&
                    count_builtin(b.f, "cmp_eq_Int64") == 2 && /* null check + count==0 */
                    count_callee(b.f, "$sSlsE7isEmptySbvg") == 1;
        ok &= check_case(pass, "arr_isempty_unwrap_copy_temp", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Hoist uniqueness check across removeLast on the same local Array, folding
     * removeLast's IR_IS_UNIQUE_OP without caching stale count in buf_slots. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrFunc *rl_fn = declare(w, "$sSa10removeLastxyF",
                                make_sig(w, &(SigText){
                                    .rep = IR_REP_METHOD,
                                    .params = {slot(e.arr_ty, IR_INDIRECT_INOUT)},
                                    .results = {slot(e.elem_ty, IR_OUT_TRIVIAL)},
                                }), NULL);
        IrB b = begin(w, "arr_hoist_uniq_with_removelast", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = irb_alloc_stack(&b, e.arr_ty, NULL);
        irb_store(&b, b.block->params.items[0], arr, IR_F_TRIVIAL);
        IrValue *lim = b.block->params.items[1];
        IrValue *zero64 = irb_int(&b, i64, 0), *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0), *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16), *off24_w = irb_int(&b, word, 24), *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *chk = irb_block(&b),
                *fast = irb_block(&b), *slow = irb_block(&b), *cont = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, &zero64, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){iv, lim}, 2), body, ex);
        irb_at(&b, body);
        (void)irb_apply(&b, irb_func_ref(&b, rl_fn), NULL, &arr, 1, 0);
        IrValue *el_rl = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, irb_struct(&b, int_ty, &iv, 1), el_rl, IR_F_TRIVIAL);
        IrValue *app_ref_rl = irb_func_ref(&b, app_fn);
        IrValue *bf = irb_field(&b, arr, e.f_buf);
        IrValue *st = irb_field(&b, bf, e.f_stor);
        IrValue *rw = irb_field(&b, st, e.f_raw);
        IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
        IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
        IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){
            irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2),
            irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2)
        }, 2);
        irb_cond_br(&b, nn, slow, chk);
        irb_at(&b, chk);
        IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
        IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
        IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
        IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word,
                                     (IrValue *[]){irb_load(&b, kad, IR_F_TRIVIAL), one_w}, 2);
        IrValue *room = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
        IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
        irb_cond_br(&b, irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){room, iu}, 2), fast, slow);
        irb_at(&b, fast);
        IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off32_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        irb_store(&b, irb_struct(&b, int_ty, &iv, 1), ead, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
        irb_br(&b, cont, NULL, 0);
        irb_at(&b, slow);
        (void)irb_apply(&b, app_ref_rl, NULL, (IrValue *[]){el_rl, arr}, 2, 0);
        irb_br(&b, cont, NULL, 0);
        irb_at(&b, cont);
        irb_dealloc_stack(&b, el_rl);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){iv, one64}, 2)}, 1);
        irb_at(&b, ex);
        irb_dealloc_stack(&b, arr);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_op(b.f, IR_IS_UNIQUE_OP) == 0 &&
                    count_callee(b.f, "swift_isUniquelyReferenced_nonNull_native") >= 2 &&
                    count_callee(b.f, "$sSa10removeLastxyF") == 1;
        ok &= check_case(pass, "arr_hoist_uniq_with_removelast_folds_is_unique", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Two slow append sites inside one hoisted loop share a single cold refresh
     * trampoline (1 preheader check + 1 shared refresh = 2 uniq calls, not 3). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrB b = begin(w, "arr_hoist_uniq_shared_refresh", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL), slot(i1, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = irb_alloc_stack(&b, e.arr_ty, NULL);
        irb_store(&b, b.block->params.items[0], arr, IR_F_TRIVIAL);
        IrValue *lim = b.block->params.items[1];
        IrValue *flag = b.block->params.items[2];
        IrValue *zero64 = irb_int(&b, i64, 0), *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0), *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16), *off24_w = irb_int(&b, word, 24), *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrBlock *hdr = irb_block(&b), *disp = irb_block(&b),
                *b1 = irb_block(&b), *c1 = irb_block(&b), *f1 = irb_block(&b), *s1 = irb_block(&b), *k1 = irb_block(&b),
                *b2 = irb_block(&b), *c2 = irb_block(&b), *f2 = irb_block(&b), *s2 = irb_block(&b), *k2 = irb_block(&b),
                *latch = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, &zero64, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){iv, lim}, 2), disp, ex);
        irb_at(&b, disp);
        irb_cond_br(&b, flag, b1, b2);

        IrBlock *bs[2] = {b1, b2}, *cs[2] = {c1, c2}, *fs[2] = {f1, f2}, *ss[2] = {s1, s2}, *ks[2] = {k1, k2};
        for (int idx = 0; idx < 2; idx++) {
            irb_at(&b, bs[idx]);
            IrValue *el = irb_alloc_stack(&b, int_ty, NULL);
            irb_store(&b, irb_struct(&b, int_ty, &iv, 1), el, IR_F_TRIVIAL);
            IrValue *app_ref = irb_func_ref(&b, app_fn);
            IrValue *bf = irb_field(&b, arr, e.f_buf);
            IrValue *st = irb_field(&b, bf, e.f_stor);
            IrValue *rw = irb_field(&b, st, e.f_raw);
            IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
            IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
            IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
            IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){
                irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2),
                irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2)
            }, 2);
            irb_cond_br(&b, nn, ss[idx], cs[idx]);
            irb_at(&b, cs[idx]);
            IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
            IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
            IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
            IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
            IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word,
                                         (IrValue *[]){irb_load(&b, kad, IR_F_TRIVIAL), one_w}, 2);
            IrValue *room = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
            IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
            irb_cond_br(&b, irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){room, iu}, 2), fs[idx], ss[idx]);
            irb_at(&b, fs[idx]);
            IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off32_w}, 2, NULL, NULL, 0)->results[0];
            IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
            irb_store(&b, irb_struct(&b, int_ty, &iv, 1), ead, IR_F_TRIVIAL);
            irb_store(&b, irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2), cad, IR_F_TRIVIAL);
            irb_br(&b, ks[idx], NULL, 0);
            irb_at(&b, ss[idx]);
            (void)irb_apply(&b, app_ref, NULL, (IrValue *[]){el, arr}, 2, 0);
            irb_br(&b, ks[idx], NULL, 0);
            irb_at(&b, ks[idx]);
            irb_dealloc_stack(&b, el);
            irb_br(&b, latch, NULL, 0);
        }
        irb_at(&b, latch);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){iv, one64}, 2)}, 1);
        irb_at(&b, ex);
        irb_dealloc_stack(&b, arr);
        irb_return(&b, NULL);
        bool pass = run_opt(w, b.f, &a) &&
                    count_callee(b.f, "swift_isUniquelyReferenced_nonNull_native") == 2;
        ok &= check_case(pass, "arr_hoist_uniq_shared_refresh_multi_site", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Regression: when an unmatched branch in the loop stores through a
     * loop-carried RawPointer block parameter (e.g. an earlier specialized
     * append fast path writing *(bp + 16)), hoist_spec_append_unique must NOT
     * promote (base, count, cap) into separate buf_slots (which would leave
     * count stale when falling back to the checked append diamond). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
        ArrEnv e = make_arr_env(w, "Int", int_ty);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *word = ty_builtin(w->cx, "Word");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        IrFunc *uniq_fn = declare(w, "swift_isUniquelyReferenced_nonNull_native",
                                  make_sig(w, &(SigText){
                                      .rep = IR_REP_THIN,
                                      .params = {slot(rp, IR_IN_TRIVIAL)},
                                      .results = {slot(i1, IR_OUT_TRIVIAL)},
                                  }), NULL);
        IrFunc *app_fn = declare(w, "$sSa6appendyyxnF",
                                 make_sig(w, &(SigText){
                                     .rep = IR_REP_METHOD,
                                     .params = {slot(int_ty, IR_INDIRECT_IN), slot(e.arr_ty, IR_INDIRECT_INOUT)},
                                 }), NULL);
        IrB b = begin(w, "arr_hoist_uniq_blockparam_raw_store", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.arr_ty, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL), slot(rp, IR_IN_TRIVIAL), slot(i1, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *arr = irb_alloc_stack(&b, e.arr_ty, NULL);
        irb_store(&b, b.block->params.items[0], arr, IR_F_TRIVIAL);
        IrValue *lim = b.block->params.items[1];
        IrValue *init_bp = b.block->params.items[2];
        IrValue *fast_flag = b.block->params.items[3];
        IrValue *zero64 = irb_int(&b, i64, 0), *one64 = irb_int(&b, i64, 1);
        IrValue *zero_w = irb_int(&b, word, 0), *one_w = irb_int(&b, word, 1);
        IrValue *off16_w = irb_int(&b, word, 16), *off24_w = irb_int(&b, word, 24), *off32_w = irb_int(&b, word, 32);
        IrValue *tag_w = irb_int(&b, word, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_w = irb_int(&b, word, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrBlock *hdr = irb_block(&b), *disp = irb_block(&b), *fast_outer = irb_block(&b),
                *chk_nat = irb_block(&b), *chk_cap = irb_block(&b), *fast_in = irb_block(&b),
                *slow_in = irb_block(&b), *join_in = irb_block(&b), *latch = irb_block(&b), *ex = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *bp_p = irb_param(&b, hdr, rp, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){zero64, init_bp}, 2);
        irb_at(&b, hdr);
        irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){iv, lim}, 2), disp, ex);
        irb_at(&b, disp);
        irb_cond_br(&b, fast_flag, fast_outer, chk_nat);

        /* Unmatched outer fast path: mutates *(bp_p + 16) via block param. */
        irb_at(&b, fast_outer);
        IrValue *ocnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_p, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *ocnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ocnt_rp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *ocnt_cur = irb_load(&b, ocnt_ad, IR_F_TRIVIAL);
        IrValue *ocnt_next = irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){ocnt_cur, one_w}, 2);
        irb_store(&b, ocnt_next, ocnt_ad, IR_F_TRIVIAL);
        irb_br(&b, latch, NULL, 0);

        /* Fallback checked append diamond on `arr`. */
        irb_at(&b, chk_nat);
        IrValue *el = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, irb_struct(&b, int_ty, &iv, 1), el, IR_F_TRIVIAL);
        IrValue *app_ref = irb_func_ref(&b, app_fn);
        IrValue *bf = irb_field(&b, arr, e.f_buf);
        IrValue *st = irb_field(&b, bf, e.f_stor);
        IrValue *rw = irb_field(&b, st, e.f_raw);
        IrValue *ap = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ap, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *bits = irb_load(&b, pa, IR_F_TRIVIAL);
        IrValue *tw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, tag_w}, 2);
        IrValue *nn = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){
            irb_builtin(&b, "cmp_ne_Word", NULL, i1, (IrValue *[]){tw, zero_w}, 2),
            irb_builtin(&b, "cmp_eq_Word", NULL, i1, (IrValue *[]){bits, zero_w}, 2)
        }, 2);
        irb_cond_br(&b, nn, slow_in, chk_cap);
        irb_at(&b, chk_cap);
        IrValue *pw = irb_builtin(&b, "and_Word", NULL, word, (IrValue *[]){bits, ptr_w}, 2);
        IrValue *bp = irb_builtin(&b, "inttoptr_Word", NULL, rp, &pw, 1);
        IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off16_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_load(&b, cad, IR_F_TRIVIAL);
        IrValue *krp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off24_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *kad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &krp, 1, &(IrAttrs){.ty = word}, NULL, 0)->results[0];
        IrValue *cap_v = irb_builtin(&b, "lshr_Word", NULL, word,
                                     (IrValue *[]){irb_load(&b, kad, IR_F_TRIVIAL), one_w}, 2);
        IrValue *room = irb_builtin(&b, "cmp_ult_Word", NULL, i1, (IrValue *[]){cnt_v, cap_v}, 2);
        IrValue *iu = irb_apply(&b, irb_func_ref(&b, uniq_fn), NULL, &bp, 1, 0);
        irb_cond_br(&b, irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){room, iu}, 2), fast_in, slow_in);
        irb_at(&b, fast_in);
        IrValue *erp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp, off32_w}, 2, NULL, NULL, 0)->results[0];
        IrValue *ead = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &erp, 1, &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        irb_store(&b, irb_struct(&b, int_ty, &iv, 1), ead, IR_F_TRIVIAL);
        IrValue *nc = irb_builtin(&b, "add_Word", NULL, word, (IrValue *[]){cnt_v, one_w}, 2);
        irb_store(&b, nc, cad, IR_F_TRIVIAL);
        irb_br(&b, join_in, NULL, 0);
        irb_at(&b, slow_in);
        (void)irb_apply(&b, app_ref, NULL, (IrValue *[]){el, arr}, 2, 0);
        irb_br(&b, join_in, NULL, 0);
        irb_at(&b, join_in);
        irb_dealloc_stack(&b, el);
        irb_br(&b, latch, NULL, 0);

        irb_at(&b, latch);
        irb_br(&b, hdr, (IrValue *[]){irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){iv, one64}, 2), bp_p}, 2);
        irb_at(&b, ex);
        irb_dealloc_stack(&b, arr);
        irb_return(&b, NULL);

        bool ran = run_opt(w, b.f, &a);
        bool kept_heap_cnt = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count && !kept_heap_cnt; bi++) {
            for (const IrInst *ci = b.f->blocks.items[bi]->first; ci; ci = ci->next) {
                if (ci->op == IR_BUILTIN_OP && sv_eq_cstr(ci->at.text, "cmp_ult_Word") &&
                    ci->operand_count == 2 && ci->operands[0]->def &&
                    ci->operands[0]->def->op == IR_LOAD_OP &&
                    ci->operands[0]->def->operand_count == 1 &&
                    ci->operands[0]->def->operands[0]->def &&
                    ci->operands[0]->def->operands[0]->def->op == IR_POINTER_TO_ADDRESS_OP) {
                    kept_heap_cnt = true;
                    break;
                }
            }
        }
        bool pass = ran && kept_heap_cnt &&
                    count_callee(b.f, "swift_isUniquelyReferenced_nonNull_native") == 2;
        ok &= check_case(pass, "arr_hoist_uniq_blockparam_raw_store_disables_buf_slots", stats, false);
        arena_free(&a);
        world_free(w);
    }

    return ok;
}
