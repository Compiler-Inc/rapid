/*
 * test_wave9b.c — Emit W9BLib.o, W9BScript.o, W9BScript_ios.o exercising Wave-9B
 *                 codegen_fn.{h,c} fixes & features:
 *                 1. Large stack frame (>= 4096B) via extended-register ADD/SUB sp
 *                 2. Array.map & Array.filter (CG_EXPR_ARRAY_MAP, CG_EXPR_ARRAY_FILTER)
 *                    on [Int] and [String], 0-cap & capturing closures, chaining, CoW
 *                 3. Rich CG_EXPR_PRINT (Optional<Int/Bool/Double/String>, [Int], [String])
 *                 4. inout struct field mutation (assign & compound assign +=, -=, *=)
 *                 5. Optional<Struct> (xi_kind 0/1/2) & optional chaining (b?.x)
 */
#include "codegen_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_pool[4 * 1024 * 1024];
static size_t g_pool_pos = 0;

static void *w_alloc(size_t sz) {
    sz = (sz + 7u) & ~7u;
    if (g_pool_pos + sz > sizeof(g_pool)) {
        fprintf(stderr, "AST pool exhausted\n");
        exit(1);
    }
    void *p = g_pool + g_pool_pos;
    g_pool_pos += sz;
    memset(p, 0, sz);
    return p;
}

static CgExpr *ex_int(int64_t v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_INT_LIT; e->type = cg_ty_int(); e->u.int_val = v;
    return e;
}
static CgExpr *ex_bool(bool v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_BOOL_LIT; e->type = cg_ty_bool(); e->u.bool_val = v;
    return e;
}
static CgExpr *ex_double(double v) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_DOUBLE_LIT; e->type = cg_ty_double(); e->u.double_val = v;
    return e;
}
static CgExpr *ex_str(const char *s) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_LIT; e->type = cg_ty_string();
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s);
    return e;
}
static CgExpr *ex_var(const char *name, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_VAR; e->type = ty; e->u.var_name = name;
    return e;
}
static CgExpr *ex_field(CgExpr *base, const char *fname, CgType fty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_FIELD; e->type = fty;
    e->u.field.base = base; e->u.field.field_name = fname;
    return e;
}
static CgExpr *ex_unop(CgUnOp op, CgExpr *operand, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_UNOP; e->type = ty;
    e->u.unop.op = op; e->u.unop.operand = operand;
    return e;
}
static CgExpr *ex_binop(CgBinOp op, CgExpr *lhs, CgExpr *rhs, CgType ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_BINOP; e->type = ty;
    e->u.binop.op = op; e->u.binop.lhs = lhs; e->u.binop.rhs = rhs;
    return e;
}
static CgExpr *ex_str_count(CgExpr *s) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_COUNT; e->type = cg_ty_int(); e->u.str_operand = s;
    return e;
}
static CgExpr *ex_nil(CgType opt_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_NIL; e->type = opt_ty;
    return e;
}
static CgExpr *ex_some_ty(CgExpr *val, CgType opt_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_OPT_SOME; e->type = opt_ty; e->u.opt_val = val;
    return e;
}
static CgExpr *ex_some(CgExpr *val) {
    return ex_some_ty(val, cg_ty_optional(val->type));
}
static CgExpr *ex_coalesce(CgExpr *opt, CgExpr *fallback, CgType out_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_COALESCE; e->type = out_ty;
    e->u.coalesce.opt = opt; e->u.coalesce.fallback = fallback;
    return e;
}
static CgExpr *ex_opt_chain(CgExpr *opt_struct, const char *field_name, CgType opt_field_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_OPT_CHAIN; e->type = opt_field_ty;
    e->u.opt_chain.base = opt_struct;
    e->u.opt_chain.field_name = field_name;
    return e;
}
static CgExpr *ex_arr_lit(CgType elem_ty, CgExpr **elems, int count) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_LIT; e->type = cg_ty_array(elem_ty);
    if (count > 0) {
        CgExpr **cp = w_alloc((size_t)count * sizeof(CgExpr *));
        memcpy(cp, elems, (size_t)count * sizeof(CgExpr *));
        e->u.array_lit.elems = cp;
    }
    e->u.array_lit.count = count;
    return e;
}
static CgExpr *ex_arr_get(CgExpr *arr, CgExpr *idx) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_GET; e->type = cg_ty_array_elem(arr->type);
    e->u.array_get.array = arr; e->u.array_get.index = idx;
    return e;
}
static CgExpr *ex_arr_map(CgExpr *arr, CgExpr *transform, CgType out_elem_ty) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_MAP; e->type = cg_ty_array(out_elem_ty);
    e->u.array_hof.array = arr;
    e->u.array_hof.transform = transform;
    return e;
}
static CgExpr *ex_arr_filter(CgExpr *arr, CgExpr *pred) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_ARRAY_FILTER; e->type = arr->type;
    e->u.array_hof.array = arr;
    e->u.array_hof.transform = pred;
    return e;
}
static CgExpr *ex_closure(CgType cls_ty, const char **pnames, const CgType *ptys, int np,
                          CgType ret_ty, const CgCapture *caps, int ncaps, CgStmt *body) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_CLOSURE; e->type = cls_ty;
    e->u.closure.nparams = np;
    for (int i = 0; i < np; i++) {
        e->u.closure.param_names[i] = pnames[i];
        e->u.closure.param_tys[i] = ptys[i];
    }
    e->u.closure.ret_ty = ret_ty;
    e->u.closure.ncaptures = ncaps;
    for (int i = 0; i < ncaps; i++) e->u.closure.captures[i] = caps[i];
    e->u.closure.body = body;
    return e;
}
static CgExpr *ex_struct_init(const CgModule *mod, int sidx, CgExpr **args, int nargs) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_STRUCT_INIT; e->type = cg_ty_struct(mod, sidx);
    e->u.struct_init.struct_idx = sidx;
    e->u.struct_init.nargs = nargs;
    for (int i = 0; i < nargs; i++) e->u.struct_init.args[i] = args[i];
    return e;
}
static CgExpr *ex_call(const char *sym, CgType ret_ty, CgExpr **args, const CgType *arg_tys,
                       const bool *is_inout, int nargs) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret_ty;
    e->u.call.sym = sym; e->u.call.ret_ty = ret_ty; e->u.call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.call.args[i] = args[i];
        e->u.call.arg_tys[i] = arg_tys[i];
        e->u.call.arg_is_inout[i] = is_inout ? is_inout[i] : false;
    }
    return e;
}
static CgExpr *ex_print(CgExpr **args, const CgType *arg_tys, int nargs, CgExpr *sep, CgExpr *term) {
    CgExpr *e = w_alloc(sizeof(*e));
    e->kind = CG_EXPR_PRINT; e->type = cg_ty_void();
    e->u.print_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.print_call.args[i] = args[i];
        e->u.print_call.arg_tys[i] = arg_tys[i];
    }
    e->u.print_call.separator = sep;
    e->u.print_call.terminator = term;
    return e;
}

