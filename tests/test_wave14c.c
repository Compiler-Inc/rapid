/*
 * test_wave14c.c — Emit W14CLib.o (macOS arm64) exercising all 6 Wave-14C capabilities:
 *   1. Dictionary<K,V>: literals ([:], [k:v]), get, set/nil-remove (inout), count, isEmpty, for (k,v) + where
 *   2. Set<T>: init/literals, insert, contains, remove, count, isEmpty, for x + where
 *   3. Result<T,E>: .success, .failure, switch stmt/expr, throwing .get() (swifterror x21)
 *   4. Indirect (x8 sret) struct returns & arbitrary struct params (>32B, nontrivial, ext fields)
 *   5. AnyObject / class ref params, returns, ARC, print, property & vtable method dispatch
 *   6. General for-in (Array<T>, ranges, where), assignment targets, and ~Copyable value-type deinit
 */
#include "codegen_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static CgExpr *mk_e(CgExprKind k, CgType ty) {
    CgExpr *e = calloc(1, sizeof(CgExpr));
    e->kind = k;
    e->type = ty;
    return e;
}
static CgStmt *mk_s(CgStmtKind k) {
    CgStmt *s = calloc(1, sizeof(CgStmt));
    s->kind = k;
    return s;
}
static CgExpr *e_int(int64_t v) { CgExpr *e = mk_e(CG_EXPR_INT_LIT, cg_ty_int()); e->u.int_val = v; return e; }
static CgExpr *e_bool(bool v)   { CgExpr *e = mk_e(CG_EXPR_BOOL_LIT, cg_ty_bool()); e->u.bool_val = v; return e; }
static CgExpr *e_str(const char *s) {
    CgExpr *e = mk_e(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
    return e;
}
static CgExpr *e_var(const char *n, CgType ty) { CgExpr *e = mk_e(CG_EXPR_VAR, ty); e->u.var_name = n; return e; }
static CgExpr *e_self(CgType ty) { return mk_e(CG_EXPR_SELF, ty); }
static CgExpr *e_field(CgExpr *base, const char *fn, CgType fty) {
    CgExpr *e = mk_e(CG_EXPR_FIELD, fty);
    e->u.field.base = base;
    e->u.field.field_name = fn;
    return e;
}
static CgExpr *e_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType ty) {
    CgExpr *e = mk_e(CG_EXPR_BINOP, ty);
    e->u.binop.op = op;
    e->u.binop.lhs = l;
    e->u.binop.rhs = r;
    return e;
}
static CgExpr *e_coalesce(CgExpr *opt, CgExpr *fb, CgType ty) {
    CgExpr *e = mk_e(CG_EXPR_COALESCE, ty);
    e->u.coalesce.opt = opt;
    e->u.coalesce.fallback = fb;
    return e;
}
static CgExpr *e_str_count(CgExpr *s) {
    CgExpr *e = mk_e(CG_EXPR_STRING_COUNT, cg_ty_int());
    e->u.str_operand = s;
    return e;
}
static CgExpr *e_print1(CgExpr *a) {
    CgExpr *e = mk_e(CG_EXPR_PRINT, cg_ty_void());
    e->u.print_call.args[0] = a;
    e->u.print_call.arg_tys[0] = a->type;
    e->u.print_call.nargs = 1;
    return e;
}
static CgStmt *s_block(CgStmt **list, int n) {
    CgStmt *s = mk_s(CG_STMT_BLOCK);
    s->u.block.stmts = malloc((size_t)(n > 0 ? n : 1) * sizeof(CgStmt *));
    for (int i = 0; i < n; i++) s->u.block.stmts[i] = list[i];
    s->u.block.count = n;
    return s;
}
static CgStmt *s_var(const char *n, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = mk_s(CG_STMT_VAR);
    s->u.var_decl.name = n;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    s->u.var_decl.is_var = is_var;
    return s;
}
static CgStmt *s_assign(const char *n, CgExpr *rhs) {
    CgStmt *s = mk_s(CG_STMT_ASSIGN);
    s->u.assign.var_name = n;
    s->u.assign.rhs = rhs;
    return s;
}
static CgStmt *s_expr(CgExpr *e) {
    CgStmt *s = mk_s(CG_STMT_EXPR);
    s->u.expr = e;
    return s;
}
static CgStmt *s_ret(CgExpr *e) {
    CgStmt *s = mk_s(CG_STMT_RETURN);
    s->u.ret_expr = e;
    return s;
}
static CgStmt *s_if(CgExpr *c, CgStmt *tbr, CgStmt *ebr) {
    CgStmt *s = mk_s(CG_STMT_IF);
    s->u.if_stmt.cond = c;
    s->u.if_stmt.then_br = tbr;
    s->u.if_stmt.else_br = ebr;
    return s;
}

static CgExpr *e_dict_lit(CgType dty, CgExpr **keys, CgExpr **vals, int n) {
    CgExpr *e = mk_e(CG_EXPR_DICT_LIT, dty);
    e->u.dict_lit.count = n;
    if (n > 0) {
        e->u.dict_lit.keys = malloc((size_t)n * sizeof(CgExpr *));
        e->u.dict_lit.vals = malloc((size_t)n * sizeof(CgExpr *));
        for (int i = 0; i < n; i++) {
            e->u.dict_lit.keys[i] = keys[i];
            e->u.dict_lit.vals[i] = vals[i];
        }
    }
    return e;
}
static CgExpr *e_set_lit(CgType sty, CgExpr **elems, int n) {
    CgExpr *e = mk_e(CG_EXPR_SET_LIT, sty);
    e->u.set_lit.count = n;
    if (n > 0) {
        e->u.set_lit.elems = malloc((size_t)n * sizeof(CgExpr *));
        for (int i = 0; i < n; i++) e->u.set_lit.elems[i] = elems[i];
    }
    return e;
}
static CgExpr *e_arr_lit(CgType aty, CgExpr **elems, int n) {
    CgExpr *e = mk_e(CG_EXPR_ARRAY_LIT, aty);
    e->u.array_lit.count = n;
    if (n > 0) {
        e->u.array_lit.elems = malloc((size_t)n * sizeof(CgExpr *));
        for (int i = 0; i < n; i++) e->u.array_lit.elems[i] = elems[i];
    }
    return e;
}

