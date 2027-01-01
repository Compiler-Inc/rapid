/*
 * test_wave3d.c — Builds a complete Swift 6.4.4 module (associated-value enums,
 *                 multi-field structs with ARC, methods, computed properties,
 *                 and full control flow) directly to arm64 Mach-O .o using
 *                 codegen_abi + codegen_enum + codegen_fn.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"
#include "../src/codegen_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Tiny bump pool for AST nodes in this test driver */
static uint8_t g_pool[1 << 20];
static size_t g_pool_pos = 0;
static void *palloc(size_t sz) {
    sz = (sz + 7u) & ~7u;
    void *p = g_pool + g_pool_pos;
    g_pool_pos += sz;
    memset(p, 0, sz);
    return p;
}

static CgExpr *ex_int(int64_t v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_INT_LIT; e->type = cg_ty_int(); e->u.int_val = v; return e;
}
static CgExpr *ex_dbl(double v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_DOUBLE_LIT; e->type = cg_ty_double(); e->u.double_val = v; return e;
}
static CgExpr *ex_bool(bool v) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_BOOL_LIT; e->type = cg_ty_bool(); e->u.bool_val = v; return e;
}
static CgExpr *ex_str(const char *s) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_STRING_LIT; e->type = cg_ty_string();
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s); return e;
}
static CgExpr *ex_var(const char *n, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_VAR; e->type = t; e->u.var_name = n; return e;
}
static CgExpr *ex_self(CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_SELF; e->type = t; return e;
}
static CgExpr *ex_field(CgExpr *base, const char *fn, CgType ft) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_FIELD; e->type = ft; e->u.field.base = base; e->u.field.field_name = fn; return e;
}
static CgExpr *ex_un(CgUnOp op, CgExpr *x, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_UNOP; e->type = t; e->u.unop.op = op; e->u.unop.operand = x; return e;
}
static CgExpr *ex_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType t) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_BINOP; e->type = t; e->u.binop.op = op; e->u.binop.lhs = l; e->u.binop.rhs = r; return e;
}
static CgExpr *ex_i2d(CgExpr *x) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_INT_TO_DOUBLE; e->type = cg_ty_double(); e->u.cast_src = x; return e;
}
static CgExpr *ex_enum(const CgModule *mod, int eidx, int cidx, CgExpr *payload) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_ENUM_CASE; e->type = cg_ty_enum(mod, eidx);
    e->u.enum_case.enum_idx = eidx; e->u.enum_case.case_idx = cidx; e->u.enum_case.payload = payload;
    return e;
}
static CgExpr *ex_call0(const char *sym, CgType ret) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_CALL; e->type = ret; e->u.call.sym = sym; e->u.call.ret_ty = ret; return e;
}
static CgExpr *ex_call1(const char *sym, CgType ret, CgExpr *a0, CgType t0) {
    CgExpr *e = ex_call0(sym, ret);
    e->u.call.args[0] = a0; e->u.call.arg_tys[0] = t0; e->u.call.nargs = 1; return e;
}
static CgExpr *ex_call2(const char *sym, CgType ret, CgExpr *a0, CgType t0, CgExpr *a1, CgType t1) {
    CgExpr *e = ex_call1(sym, ret, a0, t0);
    e->u.call.args[1] = a1; e->u.call.arg_tys[1] = t1; e->u.call.nargs = 2; return e;
}
static CgExpr *ex_call5(const char *sym, CgType ret,
                        CgExpr *a0, CgType t0, CgExpr *a1, CgType t1,
                        CgExpr *a2, CgType t2, CgExpr *a3, CgType t3,
                        CgExpr *a4, CgType t4) {
    CgExpr *e = ex_call2(sym, ret, a0, t0, a1, t1);
    e->u.call.args[2] = a2; e->u.call.arg_tys[2] = t2;
    e->u.call.args[3] = a3; e->u.call.arg_tys[3] = t3;
    e->u.call.args[4] = a4; e->u.call.arg_tys[4] = t4;
    e->u.call.nargs = 5; return e;
}
static CgExpr *ex_mcall(const char *var, const char *sym, CgType ret, int n, CgExpr **args, CgType *tys) {
    CgExpr *e = palloc(sizeof(*e));
    e->kind = CG_EXPR_METHOD_CALL; e->type = ret;
    e->u.method_call.target_var = var; e->u.method_call.sym = sym; e->u.method_call.ret_ty = ret;
    e->u.method_call.nargs = n;
    for (int i = 0; i < n; i++) { e->u.method_call.args[i] = args[i]; e->u.method_call.arg_tys[i] = tys[i]; }
    return e;
}