static CgStmt *st_block(CgStmt **items, int n) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_BLOCK; s->u.block.count = n;
    if (n > 0) {
        CgStmt **cp = w_alloc((size_t)n * sizeof(CgStmt *));
        memcpy(cp, items, (size_t)n * sizeof(CgStmt *));
        s->u.block.stmts = cp;
    }
    return s;
}
static CgStmt *st_var(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_VAR;
    s->u.var_decl.name = name; s->u.var_decl.type = ty;
    s->u.var_decl.init = init; s->u.var_decl.is_var = is_var;
    return s;
}
static CgStmt *st_assign_field(const char *vname, const char *fname, CgExpr *rhs) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_ASSIGN;
    s->u.assign.var_name = vname; s->u.assign.field_name = fname; s->u.assign.rhs = rhs;
    return s;
}
static CgStmt *st_comp_assign(const char *vname, const char *fname, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_COMPOUND_ASSIGN;
    s->u.comp_assign.var_name = vname; s->u.comp_assign.field_name = fname;
    s->u.comp_assign.op = op; s->u.comp_assign.rhs = rhs;
    return s;
}
static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_EXPR; s->u.expr = e;
    return s;
}
static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_RETURN; s->u.ret_expr = e;
    return s;
}
static CgStmt *st_for_range(const char *iter, CgExpr *lo, CgExpr *hi, bool incl, CgStmt *body) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_FOR_RANGE;
    s->u.for_range.iter_name = iter; s->u.for_range.start = lo;
    s->u.for_range.end = hi; s->u.for_range.inclusive = incl; s->u.for_range.body = body;
    return s;
}
static CgStmt *st_if_let(const char *bind, CgExpr *opt, CgStmt *then_br, CgStmt *else_br) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_IF_LET;
    s->u.if_let.bind_name = bind; s->u.if_let.opt_expr = opt;
    s->u.if_let.then_br = then_br; s->u.if_let.else_br = else_br;
    return s;
}
static CgStmt *st_guard_let(const char *bind, CgExpr *opt, CgStmt *else_br) {
    CgStmt *s = w_alloc(sizeof(*s));
    s->kind = CG_STMT_GUARD_LET;
    s->u.guard_let.bind_name = bind; s->u.guard_let.opt_expr = opt;
    s->u.guard_let.else_br = else_br;
    return s;
}

