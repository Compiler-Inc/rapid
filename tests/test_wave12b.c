/*
 * test_wave12b.c — Wave-12B differential test module emitter for codegen_async.{h,c}.
 *
 * Tests:
 *   1. Arbitrary async control flow across `await` (if/else, while, for-in ..< / ...,
 *      switch with multi-value cases & default, break/continue, live String ARC spills).
 *   2. DispatchSemaphore + Task sync bridge (Int, chain, heap String, throwing).
 *   3. Foundation.Data + JSONEncoder / JSONDecoder (Int roundtrip, String decode from UTF-8,
 *      encode Int to UTF-8 String?, Bool roundtrip, invalid JSON try? nil, custom Codable struct).
 *   4. Exact Swift 6.4.4 mangling verification (--check-mangle prints symbols for diffing vs swift-frontend).
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_async.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_NODES 4096
static CgaExpr  g_exprs[MAX_NODES];
static int      g_nexprs = 0;
static CgaStmt  g_stmts[MAX_NODES];
static int      g_nstmts = 0;
static CgaStmt *g_ptrs[MAX_NODES];
static int      g_nptrs = 0;

static CgaExpr *ex_int(int64_t v) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_INT_LIT;
    e->type = CGA_TY_INT;
    e->u.int_val = v;
    return e;
}

static CgaExpr *ex_bool(bool v) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_BOOL_LIT;
    e->type = CGA_TY_BOOL;
    e->u.bool_val = v;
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

static CgaExpr *ex_not(CgaExpr *b) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_NOT;
    e->type = CGA_TY_BOOL;
    e->u.unary = b;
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

static CgaExpr *ex_await1(const char *sym, const char *tu, CgaTypeKind ret,
                          CgaExpr *a0, CgaTypeKind t0, bool throwing) {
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
    e->u.call.file_name = "Wave12BMod.swift";
    e->u.call.line = 1;
    return e;
}

static CgaExpr *ex_sem_await1(const char *sym, const char *tu, CgaTypeKind ret,
                              CgaExpr *a0, CgaTypeKind t0, bool throwing) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_TASK_SEM_AWAIT;
    e->type = ret;
    e->u.call.sym = sym;
    e->u.call.tu_sym = tu;
    e->u.call.ret_ty = ret;
    e->u.call.args[0] = a0;
    e->u.call.arg_tys[0] = t0;
    e->u.call.nargs = 1;
    e->u.call.is_throwing = throwing;
    e->u.call.is_async = true;
    return e;
}

static CgaExpr *ex_data_from_utf8(CgaExpr *s) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_DATA_FROM_UTF8;
    e->type = CGA_TY_DATA;
    e->u.unary = s;
    return e;
}

static CgaExpr *ex_str_from_data(CgaExpr *d) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_STR_FROM_DATA;
    e->type = CGA_TY_OPT_STRING;
    e->u.unary = d;
    return e;
}

static CgaExpr *ex_json_enc(CgaExpr *val, CgaTypeKind val_ty) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_JSON_ENCODE;
    e->type = CGA_TY_DATA;
    e->u.json.val = val;
    e->u.json.val_ty = val_ty;
    return e;
}

static CgaExpr *ex_json_dec(CgaExpr *data_ex, CgaTypeKind out_ty) {
    CgaExpr *e = &g_exprs[g_nexprs++];
    memset(e, 0, sizeof(*e));
    e->kind = CGA_EXPR_JSON_DECODE;
    e->type = out_ty;
    e->u.json.val = data_ex;
    e->u.json.val_ty = out_ty;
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

static CgaStmt *st_var(const char *name, CgaTypeKind ty, CgaExpr *init) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_VAR;
    s->u.var_decl.name = name;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    return s;
}

static CgaStmt *st_assign(const char *name, CgaExpr *val) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_ASSIGN;
    s->u.assign.name = name;
    s->u.assign.val = val;
    return s;
}

static CgaStmt *st_if(CgaExpr *cond, CgaStmt *th, CgaStmt *el) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_IF;
    s->u.if_stmt.cond = cond;
    s->u.if_stmt.then_br = th;
    s->u.if_stmt.else_br = el;
    return s;
}

static CgaStmt *st_while(CgaExpr *cond, CgaStmt *body) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_WHILE;
    s->u.while_stmt.cond = cond;
    s->u.while_stmt.body = body;
    return s;
}

static CgaStmt *st_for(const char *vn, CgaExpr *start, CgaExpr *end, bool closed, CgaStmt *body) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_FOR_RANGE;
    s->u.for_range.var_name = vn;
    s->u.for_range.start = start;
    s->u.for_range.end = end;
    s->u.for_range.closed = closed;
    s->u.for_range.body = body;
    return s;
}

static CgaStmt *st_break(void) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_BREAK;
    return s;
}

static CgaStmt *st_continue(void) {
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_CONTINUE;
    return s;
}

static CgaStmt *st_block(CgaStmt **list, int n) {
    CgaStmt **arr = &g_ptrs[g_nptrs];
    g_nptrs += n;
    for (int i = 0; i < n; i++) arr[i] = list[i];
    CgaStmt *s = &g_stmts[g_nstmts++];
    memset(s, 0, sizeof(*s));
    s->kind = CGA_STMT_BLOCK;
    s->u.block.stmts = arr;
    s->u.block.count = n;
    return s;
}

static CgaStmt *st_block2(CgaStmt *a, CgaStmt *b) {
    CgaStmt *l[2] = { a, b };
    return st_block(l, 2);
}

static CgaStmt *st_block3(CgaStmt *a, CgaStmt *b, CgaStmt *c) {
    CgaStmt *l[3] = { a, b, c };
    return st_block(l, 3);
}

static CgaStmt *st_block4(CgaStmt *a, CgaStmt *b, CgaStmt *c, CgaStmt *d) {
    CgaStmt *l[4] = { a, b, c, d };
    return st_block(l, 4);
}

static void print_mangle_checks(void) {
    struct {
        const char *tag;
        const char *mod;
        CgaFuncDesc fn;
    } tests[] = {
        { "f_ii", "Probe", { .name = "f_ii", .nparams = 1, .params = {{ "a", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_iii", "Probe", { .name = "f_iii", .nparams = 2, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_iiii", "Probe", { .name = "f_iiii", .nparams = 3, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_INT }, { "c", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_5i", "Probe", { .name = "f_5i", .nparams = 4, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_INT }, { "c", "_", CGA_TY_INT }, { "d", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_ss", "Probe", { .name = "f_ss", .nparams = 1, .params = {{ "a", "_", CGA_TY_STRING }}, .ret_ty = CGA_TY_STRING } },
        { "f_sss", "Probe", { .name = "f_sss", .nparams = 2, .params = {{ "a", "_", CGA_TY_STRING }, { "b", "_", CGA_TY_STRING }}, .ret_ty = CGA_TY_STRING } },
        { "f_bb", "Probe", { .name = "f_bb", .nparams = 1, .params = {{ "a", "_", CGA_TY_BOOL }}, .ret_ty = CGA_TY_BOOL } },
        { "f_b_b_b", "Probe", { .name = "f_b_b_b", .nparams = 2, .params = {{ "a", "_", CGA_TY_BOOL }, { "b", "_", CGA_TY_BOOL }}, .ret_ty = CGA_TY_BOOL } },
        { "f_isis", "Probe", { .name = "f_isis", .nparams = 3, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_STRING }, { "c", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_STRING } },
        { "f_mixed_s", "Probe", { .name = "f_mixed_s", .nparams = 5, .params = {{ "a", "_", CGA_TY_STRING }, { "b", "_", CGA_TY_STRING }, { "c", "_", CGA_TY_INT }, { "d", "_", CGA_TY_INT }, { "e", "_", CGA_TY_STRING }}, .ret_ty = CGA_TY_INT } },
        { "f_void_two_int", "Probe", { .name = "f_void_two_int", .nparams = 2, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_VOID } },
        { "f_void_three_int", "Probe", { .name = "f_void_three_int", .nparams = 3, .params = {{ "a", "_", CGA_TY_INT }, { "b", "_", CGA_TY_INT }, { "c", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_VOID } },
        { "f_void_two_str", "Probe", { .name = "f_void_two_str", .nparams = 2, .params = {{ "a", "_", CGA_TY_STRING }, { "b", "_", CGA_TY_STRING }}, .ret_ty = CGA_TY_VOID } },
        { "f_single_label", "Probe", { .name = "f_single_label", .nparams = 1, .params = {{ "a", "from", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_ext_label", "Probe", { .name = "f_ext_label", .nparams = 2, .params = {{ "a", "from", CGA_TY_INT }, { "b", "to", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_mixed_labels", "Probe", { .name = "f_mixed_labels", .nparams = 2, .params = {{ "a", "from", CGA_TY_INT }, { "b", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_void_single_label", "Probe", { .name = "f_void_single_label", .nparams = 1, .params = {{ "a", "from", CGA_TY_INT }}, .ret_ty = CGA_TY_VOID } },
        { "f_opt_ii", "Probe", { .name = "f_opt_ii", .nparams = 1, .params = {{ "a", "_", CGA_TY_OPT_INT }}, .ret_ty = CGA_TY_OPT_INT } },
        { "f_opt_int_2", "Probe", { .name = "f_opt_int_2", .nparams = 2, .params = {{ "a", "_", CGA_TY_OPT_INT }, { "b", "_", CGA_TY_OPT_INT }}, .ret_ty = CGA_TY_INT } },
        { "f_opt_int_3", "Probe", { .name = "f_opt_int_3", .nparams = 3, .params = {{ "a", "_", CGA_TY_OPT_INT }, { "b", "_", CGA_TY_OPT_INT }, { "c", "_", CGA_TY_OPT_INT }}, .ret_ty = CGA_TY_OPT_INT } },
        { "f_data_ret", "Probe", { .name = "f_data_ret", .nparams = 0, .ret_ty = CGA_TY_DATA } },
        { "f_data_rt", "Probe", { .name = "f_data_rt", .nparams = 1, .params = {{ "d", "_", CGA_TY_DATA }}, .ret_ty = CGA_TY_DATA } },
        { "f_data_2", "Probe", { .name = "f_data_2", .nparams = 2, .params = {{ "a", "_", CGA_TY_DATA }, { "b", "_", CGA_TY_DATA }}, .ret_ty = CGA_TY_DATA } },
        { "f_data_str", "Probe", { .name = "f_data_str", .nparams = 1, .params = {{ "d", "_", CGA_TY_DATA }}, .ret_ty = CGA_TY_OPT_STRING } },
        { "f_typed_throw", "Probe", { .name = "f_typed_throw", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "MyError" } },
        { "f_typed_async_throw", "Probe", { .name = "f_typed_async_throw", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_async = true, .is_throws = true, .throws_error_type = "MyError" } },
        { "f_typed_async_no_param", "Probe", { .name = "f_typed_async_no_param", .nparams = 0, .ret_ty = CGA_TY_INT, .is_async = true, .is_throws = true, .throws_error_type = "MyError" } },
        { "f_typed_void", "Probe", { .name = "f_typed_void", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_VOID, .is_throws = true, .throws_error_type = "MyError" } },
        { "parseMyError", "Probe", { .name = "parseMyError", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "MyError" } },
        { "f_typed_never", "Probe", { .name = "f_typed_never", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "Never" } },
        { "f_typed_any", "Probe", { .name = "f_typed_any", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "any Error" } },
        { "f_typed_cancel", "Probe", { .name = "f_typed_cancel", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "CancellationError" } },
        { "f_typed_xmod", "Probe", { .name = "f_typed_xmod", .nparams = 1, .params = {{ "x", "_", CGA_TY_INT }}, .ret_ty = CGA_TY_INT, .is_throws = true, .throws_error_type = "NetError", .throws_error_mod = "OtherMod" } },
    };
    char buf[256];
    int n = (int)(sizeof(tests) / sizeof(tests[0]));
    for (int i = 0; i < n; i++) {
        if (!cga_mangle_func_sym(buf, sizeof(buf), tests[i].mod, &tests[i].fn)) {
            fprintf(stderr, "mangle failed for %s\n", tests[i].tag);
            exit(1);
        }
        printf("%s=%s\n", tests[i].tag, buf);
    }
}

static bool emit_module(const char *out_path, CgPlatform plat) {
    g_nexprs = 0; g_nstmts = 0; g_nptrs = 0;

    CgModule mod;
    cg_mod_init(&mod, "Wave12BMod");
    CgaContext ctx;
    cga_init(&ctx, &mod);
    ctx.default_file_name = "Wave12BMod.swift";

    /* Error enum for throwing async bridge tests */
    CgaErrorEnumDesc ed;
    memset(&ed, 0, sizeof(ed));
    ed.name = "BridgeError";
    ed.is_public = true;
    ed.ncases = 2;
    ed.cases[0].name = "neg";
    ed.cases[0].has_payload = true;
    ed.cases[0].payload_ty = cg_ty_int();
    ed.cases[1].name = "zero";
    ed.cases[1].has_payload = false;
    int e_idx = cga_register_error_enum(&ctx, &ed);
    if (e_idx < 0) return false;

    /* 1. asyncStep(_ x: Int) async -> Int { return x + 7 } */
    CgaFuncDesc f_step;
    memset(&f_step, 0, sizeof(f_step));
    f_step.name = "asyncStep";
    f_step.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_step.nparams = 1;
    f_step.ret_ty = CGA_TY_INT;
    f_step.is_async = true;
    f_step.is_public = true;
    f_step.body = st_ret(ex_bin(CGA_OP_ADD, ex_var("x", CGA_TY_INT), ex_int(7), CGA_TY_INT));
    if (!cga_emit_func(&ctx, &f_step)) return false;
    char step_sym[256];
    cga_mangle_func_sym(step_sym, sizeof(step_sym), mod.module_name, &f_step);

    /* 2. asyncChain(_ x: Int) async -> Int { let a = await asyncStep(x); let b = await asyncStep(a); return a + b } */
    CgaFuncDesc f_chain;
    memset(&f_chain, 0, sizeof(f_chain));
    f_chain.name = "asyncChain";
    f_chain.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_chain.nparams = 1;
    f_chain.ret_ty = CGA_TY_INT;
    f_chain.is_async = true;
    f_chain.is_public = true;
    f_chain.body = st_block3(
        st_var("a", CGA_TY_INT, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
        st_var("b", CGA_TY_INT, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("a", CGA_TY_INT), CGA_TY_INT, false)),
        st_ret(ex_bin(CGA_OP_ADD, ex_var("a", CGA_TY_INT), ex_var("b", CGA_TY_INT), CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_chain)) return false;
    char chain_sym[256];
    cga_mangle_func_sym(chain_sym, sizeof(chain_sym), mod.module_name, &f_chain);

    /* 3. asyncEcho(_ s: String) async -> String { return s } (tests heap String across Task+Sem) */
    CgaFuncDesc f_echo;
    memset(&f_echo, 0, sizeof(f_echo));
    f_echo.name = "asyncEcho";
    f_echo.params[0] = (CgaParam){ "s", "_", CGA_TY_STRING };
    f_echo.nparams = 1;
    f_echo.ret_ty = CGA_TY_STRING;
    f_echo.is_async = true;
    f_echo.is_public = true;
    f_echo.body = st_ret(ex_var("s", CGA_TY_STRING));
    if (!cga_emit_func(&ctx, &f_echo)) return false;
    char echo_sym[256];
    cga_mangle_func_sym(echo_sym, sizeof(echo_sym), mod.module_name, &f_echo);

    /* 4. asyncMaybeFail(_ x: Int) async throws -> Int */
    CgaFuncDesc f_mfail;
    memset(&f_mfail, 0, sizeof(f_mfail));
    f_mfail.name = "asyncMaybeFail";
    f_mfail.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_mfail.nparams = 1;
    f_mfail.ret_ty = CGA_TY_INT;
    f_mfail.is_async = true;
    f_mfail.is_throws = true;
    f_mfail.is_public = true;
    f_mfail.body = st_block3(
        st_var("v", CGA_TY_INT, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
        st_if(ex_bin(CGA_OP_LT, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
              st_throw(e_idx, 0, ex_var("x", CGA_TY_INT)),
              st_if(ex_bin(CGA_OP_EQ, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                    st_throw(e_idx, 1, NULL),
                    NULL)),
        st_ret(ex_bin(CGA_OP_MUL, ex_var("v", CGA_TY_INT), ex_int(2), CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_mfail)) return false;
    char mfail_sym[256];
    cga_mangle_func_sym(mfail_sym, sizeof(mfail_sym), mod.module_name, &f_mfail);

    /* 5. asyncIfChain(_ x: Int) async -> Int (if/else if/else across await with live heap String) */
    CgaFuncDesc f_if;
    memset(&f_if, 0, sizeof(f_if));
    f_if.name = "asyncIfChain";
    f_if.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_if.nparams = 1;
    f_if.ret_ty = CGA_TY_INT;
    f_if.is_async = true;
    f_if.is_public = true;
    f_if.body = st_block3(
        st_var("tag", CGA_TY_STRING, ex_str("heap-string-spilled-across-await-branches!")),
        st_var("r", CGA_TY_INT, ex_int(0)),
        st_if(ex_bin(CGA_OP_LT, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(7), CGA_TY_BOOL),
              st_block2(
                  st_assign("r", ex_await1(chain_sym, f_chain.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false)),
                  st_ret(ex_bin(CGA_OP_ADD, ex_var("r", CGA_TY_INT), ex_str_count(ex_var("tag", CGA_TY_STRING)), CGA_TY_INT))),
              st_if(ex_bin(CGA_OP_AND,
                           ex_bin(CGA_OP_GE, ex_var("x", CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                           ex_bin(CGA_OP_LT, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(20), CGA_TY_BOOL),
                           CGA_TY_BOOL),
                    st_ret(ex_bin(CGA_OP_ADD, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(100), CGA_TY_INT)),
                    st_ret(ex_bin(CGA_OP_ADD, ex_await1(chain_sym, f_chain.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(1000), CGA_TY_INT))))
    );
    if (!cga_emit_func(&ctx, &f_if)) return false;

    /* 6. asyncWhileSum(_ n: Int) async -> Int (while + await in cond/body + continue + break + String ARC) */
    CgaFuncDesc f_while;
    memset(&f_while, 0, sizeof(f_while));
    f_while.name = "asyncWhileSum";
    f_while.params[0] = (CgaParam){ "n", "_", CGA_TY_INT };
    f_while.nparams = 1;
    f_while.ret_ty = CGA_TY_INT;
    f_while.is_async = true;
    f_while.is_public = true;
    f_while.body = st_block4(
        st_var("i", CGA_TY_INT, ex_int(0)),
        st_var("acc", CGA_TY_INT, ex_int(0)),
        st_while(
            ex_bin(CGA_OP_LT, ex_var("i", CGA_TY_INT), ex_var("n", CGA_TY_INT), CGA_TY_BOOL),
            st_block4(
                st_var("s", CGA_TY_STRING, ex_await1(echo_sym, f_echo.tu_sym, CGA_TY_STRING, ex_str("loop-iter-heap-string-over-15!"), CGA_TY_STRING, false)),
                st_assign("i", ex_bin(CGA_OP_ADD, ex_var("i", CGA_TY_INT), ex_int(1), CGA_TY_INT)),
                st_if(ex_bin(CGA_OP_EQ, ex_var("i", CGA_TY_INT), ex_int(3), CGA_TY_BOOL),
                      st_continue(),
                      st_if(ex_bin(CGA_OP_EQ, ex_var("i", CGA_TY_INT), ex_int(8), CGA_TY_BOOL),
                            st_break(),
                            NULL)),
                st_assign("acc", ex_bin(CGA_OP_ADD,
                                        ex_bin(CGA_OP_ADD, ex_var("acc", CGA_TY_INT),
                                               ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("i", CGA_TY_INT), CGA_TY_INT, false),
                                               CGA_TY_INT),
                                        ex_str_count(ex_var("s", CGA_TY_STRING)),
                                        CGA_TY_INT))
            )
        ),
        st_ret(ex_var("acc", CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_while)) return false;

    /* 7. asyncForRange(_ n: Int) async -> Int (for i in 0..<n + await + continue + break) */
    CgaFuncDesc f_for;
    memset(&f_for, 0, sizeof(f_for));
    f_for.name = "asyncForRange";
    f_for.params[0] = (CgaParam){ "n", "_", CGA_TY_INT };
    f_for.nparams = 1;
    f_for.ret_ty = CGA_TY_INT;
    f_for.is_async = true;
    f_for.is_public = true;
    f_for.body = st_block3(
        st_var("acc", CGA_TY_INT, ex_int(0)),
        st_for("i", ex_int(0), ex_var("n", CGA_TY_INT), false,
               st_block3(
                   st_if(ex_bin(CGA_OP_EQ, ex_bin(CGA_OP_MOD, ex_var("i", CGA_TY_INT), ex_int(2), CGA_TY_INT), ex_int(0), CGA_TY_BOOL),
                         st_continue(),
                         NULL),
                   st_if(ex_bin(CGA_OP_GT, ex_var("i", CGA_TY_INT), ex_int(9), CGA_TY_BOOL),
                         st_break(),
                         NULL),
                   st_assign("acc", ex_bin(CGA_OP_ADD, ex_var("acc", CGA_TY_INT),
                                           ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("i", CGA_TY_INT), CGA_TY_INT, false),
                                           CGA_TY_INT))
               )),
        st_ret(ex_var("acc", CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_for)) return false;

    /* 8. asyncForClosed(_ n: Int) async -> Int (for i in 1...n + await) */
    CgaFuncDesc f_forc;
    memset(&f_forc, 0, sizeof(f_forc));
    f_forc.name = "asyncForClosed";
    f_forc.params[0] = (CgaParam){ "n", "_", CGA_TY_INT };
    f_forc.nparams = 1;
    f_forc.ret_ty = CGA_TY_INT;
    f_forc.is_async = true;
    f_forc.is_public = true;
    f_forc.body = st_block3(
        st_var("acc", CGA_TY_INT, ex_int(0)),
        st_for("i", ex_int(1), ex_var("n", CGA_TY_INT), true,
               st_assign("acc", ex_bin(CGA_OP_ADD, ex_var("acc", CGA_TY_INT),
                                       ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("i", CGA_TY_INT), CGA_TY_INT, false),
                                       CGA_TY_INT))),
        st_ret(ex_var("acc", CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_forc)) return false;

    /* 9. asyncSwitch(_ x: Int) async -> Int (switch over await result with multi-value case & default) */
    CgaStmt sw_st;
    memset(&sw_st, 0, sizeof(sw_st));
    sw_st.kind = CGA_STMT_SWITCH;
    sw_st.u.switch_stmt.expr = ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false);
    sw_st.u.switch_stmt.ncases = 4;
    sw_st.u.switch_stmt.cases[0].values[0] = 7;
    sw_st.u.switch_stmt.cases[0].nvalues = 1;
    sw_st.u.switch_stmt.cases[0].body = st_ret(ex_await1(chain_sym, f_chain.tu_sym, CGA_TY_INT, ex_int(1), CGA_TY_INT, false));
    sw_st.u.switch_stmt.cases[1].values[0] = 8;
    sw_st.u.switch_stmt.cases[1].values[1] = 9;
    sw_st.u.switch_stmt.cases[1].nvalues = 2;
    sw_st.u.switch_stmt.cases[1].body = st_ret(ex_bin(CGA_OP_MUL, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(10), CGA_TY_INT));
    sw_st.u.switch_stmt.cases[2].values[0] = 10;
    sw_st.u.switch_stmt.cases[2].nvalues = 1;
    sw_st.u.switch_stmt.cases[2].body = st_ret(ex_int(420));
    sw_st.u.switch_stmt.cases[3].is_default = true;
    sw_st.u.switch_stmt.cases[3].body = st_ret(ex_bin(CGA_OP_SUB, ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false), ex_int(100), CGA_TY_INT));

    CgaFuncDesc f_sw;
    memset(&f_sw, 0, sizeof(f_sw));
    f_sw.name = "asyncSwitch";
    f_sw.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_sw.nparams = 1;
    f_sw.ret_ty = CGA_TY_INT;
    f_sw.is_async = true;
    f_sw.is_public = true;
    f_sw.body = &sw_st;
    if (!cga_emit_func(&ctx, &f_sw)) return false;

    /* 10. asyncNestedCF(_ n: Int) async -> Int (for + if + switch + await + live String) */
    CgaStmt inner_sw;
    memset(&inner_sw, 0, sizeof(inner_sw));
    inner_sw.kind = CGA_STMT_SWITCH;
    inner_sw.u.switch_stmt.expr = ex_bin(CGA_OP_MOD, ex_var("i", CGA_TY_INT), ex_int(3), CGA_TY_INT);
    inner_sw.u.switch_stmt.ncases = 3;
    inner_sw.u.switch_stmt.cases[0].values[0] = 0;
    inner_sw.u.switch_stmt.cases[0].nvalues = 1;
    inner_sw.u.switch_stmt.cases[0].body = st_assign("sum", ex_bin(CGA_OP_ADD, ex_var("sum", CGA_TY_INT),
                                                                    ex_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("i", CGA_TY_INT), CGA_TY_INT, false), CGA_TY_INT));
    inner_sw.u.switch_stmt.cases[1].values[0] = 1;
    inner_sw.u.switch_stmt.cases[1].nvalues = 1;
    inner_sw.u.switch_stmt.cases[1].body = st_assign("sum", ex_bin(CGA_OP_ADD, ex_var("sum", CGA_TY_INT),
                                                                    ex_await1(chain_sym, f_chain.tu_sym, CGA_TY_INT, ex_var("i", CGA_TY_INT), CGA_TY_INT, false), CGA_TY_INT));
    inner_sw.u.switch_stmt.cases[2].is_default = true;
    inner_sw.u.switch_stmt.cases[2].body = st_assign("sum", ex_bin(CGA_OP_ADD, ex_var("sum", CGA_TY_INT), ex_int(1), CGA_TY_INT));

    CgaFuncDesc f_ncf;
    memset(&f_ncf, 0, sizeof(f_ncf));
    f_ncf.name = "asyncNestedCF";
    f_ncf.params[0] = (CgaParam){ "n", "_", CGA_TY_INT };
    f_ncf.nparams = 1;
    f_ncf.ret_ty = CGA_TY_INT;
    f_ncf.is_async = true;
    f_ncf.is_public = true;
    f_ncf.body = st_block3(
        st_var("sum", CGA_TY_INT, ex_int(0)),
        st_for("i", ex_int(0), ex_var("n", CGA_TY_INT), false,
               st_block2(
                   st_var("lbl", CGA_TY_STRING, ex_str("nested-cf-heap-string-alive!")),
                   st_if(ex_not(ex_bin(CGA_OP_EQ, ex_var("i", CGA_TY_INT), ex_int(2), CGA_TY_BOOL)),
                         st_block2(&inner_sw,
                                   st_assign("sum", ex_bin(CGA_OP_ADD, ex_var("sum", CGA_TY_INT), ex_str_count(ex_var("lbl", CGA_TY_STRING)), CGA_TY_INT))),
                         NULL))),
        st_ret(ex_var("sum", CGA_TY_INT))
    );
    if (!cga_emit_func(&ctx, &f_ncf)) return false;

    /* 11. DispatchSemaphore + Task sync bridges */
    CgaParam p_int[1] = {{ "x", "_", CGA_TY_INT }};
    CgaParam p_str[1] = {{ "s", "_", CGA_TY_STRING }};
    if (!cga_emit_task_semaphore_bridge(&ctx, "_$s10Wave12BMod15syncBridgeBasicyS2iF",
                                        step_sym, f_step.tu_sym, p_int, 1, CGA_TY_INT, false, true)) return false;
    if (!cga_emit_task_semaphore_bridge(&ctx, "_$s10Wave12BMod15syncBridgeChainyS2iF",
                                        chain_sym, f_chain.tu_sym, p_int, 1, CGA_TY_INT, false, true)) return false;
    if (!cga_emit_task_semaphore_bridge(&ctx, "_$s10Wave12BMod16syncBridgeStringyS2SF",
                                        echo_sym, f_echo.tu_sym, p_str, 1, CGA_TY_STRING, false, true)) return false;
    if (!cga_emit_task_semaphore_bridge(&ctx, "_$s10Wave12BMod16syncBridgeThrowsyS2iKF",
                                        mfail_sym, f_mfail.tu_sym, p_int, 1, CGA_TY_INT, true, true)) return false;

    /* syncBridgeExpr using CGA_EXPR_TASK_SEM_AWAIT directly */
    CgaFuncDesc f_sbe;
    memset(&f_sbe, 0, sizeof(f_sbe));
    f_sbe.name = "syncBridgeExpr";
    f_sbe.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_sbe.nparams = 1;
    f_sbe.ret_ty = CGA_TY_INT;
    f_sbe.is_public = true;
    f_sbe.body = st_ret(ex_bin(CGA_OP_ADD,
                               ex_sem_await1(step_sym, f_step.tu_sym, CGA_TY_INT, ex_var("x", CGA_TY_INT), CGA_TY_INT, false),
                               ex_int(100), CGA_TY_INT));
    if (!cga_emit_func(&ctx, &f_sbe)) return false;

    /* 12. Foundation.Data + JSONEncoder / JSONDecoder */
    /* codableRoundtripInt(_ x: Int) -> Int */
    CgaStmt dc_rt_int;
    memset(&dc_rt_int, 0, sizeof(dc_rt_int));
    dc_rt_int.kind = CGA_STMT_DO_CATCH;
    dc_rt_int.u.do_catch.body = st_block2(
        st_var("d", CGA_TY_DATA, ex_json_enc(ex_var("x", CGA_TY_INT), CGA_TY_INT)),
        st_ret(ex_json_dec(ex_var("d", CGA_TY_DATA), CGA_TY_INT))
    );
    dc_rt_int.u.do_catch.ncatches = 1;
    dc_rt_int.u.do_catch.catches[0].error_idx = -1;
    dc_rt_int.u.do_catch.catches[0].body = st_ret(ex_int(-1));
    CgaFuncDesc f_rt_int;
    memset(&f_rt_int, 0, sizeof(f_rt_int));
    f_rt_int.name = "codableRoundtripInt";
    f_rt_int.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_rt_int.nparams = 1;
    f_rt_int.ret_ty = CGA_TY_INT;
    f_rt_int.is_public = true;
    f_rt_int.body = &dc_rt_int;
    if (!cga_emit_func(&ctx, &f_rt_int)) return false;

    /* codableRoundtripBool(_ b: Bool) -> Bool */
    CgaStmt dc_rt_bool;
    memset(&dc_rt_bool, 0, sizeof(dc_rt_bool));
    dc_rt_bool.kind = CGA_STMT_DO_CATCH;
    dc_rt_bool.u.do_catch.body = st_block2(
        st_var("d", CGA_TY_DATA, ex_json_enc(ex_var("b", CGA_TY_BOOL), CGA_TY_BOOL)),
        st_ret(ex_json_dec(ex_var("d", CGA_TY_DATA), CGA_TY_BOOL))
    );
    dc_rt_bool.u.do_catch.ncatches = 1;
    dc_rt_bool.u.do_catch.catches[0].error_idx = -1;
    dc_rt_bool.u.do_catch.catches[0].body = st_ret(ex_bool(false));
    CgaFuncDesc f_rt_bool;
    memset(&f_rt_bool, 0, sizeof(f_rt_bool));
    f_rt_bool.name = "codableRoundtripBool";
    f_rt_bool.params[0] = (CgaParam){ "b", "_", CGA_TY_BOOL };
    f_rt_bool.nparams = 1;
    f_rt_bool.ret_ty = CGA_TY_BOOL;
    f_rt_bool.is_public = true;
    f_rt_bool.body = &dc_rt_bool;
    if (!cga_emit_func(&ctx, &f_rt_bool)) return false;

    /* codableDecodeStr(_ s: String) -> String */
    CgaStmt dc_dec_str;
    memset(&dc_dec_str, 0, sizeof(dc_dec_str));
    dc_dec_str.kind = CGA_STMT_DO_CATCH;
    dc_dec_str.u.do_catch.body = st_block2(
        st_var("d", CGA_TY_DATA, ex_data_from_utf8(ex_var("s", CGA_TY_STRING))),
        st_ret(ex_json_dec(ex_var("d", CGA_TY_DATA), CGA_TY_STRING))
    );
    dc_dec_str.u.do_catch.ncatches = 1;
    dc_dec_str.u.do_catch.catches[0].error_idx = -1;
    dc_dec_str.u.do_catch.catches[0].body = st_ret(ex_str("ERR"));
    CgaFuncDesc f_dec_str;
    memset(&f_dec_str, 0, sizeof(f_dec_str));
    f_dec_str.name = "codableDecodeStr";
    f_dec_str.params[0] = (CgaParam){ "s", "_", CGA_TY_STRING };
    f_dec_str.nparams = 1;
    f_dec_str.ret_ty = CGA_TY_STRING;
    f_dec_str.is_public = true;
    f_dec_str.body = &dc_dec_str;
    if (!cga_emit_func(&ctx, &f_dec_str)) return false;

    /* codableEncodeIntUtf8(_ x: Int) -> String? */
    CgaStmt dc_enc_utf8;
    memset(&dc_enc_utf8, 0, sizeof(dc_enc_utf8));
    dc_enc_utf8.kind = CGA_STMT_DO_CATCH;
    dc_enc_utf8.u.do_catch.body = st_block2(
        st_var("d", CGA_TY_DATA, ex_json_enc(ex_var("x", CGA_TY_INT), CGA_TY_INT)),
        st_ret(ex_str_from_data(ex_var("d", CGA_TY_DATA)))
    );
    dc_enc_utf8.u.do_catch.ncatches = 1;
    dc_enc_utf8.u.do_catch.catches[0].error_idx = -1;
    dc_enc_utf8.u.do_catch.catches[0].body = st_ret(ex_str("ERR"));
    CgaFuncDesc f_enc_utf8;
    memset(&f_enc_utf8, 0, sizeof(f_enc_utf8));
    f_enc_utf8.name = "codableEncodeIntUtf8";
    f_enc_utf8.params[0] = (CgaParam){ "x", "_", CGA_TY_INT };
    f_enc_utf8.nparams = 1;
    f_enc_utf8.ret_ty = CGA_TY_OPT_STRING;
    f_enc_utf8.is_public = true;
    f_enc_utf8.body = &dc_enc_utf8;
    if (!cga_emit_func(&ctx, &f_enc_utf8)) return false;

    /* codableTryOptInt(_ s: String) -> Int? (try? JSONDecoder().decode(Int.self, from: Data(s.utf8))) */
    CgaFuncDesc f_try_opt;
    memset(&f_try_opt, 0, sizeof(f_try_opt));
    f_try_opt.name = "codableTryOptInt";
    f_try_opt.params[0] = (CgaParam){ "s", "_", CGA_TY_STRING };
    f_try_opt.nparams = 1;
    f_try_opt.ret_ty = CGA_TY_OPT_INT;
    f_try_opt.is_public = true;
    f_try_opt.body = st_block2(
        st_var("d", CGA_TY_DATA, ex_data_from_utf8(ex_var("s", CGA_TY_STRING))),
        st_ret(ex_try_opt(ex_json_dec(ex_var("d", CGA_TY_DATA), CGA_TY_INT), CGA_TY_OPT_INT))
    );
    if (!cga_emit_func(&ctx, &f_try_opt)) return false;

    /* Standalone Foundation helpers */
    if (!cga_emit_data_from_utf8_helper(&ctx, "_$s10Wave12BMod12helperToDatay10Foundation0E0VSSF", true)) return false;
    if (!cga_emit_str_from_data_helper(&ctx, "_$s10Wave12BMod12helperToStr_ySSSg10Foundation4DataVF", true)) return false;
    if (!cga_emit_json_encode_helper(&ctx, "_$s10Wave12BMod15helperEncodeInty10Foundation4DataVSiKF", CGA_TY_INT, NULL, NULL, true)) return false;
    if (!cga_emit_json_decode_helper(&ctx, "_$s10Wave12BMod15helperDecodeIntySi10Foundation4DataVKF", CGA_TY_INT, NULL, NULL, true)) return false;

    cga_finalize(&ctx);
    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cga_free(&ctx);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    const char *out_path = NULL;
    CgPlatform plat = CG_PLAT_MACOS;
    int repeat = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check-mangle") == 0) {
            print_mangle_checks();
            return 0;
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "ios-simulator") == 0) plat = CG_PLAT_IOS_SIM;
            else plat = CG_PLAT_MACOS;
        } else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            repeat = atoi(argv[++i]);
            if (repeat < 1) repeat = 1;
        }
    }
    if (!out_path) {
        fprintf(stderr, "usage: %s --check-mangle | --out <path.o> [--platform macos|ios-simulator] [--repeat N]\n", argv[0]);
        return 2;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int r = 0; r < repeat; r++) {
        if (!emit_module(out_path, plat)) {
            fprintf(stderr, "emit_module failed on iter %d\n", r);
            return 1;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / repeat;
    printf("test_wave12b: emitted %s (%d iters) in %.3f ms/iter\n", out_path, repeat, ms);
    return 0;
}