static CgStmt *st_block(int n, ...) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_BLOCK; s->u.block.count = n;
    s->u.block.stmts = palloc((size_t)(n ? n : 1) * sizeof(CgStmt *));
    va_list ap;
    /* Manual helper below avoids stdarg include order issues */
    (void)ap;
    return s;
}
#include <stdarg.h>
static CgStmt *mk_block(int n, ...) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_BLOCK; s->u.block.count = n;
    s->u.block.stmts = palloc((size_t)(n ? n : 1) * sizeof(CgStmt *));
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) s->u.block.stmts[i] = va_arg(ap, CgStmt *);
    va_end(ap);
    return s;
}
static CgStmt *st_var(const char *n, CgType t, CgExpr *init, bool is_var) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_VAR; s->u.var_decl.name = n; s->u.var_decl.type = t;
    s->u.var_decl.init = init; s->u.var_decl.is_var = is_var; return s;
}
static CgStmt *st_assign_var(const char *n, CgExpr *rhs) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_ASSIGN; s->u.assign.var_name = n; s->u.assign.rhs = rhs; return s;
}
static CgStmt *st_comp_var(const char *n, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_COMPOUND_ASSIGN; s->u.comp_assign.var_name = n;
    s->u.comp_assign.op = op; s->u.comp_assign.rhs = rhs; return s;
}
static CgStmt *st_comp_self(const char *fn, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_COMPOUND_ASSIGN; s->u.comp_assign.is_self_field = true;
    s->u.comp_assign.field_name = fn; s->u.comp_assign.op = op; s->u.comp_assign.rhs = rhs; return s;
}
static CgStmt *st_expr(CgExpr *e) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_EXPR; s->u.expr = e; return s;
}
static CgStmt *st_ret(CgExpr *e) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_RETURN; s->u.ret_expr = e; return s;
}
static CgStmt *st_if(CgExpr *c, CgStmt *th, CgStmt *el) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_IF; s->u.if_stmt.cond = c; s->u.if_stmt.then_br = th; s->u.if_stmt.else_br = el; return s;
}
static CgStmt *st_guard(CgExpr *c, CgStmt *el) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_GUARD; s->u.guard_stmt.cond = c; s->u.guard_stmt.else_br = el; return s;
}
static CgStmt *st_while(CgExpr *c, CgStmt *b) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_WHILE; s->u.while_stmt.cond = c; s->u.while_stmt.body = b; return s;
}
static CgStmt *st_for(const char *it, CgExpr *a, CgExpr *b, bool inc, CgStmt *body) {
    CgStmt *s = palloc(sizeof(*s));
    s->kind = CG_STMT_FOR_RANGE; s->u.for_range.iter_name = it;
    s->u.for_range.start = a; s->u.for_range.end = b;
    s->u.for_range.inclusive = inc; s->u.for_range.body = body; return s;
}
static CgStmt *st_break(void) { CgStmt *s = palloc(sizeof(*s)); s->kind = CG_STMT_BREAK; return s; }
static CgStmt *st_cont(void)  { CgStmt *s = palloc(sizeof(*s)); s->kind = CG_STMT_CONTINUE; return s; }

