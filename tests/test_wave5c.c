/*
 * test_wave5c.c — Driver emitting Wave5CMod.o via codegen_async.{h,c}
 *                 for macOS arm64 and iOS Simulator verification + benchmarking.
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_async.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Tiny bump pool for building declarative IR trees cleanly */
#define MAX_NODES 2048
static CgaExpr g_exprs[MAX_NODES];
static int     g_nexprs = 0;
static CgaStmt g_stmts[MAX_NODES];
static int     g_nstmts = 0;
static CgaStmt *g_ptrs[MAX_NODES];
static int     g_nptrs = 0;

static void ir_reset(void) {
    g_nexprs = 0;
    g_nstmts = 0;
    g_nptrs = 0;
}

static CgaExpr *ex_int(int64_t v) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_INT_LIT;
    e->type = CGA_TY_INT;
    e->u.int_val = v;
    return e;
}

static CgaExpr *ex_str(const char *s) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_STRING_LIT;
    e->type = CGA_TY_STRING;
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
    return e;
}

static CgaExpr *ex_var(const char *name, CgaTypeKind ty) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_VAR;
    e->type = ty;
    e->u.var_name = name;
    return e;
}

static CgaExpr *ex_str_count(CgaExpr *s) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_STR_COUNT;
    e->type = CGA_TY_INT;
    e->u.unary = s;
    return e;
}

static CgaExpr *ex_bin(CgaBinOp op, CgaExpr *l, CgaExpr *r, CgaTypeKind ty) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_BINOP;
    e->type = ty;
    e->u.binop.op = op;
    e->u.binop.lhs = l;
    e->u.binop.rhs = r;
    return e;
}

static CgaExpr *ex_call1(const char *sym, CgaTypeKind ret, CgaExpr *a0, CgaTypeKind t0, bool throwing) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_CALL;
    e->type = ret;
    e->u.call.sym = sym;
    e->u.call.ret_ty = ret;
    e->u.call.args[0] = a0;
    e->u.call.arg_tys[0] = t0;
    e->u.call.nargs = 1;
    e->u.call.is_throwing = throwing;
    e->u.call.file_name = "Wave5CMod.swift";
    e->u.call.line = 1;
    return e;
}

static CgaExpr *ex_await1(const char *sym, const char *tu, CgaTypeKind ret, CgaExpr *a0, CgaTypeKind t0, bool throwing) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_AWAIT;
    e->type = ret;
    e->u.call.sym = sym;
    e->u.call.tu_sym = tu;
    e->u.call.ret_ty = ret;
    e->u.call.args[0] = a0;
    e->u.call.arg_tys[0] = t0;
    e->u.call.nargs = 1;
    e->u.call.is_throwing = throwing;
    e->u.call.is_async = true;
    e->u.call.file_name = "Wave5CMod.swift";
    e->u.call.line = 1;
    return e;
}

static CgaExpr *ex_task_await1(const char *sym, const char *tu, CgaTypeKind ret, CgaExpr *a0, CgaTypeKind t0) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_TASK_AWAIT;
    e->type = ret;
    e->u.call.sym = sym;
    e->u.call.tu_sym = tu;
    e->u.call.ret_ty = ret;
    e->u.call.args[0] = a0;
    e->u.call.arg_tys[0] = t0;
    e->u.call.nargs = 1;
    e->u.call.is_async = true;
    return e;
}

static CgaExpr *ex_try_opt(CgaExpr *inner, CgaTypeKind opt_ty) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_TRY_OPT;
    e->type = opt_ty;
    e->u.try_inner = inner;
    return e;
}

static CgaExpr *ex_try_force(CgaExpr *inner) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_TRY_FORCE;
    e->type = inner->type;
    e->u.try_inner = inner;
    return e;
}

static CgaStmt *st_ret(CgaExpr *val) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_RETURN;
    s->u.ret_expr = val;
    return s;
}

static CgaStmt *st_throw(int err_idx, int case_idx, CgaExpr *payload) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_THROW;
    s->u.throw_stmt.error_idx = err_idx;
    s->u.throw_stmt.case_idx = case_idx;
    s->u.throw_stmt.payload = payload;
    return s;
}

static CgaStmt *st_rethrow(void) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_RETHROW;
    return s;
}

static CgaStmt *st_var(const char *name, CgaTypeKind ty, CgaExpr *init) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_VAR;
    s->u.var_decl.name = name;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    return s;
}