int main(int argc, char **argv) {
    const char *out_obj = (argc > 1) ? argv[1] : "/tmp/W14CLib.o";
    CgModule mod;
    cg_mod_init(&mod, "W14CLib");
    cg_fn_clear_ext_registry(&mod);

    CgType ty_int = cg_ty_int();
    CgType ty_bool = cg_ty_bool();
    CgType ty_str = cg_ty_string();
    CgType ty_opt_int = cg_ty_optional(ty_int);
    CgType ty_opt_str = cg_ty_optional(ty_str);
    CgType ty_dict_si = cg_ty_dict(&mod, ty_str, ty_int);
    CgType ty_dict_ss = cg_ty_dict(&mod, ty_str, ty_str);
    CgType ty_dict_is = cg_ty_dict(&mod, ty_int, ty_str);
    CgType ty_set_i = cg_ty_set(&mod, ty_int);
    CgType ty_set_s = cg_ty_set(&mod, ty_str);
    CgType ty_anyobj = cg_ty_anyobject();

    /* ---- Structs: Big5 (40B), BigNT (40B nontrivial), BoxPair (contains Dict+Set), NC (8B ~Copyable) ---- */
    CgStructDesc s_big5;
    memset(&s_big5, 0, sizeof(s_big5));
    s_big5.name = "Big5";
    s_big5.is_public = true;
    const char *b5_names[5] = { "a", "b", "c", "d", "e" };
    s_big5.nfields = 5;
    for (int i = 0; i < 5; i++) {
        s_big5.fields[i].name = b5_names[i];
        s_big5.fields[i].type = ty_int;
        s_big5.fields[i].is_var = true;
    }
    cg_struct_compute_layout(&mod, &s_big5);
    int idx_big5 = cg_mod_add_struct(&mod, &s_big5);
    CgType ty_big5 = cg_ty_struct(&mod, idx_big5);

    CgStructDesc s_bignt;
    memset(&s_bignt, 0, sizeof(s_bignt));
    s_bignt.name = "BigNT";
    s_bignt.is_public = true;
    s_bignt.nfields = 3;
    s_bignt.fields[0] = (CgField){ "first", ty_str, 0, true };
    s_bignt.fields[1] = (CgField){ "mid", ty_int, 0, true };
    s_bignt.fields[2] = (CgField){ "last", ty_str, 0, true };
    cg_struct_compute_layout(&mod, &s_bignt);
    int idx_bignt = cg_mod_add_struct(&mod, &s_bignt);
    CgType ty_bignt = cg_ty_struct(&mod, idx_bignt);

    CgStructDesc s_nc;
    memset(&s_nc, 0, sizeof(s_nc));
    s_nc.name = "NCVal";
    s_nc.is_public = true;
    s_nc.nfields = 1;
    s_nc.fields[0] = (CgField){ "id", ty_int, 0, true };
    cg_struct_compute_layout(&mod, &s_nc);
    int idx_nc = cg_mod_add_struct(&mod, &s_nc);
    CgType ty_nc = cg_ty_struct(&mod, idx_nc);

    /* Struct containing Dict + Set + Int (24B, 3 direct regs; or with 2 more ints -> indirect!) */
    CgStructDesc s_bag;
    memset(&s_bag, 0, sizeof(s_bag));
    s_bag.name = "Bag";
    s_bag.is_public = true;
    s_bag.nfields = 3;
    s_bag.fields[0] = (CgField){ "d", ty_dict_si, 0, true };
    s_bag.fields[1] = (CgField){ "s", ty_set_i, 0, true };
    s_bag.fields[2] = (CgField){ "tag", ty_int, 0, true };
    cg_struct_compute_layout(&mod, &s_bag);
    int idx_bag = cg_mod_add_struct(&mod, &s_bag);
    CgType ty_bag = cg_ty_struct(&mod, idx_bag);
    if (cg_fn_ty_uses_sret(&mod, ty_bag)) {
        fprintf(stderr, "FAIL: Bag (3 regs) should not use sret\n");
        return 1;
    }

    CgStructDesc s_bigbag;
    memset(&s_bigbag, 0, sizeof(s_bigbag));
    s_bigbag.name = "BigBag";
    s_bigbag.is_public = true;
    s_bigbag.nfields = 5;
    s_bigbag.fields[0] = (CgField){ "d", ty_dict_si, 0, true };
    s_bigbag.fields[1] = (CgField){ "s", ty_set_i, 0, true };
    s_bigbag.fields[2] = (CgField){ "x", ty_int, 0, true };
    s_bigbag.fields[3] = (CgField){ "y", ty_int, 0, true };
    s_bigbag.fields[4] = (CgField){ "z", ty_int, 0, true };
    cg_struct_compute_layout(&mod, &s_bigbag);
    int idx_bigbag = cg_mod_add_struct(&mod, &s_bigbag);
    CgType ty_bigbag = cg_ty_struct(&mod, idx_bigbag);
    if (!cg_fn_ty_uses_sret(&mod, ty_bigbag)) {
        fprintf(stderr, "FAIL: BigBag (5 regs) must use sret\n");
        return 1;
    }
    if (!cg_fn_ty_uses_sret(&mod, ty_big5) || !cg_fn_ty_uses_sret(&mod, ty_bignt)) {
        fprintf(stderr, "FAIL: Big5 and BigNT must use sret\n");
        return 1;
    }

    /* ---- Error enum: MyErr (case bad(Int) -> rt_tag=0, case empty -> rt_tag=1) ---- */
    CgEnumDesc e_err;
    memset(&e_err, 0, sizeof(e_err));
    e_err.name = "MyErr";
    e_err.is_public = true;
    e_err.ncases = 2;
    e_err.cases[0].name = "bad";
    e_err.cases[0].has_payload = true;
    e_err.cases[0].payload_ty = ty_int;
    e_err.cases[0].decl_index = 0;
    e_err.cases[1].name = "empty";
    e_err.cases[1].has_payload = false;
    e_err.cases[1].decl_index = 1;
    cg_enum_compute_layout(&mod, &e_err);
    int idx_err = cg_mod_add_enum(&mod, &e_err);
    CgType ty_err = cg_ty_enum(&mod, idx_err);

    CgType ty_res_i = cg_ty_result(&mod, ty_int, ty_err);
    CgType ty_res_s = cg_ty_result(&mod, ty_str, ty_err);
    CgType ty_res_big = cg_ty_result(&mod, ty_big5, ty_err);

    /* ---- Classes: Base -> Sub (vtable override + AnyObject) ---- */
    CgClassDesc c_base;
    memset(&c_base, 0, sizeof(c_base));
    c_base.name = "Base";
    c_base.super_class_idx = -1;
    c_base.is_public = true;
    c_base.nfields = 1;
    c_base.fields[0] = (CgField){ "val", ty_int, 0, true };
    c_base.nmethods = 1;
    c_base.methods[0].name = "score";
    c_base.methods[0].sym = "_$s7W14CLib4BaseC5scoreSiyF";
    c_base.methods[0].ret_ty = ty_int;
    c_base.methods[0].body = NULL;
    int cidx_base = cg_fn_add_class(&mod, &c_base);
    CgType ty_base = cg_ty_class(cidx_base);
    cg_emit_class(&mod, cidx_base);

    CgClassDesc c_sub;
    memset(&c_sub, 0, sizeof(c_sub));
    c_sub.name = "Sub";
    c_sub.super_class_idx = cidx_base;
    c_sub.is_public = true;
    c_sub.nfields = 1;
    c_sub.fields[0] = (CgField){ "bonus", ty_int, 0, true };
    c_sub.nmethods = 1;
    c_sub.methods[0].name = "score";
    c_sub.methods[0].sym = "_$s7W14CLib3SubC5scoreSiyF";
    c_sub.methods[0].is_override = true;
    c_sub.methods[0].ret_ty = ty_int;
    c_sub.methods[0].body = NULL;
    int cidx_sub = cg_fn_add_class(&mod, &c_sub);
    CgType ty_sub = cg_ty_class(cidx_sub);
    cg_emit_class(&mod, cidx_sub);

    /* Emit Base.score and Sub.score bodies using exact class field expressions */
    {
        CgExpr *fval = mk_e(CG_EXPR_CLASS_FIELD, ty_int);
        fval->u.class_field.base = e_self(ty_base);
        fval->u.class_field.field_name = "val";
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "score";
        f.mangled_sym = "_$s7W14CLib4BaseC5scoreSiyF";
        f.ret_ty = ty_int;
        f.is_method = true;
        f.is_public = true;
        f.body = s_ret(fval);
        cg_emit_class_method(&mod, cidx_base, &f);
    }
    {
        CgExpr *fval = mk_e(CG_EXPR_CLASS_FIELD, ty_int);
        fval->u.class_field.base = e_self(ty_sub);
        fval->u.class_field.field_name = "val";
        CgExpr *fbon = mk_e(CG_EXPR_CLASS_FIELD, ty_int);
        fbon->u.class_field.base = e_self(ty_sub);
        fbon->u.class_field.field_name = "bonus";
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "score";
        f.mangled_sym = "_$s7W14CLib3SubC5scoreSiyF";
        f.ret_ty = ty_int;
        f.is_method = true;
        f.is_public = true;
        f.body = s_ret(e_bin(CG_OP_ADD, fval, fbon, ty_int));
        cg_emit_class_method(&mod, cidx_sub, &f);
    }

    /* =====================================================================
     * 1. test_dict() -> Int (prints & returns checksum)
     * ===================================================================== */
    {
        CgExpr *dk[3] = { e_str("alpha"), e_str("beta"), e_str("gamma") };
        CgExpr *dv[3] = { e_int(10), e_int(20), e_int(30) };
        CgExpr *get_a = mk_e(CG_EXPR_DICT_GET, ty_opt_int);
        get_a->u.dict_get.dict = e_var("d", ty_dict_si);
        get_a->u.dict_get.key = e_str("alpha");
        CgExpr *get_miss = mk_e(CG_EXPR_DICT_GET, ty_opt_int);
        get_miss->u.dict_get.dict = e_var("d", ty_dict_si);
        get_miss->u.dict_get.key = e_str("missing");

        CgExpr *dcnt = mk_e(CG_EXPR_DICT_COUNT, ty_int);
        dcnt->u.dict_operand.dict = e_var("d", ty_dict_si);
        CgExpr *demp = mk_e(CG_EXPR_DICT_IS_EMPTY, ty_bool);
        demp->u.dict_operand.dict = e_var("empty", ty_dict_si);
        CgExpr *demp2 = mk_e(CG_EXPR_DICT_IS_EMPTY, ty_bool);
        demp2->u.dict_operand.dict = e_var("d", ty_dict_si);

        /* dict["delta"] = 40 via CG_STMT_DICT_SET; dict["beta"] = 99 & dict["gamma"] = nil via CG_STMT_ASSIGN_TARGET */
        CgStmt *set_delta = mk_s(CG_STMT_DICT_SET);
        set_delta->u.dict_set.var_name = "d";
        set_delta->u.dict_set.key = e_str("delta");
        set_delta->u.dict_set.value = e_int(40);

        CgExpr *tgt_beta = mk_e(CG_EXPR_DICT_GET, ty_opt_int);
        tgt_beta->u.dict_get.dict = e_var("d", ty_dict_si);
        tgt_beta->u.dict_get.key = e_str("beta");
        CgStmt *set_beta = mk_s(CG_STMT_ASSIGN_TARGET);
        set_beta->u.assign_target.target = tgt_beta;
        set_beta->u.assign_target.rhs = e_int(99);

        CgExpr *tgt_gamma = mk_e(CG_EXPR_DICT_GET, ty_opt_int);
        tgt_gamma->u.dict_get.dict = e_var("d", ty_dict_si);
        tgt_gamma->u.dict_get.key = e_str("gamma");
        CgStmt *rm_gamma = mk_s(CG_STMT_ASSIGN_TARGET);
        rm_gamma->u.assign_target.target = tgt_gamma;
        rm_gamma->u.assign_target.is_nil_rhs = true;

        /* for (k, v) in d { sum += k.count + v } */
        CgStmt *loop_d = mk_s(CG_STMT_FOR_IN_DICT);
        loop_d->u.for_in_dict.key_name = "k";
        loop_d->u.for_in_dict.val_name = "v";
        loop_d->u.for_in_dict.dict_expr = e_var("d", ty_dict_si);
        loop_d->u.for_in_dict.body = s_assign("sum",
            e_bin(CG_OP_ADD, e_var("sum", ty_int),
                  e_bin(CG_OP_ADD, e_str_count(e_var("k", ty_str)), e_var("v", ty_int), ty_int),
                  ty_int));

        /* for (k, v) in d where v > 20 { wsum += v } */
        CgStmt *loop_dw = mk_s(CG_STMT_FOR_IN_DICT);
        loop_dw->u.for_in_dict.key_name = "_";
        loop_dw->u.for_in_dict.val_name = "v";
        loop_dw->u.for_in_dict.dict_expr = e_var("d", ty_dict_si);
        loop_dw->u.for_in_dict.where_cond = e_bin(CG_OP_GT, e_var("v", ty_int), e_int(20), ty_bool);
        loop_dw->u.for_in_dict.body = s_assign("wsum", e_bin(CG_OP_ADD, e_var("wsum", ty_int), e_var("v", ty_int), ty_int));

        /* [String: String] & [Int: String] checks */
        CgExpr *ss_k[2] = { e_str("hi"), e_str("bye") };
        CgExpr *ss_v[2] = { e_str("world"), e_str("now") };
        CgExpr *ss_get = mk_e(CG_EXPR_DICT_GET, ty_opt_str);
        ss_get->u.dict_get.dict = e_var("ss", ty_dict_ss);
        ss_get->u.dict_get.key = e_str("hi");

        CgExpr *is_k[2] = { e_int(7), e_int(9) };
        CgExpr *is_v[2] = { e_str("seven"), e_str("nine") };
        CgExpr *is_get = mk_e(CG_EXPR_DICT_GET, ty_opt_str);
        is_get->u.dict_get.dict = e_var("imap", ty_dict_is);
        is_get->u.dict_get.key = e_int(7);

        CgStmt *body_list[] = {
            s_var("empty", ty_dict_si, e_dict_lit(ty_dict_si, NULL, NULL, 0), false),
            s_var("d", ty_dict_si, e_dict_lit(ty_dict_si, dk, dv, 3), true),
            s_expr(e_print1(demp)),
            s_expr(e_print1(demp2)),
            s_expr(e_print1(e_coalesce(get_a, e_int(-1), ty_int))),
            s_expr(e_print1(e_coalesce(get_miss, e_int(-1), ty_int))),
            set_delta,
            set_beta,
            rm_gamma,
            s_expr(e_print1(dcnt)),
            s_var("sum", ty_int, e_int(0), true),
            loop_d,
            s_var("wsum", ty_int, e_int(0), true),
            loop_dw,
            s_expr(e_print1(e_var("sum", ty_int))),
            s_expr(e_print1(e_var("wsum", ty_int))),
            s_var("ss", ty_dict_ss, e_dict_lit(ty_dict_ss, ss_k, ss_v, 2), false),
            s_expr(e_print1(e_coalesce(ss_get, e_str("?"), ty_str))),
            s_var("imap", ty_dict_is, e_dict_lit(ty_dict_is, is_k, is_v, 2), false),
            s_expr(e_print1(e_coalesce(is_get, e_str("?"), ty_str))),
            s_ret(e_bin(CG_OP_ADD, e_var("sum", ty_int), e_var("wsum", ty_int), ty_int)),
        };
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "w14c_test_dict";
        fn.mangled_sym = "_w14c_test_dict";
        fn.ret_ty = ty_int;
        fn.is_public = true;
        fn.body = s_block(body_list, (int)(sizeof(body_list) / sizeof(body_list[0])));
        if (!cg_emit_func(&mod, &fn)) return 1;
    }

    /* =====================================================================
     * 2. test_set() -> Int
     * ===================================================================== */
    {
        CgExpr *se[4] = { e_int(1), e_int(2), e_int(3), e_int(2) };
        CgStmt *ins10 = mk_s(CG_STMT_SET_INSERT);
        ins10->u.set_insert.var_name = "s";
        ins10->u.set_insert.elem = e_int(10);
        ins10->u.set_insert.inserted_out_var = "ins1";

        CgStmt *ins2 = mk_s(CG_STMT_SET_INSERT);
        ins2->u.set_insert.var_name = "s";
        ins2->u.set_insert.elem = e_int(2);
        ins2->u.set_insert.inserted_out_var = "ins2";

        CgExpr *c10 = mk_e(CG_EXPR_SET_CONTAINS, ty_bool);
        c10->u.set_contains.set = e_var("s", ty_set_i);
        c10->u.set_contains.elem = e_int(10);
        CgExpr *c99 = mk_e(CG_EXPR_SET_CONTAINS, ty_bool);
        c99->u.set_contains.set = e_var("s", ty_set_i);
        c99->u.set_contains.elem = e_int(99);

        CgStmt *rm10 = mk_s(CG_STMT_SET_REMOVE);
        rm10->u.set_remove.var_name = "s";
        rm10->u.set_remove.elem = e_int(10);
        rm10->u.set_remove.removed_out_var = "rem1";

        CgStmt *rm99 = mk_s(CG_STMT_SET_REMOVE);
        rm99->u.set_remove.var_name = "s";
        rm99->u.set_remove.elem = e_int(99);
        rm99->u.set_remove.removed_out_var = "rem2";

        CgExpr *scnt = mk_e(CG_EXPR_SET_COUNT, ty_int);
        scnt->u.set_operand.set = e_var("s", ty_set_i);
        CgExpr *semp = mk_e(CG_EXPR_SET_IS_EMPTY, ty_bool);
        semp->u.set_operand.set = e_var("es", ty_set_i);

        CgStmt *loop_s = mk_s(CG_STMT_FOR_IN_SET);
        loop_s->u.for_in_set.elem_name = "x";
        loop_s->u.for_in_set.set_expr = e_var("s", ty_set_i);
        loop_s->u.for_in_set.body = s_assign("sum", e_bin(CG_OP_ADD, e_var("sum", ty_int), e_var("x", ty_int), ty_int));

        CgStmt *loop_sw = mk_s(CG_STMT_FOR_IN_SET);
        loop_sw->u.for_in_set.elem_name = "x";
        loop_sw->u.for_in_set.set_expr = e_var("s", ty_set_i);
        loop_sw->u.for_in_set.where_cond = e_bin(CG_OP_EQ, e_bin(CG_OP_MOD, e_var("x", ty_int), e_int(2), ty_int), e_int(0), ty_bool);
        loop_sw->u.for_in_set.body = s_assign("esum", e_bin(CG_OP_ADD, e_var("esum", ty_int), e_var("x", ty_int), ty_int));

        CgExpr *ss_el[2] = { e_str("one"), e_str("three") };
        CgStmt *ss_ins = mk_s(CG_STMT_SET_INSERT);
        ss_ins->u.set_insert.var_name = "ss";
        ss_ins->u.set_insert.elem = e_str("five");
        CgExpr *ss_cnt = mk_e(CG_EXPR_SET_COUNT, ty_int);
        ss_cnt->u.set_operand.set = e_var("ss", ty_set_s);
        CgStmt *ss_loop = mk_s(CG_STMT_FOR_IN_SET);
        ss_loop->u.for_in_set.elem_name = "w";
        ss_loop->u.for_in_set.set_expr = e_var("ss", ty_set_s);
        ss_loop->u.for_in_set.body = s_assign("slen", e_bin(CG_OP_ADD, e_var("slen", ty_int), e_str_count(e_var("w", ty_str)), ty_int));

        CgStmt *body_list[] = {
            s_var("es", ty_set_i, e_set_lit(ty_set_i, NULL, 0), false),
            s_var("s", ty_set_i, e_set_lit(ty_set_i, se, 4), true),
            s_var("ins1", ty_bool, e_bool(false), true),
            s_var("ins2", ty_bool, e_bool(false), true),
            s_var("rem1", ty_opt_int, mk_e(CG_EXPR_NIL, ty_opt_int), true),
            s_var("rem2", ty_opt_int, mk_e(CG_EXPR_NIL, ty_opt_int), true),
            s_expr(e_print1(semp)),
            ins10,
            ins2,
            s_expr(e_print1(e_var("ins1", ty_bool))),
            s_expr(e_print1(e_var("ins2", ty_bool))),
            s_expr(e_print1(c10)),
            s_expr(e_print1(c99)),
            rm10,
            rm99,
            s_expr(e_print1(e_coalesce(e_var("rem1", ty_opt_int), e_int(-1), ty_int))),
            s_expr(e_print1(e_coalesce(e_var("rem2", ty_opt_int), e_int(-1), ty_int))),
            s_expr(e_print1(scnt)),
            s_var("sum", ty_int, e_int(0), true),
            s_var("esum", ty_int, e_int(0), true),
            loop_s,
            loop_sw,
            s_expr(e_print1(e_var("sum", ty_int))),
            s_expr(e_print1(e_var("esum", ty_int))),
            s_var("ss", ty_set_s, e_set_lit(ty_set_s, ss_el, 2), true),
            ss_ins,
            s_var("slen", ty_int, e_int(0), true),
            ss_loop,
            s_expr(e_print1(ss_cnt)),
            s_expr(e_print1(e_var("slen", ty_int))),
            s_ret(e_bin(CG_OP_ADD, e_var("sum", ty_int), e_var("slen", ty_int), ty_int)),
        };
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "w14c_test_set";
        fn.mangled_sym = "_w14c_test_set";
        fn.ret_ty = ty_int;
        fn.is_public = true;
        fn.body = s_block(body_list, (int)(sizeof(body_list) / sizeof(body_list[0])));
        if (!cg_emit_func(&mod, &fn)) return 1;
    }

    /* =====================================================================
     * 3. Result<T, E>: switch stmt/expr + throwing .get() (swifterror x21)
     * ===================================================================== */
    {
        CgExpr *err_bad7 = mk_e(CG_EXPR_ENUM_CASE, ty_err);
        err_bad7->u.enum_case.enum_idx = idx_err;
        err_bad7->u.enum_case.case_idx = 0;
        err_bad7->u.enum_case.payload = e_int(7);

        CgExpr *ok42 = mk_e(CG_EXPR_RESULT_SUCCESS, ty_res_i);
        ok42->u.result_ctor.val = e_int(42);
        CgExpr *fail7 = mk_e(CG_EXPR_RESULT_FAILURE, ty_res_i);
        fail7->u.result_ctor.val = err_bad7;

        /* switch expr */
        CgExpr *sw_e = mk_e(CG_EXPR_SWITCH_RESULT, ty_int);
        sw_e->u.switch_result_expr.scrutinee = e_var("r1", ty_res_i);
        sw_e->u.switch_result_expr.ok_bind_name = "v";
        sw_e->u.switch_result_expr.ok_value_expr = e_bin(CG_OP_ADD, e_var("v", ty_int), e_int(1), ty_int);
        sw_e->u.switch_result_expr.err_bind_name = "e";
        sw_e->u.switch_result_expr.err_value_expr = e_int(-99);

        /* switch stmt on failure */
        CgEnumSwitchArm arms[2];
        memset(arms, 0, sizeof(arms));
        arms[0].case_idx = 0;
        arms[0].bind_name = "code";
        arms[0].body = s_expr(e_print1(e_var("code", ty_int)));
        arms[1].case_idx = 1;
        arms[1].body = s_expr(e_print1(e_int(-1)));
        CgStmt *sw_err = mk_s(CG_STMT_SWITCH_ENUM);
        sw_err->u.switch_enum.enum_idx = idx_err;
        sw_err->u.switch_enum.scrutinee = e_var("errv", ty_err);
        sw_err->u.switch_enum.arms = arms;
        sw_err->u.switch_enum.narms = 2;

        CgStmt *sw_r2 = mk_s(CG_STMT_SWITCH_RESULT);
        sw_r2->u.switch_result.scrutinee = e_var("r2", ty_res_i);
        sw_r2->u.switch_result.ok_bind_name = "v";
        sw_r2->u.switch_result.ok_body = s_expr(e_print1(e_var("v", ty_int)));
        sw_r2->u.switch_result.err_bind_name = "errv";
        sw_r2->u.switch_result.err_body = sw_err;

        /* String payload Result */
        CgExpr *oks = mk_e(CG_EXPR_RESULT_SUCCESS, ty_res_s);
        oks->u.result_ctor.val = e_str("ok-str");
        CgStmt *sw_rs = mk_s(CG_STMT_SWITCH_RESULT);
        sw_rs->u.switch_result.scrutinee = e_var("rs", ty_res_s);
        sw_rs->u.switch_result.ok_bind_name = "sv";
        sw_rs->u.switch_result.ok_body = s_expr(e_print1(e_var("sv", ty_str)));
        sw_rs->u.switch_result.err_bind_name = NULL;
        sw_rs->u.switch_result.err_body = s_expr(e_print1(e_str("err")));

        /* Indirect >32B Big5 Result */
        CgExpr *b5 = mk_e(CG_EXPR_STRUCT_INIT, ty_big5);
        b5->u.struct_init.struct_idx = idx_big5;
        b5->u.struct_init.nargs = 5;
        for (int i = 0; i < 5; i++) b5->u.struct_init.args[i] = e_int(i + 1);
        CgExpr *okbig = mk_e(CG_EXPR_RESULT_SUCCESS, ty_res_big);
        okbig->u.result_ctor.val = b5;
        CgStmt *sw_rbig = mk_s(CG_STMT_SWITCH_RESULT);
        sw_rbig->u.switch_result.scrutinee = e_var("rbig", ty_res_big);
        sw_rbig->u.switch_result.ok_bind_name = "bv";
        sw_rbig->u.switch_result.ok_body = s_expr(e_print1(e_field(e_var("bv", ty_big5), "e", ty_int)));
        sw_rbig->u.switch_result.err_bind_name = NULL;
        sw_rbig->u.switch_result.err_body = s_expr(e_print1(e_int(-1)));

        CgStmt *body_list[] = {
            s_var("r1", ty_res_i, ok42, false),
            s_var("r2", ty_res_i, fail7, false),
            s_expr(e_print1(sw_e)),
            sw_r2,
            s_var("rs", ty_res_s, oks, false),
            sw_rs,
            s_var("rbig", ty_res_big, okbig, false),
            sw_rbig,
            s_ret(e_int(0)),
        };
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "w14c_test_result";
        fn.mangled_sym = "_w14c_test_result";
        fn.ret_ty = ty_int;
        fn.is_public = true;
        fn.body = s_block(body_list, (int)(sizeof(body_list) / sizeof(body_list[0])));
        if (!cg_emit_func(&mod, &fn)) return 1;

        /* Throwing function: w14c_result_get(flag: Int) throws -> Int
         * Swift caller supplies MyErr metadata/witness accessors exported from Swift driver! */
        CgExpr *ok123 = mk_e(CG_EXPR_RESULT_SUCCESS, ty_res_i);
        ok123->u.result_ctor.val = e_int(123);
        CgExpr *err9 = mk_e(CG_EXPR_ENUM_CASE, ty_err);
        err9->u.enum_case.enum_idx = idx_err;
        err9->u.enum_case.case_idx = 0;
        err9->u.enum_case.payload = e_int(9);
        CgExpr *fail9 = mk_e(CG_EXPR_RESULT_FAILURE, ty_res_i);
        fail9->u.result_ctor.val = err9;

        CgExpr *get_r = mk_e(CG_EXPR_RESULT_GET, ty_int);
        get_r->u.result_get.result = e_var("r", ty_res_i);
        get_r->u.result_get.err_meta_sym = "_$s11driver_w14c5MyErrOMa";
        get_r->u.result_get.err_wp_sym = "_$s11driver_w14c5MyErrOACs5ErrorAAWl";

        CgStmt *tb_list[] = {
            s_var("r", ty_res_i, ok123, true),
            s_if(e_bin(CG_OP_EQ, e_var("flag", ty_int), e_int(0), ty_bool),
                 s_assign("r", fail9), NULL),
            s_ret(get_r),
        };
        CgFuncDesc tf;
        memset(&tf, 0, sizeof(tf));
        tf.name = "w14c_result_get";
        tf.mangled_sym = "_w14c_result_get";
        tf.params[0] = (CgParam){ "flag", NULL, ty_int };
        tf.nparams = 1;
        tf.ret_ty = ty_int;
        tf.is_public = true;
        tf.body = s_block(tb_list, 3);
        if (!cg_emit_func_throwing(&mod, &tf)) return 1;
    }

    /* =====================================================================
     * 4. Indirect (x8 sret) structs: Big5 (40B), BigNT (40B nontrivial)
     * ===================================================================== */
    {
        CgExpr *b5 = mk_e(CG_EXPR_STRUCT_INIT, ty_big5);
        b5->u.struct_init.struct_idx = idx_big5;
        b5->u.struct_init.nargs = 5;
        b5->u.struct_init.args[0] = e_bin(CG_OP_ADD, e_field(e_var("s", ty_big5), "a", ty_int), e_int(1), ty_int);
        b5->u.struct_init.args[1] = e_bin(CG_OP_ADD, e_field(e_var("s", ty_big5), "b", ty_int), e_int(2), ty_int);
        b5->u.struct_init.args[2] = e_bin(CG_OP_ADD, e_field(e_var("s", ty_big5), "c", ty_int), e_int(3), ty_int);
        b5->u.struct_init.args[3] = e_bin(CG_OP_ADD, e_field(e_var("s", ty_big5), "d", ty_int), e_int(4), ty_int);
        b5->u.struct_init.args[4] = e_bin(CG_OP_ADD, e_field(e_var("s", ty_big5), "e", ty_int), e_int(5), ty_int);
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_bump_big5";
        f.mangled_sym = "_w14c_bump_big5";
        f.params[0] = (CgParam){ "s", NULL, ty_big5 };
        f.nparams = 1;
        f.ret_ty = ty_big5;
        f.is_public = true;
        f.body = s_ret(b5);
        if (!cg_emit_func(&mod, &f)) return 1;
    }
    {
        CgExpr *bnt = mk_e(CG_EXPR_STRUCT_INIT, ty_bignt);
        bnt->u.struct_init.struct_idx = idx_bignt;
        bnt->u.struct_init.nargs = 3;
        bnt->u.struct_init.args[0] = e_field(e_var("s", ty_bignt), "last", ty_str);
        bnt->u.struct_init.args[1] = e_bin(CG_OP_MUL, e_field(e_var("s", ty_bignt), "mid", ty_int), e_int(10), ty_int);
        bnt->u.struct_init.args[2] = e_field(e_var("s", ty_bignt), "first", ty_str);
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_swap_bignt";
        f.mangled_sym = "_w14c_swap_bignt";
        f.params[0] = (CgParam){ "s", NULL, ty_bignt };
        f.nparams = 1;
        f.ret_ty = ty_bignt;
        f.is_public = true;
        f.body = s_ret(bnt);
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    /* =====================================================================
     * 5. AnyObject & Class vtable dispatch + property write
     * ===================================================================== */
    {
        CgExpr *obj = mk_e(CG_EXPR_CLASS_INIT, ty_sub);
        obj->u.class_init.class_idx = cidx_sub;
        obj->u.class_init.nargs = 2;
        obj->u.class_init.args[0] = e_int(10);
        obj->u.class_init.args[1] = e_int(5);

        CgExpr *as_ao = mk_e(CG_EXPR_ANYOBJ_CAST, ty_anyobj);
        as_ao->u.anyobj_cast.src = e_var("sub", ty_sub);

        CgExpr *call_score = mk_e(CG_EXPR_CLASS_METHOD_CALL, ty_int);
        call_score->u.class_method_call.target_var = "sub";
        call_score->u.class_method_call.class_idx = cidx_base;
        call_score->u.class_method_call.method_name = "score";
        call_score->u.class_method_call.is_direct = false;
        call_score->u.class_method_call.ret_ty = ty_int;

        CgExpr *f_val = mk_e(CG_EXPR_CLASS_FIELD, ty_int);
        f_val->u.class_field.base = e_var("sub", ty_sub);
        f_val->u.class_field.field_name = "val";
        CgStmt *set_val = mk_s(CG_STMT_ASSIGN_TARGET);
        set_val->u.assign_target.target = f_val;
        set_val->u.assign_target.rhs = e_int(100);

        CgStmt *body_list[] = {
            s_var("sub", ty_sub, obj, true),
            s_var("ao", ty_anyobj, as_ao, false),
            s_expr(e_print1(call_score)),
            set_val,
            s_expr(e_print1(call_score)),
            s_ret(e_var("ao", ty_anyobj)),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_test_anyobject";
        f.mangled_sym = "_w14c_test_anyobject";
        f.ret_ty = ty_anyobj;
        f.is_public = true;
        f.body = s_block(body_list, 6);
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    /* =====================================================================
     * 6. General for-in (Array<Big5>, ranges, where), assignment targets, ~Copyable deinit
     * ===================================================================== */
    {
        /* Emit NCVal.deinit symbol: prints "deinit:<id>" */
        CgStmt *db = s_expr(e_print1(e_field(e_self(ty_nc), "id", ty_int)));
        if (!cg_fn_emit_value_deinit(&mod, idx_nc, "_w14c_nc_deinit", db)) return 1;

        /* for i in 1...6 where i % 2 == 0 { rsum += i } */
        CgStmt *fr = mk_s(CG_STMT_FOR_RANGE_WHERE);
        fr->u.for_range_where.iter_name = "i";
        fr->u.for_range_where.start = e_int(1);
        fr->u.for_range_where.end = e_int(6);
        fr->u.for_range_where.inclusive = true;
        fr->u.for_range_where.where_cond = e_bin(CG_OP_EQ, e_bin(CG_OP_MOD, e_var("i", ty_int), e_int(2), ty_int), e_int(0), ty_bool);
        fr->u.for_range_where.body = s_assign("rsum", e_bin(CG_OP_ADD, e_var("rsum", ty_int), e_var("i", ty_int), ty_int));

        /* Array<Big5> literal + for-in */
        CgType ty_arr_big5 = cg_ty_array_of(&mod, ty_big5);
        CgExpr *b1 = mk_e(CG_EXPR_STRUCT_INIT, ty_big5);
        b1->u.struct_init.struct_idx = idx_big5;
        b1->u.struct_init.nargs = 5;
        for (int i = 0; i < 5; i++) b1->u.struct_init.args[i] = e_int(1 + i);
        CgExpr *b2 = mk_e(CG_EXPR_STRUCT_INIT, ty_big5);
        b2->u.struct_init.struct_idx = idx_big5;
        b2->u.struct_init.nargs = 5;
        for (int i = 0; i < 5; i++) b2->u.struct_init.args[i] = e_int(10 + i);
        CgExpr *ab_elems[2] = { b1, b2 };

        CgStmt *fa_b = mk_s(CG_STMT_FOR_IN_ARRAY_WHERE);
        fa_b->u.for_in_array_where.elem_name = "item";
        fa_b->u.for_in_array_where.array_expr = e_var("barr", ty_arr_big5);
        fa_b->u.for_in_array_where.body = s_assign("bsum",
            e_bin(CG_OP_ADD, e_var("bsum", ty_int), e_field(e_var("item", ty_big5), "e", ty_int), ty_int));

        /* Array<Int> subscript assignment via CG_STMT_ASSIGN_TARGET + for-in where */
        CgType ty_arr_int = cg_ty_array(ty_int);
        CgExpr *ai_el[3] = { e_int(1), e_int(2), e_int(3) };
        CgExpr *tgt_a1 = mk_e(CG_EXPR_SUBSCRIPT_GET, ty_int);
        tgt_a1->u.subscript_get.base = e_var("arr", ty_arr_int);
        tgt_a1->u.subscript_get.index = e_int(1);
        CgStmt *set_a1 = mk_s(CG_STMT_ASSIGN_TARGET);
        set_a1->u.assign_target.target = tgt_a1;
        set_a1->u.assign_target.rhs = e_int(20);

        CgStmt *fa_i = mk_s(CG_STMT_FOR_IN_ARRAY_WHERE);
        fa_i->u.for_in_array_where.elem_name = "x";
        fa_i->u.for_in_array_where.array_expr = e_var("arr", ty_arr_int);
        fa_i->u.for_in_array_where.where_cond = e_bin(CG_OP_GT, e_var("x", ty_int), e_int(2), ty_bool);
        fa_i->u.for_in_array_where.body = s_assign("asum", e_bin(CG_OP_ADD, e_var("asum", ty_int), e_var("x", ty_int), ty_int));

        /* Nested ~Copyable locals (LIFO deinit: 2 then 1) */
        CgExpr *nc1 = mk_e(CG_EXPR_STRUCT_INIT, ty_nc);
        nc1->u.struct_init.struct_idx = idx_nc; nc1->u.struct_init.nargs = 1; nc1->u.struct_init.args[0] = e_int(111);
        CgExpr *nc2 = mk_e(CG_EXPR_STRUCT_INIT, ty_nc);
        nc2->u.struct_init.struct_idx = idx_nc; nc2->u.struct_init.nargs = 1; nc2->u.struct_init.args[0] = e_int(222);
        CgStmt *d1 = mk_s(CG_STMT_DEINIT_SCOPE); d1->u.deinit_scope.var_name = "n1"; d1->u.deinit_scope.deinit_sym = "_w14c_nc_deinit";
        CgStmt *d2 = mk_s(CG_STMT_DEINIT_SCOPE); d2->u.deinit_scope.var_name = "n2"; d2->u.deinit_scope.deinit_sym = "_w14c_nc_deinit";

        CgStmt *inner_list[] = { s_var("n1", ty_nc, nc1, false), d1, s_var("n2", ty_nc, nc2, false), d2 };
        CgStmt *body_list[] = {
            s_var("rsum", ty_int, e_int(0), true),
            fr,
            s_expr(e_print1(e_var("rsum", ty_int))),
            s_var("barr", ty_arr_big5, e_arr_lit(ty_arr_big5, ab_elems, 2), false),
            s_var("bsum", ty_int, e_int(0), true),
            fa_b,
            s_expr(e_print1(e_var("bsum", ty_int))),
            s_var("arr", ty_arr_int, e_arr_lit(ty_arr_int, ai_el, 3), true),
            set_a1,
            s_var("asum", ty_int, e_int(0), true),
            fa_i,
            s_expr(e_print1(e_var("asum", ty_int))),
            s_block(inner_list, 4),
            s_ret(e_bin(CG_OP_ADD, e_var("rsum", ty_int), e_var("asum", ty_int), ty_int)),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_test_loops_deinit";
        f.mangled_sym = "_w14c_test_loops_deinit";
        f.ret_ty = ty_int;
        f.is_public = true;
        f.body = s_block(body_list, (int)(sizeof(body_list) / sizeof(body_list[0])));
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    /* =====================================================================
     * 7. Edge cases: inout Dict/Set from Swift, Result<Big5>/Result<String>.get,
     *    early-return ~Copyable deinit, half-open range, Array<String> for-in,
     *    mutating self.field = x via ASSIGN_TARGET, AnyObject round-trip + print,
     *    Dict/Set loop break/continue, BigBag (5-reg struct w/ Dict+Set).
     * ===================================================================== */
    {
        /* inout Dict<String, Int>: d["k1"] = 100; d["drop"] = nil; return d.count */
        CgStmt *ds1 = mk_s(CG_STMT_DICT_SET);
        ds1->u.dict_set.var_name = "d";
        ds1->u.dict_set.key = e_str("k1");
        ds1->u.dict_set.value = e_int(100);
        CgStmt *ds2 = mk_s(CG_STMT_DICT_SET);
        ds2->u.dict_set.var_name = "d";
        ds2->u.dict_set.key = e_str("drop");
        ds2->u.dict_set.value = NULL;
        CgExpr *cnt = mk_e(CG_EXPR_DICT_COUNT, ty_int);
        cnt->u.dict_operand.dict = e_var("d", ty_dict_si);
        CgStmt *bl[] = { ds1, ds2, s_ret(cnt) };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_mutate_dict";
        f.mangled_sym = "_w14c_mutate_dict";
        f.params[0] = (CgParam){ "d", NULL, ty_dict_si };
        f.param_is_inout[0] = true;
        f.nparams = 1;
        f.ret_ty = ty_int;
        f.is_public = true;
        f.body = s_block(bl, 3);
        if (!cg_emit_func(&mod, &f)) return 1;
    }
    {
        /* inout Set<Int>: s.insert(77); s.remove(2); return s.count */
        CgStmt *si = mk_s(CG_STMT_SET_INSERT);
        si->u.set_insert.var_name = "s";
        si->u.set_insert.elem = e_int(77);
        CgStmt *sr = mk_s(CG_STMT_SET_REMOVE);
        sr->u.set_remove.var_name = "s";
        sr->u.set_remove.elem = e_int(2);
        CgExpr *cnt = mk_e(CG_EXPR_SET_COUNT, ty_int);
        cnt->u.set_operand.set = e_var("s", ty_set_i);
        CgStmt *bl[] = { si, sr, s_ret(cnt) };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_mutate_set";
        f.mangled_sym = "_w14c_mutate_set";
        f.params[0] = (CgParam){ "s", NULL, ty_set_i };
        f.param_is_inout[0] = true;
        f.nparams = 1;
        f.ret_ty = ty_int;
        f.is_public = true;
        f.body = s_block(bl, 3);
        if (!cg_emit_func(&mod, &f)) return 1;
    }
    {
        /* Throwing Result<Big5, MyErr>.get() (indirect x8 sret + swifterror x21) */
        CgExpr *b5 = mk_e(CG_EXPR_STRUCT_INIT, ty_big5);
        b5->u.struct_init.struct_idx = idx_big5;
        b5->u.struct_init.nargs = 5;
        for (int i = 0; i < 5; i++) b5->u.struct_init.args[i] = e_int(100 + i);
        CgExpr *okb = mk_e(CG_EXPR_RESULT_SUCCESS, ty_res_big);
        okb->u.result_ctor.val = b5;
        CgExpr *err5 = mk_e(CG_EXPR_ENUM_CASE, ty_err);
        err5->u.enum_case.enum_idx = idx_err;
        err5->u.enum_case.case_idx = 0;
        err5->u.enum_case.payload = e_int(55);
        CgExpr *failb = mk_e(CG_EXPR_RESULT_FAILURE, ty_res_big);
        failb->u.result_ctor.val = err5;
        CgExpr *gr = mk_e(CG_EXPR_RESULT_GET, ty_big5);
        gr->u.result_get.result = e_var("r", ty_res_big);
        gr->u.result_get.err_meta_sym = "_$s11driver_w14c5MyErrOMa";
        gr->u.result_get.err_wp_sym = "_$s11driver_w14c5MyErrOACs5ErrorAAWl";
        CgStmt *bl[] = {
            s_var("r", ty_res_big, okb, true),
            s_if(e_bin(CG_OP_EQ, e_var("flag", ty_int), e_int(0), ty_bool), s_assign("r", failb), NULL),
            s_ret(gr),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_result_big5_get";
        f.mangled_sym = "_w14c_result_big5_get";
        f.params[0] = (CgParam){ "flag", NULL, ty_int };
        f.nparams = 1;
        f.ret_ty = ty_big5;
        f.is_public = true;
        f.body = s_block(bl, 3);
        if (!cg_emit_func_throwing(&mod, &f)) return 1;
    }
    {
        /* AnyObject pass-through from Swift -> rapidc -> print + return */
        CgStmt *bl[] = {
            s_expr(e_print1(e_var("o", ty_anyobj))),
            s_ret(e_var("o", ty_anyobj)),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_echo_anyobject";
        f.mangled_sym = "_w14c_echo_anyobject";
        f.params[0] = (CgParam){ "o", NULL, ty_anyobj };
        f.nparams = 1;
        f.ret_ty = ty_anyobj;
        f.is_public = true;
        f.body = s_block(bl, 2);
        if (!cg_emit_func(&mod, &f)) return 1;
    }
    {
        /* Early-return ~Copyable deinit + half-open range + Array<String> for-in + Dict break/continue */
        CgExpr *nc = mk_e(CG_EXPR_STRUCT_INIT, ty_nc);
        nc->u.struct_init.struct_idx = idx_nc; nc->u.struct_init.nargs = 1; nc->u.struct_init.args[0] = e_int(333);
        CgStmt *dn = mk_s(CG_STMT_DEINIT_SCOPE); dn->u.deinit_scope.var_name = "early"; dn->u.deinit_scope.deinit_sym = "_w14c_nc_deinit";

        CgStmt *hr = mk_s(CG_STMT_FOR_RANGE_WHERE);
        hr->u.for_range_where.iter_name = "i";
        hr->u.for_range_where.start = e_int(1);
        hr->u.for_range_where.end = e_int(5);
        hr->u.for_range_where.inclusive = false;
        hr->u.for_range_where.body = s_assign("hsum", e_bin(CG_OP_ADD, e_var("hsum", ty_int), e_var("i", ty_int), ty_int));

        CgType ty_arr_str = cg_ty_array(ty_str);
        CgExpr *as_el[3] = { e_str("aa"), e_str("bbb"), e_str("c") };
        CgStmt *fas = mk_s(CG_STMT_FOR_IN_ARRAY_WHERE);
        fas->u.for_in_array_where.elem_name = "w";
        fas->u.for_in_array_where.array_expr = e_arr_lit(ty_arr_str, as_el, 3);
        fas->u.for_in_array_where.body = s_assign("slen", e_bin(CG_OP_ADD, e_var("slen", ty_int), e_str_count(e_var("w", ty_str)), ty_int));

        CgExpr *dk[2] = { e_str("a"), e_str("b") };
        CgExpr *dv[2] = { e_int(1), e_int(2) };
        CgStmt *brk = mk_s(CG_STMT_BREAK);
        CgStmt *dloop = mk_s(CG_STMT_FOR_IN_DICT);
        dloop->u.for_in_dict.key_name = "k";
        dloop->u.for_in_dict.val_name = "v";
        dloop->u.for_in_dict.dict_expr = e_dict_lit(ty_dict_si, dk, dv, 2);
        dloop->u.for_in_dict.body = brk;

        CgStmt *bl[] = {
            s_var("early", ty_nc, nc, false),
            dn,
            s_var("hsum", ty_int, e_int(0), true),
            hr,
            s_var("slen", ty_int, e_int(0), true),
            fas,
            dloop,
            s_if(e_bool(true), s_ret(e_bin(CG_OP_ADD, e_var("hsum", ty_int), e_var("slen", ty_int), ty_int)), NULL),
            s_ret(e_int(-1)),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_test_edges";
        f.mangled_sym = "_w14c_test_edges";
        f.ret_ty = ty_int;
        f.is_public = true;
        f.body = s_block(bl, (int)(sizeof(bl) / sizeof(bl[0])));
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    /* Mutating struct method using CG_STMT_ASSIGN_TARGET on self.field */
    {
        CgExpr *sf = e_field(e_self(ty_big5), "e", ty_int);
        CgStmt *as = mk_s(CG_STMT_ASSIGN_TARGET);
        as->u.assign_target.target = sf;
        as->u.assign_target.rhs = e_bin(CG_OP_ADD, e_field(e_self(ty_big5), "e", ty_int), e_var("delta", ty_int), ty_int);
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "addE";
        f.mangled_sym = "_w14c_big5_add_e";
        f.params[0] = (CgParam){ "delta", NULL, ty_int };
        f.nparams = 1;
        f.ret_ty = cg_ty_void();
        f.owner_struct_idx = idx_big5;
        f.is_method = true;
        f.is_mutating = true;
        f.is_public = true;
        f.body = as;
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    /* BigBag (5-reg struct containing Dict + Set + 3 Ints -> indirect x8 sret) */
    {
        CgExpr *dk[1] = { e_str("k") };
        CgExpr *dv[1] = { e_int(9) };
        CgExpr *se[1] = { e_int(4) };
        CgExpr *bb = mk_e(CG_EXPR_STRUCT_INIT, ty_bigbag);
        bb->u.struct_init.struct_idx = idx_bigbag;
        bb->u.struct_init.nargs = 5;
        bb->u.struct_init.args[0] = e_dict_lit(ty_dict_si, dk, dv, 1);
        bb->u.struct_init.args[1] = e_set_lit(ty_set_i, se, 1);
        bb->u.struct_init.args[2] = e_int(1);
        bb->u.struct_init.args[3] = e_int(2);
        bb->u.struct_init.args[4] = e_int(3);
        CgExpr *dc = mk_e(CG_EXPR_DICT_COUNT, ty_int);
        dc->u.dict_operand.dict = e_field(e_var("b", ty_bigbag), "d", ty_dict_si);
        CgExpr *sc = mk_e(CG_EXPR_SET_COUNT, ty_int);
        sc->u.set_operand.set = e_field(e_var("b", ty_bigbag), "s", ty_set_i);
        CgStmt *bl[] = {
            s_var("b", ty_bigbag, bb, false),
            s_ret(e_bin(CG_OP_ADD, e_bin(CG_OP_ADD, dc, sc, ty_int), e_field(e_var("b", ty_bigbag), "z", ty_int), ty_int)),
        };
        CgFuncDesc f;
        memset(&f, 0, sizeof(f));
        f.name = "w14c_test_bigbag";
        f.mangled_sym = "_w14c_test_bigbag";
        f.ret_ty = ty_int;
        f.is_public = true;
        f.body = s_block(bl, 2);
        if (!cg_emit_func(&mod, &f)) return 1;
    }

    if (!cg_mod_write_obj(&mod, out_obj, CG_PLAT_MACOS)) {
        fprintf(stderr, "FAIL: cg_mod_write_obj\n");
        return 1;
    }
    cg_mod_free(&mod);
    printf("EMITTED %s\n", out_obj);
    return 0;
}