static bool emit_lib(const char *out_path) {
    CgModule mod;
    cg_mod_init(&mod, "W9BLib");
    CgType tInt = cg_ty_int();
    CgType tBool = cg_ty_bool();
    CgType tDbl = cg_ty_double();
    CgType tStr = cg_ty_string();
    CgType tArrInt = cg_ty_array(tInt);
    CgType tArrStr = cg_ty_array(tStr);
    CgType tOptInt = cg_ty_optional(tInt);
    CgType tOptBool = cg_ty_optional(tBool);
    CgType tOptStr = cg_ty_optional(tStr);

    /* Structs:
     *   Pair    { x: Int, y: Int }                          -> xi_kind = 0 (tag byte)
     *   FlagBox { x: Int, flag: Bool }                      -> xi_kind = 1 (Bool XI)
     *   StrBox  { x: Int, d: Double, b: Bool, s: String }   -> xi_kind = 2 (String XI)
     */
    CgStructDesc d_pair;
    memset(&d_pair, 0, sizeof(d_pair));
    d_pair.name = "Pair"; d_pair.is_public = true; d_pair.nfields = 2;
    d_pair.fields[0] = (CgField){ "x", tInt, 0, true };
    d_pair.fields[1] = (CgField){ "y", tInt, 0, true };
    int s_pair = cg_mod_add_struct(&mod, &d_pair);
    cg_emit_struct_accessors(&mod, s_pair);
    CgType tPair = cg_ty_struct(&mod, s_pair);
    CgType tOptPair = cg_ty_optional_struct(&mod, s_pair);

    CgStructDesc d_flag;
    memset(&d_flag, 0, sizeof(d_flag));
    d_flag.name = "FlagBox"; d_flag.is_public = true; d_flag.nfields = 2;
    d_flag.fields[0] = (CgField){ "x", tInt, 0, true };
    d_flag.fields[1] = (CgField){ "flag", tBool, 0, true };
    int s_flag = cg_mod_add_struct(&mod, &d_flag);
    cg_emit_struct_accessors(&mod, s_flag);
    CgType tFlag = cg_ty_struct(&mod, s_flag);
    CgType tOptFlag = cg_ty_optional_struct(&mod, s_flag);

    CgStructDesc d_str;
    memset(&d_str, 0, sizeof(d_str));
    d_str.name = "StrBox"; d_str.is_public = true; d_str.nfields = 4;
    d_str.fields[0] = (CgField){ "x", tInt, 0, true };
    d_str.fields[1] = (CgField){ "d", tDbl, 0, true };
    d_str.fields[2] = (CgField){ "b", tBool, 0, true };
    d_str.fields[3] = (CgField){ "s", tStr, 0, true };
    int s_str = cg_mod_add_struct(&mod, &d_str);
    cg_emit_struct_accessors(&mod, s_str);
    CgType tStrBox = cg_ty_struct(&mod, s_str);
    CgType tOptStrBox = cg_ty_optional_struct(&mod, s_str);

    /* ---- 1. Large stack frame (>= 4096B) ---- */
    {
        /* 36 local Int vars + compound assigns -> frame_size > 4096B */
        CgStmt *stmts[80];
        int k = 0;
        stmts[k++] = st_var("acc", tInt, ex_var("n", tInt), true);
        char names[36][8];
        for (int i = 0; i < 36; i++) {
            snprintf(names[i], sizeof(names[i]), "v%d", i);
            CgExpr *init = ex_binop(CG_OP_ADD, ex_var("acc", tInt), ex_int(i + 1), tInt);
            stmts[k++] = st_var(names[i], tInt, init, false);
            stmts[k++] = st_comp_assign("acc", NULL, CG_OP_ADD,
                                        ex_binop(CG_OP_MOD, ex_var(names[i], tInt), ex_int(97), tInt));
        }
        stmts[k++] = st_var("tag", tStr, ex_str("large_frame_ok_0123456789abcdef"), false);
        /* Read tag count so String ARC runs too */
        stmts[k++] = st_ret(ex_binop(CG_OP_ADD, ex_var("acc", tInt), ex_str_count(ex_var("tag", tStr)), tInt));
        CgFuncDesc fn = { .name = "bigFrameSum", .mangled_sym = "_$s6W9BLib11bigFrameSumyS2iF",
                          .params = { { "n", "_", tInt } }, .nparams = 1, .ret_ty = tInt,
                          .owner_struct_idx = -1, .is_public = true, .body = st_block(stmts, k) };
        cg_emit_func(&mod, &fn);
    }

    /* ---- 2. Array.map & Array.filter ---- */
    {
        /* mapIntDouble(_ a: [Int]) -> [Int] { return a.map { $0 * 2 + 1 } } */
        const char *pn[1] = { "x" };
        CgType pt[1] = { tInt };
        CgType cls_ii = cg_ty_closure(tInt, pt, 1);
        CgExpr *cls = ex_closure(cls_ii, pn, pt, 1, tInt, NULL, 0,
            st_ret(ex_binop(CG_OP_ADD, ex_binop(CG_OP_MUL, ex_var("x", tInt), ex_int(2), tInt), ex_int(1), tInt)));
        CgFuncDesc fn = { .name = "mapIntDouble", .mangled_sym = "_$s6W9BLib12mapIntDoubleySaySiGACF",
                          .params = { { "a", "_", tArrInt } }, .nparams = 1, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(ex_var("a", tArrInt), cls, tInt)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* mapIntCapture(_ a: [Int], _ k: Int) -> [Int] { return a.map { $0 + k } } */
        const char *pn[1] = { "x" };
        CgType pt[1] = { tInt };
        CgType cls_ii = cg_ty_closure(tInt, pt, 1);
        CgCapture caps[1] = { { "k", "k", tInt } };
        CgExpr *cls = ex_closure(cls_ii, pn, pt, 1, tInt, caps, 1,
            st_ret(ex_binop(CG_OP_ADD, ex_var("x", tInt), ex_var("k", tInt), tInt)));
        CgFuncDesc fn = { .name = "mapIntCapture", .mangled_sym = "_$s6W9BLib13mapIntCaptureySaySiGAC_SitF",
                          .params = { { "a", "_", tArrInt }, { "k", "_", tInt } }, .nparams = 2, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(ex_var("a", tArrInt), cls, tInt)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* mapStrAppend(_ a: [String], _ suf: String) -> [String] { return a.map { $0 + suf } } */
        const char *pn[1] = { "s" };
        CgType pt[1] = { tStr };
        CgType cls_ss = cg_ty_closure(tStr, pt, 1);
        CgCapture caps[1] = { { "suf", "suf", tStr } };
        CgExpr *cls = ex_closure(cls_ss, pn, pt, 1, tStr, caps, 1,
            st_ret(ex_binop(CG_OP_ADD, ex_var("s", tStr), ex_var("suf", tStr), tStr)));
        CgFuncDesc fn = { .name = "mapStrAppend", .mangled_sym = "_$s6W9BLib12mapStrAppendySaySSGAC_SStF",
                          .params = { { "a", "_", tArrStr }, { "suf", "_", tStr } }, .nparams = 2, .ret_ty = tArrStr,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(ex_var("a", tArrStr), cls, tStr)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* mapStrCounts(_ a: [String]) -> [Int] { return a.map { $0.count } } */
        const char *pn[1] = { "s" };
        CgType pt[1] = { tStr };
        CgType cls_si = cg_ty_closure(tInt, pt, 1);
        CgExpr *cls = ex_closure(cls_si, pn, pt, 1, tInt, NULL, 0,
            st_ret(ex_str_count(ex_var("s", tStr))));
        CgFuncDesc fn = { .name = "mapStrCounts", .mangled_sym = "_$s6W9BLib12mapStrCountsySaySiGSaySSGF",
                          .params = { { "a", "_", tArrStr } }, .nparams = 1, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(ex_var("a", tArrStr), cls, tInt)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* filterIntEven(_ a: [Int]) -> [Int] { return a.filter { $0 % 2 == 0 } } */
        const char *pn[1] = { "x" };
        CgType pt[1] = { tInt };
        CgType cls_ib = cg_ty_closure(tBool, pt, 1);
        CgExpr *cls = ex_closure(cls_ib, pn, pt, 1, tBool, NULL, 0,
            st_ret(ex_binop(CG_OP_EQ, ex_binop(CG_OP_MOD, ex_var("x", tInt), ex_int(2), tInt), ex_int(0), tBool)));
        CgFuncDesc fn = { .name = "filterIntEven", .mangled_sym = "_$s6W9BLib13filterIntEvenySaySiGACF",
                          .params = { { "a", "_", tArrInt } }, .nparams = 1, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_filter(ex_var("a", tArrInt), cls)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* filterStrLong(_ a: [String], _ minLen: Int) -> [String] { return a.filter { $0.count > minLen } } */
        const char *pn[1] = { "s" };
        CgType pt[1] = { tStr };
        CgType cls_sb = cg_ty_closure(tBool, pt, 1);
        CgCapture caps[1] = { { "minLen", "minLen", tInt } };
        CgExpr *cls = ex_closure(cls_sb, pn, pt, 1, tBool, caps, 1,
            st_ret(ex_binop(CG_OP_GT, ex_str_count(ex_var("s", tStr)), ex_var("minLen", tInt), tBool)));
        CgFuncDesc fn = { .name = "filterStrLong", .mangled_sym = "_$s6W9BLib13filterStrLongySaySSGAC_SitF",
                          .params = { { "a", "_", tArrStr }, { "minLen", "_", tInt } }, .nparams = 2, .ret_ty = tArrStr,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_filter(ex_var("a", tArrStr), cls)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* chainFilterMap(_ a: [Int], _ minV: Int) -> [Int] { return a.filter { $0 > minV }.map { $0 * 10 } } */
        const char *pn[1] = { "x" };
        CgType pt[1] = { tInt };
        CgType cls_ib = cg_ty_closure(tBool, pt, 1);
        CgType cls_ii = cg_ty_closure(tInt, pt, 1);
        CgCapture caps[1] = { { "minV", "minV", tInt } };
        CgExpr *pred = ex_closure(cls_ib, pn, pt, 1, tBool, caps, 1,
            st_ret(ex_binop(CG_OP_GT, ex_var("x", tInt), ex_var("minV", tInt), tBool)));
        CgExpr *xfrm = ex_closure(cls_ii, pn, pt, 1, tInt, NULL, 0,
            st_ret(ex_binop(CG_OP_MUL, ex_var("x", tInt), ex_int(10), tInt)));
        CgExpr *filtered = ex_arr_filter(ex_var("a", tArrInt), pred);
        CgFuncDesc fn = { .name = "chainFilterMap", .mangled_sym = "_$s6W9BLib14chainFilterMapySaySiGAC_SitF",
                          .params = { { "a", "_", tArrInt }, { "minV", "_", tInt } }, .nparams = 2, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(filtered, xfrm, tInt)) };
        cg_emit_func(&mod, &fn);
    }
    {
        /* mapViaVarClosure(_ a: [Int], _ f: (Int) -> Int) -> [Int] { return a.map(f) } */
        CgType pt[1] = { tInt };
        CgType cls_ii = cg_ty_closure_noescape(tInt, pt, 1);
        CgFuncDesc fn = { .name = "mapViaVarClosure", .mangled_sym = "_$s6W9BLib16mapViaVarClosureySaySiGAC_S2iXEtF",
                          .params = { { "a", "_", tArrInt }, { "f", "_", cls_ii } }, .nparams = 2, .ret_ty = tArrInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_arr_map(ex_var("a", tArrInt), ex_var("f", cls_ii), tInt)) };
        cg_emit_func(&mod, &fn);
    }

    /* ---- 3. inout struct field mutation (assign & compound assign & forwarding) ---- */
    {
        CgFuncDesc bump = { .name = "bumpInt", .mangled_sym = "_$s6W9BLib7bumpIntyySizF",
                            .params = { { "x", "_", tInt } }, .nparams = 1, .ret_ty = cg_ty_void(),
                            .owner_struct_idx = -1, .is_public = true,
                            .param_is_inout = { true },
                            .body = st_comp_assign("x", NULL, CG_OP_ADD, ex_int(11)) };
        cg_emit_func(&mod, &bump);

        CgExpr *fwd_args[1] = { ex_field(ex_var("b", tStrBox), "x", tInt) };
        CgType fwd_tys[1] = { tInt };
        bool fwd_io[1] = { true };
        CgStmt *body_items[] = {
            st_comp_assign("b", "x", CG_OP_ADD, ex_int(5)),
            st_comp_assign("b", "x", CG_OP_MUL, ex_int(3)),
            st_comp_assign("b", "x", CG_OP_SUB, ex_int(2)),
            st_comp_assign("b", "d", CG_OP_ADD, ex_double(1.5)),
            st_assign_field("b", "b", ex_unop(CG_UOP_NOT, ex_field(ex_var("b", tStrBox), "b", tBool), tBool)),
            st_comp_assign("b", "s", CG_OP_ADD, ex_str("_mutated_0123456789")),
            st_expr(ex_call("_$s6W9BLib7bumpIntyySizF", cg_ty_void(), fwd_args, fwd_tys, fwd_io, 1)),
        };
        CgFuncDesc fn = { .name = "mutateStrBox", .mangled_sym = "_$s6W9BLib12mutateStrBoxyyAA0dE0VzF",
                          .params = { { "b", "_", tStrBox } }, .nparams = 1, .ret_ty = cg_ty_void(),
                          .owner_struct_idx = -1, .is_public = true,
                          .param_is_inout = { true },
                          .body = st_block(body_items, 7) };
        cg_emit_func(&mod, &fn);

        /* Local var struct compound assign */
        CgExpr *init_args[2] = { ex_var("x", tInt), ex_int(10) };
        CgStmt *loc_items[] = {
            st_var("p", tPair, ex_struct_init(&mod, s_pair, init_args, 2), true),
            st_comp_assign("p", "x", CG_OP_ADD, ex_int(7)),
            st_comp_assign("p", "y", CG_OP_MUL, ex_int(3)),
            st_ret(ex_binop(CG_OP_ADD, ex_field(ex_var("p", tPair), "x", tInt),
                            ex_field(ex_var("p", tPair), "y", tInt), tInt)),
        };
        CgFuncDesc floc = { .name = "localPairCompound", .mangled_sym = "_$s6W9BLib17localPairCompoundyS2iF",
                            .params = { { "x", "_", tInt } }, .nparams = 1, .ret_ty = tInt,
                            .owner_struct_idx = -1, .is_public = true,
                            .body = st_block(loc_items, 4) };
        cg_emit_func(&mod, &floc);
    }

    /* ---- 4. Optional<Struct> & optional chaining (b?.field) ---- */
    {
        /* Pair? (xi_kind = 0) */
        CgFuncDesc f1 = { .name = "chainPairX", .mangled_sym = "_$s6W9BLib10chainPairXySiSgAA0D0VSgF",
                          .params = { { "p", "_", tOptPair } }, .nparams = 1, .ret_ty = tOptInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("p", tOptPair), "x", tOptInt)) };
        cg_emit_func(&mod, &f1);
        CgFuncDesc f2 = { .name = "chainPairY", .mangled_sym = "_$s6W9BLib10chainPairYySiSgAA0D0VSgF",
                          .params = { { "p", "_", tOptPair } }, .nparams = 1, .ret_ty = tOptInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("p", tOptPair), "y", tOptInt)) };
        cg_emit_func(&mod, &f2);

        /* FlagBox? (xi_kind = 1, Bool XI) */
        CgFuncDesc f3 = { .name = "chainFlagX", .mangled_sym = "_$s6W9BLib10chainFlagXySiSgAA0D3BoxVSgF",
                          .params = { { "f", "_", tOptFlag } }, .nparams = 1, .ret_ty = tOptInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("f", tOptFlag), "x", tOptInt)) };
        cg_emit_func(&mod, &f3);
        CgFuncDesc f4 = { .name = "chainFlagB", .mangled_sym = "_$s6W9BLib10chainFlagBySbSgAA0D3BoxVSgF",
                          .params = { { "f", "_", tOptFlag } }, .nparams = 1, .ret_ty = tOptBool,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("f", tOptFlag), "flag", tOptBool)) };
        cg_emit_func(&mod, &f4);

        /* StrBox? (xi_kind = 2, String XI) */
        CgFuncDesc f5 = { .name = "chainStrX", .mangled_sym = "_$s6W9BLib9chainStrXySiSgAA0D3BoxVSgF",
                          .params = { { "b", "_", tOptStrBox } }, .nparams = 1, .ret_ty = tOptInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("b", tOptStrBox), "x", tOptInt)) };
        cg_emit_func(&mod, &f5);
        CgFuncDesc f6 = { .name = "chainStrS", .mangled_sym = "_$s6W9BLib9chainStrSySSSgAA0D3BoxVSgF",
                          .params = { { "b", "_", tOptStrBox } }, .nparams = 1, .ret_ty = tOptStr,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_opt_chain(ex_var("b", tOptStrBox), "s", tOptStr)) };
        cg_emit_func(&mod, &f6);

        /* Combined: b?.s ?? "fallback" + if let / guard let on Optional<Struct> */
        CgFuncDesc f7 = { .name = "chainStrOrDefault", .mangled_sym = "_$s6W9BLib17chainStrOrDefaultySSAA0D3BoxVSgF",
                          .params = { { "b", "_", tOptStrBox } }, .nparams = 1, .ret_ty = tStr,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_ret(ex_coalesce(ex_opt_chain(ex_var("b", tOptStrBox), "s", tOptStr),
                                                     ex_str("fallback"), tStr)) };
        cg_emit_func(&mod, &f7);

        CgStmt *il_body[] = {
            st_if_let("p", ex_var("opt", tOptPair),
                      st_ret(ex_binop(CG_OP_ADD, ex_field(ex_var("p", tPair), "x", tInt),
                                      ex_field(ex_var("p", tPair), "y", tInt), tInt)),
                      st_ret(ex_int(-1))),
        };
        CgFuncDesc f8 = { .name = "ifLetPair", .mangled_sym = "_$s6W9BLib9ifLetPairySiAA0E0VSgF",
                          .params = { { "opt", "_", tOptPair } }, .nparams = 1, .ret_ty = tInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_block(il_body, 1) };
        cg_emit_func(&mod, &f8);

        CgStmt *gl_body[] = {
            st_guard_let("b", ex_var("opt", tOptStrBox), st_ret(ex_str("none"))),
            st_ret(ex_binop(CG_OP_ADD, ex_field(ex_var("b", tStrBox), "s", tStr), ex_str("!"), tStr)),
        };
        CgFuncDesc f9 = { .name = "guardLetStrBox", .mangled_sym = "_$s6W9BLib14guardLetStrBoxySSAA0eF0VSgF",
                          .params = { { "opt", "_", tOptStrBox } }, .nparams = 1, .ret_ty = tStr,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_block(gl_body, 2) };
        cg_emit_func(&mod, &f9);

        /* makeOptFlag(nil) round-trip -> verifies nil byte 2 preserved in return reg */
        CgStmt *mf_body[] = {
            st_ret(ex_nil(tOptFlag)),
        };
        CgFuncDesc f10 = { .name = "makeNilFlag", .mangled_sym = "_$s6W9BLib11makeNilFlagAA0E3BoxVSgyF",
                           .nparams = 0, .ret_ty = tOptFlag,
                           .owner_struct_idx = -1, .is_public = true,
                           .body = st_block(mf_body, 1) };
        cg_emit_func(&mod, &f10);
        (void)tFlag;
    }

    /* ---- 5. ARC stress loop (map/filter [String], Optional<StrBox> chain, inout StrBox) ---- */
    {
        const char *pn[1] = { "s" };
        CgType pt[1] = { tStr };
        CgType cls_sb = cg_ty_closure(tBool, pt, 1);
        CgType cls_ss = cg_ty_closure(tStr, pt, 1);
        CgCapture caps[1] = { { "suf", "suf", tStr } };
        CgExpr *s_elems[3] = {
            ex_str("short"),
            ex_str("medium_heap_string_0123456789"),
            ex_str("another_long_heap_string_abcdef")
        };
        CgExpr *pred = ex_closure(cls_sb, pn, pt, 1, tBool, NULL, 0,
            st_ret(ex_binop(CG_OP_GT, ex_str_count(ex_var("s", tStr)), ex_int(6), tBool)));
        CgExpr *xfrm = ex_closure(cls_ss, pn, pt, 1, tStr, caps, 1,
            st_ret(ex_binop(CG_OP_ADD, ex_var("s", tStr), ex_var("suf", tStr), tStr)));

        CgExpr *sb_args[4] = {
            ex_var("i", tInt), ex_double(2.5), ex_bool(true),
            ex_str("strbox_payload_0123456789abcdef")
        };
        CgStmt *loop_stmts[] = {
            st_var("arr", tArrStr, ex_arr_lit(tStr, s_elems, 3), false),
            st_var("res", tArrStr, ex_arr_map(ex_arr_filter(ex_var("arr", tArrStr), pred), xfrm, tStr), false),
            st_comp_assign("total", NULL, CG_OP_ADD,
                           ex_str_count(ex_arr_get(ex_var("res", tArrStr), ex_int(0)))),
            st_var("sb", tOptStrBox, ex_some_ty(ex_struct_init(&mod, s_str, sb_args, 4), tOptStrBox), false),
            st_comp_assign("total", NULL, CG_OP_ADD,
                           ex_str_count(ex_coalesce(ex_opt_chain(ex_var("sb", tOptStrBox), "s", tOptStr),
                                                    ex_str(""), tStr))),
        };
        CgStmt *stmts[] = {
            st_var("total", tInt, ex_int(0), true),
            st_var("suf", tStr, ex_str("_stress_tail_0123456789"), false),
            st_for_range("i", ex_int(0), ex_var("n", tInt), false, st_block(loop_stmts, 5)),
            st_ret(ex_var("total", tInt)),
        };
        CgFuncDesc fn = { .name = "arcStressW9B", .mangled_sym = "_$s6W9BLib09arcStressA1ByS2iF",
                          .params = { { "n", "_", tInt } }, .nparams = 1, .ret_ty = tInt,
                          .owner_struct_idx = -1, .is_public = true,
                          .body = st_block(stmts, 4) };
        cg_emit_func(&mod, &fn);
    }

    bool ok = cg_mod_write_obj(&mod, out_path, CG_PLAT_MACOS);
    cg_mod_free(&mod);
    return ok;
}