static CgaStmt *st_if(CgaExpr *cond, CgaStmt *then_br, CgaStmt *else_br) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_IF;
    s->u.if_stmt.cond = cond;
    s->u.if_stmt.then_br = then_br;
    s->u.if_stmt.else_br = else_br;
    return s;
}

static CgaStmt *st_block2(CgaStmt *a, CgaStmt *b) {
    CgaStmt **arr = &g_ptrs[g_nptrs];
    g_nptrs += 2;
    arr[0] = a; arr[1] = b;
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_BLOCK;
    s->u.block.stmts = arr;
    s->u.block.count = 2;
    return s;
}

static CgaStmt *st_block3(CgaStmt *a, CgaStmt *b, CgaStmt *c) {
    CgaStmt **arr = &g_ptrs[g_nptrs];
    g_nptrs += 3;
    arr[0] = a; arr[1] = b; arr[2] = c;
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_BLOCK;
    s->u.block.stmts = arr;
    s->u.block.count = 3;
    return s;
}

static CgaStmt *st_block4(CgaStmt *a, CgaStmt *b, CgaStmt *c, CgaStmt *d) {
    CgaStmt **arr = &g_ptrs[g_nptrs];
    g_nptrs += 4;
    arr[0] = a; arr[1] = b; arr[2] = c; arr[3] = d;
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_BLOCK;
    s->u.block.stmts = arr;
    s->u.block.count = 4;
    return s;
}