static bool build_module(const char *out_path, CgPlatform plat) {
    g_pool_pos = 0;
    CgModule mod;
    cg_mod_init(&mod, "Wave3DMod");
    (void)st_block;

    /* ---- 1. Enums ---- */
    CgEnumDesc e_ri = {0};
    e_ri.name = "ResultInt"; e_ri.is_equatable = e_ri.is_hashable = e_ri.is_sendable = e_ri.is_public = true;
    e_ri.cases[0] = (CgEnumCase){ "ok",    true,  cg_ty_int(), 0, 0 };
    e_ri.cases[1] = (CgEnumCase){ "empty", false, cg_ty_void(), 1, 0 };
    e_ri.ncases = 2;
    int idx_ri = cg_mod_add_enum(&mod, &e_ri);

    CgEnumDesc e_rd = {0};
    e_rd.name = "ResultDouble"; e_rd.is_equatable = e_rd.is_hashable = e_rd.is_sendable = e_rd.is_public = true;
    e_rd.cases[0] = (CgEnumCase){ "value", true,  cg_ty_double(), 0, 0 };
    e_rd.cases[1] = (CgEnumCase){ "none",  false, cg_ty_void(), 1, 0 };
    e_rd.ncases = 2;
    int idx_rd = cg_mod_add_enum(&mod, &e_rd);

    CgEnumDesc e_rb = {0};
    e_rb.name = "ResultBool"; e_rb.is_equatable = e_rb.is_hashable = e_rb.is_sendable = e_rb.is_public = true;
    e_rb.cases[0] = (CgEnumCase){ "flag",  true,  cg_ty_bool(), 0, 0 };
    e_rb.cases[1] = (CgEnumCase){ "unset", false, cg_ty_void(), 1, 0 };
    e_rb.ncases = 2;
    int idx_rb = cg_mod_add_enum(&mod, &e_rb);

    CgEnumDesc e_ls = {0};
    e_ls.name = "LoadState"; e_ls.is_equatable = e_ls.is_hashable = e_ls.is_sendable = e_ls.is_public = true;
    e_ls.cases[0] = (CgEnumCase){ "idle",   false, cg_ty_void(), 0, 0 };
    e_ls.cases[1] = (CgEnumCase){ "loaded", true,  cg_ty_string(), 1, 0 };
    e_ls.ncases = 2;
    int idx_ls = cg_mod_add_enum(&mod, &e_ls);

    CgEnumDesc e_st = {0};
    e_st.name = "Status"; e_st.is_equatable = e_st.is_hashable = e_st.is_sendable = e_st.is_public = true;
    e_st.cases[0] = (CgEnumCase){ "idle",  false, cg_ty_void(),   0, 0 };
    e_st.cases[1] = (CgEnumCase){ "count", true,  cg_ty_int(),    1, 0 };
    e_st.cases[2] = (CgEnumCase){ "error", true,  cg_ty_string(), 2, 0 };
    e_st.cases[3] = (CgEnumCase){ "ratio", true,  cg_ty_double(), 3, 0 };
    e_st.ncases = 4;
    int idx_st = cg_mod_add_enum(&mod, &e_st);

    CgEnumDesc e_dir = {0};
    e_dir.name = "Direction"; e_dir.is_equatable = e_dir.is_hashable = e_dir.is_sendable = e_dir.is_public = true;
    e_dir.cases[0] = (CgEnumCase){ "north", false, cg_ty_void(), 0, 0 };
    e_dir.cases[1] = (CgEnumCase){ "south", false, cg_ty_void(), 1, 0 };
    e_dir.cases[2] = (CgEnumCase){ "east",  false, cg_ty_void(), 2, 0 };
    e_dir.cases[3] = (CgEnumCase){ "west",  false, cg_ty_void(), 3, 0 };
    e_dir.ncases = 4;
    int idx_dir = cg_mod_add_enum(&mod, &e_dir);

    for (int i = 0; i < mod.nenums; i++) cg_emit_enum(&mod, i);

    /* ---- 2. Structs ---- */
    CgStructDesc s_pt = {0};
    s_pt.name = "Point"; s_pt.is_equatable = s_pt.is_hashable = s_pt.is_sendable = s_pt.is_public = true;
    s_pt.fields[0] = (CgField){ "x", cg_ty_double(), 0, true };
    s_pt.fields[1] = (CgField){ "y", cg_ty_double(), 0, true };
    s_pt.nfields = 2;
    int idx_pt = cg_mod_add_struct(&mod, &s_pt);

    CgStructDesc s_rec = {0};
    s_rec.name = "Record"; s_rec.is_equatable = s_rec.is_hashable = s_rec.is_sendable = s_rec.is_public = true;
    s_rec.fields[0] = (CgField){ "id",     cg_ty_int(),    0, true };
    s_rec.fields[1] = (CgField){ "name",   cg_ty_string(), 0, true };
    s_rec.fields[2] = (CgField){ "score",  cg_ty_double(), 0, true };
    s_rec.fields[3] = (CgField){ "active", cg_ty_bool(),   0, true };
    s_rec.fields[4] = (CgField){ "tag",    cg_ty_int(),    0, true };
    s_rec.nfields = 5;
    int idx_rec = cg_mod_add_struct(&mod, &s_rec);

    cg_emit_struct_metadata(&mod, idx_pt);
    cg_emit_struct_accessors(&mod, idx_pt);
    cg_emit_struct_metadata(&mod, idx_rec);
    cg_emit_struct_accessors(&mod, idx_rec);

    /* Point.distSq (computed getter) */
    {
        CgType pt_ty = cg_ty_struct(&mod, idx_pt);
        CgExpr *sx = ex_field(ex_self(pt_ty), "x", cg_ty_double());
        CgExpr *sy = ex_field(ex_self(pt_ty), "y", cg_ty_double());
        CgFuncDesc f = {0};
        f.name = "distSq"; f.owner_struct_idx = idx_pt; f.is_method = true; f.is_getter = true; f.is_public = true;
        f.ret_ty = cg_ty_double();
        f.body = st_ret(ex_bin(CG_OP_ADD, ex_bin(CG_OP_MUL, sx, sx, cg_ty_double()),
                               ex_bin(CG_OP_MUL, sy, sy, cg_ty_double()), cg_ty_double()));
        cg_emit_func(&mod, &f);
    }

    /* Point.translate(dx:dy:) (mutating method) */
    {
        CgFuncDesc f = {0};
        f.name = "translate"; f.owner_struct_idx = idx_pt; f.is_method = true; f.is_mutating = true; f.is_public = true;
        f.ret_ty = cg_ty_void();
        f.params[0] = (CgParam){ "dx", "dx", cg_ty_double() };
        f.params[1] = (CgParam){ "dy", "dy", cg_ty_double() };
        f.nparams = 2;
        f.body = mk_block(2,
            st_comp_self("x", CG_OP_ADD, ex_var("dx", cg_ty_double())),
            st_comp_self("y", CG_OP_ADD, ex_var("dy", cg_ty_double())));
        cg_emit_func(&mod, &f);
    }

    /* Record.doubled (computed getter) */
    {
        CgType rec_ty = cg_ty_struct(&mod, idx_rec);
        CgFuncDesc f = {0};
        f.name = "doubled"; f.owner_struct_idx = idx_rec; f.is_method = true; f.is_getter = true; f.is_public = true;
        f.ret_ty = cg_ty_int();
        f.body = st_ret(ex_bin(CG_OP_MUL, ex_field(ex_self(rec_ty), "id", cg_ty_int()), ex_int(2), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }

    /* Record.bump(_ delta: Int) (mutating method) */
    {
        CgFuncDesc f = {0};
        f.name = "bump"; f.owner_struct_idx = idx_rec; f.is_method = true; f.is_mutating = true; f.is_public = true;
        f.ret_ty = cg_ty_void();
        f.params[0] = (CgParam){ "delta", "_", cg_ty_int() };
        f.nparams = 1;
        f.body = st_comp_self("id", CG_OP_ADD, ex_var("delta", cg_ty_int()));
        cg_emit_func(&mod, &f);
    }

    /* ---- 3. Free functions ---- */

    /* arithTest(_ a: Int, _ b: Int) -> Int */
    {
        CgFuncDesc f = {0};
        f.name = "arithTest"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        f.params[1] = (CgParam){ "b", "_", cg_ty_int() };
        f.nparams = 2;
        CgExpr *a = ex_var("a", cg_ty_int()), *b = ex_var("b", cg_ty_int());
        CgExpr *t1 = ex_bin(CG_OP_ADD, ex_bin(CG_OP_MUL, a, b, cg_ty_int()), ex_bin(CG_OP_SUB, a, b, cg_ty_int()), cg_ty_int());
        CgExpr *t2 = ex_bin(CG_OP_ADD, ex_bin(CG_OP_DIV, a, b, cg_ty_int()), ex_bin(CG_OP_MOD, a, b, cg_ty_int()), cg_ty_int());
        CgExpr *t3 = ex_bin(CG_OP_BXOR, ex_bin(CG_OP_BAND, a, ex_int(0xFF), cg_ty_int()), ex_bin(CG_OP_BOR, b, ex_int(3), cg_ty_int()), cg_ty_int());
        CgExpr *t4 = ex_bin(CG_OP_SHL, ex_int(1), ex_int(3), cg_ty_int());
        CgExpr *t5 = ex_bin(CG_OP_SHR, ex_int(32), ex_int(2), cg_ty_int());
        CgExpr *sum = ex_bin(CG_OP_ADD, ex_bin(CG_OP_ADD, t1, t2, cg_ty_int()),
                             ex_bin(CG_OP_ADD, t3, ex_bin(CG_OP_ADD, t4, t5, cg_ty_int()), cg_ty_int()), cg_ty_int());
        f.body = st_ret(ex_bin(CG_OP_SUB, sum, ex_un(CG_UOP_NEG, ex_int(5), cg_ty_int()), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }

    /* floatMath(_ x: Double, _ y: Double) -> Double */
    {
        CgFuncDesc f = {0};
        f.name = "floatMath"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_double(); f.is_public = true;
        f.params[0] = (CgParam){ "x", "_", cg_ty_double() };
        f.params[1] = (CgParam){ "y", "_", cg_ty_double() };
        f.nparams = 2;
        CgExpr *x = ex_var("x", cg_ty_double()), *y = ex_var("y", cg_ty_double());
        CgExpr *r = ex_bin(CG_OP_ADD, ex_bin(CG_OP_DIV, ex_bin(CG_OP_MUL, x, y, cg_ty_double()),
                                             ex_bin(CG_OP_ADD, y, ex_i2d(ex_int(1)), cg_ty_double()), cg_ty_double()),
                           ex_un(CG_UOP_NEG, ex_bin(CG_OP_SUB, x, y, cg_ty_double()), cg_ty_double()), cg_ty_double());
        f.body = st_ret(r);
        cg_emit_func(&mod, &f);
    }

    /* logicTest(_ a: Int, _ b: Int) -> Bool */
    {
        CgFuncDesc f = {0};
        f.name = "logicTest"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_bool(); f.is_public = true;
        f.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        f.params[1] = (CgParam){ "b", "_", cg_ty_int() };
        f.nparams = 2;
        CgExpr *a = ex_var("a", cg_ty_int()), *b = ex_var("b", cg_ty_int());
        /* (b != 0 && a / b > 2) || (a == 0 && !(b < 0)) */
        CgExpr *lhs = ex_bin(CG_OP_AND, ex_bin(CG_OP_NE, b, ex_int(0), cg_ty_bool()),
                             ex_bin(CG_OP_GT, ex_bin(CG_OP_DIV, a, b, cg_ty_int()), ex_int(2), cg_ty_bool()), cg_ty_bool());
        CgExpr *rhs = ex_bin(CG_OP_AND, ex_bin(CG_OP_EQ, a, ex_int(0), cg_ty_bool()),
                             ex_un(CG_UOP_NOT, ex_bin(CG_OP_LT, b, ex_int(0), cg_ty_bool()), cg_ty_bool()), cg_ty_bool());
        f.body = st_ret(ex_bin(CG_OP_OR, lhs, rhs, cg_ty_bool()));
        cg_emit_func(&mod, &f);
    }

    /* branchAndGuard(_ x: Int) -> Int */
    {
        CgFuncDesc f = {0};
        f.name = "branchAndGuard"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "x", "_", cg_ty_int() };
        f.nparams = 1;
        CgExpr *x = ex_var("x", cg_ty_int());
        f.body = mk_block(2,
            st_guard(ex_bin(CG_OP_GE, x, ex_int(0), cg_ty_bool()), st_ret(ex_int(-1))),
            st_if(ex_bin(CG_OP_LT, x, ex_int(10), cg_ty_bool()),
                  st_ret(ex_bin(CG_OP_MUL, x, ex_int(2), cg_ty_int())),
                  st_if(ex_bin(CG_OP_LE, x, ex_int(50), cg_ty_bool()),
                        st_ret(ex_bin(CG_OP_ADD, x, ex_int(100), cg_ty_int())),
                        st_ret(ex_bin(CG_OP_SUB, x, ex_int(7), cg_ty_int())))));
        cg_emit_func(&mod, &f);
    }

    /* sumLoop(_ n: Int) -> Int */
    {
        CgFuncDesc f = {0};
        f.name = "sumLoop"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "n", "_", cg_ty_int() };
        f.nparams = 1;
        CgExpr *n = ex_var("n", cg_ty_int()), *i = ex_var("i", cg_ty_int()), *acc = ex_var("acc", cg_ty_int());
        CgExpr *j = ex_var("j", cg_ty_int());
        f.body = mk_block(5,
            st_var("acc", cg_ty_int(), ex_int(0), true),
            st_for("i", ex_int(1), n, true, mk_block(2,
                st_if(ex_bin(CG_OP_EQ, ex_bin(CG_OP_MOD, i, ex_int(2), cg_ty_int()), ex_int(0), cg_ty_bool()), st_cont(), NULL),
                st_comp_var("acc", CG_OP_ADD, i))),
            st_var("j", cg_ty_int(), ex_int(0), true),
            st_while(ex_bin(CG_OP_LT, j, n, cg_ty_bool()), mk_block(3,
                st_comp_var("j", CG_OP_ADD, ex_int(1)),
                st_if(ex_bin(CG_OP_GT, j, ex_int(5), cg_ty_bool()), st_break(), NULL),
                st_comp_var("acc", CG_OP_ADD, j))),
            st_ret(acc));
        cg_emit_func(&mod, &f);
    }

    /* switchInt(_ x: Int) -> Int */
    {
        static CgIntCase ic[3];
        ic[0] = (CgIntCase){ 1, st_ret(ex_int(10)) };
        ic[1] = (CgIntCase){ 2, st_ret(ex_int(20)) };
        ic[2] = (CgIntCase){ 5, st_ret(ex_int(50)) };
        CgStmt *sw = palloc(sizeof(*sw));
        sw->kind = CG_STMT_SWITCH_INT;
        sw->u.switch_int.scrutinee = ex_var("x", cg_ty_int());
        sw->u.switch_int.cases = ic; sw->u.switch_int.ncases = 3;
        sw->u.switch_int.default_body = st_ret(ex_int(-99));
        CgFuncDesc f = {0};
        f.name = "switchInt"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "x", "_", cg_ty_int() };
        f.nparams = 1;
        f.body = sw;
        cg_emit_func(&mod, &f);
    }

    /* describeResultInt(_ r: ResultInt) -> Int */
    {
        static CgEnumSwitchArm arms[2];
        arms[0] = (CgEnumSwitchArm){ 0, "v", st_ret(ex_bin(CG_OP_ADD, ex_var("v", cg_ty_int()), ex_int(1), cg_ty_int())) };
        arms[1] = (CgEnumSwitchArm){ 1, NULL, st_ret(ex_int(-1)) };
        CgStmt *sw = palloc(sizeof(*sw));
        sw->kind = CG_STMT_SWITCH_ENUM; sw->u.switch_enum.enum_idx = idx_ri;
        sw->u.switch_enum.scrutinee = ex_var("r", cg_ty_enum(&mod, idx_ri));
        sw->u.switch_enum.arms = arms; sw->u.switch_enum.narms = 2;
        CgFuncDesc f = {0};
        f.name = "describeResultInt"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "r", "_", cg_ty_enum(&mod, idx_ri) };
        f.nparams = 1; f.body = sw;
        cg_emit_func(&mod, &f);
    }

    /* describeLoadState(_ s: LoadState) -> String */
    {
        static CgEnumSwitchArm arms[2];
        arms[0] = (CgEnumSwitchArm){ 0, NULL, st_ret(ex_str("idle")) };
        arms[1] = (CgEnumSwitchArm){ 1, "msg", st_ret(ex_var("msg", cg_ty_string())) };
        CgStmt *sw = palloc(sizeof(*sw));
        sw->kind = CG_STMT_SWITCH_ENUM; sw->u.switch_enum.enum_idx = idx_ls;
        sw->u.switch_enum.scrutinee = ex_var("s", cg_ty_enum(&mod, idx_ls));
        sw->u.switch_enum.arms = arms; sw->u.switch_enum.narms = 2;
        CgFuncDesc f = {0};
        f.name = "describeLoadState"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_string(); f.is_public = true;
        f.params[0] = (CgParam){ "s", "_", cg_ty_enum(&mod, idx_ls) };
        f.nparams = 1; f.body = sw;
        cg_emit_func(&mod, &f);
    }

    /* describeStatus(_ st: Status) -> Int */
    {
        static CgEnumSwitchArm arms[4];
        arms[0] = (CgEnumSwitchArm){ 0, NULL, st_ret(ex_int(0)) };
        arms[1] = (CgEnumSwitchArm){ 1, "n", st_ret(ex_bin(CG_OP_MUL, ex_var("n", cg_ty_int()), ex_int(10), cg_ty_int())) };
        arms[2] = (CgEnumSwitchArm){ 2, "e", st_if(ex_bin(CG_OP_EQ, ex_var("e", cg_ty_string()), ex_str("boom"), cg_ty_bool()),
                                                   st_ret(ex_int(-100)), st_ret(ex_int(-50))) };
        arms[3] = (CgEnumSwitchArm){ 3, "d", st_if(ex_bin(CG_OP_GT, ex_var("d", cg_ty_double()), ex_dbl(0.5), cg_ty_bool()),
                                                   st_ret(ex_int(999)), st_ret(ex_int(111))) };
        CgStmt *sw = palloc(sizeof(*sw));
        sw->kind = CG_STMT_SWITCH_ENUM; sw->u.switch_enum.enum_idx = idx_st;
        sw->u.switch_enum.scrutinee = ex_var("st", cg_ty_enum(&mod, idx_st));
        sw->u.switch_enum.arms = arms; sw->u.switch_enum.narms = 4;
        CgFuncDesc f = {0};
        f.name = "describeStatus"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "st", "_", cg_ty_enum(&mod, idx_st) };
        f.nparams = 1; f.body = sw;
        cg_emit_func(&mod, &f);
    }

    /* Enum constructors */
    {
        CgFuncDesc f = {0}; f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeResultInt"; f.ret_ty = cg_ty_enum(&mod, idx_ri);
        f.params[0] = (CgParam){ "n", "_", cg_ty_int() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_ri, 0, ex_var("n", cg_ty_int())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeResultEmpty"; f.ret_ty = cg_ty_enum(&mod, idx_ri);
        f.body = st_ret(ex_enum(&mod, idx_ri, 1, NULL));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeResultDouble"; f.ret_ty = cg_ty_enum(&mod, idx_rd);
        f.params[0] = (CgParam){ "d", "_", cg_ty_double() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_rd, 0, ex_var("d", cg_ty_double())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeResultBool"; f.ret_ty = cg_ty_enum(&mod, idx_rb);
        f.params[0] = (CgParam){ "b", "_", cg_ty_bool() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_rb, 0, ex_var("b", cg_ty_bool())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeResultBoolUnset"; f.ret_ty = cg_ty_enum(&mod, idx_rb);
        f.body = st_ret(ex_enum(&mod, idx_rb, 1, NULL));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeLoadState"; f.ret_ty = cg_ty_enum(&mod, idx_ls);
        f.params[0] = (CgParam){ "s", "_", cg_ty_string() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_ls, 1, ex_var("s", cg_ty_string())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeLoadIdle"; f.ret_ty = cg_ty_enum(&mod, idx_ls);
        f.body = st_ret(ex_enum(&mod, idx_ls, 0, NULL));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeStatusIdle"; f.ret_ty = cg_ty_enum(&mod, idx_st);
        f.body = st_ret(ex_enum(&mod, idx_st, 0, NULL));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeStatusCount"; f.ret_ty = cg_ty_enum(&mod, idx_st);
        f.params[0] = (CgParam){ "n", "_", cg_ty_int() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_st, 1, ex_var("n", cg_ty_int())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeStatusError"; f.ret_ty = cg_ty_enum(&mod, idx_st);
        f.params[0] = (CgParam){ "msg", "_", cg_ty_string() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_st, 2, ex_var("msg", cg_ty_string())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeStatusRatio"; f.ret_ty = cg_ty_enum(&mod, idx_st);
        f.params[0] = (CgParam){ "v", "_", cg_ty_double() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_st, 3, ex_var("v", cg_ty_double())));
        cg_emit_func(&mod, &f);

        memset(&f, 0, sizeof(f)); f.owner_struct_idx = -1; f.is_public = true;
        f.name = "makeDirection"; f.ret_ty = cg_ty_enum(&mod, idx_dir);
        f.params[0] = (CgParam){ "k", "_", cg_ty_int() }; f.nparams = 1;
        f.body = st_ret(ex_enum(&mod, idx_dir, 2, NULL)); /* .east */
        cg_emit_func(&mod, &f);
    }

    /* longMessage() -> String (> 15 bytes literal test!) */
    {
        CgFuncDesc f = {0};
        f.name = "longMessage"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_string(); f.is_public = true;
        f.body = st_ret(ex_str("direct arm64 Mach-O Swift 6.4.4 string!"));
        cg_emit_func(&mod, &f);
    }

    /* makeRecord(id:name:score:active:tag:) -> Record (sret!) */
    {
        CgType rec_ty = cg_ty_struct(&mod, idx_rec);
        CgFuncDesc f = {0};
        f.name = "makeRecord"; f.owner_struct_idx = -1; f.ret_ty = rec_ty; f.is_public = true;
        f.mangled_sym = "_$s9Wave3DMod10makeRecord2id4name5score6active3tagAA0D0VSi_SSSdSbSitF";
        f.params[0] = (CgParam){ "id",     "id",     cg_ty_int() };
        f.params[1] = (CgParam){ "name",   "name",   cg_ty_string() };
        f.params[2] = (CgParam){ "score",  "score",  cg_ty_double() };
        f.params[3] = (CgParam){ "active", "active", cg_ty_bool() };
        f.params[4] = (CgParam){ "tag",    "tag",    cg_ty_int() };
        f.nparams = 5;
        f.body = st_ret(ex_call5("_$s9Wave3DMod6RecordV2id4name5score6active3tagACSi_SSSdSbSitcfC", rec_ty,
                                 ex_var("id", cg_ty_int()), cg_ty_int(),
                                 ex_var("name", cg_ty_string()), cg_ty_string(),
                                 ex_var("score", cg_ty_double()), cg_ty_double(),
                                 ex_var("active", cg_ty_bool()), cg_ty_bool(),
                                 ex_var("tag", cg_ty_int()), cg_ty_int()));
        f.body->u.ret_expr->u.call.consumes_args = true;
        cg_emit_func(&mod, &f);
    }

    /* doubleViaSibling(_ x: Int) -> Int (calls sibling sumLoop) */
    {
        CgFuncDesc f = {0};
        f.name = "doubleViaSibling"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "x", "_", cg_ty_int() }; f.nparams = 1;
        f.body = st_ret(ex_bin(CG_OP_MUL, ex_call1("_$s9Wave3DMod7sumLoopyS2iF", cg_ty_int(), ex_var("x", cg_ty_int()), cg_ty_int()),
                               ex_int(2), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }

    /* usePointMethods(_ x: Double, _ y: Double, _ dx: Double, _ dy: Double) -> Double */
    {
        CgType pt_ty = cg_ty_struct(&mod, idx_pt);
        CgExpr *init_args[2] = { ex_var("x", cg_ty_double()), ex_var("y", cg_ty_double()) };
        CgType init_tys[2]  = { cg_ty_double(), cg_ty_double() };
        CgExpr *tr_args[2]  = { ex_var("dx", cg_ty_double()), ex_var("dy", cg_ty_double()) };
        CgExpr *sinit = palloc(sizeof(*sinit));
        sinit->kind = CG_EXPR_STRUCT_INIT; sinit->type = pt_ty;
        sinit->u.struct_init.struct_idx = idx_pt; sinit->u.struct_init.nargs = 2;
        sinit->u.struct_init.args[0] = init_args[0]; sinit->u.struct_init.args[1] = init_args[1];
        CgFuncDesc f = {0};
        f.name = "usePointMethods"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_double(); f.is_public = true;
        f.params[0] = (CgParam){ "x", "_", cg_ty_double() };
        f.params[1] = (CgParam){ "y", "_", cg_ty_double() };
        f.params[2] = (CgParam){ "dx", "_", cg_ty_double() };
        f.params[3] = (CgParam){ "dy", "_", cg_ty_double() };
        f.nparams = 4;
        CgExpr *dist_call = ex_mcall("p", "_$s9Wave3DMod5PointV6distSqSdvg", cg_ty_double(), 0, NULL, NULL);
        dist_call->u.method_call.direct_self = true;
        dist_call->u.method_call.owner_struct_idx = idx_pt;
        f.body = mk_block(3,
            st_var("p", pt_ty, sinit, true),
            st_expr(ex_mcall("p", "_$s9Wave3DMod5PointV9translate2dx2dyySd_SdtF", cg_ty_void(), 2, tr_args, init_tys)),
            st_ret(dist_call));
        cg_emit_func(&mod, &f);
    }

    /* useRecordMethods(_ id: Int, _ name: String, _ delta: Int) -> Int */
    {
        CgType rec_ty = cg_ty_struct(&mod, idx_rec);
        CgExpr *b_args[1] = { ex_var("delta", cg_ty_int()) };
        CgType b_tys[1]  = { cg_ty_int() };
        CgExpr *mk = ex_call5("_$s9Wave3DMod10makeRecord2id4name5score6active3tagAA0D0VSi_SSSdSbSitF", rec_ty,
                              ex_var("id", cg_ty_int()), cg_ty_int(),
                              ex_var("name", cg_ty_string()), cg_ty_string(),
                              ex_dbl(3.5), cg_ty_double(),
                              ex_bool(true), cg_ty_bool(),
                              ex_int(42), cg_ty_int());
        CgFuncDesc f = {0};
        f.name = "useRecordMethods"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "id", "_", cg_ty_int() };
        f.params[1] = (CgParam){ "name", "_", cg_ty_string() };
        f.params[2] = (CgParam){ "delta", "_", cg_ty_int() };
        f.nparams = 3;
        f.body = mk_block(3,
            st_var("r", rec_ty, mk, true),
            st_expr(ex_mcall("r", "_$s9Wave3DMod6RecordV4bumpyySiF", cg_ty_void(), 1, b_args, b_tys)),
            st_ret(ex_mcall("r", "_$s9Wave3DMod6RecordV7doubledSivg", cg_ty_int(), 0, NULL, NULL)));
        cg_emit_func(&mod, &f);
    }

    /* arcStressLoop(_ count: Int, _ msg: String) -> Int */
    {
        CgType st_ty = cg_ty_enum(&mod, idx_st);
        CgType ls_ty = cg_ty_enum(&mod, idx_ls);
        CgFuncDesc f = {0};
        f.name = "arcStressLoop"; f.owner_struct_idx = -1; f.ret_ty = cg_ty_int(); f.is_public = true;
        f.params[0] = (CgParam){ "count", "_", cg_ty_int() };
        f.params[1] = (CgParam){ "msg", "_", cg_ty_string() };
        f.nparams = 2;
        f.body = mk_block(3,
            st_var("acc", cg_ty_int(), ex_int(0), true),
            st_for("i", ex_int(0), ex_var("count", cg_ty_int()), false, mk_block(4,
                st_var("ls", ls_ty, ex_enum(&mod, idx_ls, 1, ex_var("msg", cg_ty_string())), false),
                st_var("st", st_ty, ex_enum(&mod, idx_st, 2, ex_var("msg", cg_ty_string())), false),
                st_assign_var("ls", ex_enum(&mod, idx_ls, 0, NULL)),
                st_comp_var("acc", CG_OP_ADD, ex_int(1)))),
            st_ret(ex_var("acc", cg_ty_int())));
        cg_emit_func(&mod, &f);
    }

    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    const char *out_path = "wave3d_out.o";
    CgPlatform plat = CG_PLAT_MACOS;
    int repeat = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else if (strcmp(p, "macos") == 0) plat = CG_PLAT_MACOS;
            else { fprintf(stderr, "unknown platform: %s\n", p); return 2; }
        } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = atoi(argv[++i]);
            if (repeat < 1) repeat = 1;
        }
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int r = 0; r < repeat; r++) {
        if (!build_module(out_path, plat)) {
            fprintf(stderr, "build_module failed\n");
            return 1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6) / (double)repeat;
    printf("Wrote %s (plat=%d) in %.3f ms/iter (%d iters)\n", out_path, (int)plat, ms, repeat);
    return 0;
}