static bool emit_script(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "W9BScript");
    CgType tInt = cg_ty_int();
    CgType tBool = cg_ty_bool();
    CgType tDbl = cg_ty_double();
    CgType tStr = cg_ty_string();
    CgType tOptInt = cg_ty_optional(tInt);
    CgType tOptBool = cg_ty_optional(tBool);
    CgType tOptDbl = cg_ty_optional(tDbl);
    CgType tOptStr = cg_ty_optional(tStr);
    CgType tArrInt = cg_ty_array(tInt);
    CgType tArrStr = cg_ty_array(tStr);

    CgExpr *a_oi[1] = { ex_some(ex_int(42)) }; CgType ty_oi[1] = { tOptInt };
    CgExpr *a_on[1] = { ex_nil(tOptInt) };
    CgExpr *a_ob1[1] = { ex_some(ex_bool(true)) }; CgType ty_ob[1] = { tOptBool };
    CgExpr *a_ob2[1] = { ex_some(ex_bool(false)) };
    CgExpr *a_obn[1] = { ex_nil(tOptBool) };
    CgExpr *a_od[1] = { ex_some(ex_double(3.5)) }; CgType ty_od[1] = { tOptDbl };
    CgExpr *a_odn[1] = { ex_nil(tOptDbl) };
    CgExpr *a_os1[1] = { ex_some(ex_str("hi")) }; CgType ty_os[1] = { tOptStr };
    CgExpr *a_os2[1] = { ex_some(ex_str("long_heap_opt_string_0123456789abcdef")) };
    CgExpr *a_osn[1] = { ex_nil(tOptStr) };

    CgExpr *ints[3] = { ex_int(1), ex_int(2), ex_int(3) };
    CgExpr *a_ai[1] = { ex_arr_lit(tInt, ints, 3) }; CgType ty_ai[1] = { tArrInt };
    CgExpr *a_aie[1] = { ex_arr_lit(tInt, NULL, 0) };

    CgExpr *strs[3] = { ex_str("a"), ex_str("b"), ex_str("long_heap_elem_0123456789abcdef") };
    CgExpr *a_as[1] = { ex_arr_lit(tStr, strs, 3) }; CgType ty_as[1] = { tArrStr };
    CgExpr *a_ase[1] = { ex_arr_lit(tStr, NULL, 0) };

    /* Mixed multi-arg print with custom separator/terminator */
    CgExpr *a_mix[4] = {
        ex_some(ex_int(99)),
        ex_some(ex_str("ok")),
        ex_arr_lit(tInt, ints, 3),
        ex_arr_lit(tStr, strs, 2),
    };
    CgType ty_mix[4] = { tOptInt, tOptStr, tArrInt, tArrStr };

    CgStmt *stmts[] = {
        st_expr(ex_print(a_oi, ty_oi, 1, NULL, NULL)),
        st_expr(ex_print(a_on, ty_oi, 1, NULL, NULL)),
        st_expr(ex_print(a_ob1, ty_ob, 1, NULL, NULL)),
        st_expr(ex_print(a_ob2, ty_ob, 1, NULL, NULL)),
        st_expr(ex_print(a_obn, ty_ob, 1, NULL, NULL)),
        st_expr(ex_print(a_od, ty_od, 1, NULL, NULL)),
        st_expr(ex_print(a_odn, ty_od, 1, NULL, NULL)),
        st_expr(ex_print(a_os1, ty_os, 1, NULL, NULL)),
        st_expr(ex_print(a_os2, ty_os, 1, NULL, NULL)),
        st_expr(ex_print(a_osn, ty_os, 1, NULL, NULL)),
        st_expr(ex_print(a_ai, ty_ai, 1, NULL, NULL)),
        st_expr(ex_print(a_aie, ty_ai, 1, NULL, NULL)),
        st_expr(ex_print(a_as, ty_as, 1, NULL, NULL)),
        st_expr(ex_print(a_ase, ty_as, 1, NULL, NULL)),
        st_expr(ex_print(a_mix, ty_mix, 4, ex_str(" | "), ex_str("!\n"))),
    };

    bool ok = cg_fn_emit_script_main(&mod, st_block(stmts, 15)) &&
              cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <W9BLib.o> <W9BScript.o> <W9BScript_ios.o>\n", argv[0]);
        return 1;
    }
    if (!emit_lib(argv[1])) { fprintf(stderr, "emit_lib failed\n"); return 1; }
    if (!emit_script(argv[2], CG_PLAT_MACOS)) { fprintf(stderr, "emit_script macOS failed\n"); return 1; }
    if (!emit_script(argv[3], CG_PLAT_IOS_SIM)) { fprintf(stderr, "emit_script iOS failed\n"); return 1; }
    printf("test_wave9b: emitted 3 Mach-O objects cleanly\n");
    return 0;
}