static bool emit_wave5c_module(const char *out_path, CgPlatform plat) {
    ir_reset();
    CgModule mod;
    cg_mod_init(&mod, "Wave5CMod");
    CgaContext ctx;
    cga_init(&ctx, &mod);
    ctx.default_file_name = "Wave5CMod.swift";

    /* ---- 1. Error enums ---- */
    CgaErrorEnumDesc sample_err;
    memset(&sample_err, 0, sizeof(sample_err));
    sample_err.name = "SampleError";
    sample_err.is_public = true;
    sample_err.ncases = 3;
    sample_err.cases[0].name = "empty";
    sample_err.cases[0].has_payload = false;
    sample_err.cases[1].name = "badCode";
    sample_err.cases[1].has_payload = true;
    sample_err.cases[1].payload_ty = cg_ty_int();
    sample_err.cases[2].name = "message";
    sample_err.cases[2].has_payload = true;
    sample_err.cases[2].payload_ty = cg_ty_string();
    int sample_idx = cga_register_error_enum(&ctx, &sample_err);
    if (sample_idx < 0) return false;

    CgaErrorEnumDesc code_err;
    memset(&code_err, 0, sizeof(code_err));
    code_err.name = "CodeError";
    code_err.is_public = true;
    code_err.ncases = 2;
    code_err.cases[0].name = "minor";
    code_err.cases[0].has_payload = false;
    code_err.cases[1].name = "fatal";
    code_err.cases[1].has_payload = true;
    code_err.cases[1].payload_ty = cg_ty_int();
    int code_idx = cga_register_error_enum(&ctx, &code_err);
    if (code_idx < 0) return false;

    bool ok = true;

    /* Sym names (verified against Swift 6.4.4 mangling) */
    const char *S_mayFail        = "_$s9Wave5CMod7mayFailyS2iKF";
    const char *S_mayFailCode    = "_$s9Wave5CMod11mayFailCodeyS2iKF";
    const char *S_callDoCatch    = "_$s9Wave5CMod11callDoCatchyS2iF";
    const char *S_callNested     = "_$s9Wave5CMod17callNestedDoCatchyS2iF";
    const char *S_callRethrow    = "_$s9Wave5CMod11callRethrowyS2iKF";
    const char *S_callTryOpt     = "_$s9Wave5CMod13callTryOptIntySiSgSiF";
    const char *S_callTryForce   = "_$s9Wave5CMod15callTryForceIntyS2iF";
    const char *S_asyncLeaf      = "_$s9Wave5CMod9asyncLeafyS2iYaF";
    const char *S_asyncMid       = "_$s9Wave5CMod8asyncMidyS2iYaF";
    const char *S_asyncChain3    = "_$s9Wave5CMod11asyncChain3yS2iYaF";
    const char *S_asyncThrows    = "_$s9Wave5CMod11asyncThrowsyS2iYaKF";
    const char *S_asyncCatch     = "_$s9Wave5CMod10asyncCatchyS2iYaF";
    const char *S_asyncTryOpt    = "_$s9Wave5CMod11asyncTryOptySiSgSiYaF";
    const char *S_asyncChainThr  = "_$s9Wave5CMod16asyncChainThrowsyS2iYaKF";
    const char *S_spawnTask      = "_$s9Wave5CMod9spawnTaskyS2iYaF";
    const char *S_spawnTaskPair  = "_$s9Wave5CMod13spawnTaskPairyS2iYaF";

    /* 2. mayFail(_ x: Int) throws -> Int */
    CgaFuncDesc fn_mayFail = {
        .name = "mayFail",
        .mangled_sym = S_mayFail,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_throws = true,
        .is_public = true,
        .body = st_block4(
            st_if(ex_bin(CGA_OP_LT, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                  st_throw(sample_idx, 1, ex_var("x", CGA_TY_INT)), NULL),
            st_if(ex_bin(CGA_OP_EQ, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                  st_throw(sample_idx, 0, NULL), NULL),
            st_if(ex_bin(CGA_OP_GT, ex_var("x", CGA_TY_INT), ex_int(100), CGA_TY_BOOL),
                  st_throw(sample_idx, 2, ex_str("too-large-input-over-15-bytes!")), NULL),
            st_ret(ex_bin(CGA_OP_MUL, ex_var("x", CGA_TY_INT), ex_int(2), CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_mayFail);

    /* 3. mayFailCode(_ x: Int) throws -> Int */
    CgaFuncDesc fn_mayFailCode = {
        .name = "mayFailCode",
        .mangled_sym = S_mayFailCode,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_throws = true,
        .is_public = true,
        .body = st_block3(
            st_if(ex_bin(CGA_OP_LT, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                  st_throw(code_idx, 1, ex_var("x", CGA_TY_INT)), NULL),
            st_if(ex_bin(CGA_OP_EQ, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                  st_throw(code_idx, 0, NULL), NULL),
            st_ret(ex_bin(CGA_OP_ADD, ex_var("x", CGA_TY_INT), ex_int(5), CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_mayFailCode);

    /* 4. callDoCatch(_ x: Int) -> Int */
    CgaStmt do_catch_stmt;
    memset(&do_catch_stmt, 0, sizeof(do_catch_stmt));
    do_catch_stmt.kind = CGA_STMT_DO_CATCH;
    do_catch_stmt.u.do_catch.body = st_ret(ex_call1(S_mayFail, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true));
    do_catch_stmt.u.do_catch.ncatches = 2;
    do_catch_stmt.u.do_catch.catches[0].error_idx = sample_idx;
    do_catch_stmt.u.do_catch.catches[0].bind_name = "e";
    do_catch_stmt.u.do_catch.catches[0].narms = 3;
    do_catch_stmt.u.do_catch.catches[0].arms[0] = (CgaCatchSwitchArm){ 0, NULL, st_ret(ex_int(-100)) };
    do_catch_stmt.u.do_catch.catches[0].arms[1] = (CgaCatchSwitchArm){ 1, "c", st_ret(ex_bin(CGA_OP_SUB, ex_var("c", CGA_TY_INT), ex_int(10), CGA_TY_INT)) };
    do_catch_stmt.u.do_catch.catches[0].arms[2] = (CgaCatchSwitchArm){ 2, "s", st_ret(ex_str_count(ex_var("s", CGA_TY_STRING))) };
    do_catch_stmt.u.do_catch.catches[1].error_idx = -1;
    do_catch_stmt.u.do_catch.catches[1].body = st_ret(ex_int(-999));

    CgaFuncDesc fn_callDoCatch = {
        .name = "callDoCatch",
        .mangled_sym = S_callDoCatch,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_public = true,
        .body = &do_catch_stmt,
    };
    ok = ok && cga_emit_func(&ctx, &fn_callDoCatch);

    /* 5. callNestedDoCatch(_ x: Int) -> Int */
    CgaStmt inner_do;
    memset(&inner_do, 0, sizeof(inner_do));
    inner_do.kind = CGA_STMT_DO_CATCH;
    inner_do.u.do_catch.body = st_block2(
        st_var("v1", CGA_TY_INT, ex_call1(S_mayFail, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true)),
        st_ret(ex_bin(CGA_OP_ADD, ex_var("v1", CGA_TY_INT),
                      ex_call1(S_mayFailCode, CGA_TY_INT,
                               ex_bin(CGA_OP_SUB, ex_var("x", CGA_TY_INT), ex_int(2), CGA_TY_INT),
                               CGA_TY_INT, true),
                      CGA_TY_INT))
    );
    inner_do.u.do_catch.ncatches = 1;
    inner_do.u.do_catch.catches[0].error_idx = code_idx;
    inner_do.u.do_catch.catches[0].narms = 2;
    inner_do.u.do_catch.catches[0].arms[0] = (CgaCatchSwitchArm){ 0, NULL, st_ret(ex_int(-200)) };
    inner_do.u.do_catch.catches[0].arms[1] = (CgaCatchSwitchArm){ 1, "c", st_ret(ex_bin(CGA_OP_MUL, ex_var("c", CGA_TY_INT), ex_int(3), CGA_TY_INT)) };

    CgaStmt outer_do;
    memset(&outer_do, 0, sizeof(outer_do));
    outer_do.kind = CGA_STMT_DO_CATCH;
    outer_do.u.do_catch.body = &inner_do;
    outer_do.u.do_catch.ncatches = 2;
    outer_do.u.do_catch.catches[0].error_idx = sample_idx;
    outer_do.u.do_catch.catches[0].narms = 3;
    outer_do.u.do_catch.catches[0].arms[0] = (CgaCatchSwitchArm){ 0, NULL, st_ret(ex_int(-100)) };
    outer_do.u.do_catch.catches[0].arms[1] = (CgaCatchSwitchArm){ 1, "c", st_ret(ex_bin(CGA_OP_SUB, ex_var("c", CGA_TY_INT), ex_int(50), CGA_TY_INT)) };
    outer_do.u.do_catch.catches[0].arms[2] = (CgaCatchSwitchArm){ 2, "s", st_ret(ex_bin(CGA_OP_ADD, ex_str_count(ex_var("s", CGA_TY_STRING)), ex_int(1000), CGA_TY_INT)) };
    outer_do.u.do_catch.catches[1].error_idx = -1;
    outer_do.u.do_catch.catches[1].body = st_ret(ex_int(-999));

    CgaFuncDesc fn_callNested = {
        .name = "callNestedDoCatch",
        .mangled_sym = S_callNested,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_public = true,
        .body = &outer_do,
    };
    ok = ok && cga_emit_func(&ctx, &fn_callNested);

    /* 6. callRethrow(_ x: Int) throws -> Int */
    CgaStmt rethrow_do;
    memset(&rethrow_do, 0, sizeof(rethrow_do));
    rethrow_do.kind = CGA_STMT_DO_CATCH;
    rethrow_do.u.do_catch.body = st_ret(ex_call1(S_mayFail, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true));
    rethrow_do.u.do_catch.ncatches = 1;
    rethrow_do.u.do_catch.catches[0].error_idx = -1;
    rethrow_do.u.do_catch.catches[0].body = st_rethrow();

    CgaFuncDesc fn_callRethrow = {
        .name = "callRethrow",
        .mangled_sym = S_callRethrow,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_throws = true,
        .is_public = true,
        .body = &rethrow_do,
    };
    ok = ok && cga_emit_func(&ctx, &fn_callRethrow);

    /* 7. callTryOptInt(_ x: Int) -> Int? */
    CgaFuncDesc fn_tryOpt = {
        .name = "callTryOptInt",
        .mangled_sym = S_callTryOpt,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_OPT_INT,
        .is_public = true,
        .body = st_ret(ex_try_opt(ex_call1(S_mayFail, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true), CGA_TY_OPT_INT)),
    };
    ok = ok && cga_emit_func(&ctx, &fn_tryOpt);

    /* 8. callTryForceInt(_ x: Int) -> Int */
    CgaFuncDesc fn_tryForce = {
        .name = "callTryForceInt",
        .mangled_sym = S_callTryForce,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_public = true,
        .body = st_ret(ex_try_force(ex_call1(S_mayFail, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true))),
    };
    ok = ok && cga_emit_func(&ctx, &fn_tryForce);

    /* 9. asyncLeaf(_ x: Int) async -> Int */
    CgaFuncDesc fn_asyncLeaf = {
        .name = "asyncLeaf",
        .mangled_sym = S_asyncLeaf,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = st_ret(ex_bin(CGA_OP_ADD, ex_var("x", CGA_TY_INT), ex_int(10), CGA_TY_INT)),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncLeaf);

    /* 10. asyncMid(_ x: Int) async -> Int */
    CgaFuncDesc fn_asyncMid = {
        .name = "asyncMid",
        .mangled_sym = S_asyncMid,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = st_block3(
            st_var("a", CGA_TY_INT, ex_await1(S_asyncLeaf, fn_asyncLeaf.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
            st_var("b", CGA_TY_INT, ex_await1(S_asyncLeaf, fn_asyncLeaf.tu_sym, CGA_TY_INT, ex_var("a", CGA_TY_INT), CGA_TY_INT, false)),
            st_ret(ex_bin(CGA_OP_ADD,
                          ex_bin(CGA_OP_ADD, ex_var("a", CGA_TY_INT), ex_var("b", CGA_TY_INT), CGA_TY_INT),
                          ex_var("x", CGA_TY_INT),
                          CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncMid);

    /* 11. asyncChain3(_ x: Int) async -> Int */
    CgaFuncDesc fn_asyncChain3 = {
        .name = "asyncChain3",
        .mangled_sym = S_asyncChain3,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = st_block4(
            st_var("r1", CGA_TY_INT, ex_await1(S_asyncLeaf, fn_asyncLeaf.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
            st_var("r2", CGA_TY_INT, ex_await1(S_asyncMid, fn_asyncMid.tu_sym, CGA_TY_INT, ex_var("r1", CGA_TY_INT), CGA_TY_INT, false)),
            st_var("r3", CGA_TY_INT, ex_await1(S_asyncLeaf, fn_asyncLeaf.tu_sym, CGA_TY_INT, ex_var("r2", CGA_TY_INT), CGA_TY_INT, false)),
            st_ret(ex_bin(CGA_OP_ADD,
                          ex_bin(CGA_OP_ADD, ex_var("r1", CGA_TY_INT), ex_var("r2", CGA_TY_INT), CGA_TY_INT),
                          ex_bin(CGA_OP_ADD, ex_var("r3", CGA_TY_INT), ex_var("x", CGA_TY_INT), CGA_TY_INT),
                          CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncChain3);

    /* 12. asyncThrows(_ x: Int) async throws -> Int */
    CgaFuncDesc fn_asyncThrows = {
        .name = "asyncThrows",
        .mangled_sym = S_asyncThrows,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_throws = true,
        .is_public = true,
        .body = st_block4(
            st_var("v", CGA_TY_INT, ex_await1(S_asyncLeaf, fn_asyncLeaf.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
            st_if(ex_bin(CGA_OP_LT, ex_var("v", CGA_TY_INT), ex_int(10), CGA_TY_BOOL),
                  st_throw(sample_idx, 1, ex_var("x", CGA_TY_INT)), NULL),
            st_if(ex_bin(CGA_OP_GT, ex_var("x", CGA_TY_INT), ex_int(100), CGA_TY_BOOL),
                  st_throw(sample_idx, 2, ex_str("async-heap-error-over-15-bytes!")), NULL),
            st_ret(ex_bin(CGA_OP_MUL, ex_var("v", CGA_TY_INT), ex_int(3), CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncThrows);

    /* 13. asyncCatch(_ x: Int) async -> Int */
    CgaStmt ac_do;
    memset(&ac_do, 0, sizeof(ac_do));
    ac_do.kind = CGA_STMT_DO_CATCH;
    ac_do.u.do_catch.body = st_ret(ex_await1(S_asyncThrows, fn_asyncThrows.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true));
    ac_do.u.do_catch.ncatches = 2;
    ac_do.u.do_catch.catches[0].error_idx = sample_idx;
    ac_do.u.do_catch.catches[0].narms = 3;
    ac_do.u.do_catch.catches[0].arms[0] = (CgaCatchSwitchArm){ 0, NULL, st_ret(ex_int(-1)) };
    ac_do.u.do_catch.catches[0].arms[1] = (CgaCatchSwitchArm){ 1, "c", st_ret(ex_bin(CGA_OP_MUL, ex_var("c", CGA_TY_INT), ex_int(2), CGA_TY_INT)) };
    ac_do.u.do_catch.catches[0].arms[2] = (CgaCatchSwitchArm){ 2, "s", st_ret(ex_str_count(ex_var("s", CGA_TY_STRING))) };
    ac_do.u.do_catch.catches[1].error_idx = -1;
    ac_do.u.do_catch.catches[1].body = st_ret(ex_int(-99));

    CgaFuncDesc fn_asyncCatch = {
        .name = "asyncCatch",
        .mangled_sym = S_asyncCatch,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = &ac_do,
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncCatch);

    /* 14. asyncTryOpt(_ x: Int) async -> Int? */
    CgaFuncDesc fn_asyncTryOpt = {
        .name = "asyncTryOpt",
        .mangled_sym = S_asyncTryOpt,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_OPT_INT,
        .is_async = true,
        .is_public = true,
        .body = st_ret(ex_try_opt(ex_await1(S_asyncThrows, fn_asyncThrows.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true), CGA_TY_OPT_INT)),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncTryOpt);

    /* 15. asyncChainThrows(_ x: Int) async throws -> Int */
    CgaFuncDesc fn_asyncChainThr = {
        .name = "asyncChainThrows",
        .mangled_sym = S_asyncChainThr,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_throws = true,
        .is_public = true,
        .body = st_block4(
            st_var("a", CGA_TY_INT, ex_await1(S_asyncThrows, fn_asyncThrows.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, true)),
            st_var("b", CGA_TY_INT, ex_await1(S_asyncThrows, fn_asyncThrows.tu_sym, CGA_TY_INT, ex_var("a", CGA_TY_INT), CGA_TY_INT, true)),
            st_var("c", CGA_TY_INT, ex_await1(S_asyncThrows, fn_asyncThrows.tu_sym, CGA_TY_INT, ex_var("b", CGA_TY_INT), CGA_TY_INT, true)),
            st_ret(ex_bin(CGA_OP_ADD,
                          ex_bin(CGA_OP_ADD, ex_var("a", CGA_TY_INT), ex_var("b", CGA_TY_INT), CGA_TY_INT),
                          ex_var("c", CGA_TY_INT),
                          CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_asyncChainThr);

    /* 16. spawnTask(_ x: Int) async -> Int */
    CgaFuncDesc fn_spawnTask = {
        .name = "spawnTask",
        .mangled_sym = S_spawnTask,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = st_ret(ex_task_await1(S_asyncMid, fn_asyncMid.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT)),
    };
    ok = ok && cga_emit_func(&ctx, &fn_spawnTask);

    /* 17. spawnTaskPair(_ x: Int) async -> Int */
    CgaFuncDesc fn_spawnTaskPair = {
        .name = "spawnTaskPair",
        .mangled_sym = S_spawnTaskPair,
        .params = { { "x", "_", CGA_TY_INT } },
        .nparams = 1,
        .ret_ty = CGA_TY_INT,
        .is_async = true,
        .is_public = true,
        .body = st_block3(
            st_var("t1", CGA_TY_INT, ex_task_await1(S_asyncMid, fn_asyncMid.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT)),
            st_var("t2", CGA_TY_INT, ex_task_await1(S_asyncChain3, fn_asyncChain3.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT)),
            st_ret(ex_bin(CGA_OP_ADD, ex_var("t1", CGA_TY_INT), ex_var("t2", CGA_TY_INT), CGA_TY_INT))
        ),
    };
    ok = ok && cga_emit_func(&ctx, &fn_spawnTaskPair);

    cga_finalize(&ctx);
    if (ok) ok = cg_mod_write_obj(&mod, out_path, plat);
    cga_free(&ctx);
    cg_mod_free(&mod);
    return ok;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    CgPlatform plat = CG_PLAT_MACOS;
    const char *out_path = NULL;
    int repeat = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "macos") == 0) plat = CG_PLAT_MACOS;
            else if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else {
                fprintf(stderr, "Unknown platform: %s\n", p);
                return 2;
            }
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = atoi(argv[++i]);
            if (repeat < 1) repeat = 1;
        } else {
            fprintf(stderr, "Usage: %s --platform <macos|ios-simulator> --out <file.o> [--repeat N]\n", argv[0]);
            return 2;
        }
    }
    if (!out_path) {
        fprintf(stderr, "Missing --out <file.o>\n");
        return 2;
    }

    double t0 = now_ms();
    for (int i = 0; i < repeat; i++) {
        if (!emit_wave5c_module(out_path, plat)) {
            fprintf(stderr, "Failed to emit %s\n", out_path);
            return 1;
        }
    }
    double dt = now_ms() - t0;
    printf("emitted %s (%s) %d iter(s) in %.4f ms/iter\n",
           out_path,
           plat == CG_PLAT_IOS_SIM ? "ios-simulator" : "macos",
           repeat,
           dt / (double)repeat);
    return 0;
}
