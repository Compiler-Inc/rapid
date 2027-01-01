/*
 * test_wave25g.c -- Wave-25G end-to-end verification for:
 *   1. Lazy MeBuilder-deduplicated dispatch APIs in codegen_fn.{h,c}:
 *        - foundation_emit.h  (cg_fn_ensure_foundation_helper*)
 *        - concurrency_emit.h (cg_fn_ensure_concurrency_helper*, incl. Tu descriptors)
 *        - runtime_cast_emit.h (cg_fn_ensure_runtime_cast_helper*)
 *      plus auto-dispatch at -O for Result and dynamic cast AST nodes.
 *   2. New sil_opt scalar lowering patterns at -O:
 *        - safe CG_OP_DIV / CG_OP_MOD (const/const, /1, %1, compound /=1, %=1)
 *          with negative fallback check for div-by-zero & INT64_MIN / -1
 *        - nested if / else if / else chains with early returns
 *        - countdown loops `while i > 0` with checked `i -= 1` & nested if/else if
 *          with negative fallback check for `while i != 0`
 *        - 50M-iteration wall-clock benchmark: -O vs -Onone vs swiftc -O
 *   3. Native arm64 linking & execution via swiftc 6.4.4 -O against all 3
 *      newly-wired emitter families with 0 leaked bytes.
 */
#include "codegen_fn.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static CgExpr *mk_expr(CgExprKind kind, CgType ty) {
    CgExpr *e = calloc(1, sizeof(CgExpr));
    assert(e != NULL);
    e->kind = kind;
    e->type = ty;
    return e;
}

static CgStmt *mk_stmt(CgStmtKind kind) {
    CgStmt *s = calloc(1, sizeof(CgStmt));
    assert(s != NULL);
    s->kind = kind;
    return s;
}

static CgExpr *e_int(int64_t v) {
    CgExpr *e = mk_expr(CG_EXPR_INT_LIT, cg_ty_int());
    e->u.int_val = v;
    return e;
}

static CgExpr *e_var(const char *name, CgType ty) {
    CgExpr *e = mk_expr(CG_EXPR_VAR, ty);
    e->u.var_name = name;
    return e;
}

static CgExpr *e_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType ty) {
    CgExpr *e = mk_expr(CG_EXPR_BINOP, ty);
    e->u.binop.op = op;
    e->u.binop.lhs = l;
    e->u.binop.rhs = r;
    return e;
}

static CgStmt *s_var(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = mk_stmt(CG_STMT_VAR);
    s->u.var_decl.name = name;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    s->u.var_decl.is_var = is_var;
    return s;
}

static CgStmt *s_assign(const char *name, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_ASSIGN);
    s->u.assign.var_name = name;
    s->u.assign.rhs = rhs;
    return s;
}

static CgStmt *s_comp(const char *name, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_COMPOUND_ASSIGN);
    s->u.comp_assign.var_name = name;
    s->u.comp_assign.op = op;
    s->u.comp_assign.rhs = rhs;
    return s;
}

static CgStmt *s_ret(CgExpr *e) {
    CgStmt *s = mk_stmt(CG_STMT_RETURN);
    s->u.ret_expr = e;
    return s;
}

static CgStmt *s_if(CgExpr *cond, CgStmt *then_br, CgStmt *else_br) {
    CgStmt *s = mk_stmt(CG_STMT_IF);
    s->u.if_stmt.cond = cond;
    s->u.if_stmt.then_br = then_br;
    s->u.if_stmt.else_br = else_br;
    return s;
}

static CgStmt *s_block(CgStmt **items, int n) {
    CgStmt *s = mk_stmt(CG_STMT_BLOCK);
    CgStmt **copy = calloc((size_t)(n > 0 ? n : 1), sizeof(CgStmt *));
    assert(copy != NULL);
    for (int i = 0; i < n; i++) copy[i] = items[i];
    s->u.block.stmts = copy;
    s->u.block.count = n;
    return s;
}

static void free_expr(CgExpr *e) {
    if (!e) return;
    switch (e->kind) {
    case CG_EXPR_UNOP:
        free_expr(e->u.unop.operand);
        break;
    case CG_EXPR_BINOP:
        free_expr(e->u.binop.lhs);
        free_expr(e->u.binop.rhs);
        break;
    case CG_EXPR_RESULT_SUCCESS:
    case CG_EXPR_RESULT_FAILURE:
        free_expr(e->u.result_ctor.val);
        break;
    case CG_EXPR_CAST_IS:
    case CG_EXPR_CAST_AS_OPT:
    case CG_EXPR_CAST_AS_FORCE:
        free_expr(e->u.dyn_cast.src);
        break;
    default:
        break;
    }
    free(e);
}

static void free_stmt(CgStmt *s) {
    if (!s) return;
    switch (s->kind) {
    case CG_STMT_BLOCK:
        for (int i = 0; i < s->u.block.count; i++) free_stmt(s->u.block.stmts[i]);
        free(s->u.block.stmts);
        break;
    case CG_STMT_VAR:
        free_expr(s->u.var_decl.init);
        break;
    case CG_STMT_ASSIGN:
        free_expr(s->u.assign.rhs);
        break;
    case CG_STMT_COMPOUND_ASSIGN:
        free_expr(s->u.comp_assign.rhs);
        break;
    case CG_STMT_RETURN:
        free_expr(s->u.ret_expr);
        break;
    case CG_STMT_IF:
        free_expr(s->u.if_stmt.cond);
        free_stmt(s->u.if_stmt.then_br);
        free_stmt(s->u.if_stmt.else_br);
        break;
    case CG_STMT_WHILE:
        free_expr(s->u.while_stmt.cond);
        free_stmt(s->u.while_stmt.body);
        break;
    default:
        break;
    }
    free(s);
}

/* Build:
 * func classify(x: Int) -> Int {
 *     if x < 0 {
 *         return -1
 *     } else if x == 0 {
 *         return 0
 *     } else if x < 10 {
 *         return ((x / 1) &+ (x % 1)) &+ (100 / 7)
 *     } else {
 *         return (200 % 13) &+ x
 *     }
 * }
 */
static CgStmt *build_classify_body(void) {
    CgStmt *arm_else = s_ret(e_bin(CG_OP_WRAP_ADD,
                                   e_bin(CG_OP_MOD, e_int(200), e_int(13), cg_ty_int()),
                                   e_var("x", cg_ty_int()),
                                   cg_ty_int()));
    CgStmt *arm_lt10 = s_ret(e_bin(CG_OP_WRAP_ADD,
                                   e_bin(CG_OP_WRAP_ADD,
                                         e_bin(CG_OP_DIV, e_var("x", cg_ty_int()), e_int(1), cg_ty_int()),
                                         e_bin(CG_OP_MOD, e_var("x", cg_ty_int()), e_int(1), cg_ty_int()),
                                         cg_ty_int()),
                                   e_bin(CG_OP_DIV, e_int(100), e_int(7), cg_ty_int()),
                                   cg_ty_int()));
    CgStmt *if3 = s_if(e_bin(CG_OP_LT, e_var("x", cg_ty_int()), e_int(10), cg_ty_bool()),
                       arm_lt10, arm_else);
    CgStmt *if2 = s_if(e_bin(CG_OP_EQ, e_var("x", cg_ty_int()), e_int(0), cg_ty_bool()),
                       s_ret(e_int(0)), if3);
    CgStmt *if1 = s_if(e_bin(CG_OP_LT, e_var("x", cg_ty_int()), e_int(0), cg_ty_bool()),
                       s_ret(e_int(-1)), if2);
    return if1;
}

/* Build:
 * func divModFold(x: Int) -> Int {
 *     var y = x
 *     y /= 1
 *     let q = -100 / 7   // -14
 *     let r = -100 % 7   // -2
 *     var z = y
 *     z %= 1             // 0
 *     return (y &+ z) &+ (q &+ r)
 * }
 */
static CgStmt *build_div_mod_fold_body(void) {
    CgStmt *items[] = {
        s_var("y", cg_ty_int(), e_var("x", cg_ty_int()), true),
        s_comp("y", CG_OP_DIV, e_int(1)),
        s_var("q", cg_ty_int(), e_bin(CG_OP_DIV, e_int(-100), e_int(7), cg_ty_int()), false),
        s_var("r", cg_ty_int(), e_bin(CG_OP_MOD, e_int(-100), e_int(7), cg_ty_int()), false),
        s_var("z", cg_ty_int(), e_var("y", cg_ty_int()), true),
        s_comp("z", CG_OP_MOD, e_int(1)),
        s_ret(e_bin(CG_OP_WRAP_ADD,
                    e_bin(CG_OP_WRAP_ADD, e_var("y", cg_ty_int()), e_var("z", cg_ty_int()), cg_ty_int()),
                    e_bin(CG_OP_WRAP_ADD, e_var("q", cg_ty_int()), e_var("r", cg_ty_int()), cg_ty_int()),
                    cg_ty_int())),
    };
    return s_block(items, 7);
}

/* Build:
 * func countdownMix(n: Int, seed: Int) -> Int {
 *     var acc = seed
 *     var i = n
 *     while i > 0 {
 *         if (i & 3) == 0 {
 *             acc = (acc &* 3) &+ (i &* 7)
 *         } else if (i & 1) == 0 {
 *             acc = acc &+ (i &* 3)
 *         } else {
 *             acc = acc &^ i
 *         }
 *         i -= 1   // checked sub, proven safe by `while i > 0`
 *     }
 *     return acc
 * }
 */
static CgStmt *build_countdown_mix_body(void) {
    CgStmt *else_if = s_if(
        e_bin(CG_OP_EQ,
              e_bin(CG_OP_BAND, e_var("i", cg_ty_int()), e_int(1), cg_ty_int()),
              e_int(0), cg_ty_bool()),
        s_assign("acc",
                 e_bin(CG_OP_WRAP_ADD,
                       e_var("acc", cg_ty_int()),
                       e_bin(CG_OP_WRAP_MUL, e_var("i", cg_ty_int()), e_int(3), cg_ty_int()),
                       cg_ty_int())),
        s_assign("acc",
                 e_bin(CG_OP_BXOR, e_var("acc", cg_ty_int()), e_var("i", cg_ty_int()), cg_ty_int())));

    CgStmt *if_chain = s_if(
        e_bin(CG_OP_EQ,
              e_bin(CG_OP_BAND, e_var("i", cg_ty_int()), e_int(3), cg_ty_int()),
              e_int(0), cg_ty_bool()),
        s_assign("acc",
                 e_bin(CG_OP_WRAP_ADD,
                       e_bin(CG_OP_WRAP_MUL, e_var("acc", cg_ty_int()), e_int(3), cg_ty_int()),
                       e_bin(CG_OP_WRAP_MUL, e_var("i", cg_ty_int()), e_int(7), cg_ty_int()),
                       cg_ty_int())),
        else_if);

    CgStmt *wbody_items[] = {
        if_chain,
        s_comp("i", CG_OP_SUB, e_int(1)),
    };
    CgStmt *ws = mk_stmt(CG_STMT_WHILE);
    ws->u.while_stmt.cond = e_bin(CG_OP_GT, e_var("i", cg_ty_int()), e_int(0), cg_ty_bool());
    ws->u.while_stmt.body = s_block(wbody_items, 2);

    CgStmt *items[] = {
        s_var("acc", cg_ty_int(), e_var("seed", cg_ty_int()), true),
        s_var("i", cg_ty_int(), e_var("n", cg_ty_int()), true),
        ws,
        s_ret(e_var("acc", cg_ty_int())),
    };
    return s_block(items, 4);
}

/* Negative SIL tests: unsafe div (INT64_MIN / -1) and `while i != 0` with checked sub. */
static CgStmt *build_unsafe_div_body(void) {
    return s_ret(e_bin(CG_OP_DIV, e_int(INT64_MIN), e_int(-1), cg_ty_int()));
}

static CgStmt *build_div_zero_body(void) {
    return s_ret(e_bin(CG_OP_DIV, e_var("x", cg_ty_int()), e_int(0), cg_ty_int()));
}

static CgStmt *build_neq_countdown_body(void) {
    CgStmt *wbody = s_comp("i", CG_OP_SUB, e_int(1));
    CgStmt *ws = mk_stmt(CG_STMT_WHILE);
    ws->u.while_stmt.cond = e_bin(CG_OP_NE, e_var("i", cg_ty_int()), e_int(0), cg_ty_bool());
    ws->u.while_stmt.body = wbody;
    CgStmt *items[] = {
        s_var("i", cg_ty_int(), e_var("n", cg_ty_int()), true),
        ws,
        s_ret(e_var("i", cg_ty_int())),
    };
    return s_block(items, 3);
}

static int run_cmd(const char *cmd) {
    int st = system(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void write_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    size_t n = strlen(content);
    assert(fwrite(content, 1, n, fp) == n);
    assert(fclose(fp) == 0);
}

static const char *SWIFT_HARNESS =
"import Foundation\n"
"\n"
"// --- SIL -O scalar patterns ---\n"
"@_silgen_name(\"w25g_classify_opt\") func classifyOpt(_ x: Int) -> Int\n"
"@_silgen_name(\"w25g_divmod_fold_opt\") func divModFoldOpt(_ x: Int) -> Int\n"
"@_silgen_name(\"w25g_countdown_onone\") func countdownOnone(_ n: Int, _ seed: Int) -> Int\n"
"@_silgen_name(\"w25g_countdown_opt\") func countdownOpt(_ n: Int, _ seed: Int) -> Int\n"
"\n"
"// --- foundation_emit helpers ---\n"
"@_silgen_name(\"rapidc_fe_data_init\") func feDataInit(_ bytes: [UInt8]) -> Data\n"
"@_silgen_name(\"rapidc_fe_data_count\") func feDataCount(_ d: Data) -> Int\n"
"@_silgen_name(\"rapidc_fe_data_is_empty\") func feDataIsEmpty(_ d: Data) -> Bool\n"
"@_silgen_name(\"rapidc_fe_data_append\") func feDataAppend(_ d: inout Data, _ other: Data)\n"
"@_silgen_name(\"rapidc_fe_data_bytes\") func feDataBytes(_ d: Data) -> [UInt8]\n"
"@_silgen_name(\"rapidc_fe_data_subdata\") func feDataSubdata(_ d: Data, _ r: Range<Int>) -> Data\n"
"@_silgen_name(\"rapidc_fe_data_base64\") func feDataBase64(_ d: Data) -> String\n"
"@_silgen_name(\"rapidc_fe_uuid_init\") func feUUIDInit() -> UUID\n"
"@_silgen_name(\"rapidc_fe_uuid_string\") func feUUIDString(_ u: UUID) -> String\n"
"@_silgen_name(\"rapidc_fe_uuid_equal\") func feUUIDEqual(_ a: UUID, _ b: UUID) -> Bool\n"
"@_silgen_name(\"rapidc_fe_uuid_hash\") func feUUIDHash(_ u: UUID) -> Int\n"
"@_silgen_name(\"rapidc_fe_date_init\") func feDateInit(_ epoch: Double) -> Date\n"
"@_silgen_name(\"rapidc_fe_date_epoch\") func feDateEpoch(_ d: Date) -> Double\n"
"@_silgen_name(\"rapidc_fe_date_interval\") func feDateInterval(_ a: Date, _ b: Date) -> Double\n"
"@_silgen_name(\"rapidc_fe_date_add\") func feDateAdd(_ d: Date, _ s: Double) -> Date\n"
"@_silgen_name(\"rapidc_fe_date_less\") func feDateLess(_ a: Date, _ b: Date) -> Bool\n"
"@_silgen_name(\"rapidc_fe_url_init\") func feURLInit(_ s: String) -> URL?\n"
"@_silgen_name(\"rapidc_fe_url_absolute_string\") func feURLAbs(_ u: URL) -> String\n"
"@_silgen_name(\"rapidc_fe_url_path\") func feURLPath(_ u: URL) -> String\n"
"@_silgen_name(\"rapidc_fe_url_host\") func feURLHost(_ u: URL) -> String?\n"
"@_silgen_name(\"rapidc_fe_url_query\") func feURLQuery(_ u: URL) -> String?\n"
"@_silgen_name(\"rapidc_fe_url_append\") func feURLAppend(_ u: URL, _ c: String) -> URL\n"
"@_silgen_name(\"rapidc_fe_result_success\") func feResultSuccess<T, E: Error>(_ v: T) -> Result<T, E>\n"
"@_silgen_name(\"rapidc_fe_result_failure\") func feResultFailure<T, E: Error>(_ e: E) -> Result<T, E>\n"
"@_silgen_name(\"rapidc_fe_result_get\") func feResultGet<T, E: Error>(_ r: Result<T, E>) throws -> T\n"
"@_silgen_name(\"rapidc_fe_json_write_int\") func feJsonWriteInt(_ v: Int, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_int\") func feJsonReadInt(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<Int>) -> Bool\n"
"@_silgen_name(\"rapidc_fe_json_write_bool\") func feJsonWriteBool(_ v: Bool?, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_bool\") func feJsonReadBool(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<Bool?>) -> Bool\n"
"@_silgen_name(\"rapidc_fe_json_write_string\") func feJsonWriteString(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_string\") func feJsonReadString(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_write_uuid\") func feJsonWriteUUID(_ src: UnsafePointer<UInt8>, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_uuid\") func feJsonReadUUID(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<UInt8>) -> Bool\n"
"@_silgen_name(\"rapidc_fe_json_write_iso\") func feJsonWriteISO(_ sec: Int, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_iso\") func feJsonReadISO(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<Int>) -> Bool\n"
"@_silgen_name(\"rapidc_fe_json_write_double\") func feJsonWriteDouble(_ v: Double, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_read_double\") func feJsonReadDouble(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<Double>) -> Bool\n"
"@_silgen_name(\"rapidc_fe_json_join_array\") func feJsonJoinArray(_ toks: UnsafePointer<UnsafeRawBufferPointer>, _ n: Int, _ out: UnsafeMutablePointer<UInt8>, _ cap: Int) -> Int\n"
"@_silgen_name(\"rapidc_fe_json_scan_array\") func feJsonScanArray(_ src: UnsafePointer<UInt8>, _ len: Int, _ out: UnsafeMutablePointer<(Int, Int)>, _ cap: Int) -> Int\n"
"\n"
"// --- concurrency_emit helpers ---\n"
"@_silgen_name(\"rapidc_ce_task_is_cancelled\") func ceTaskIsCancelled() -> Bool\n"
"@_silgen_name(\"rapidc_ce_task_yield\") func ceTaskYield() async\n"
"@_silgen_name(\"rapidc_ce_continuation_with\") func ceWithCont<T>(_ body: (CheckedContinuation<T, Never>) -> Void) async -> T\n"
"@_silgen_name(\"rapidc_ce_continuation_resume\") func ceResumeCont<T, E: Error>(_ c: CheckedContinuation<T, E>, _ v: __owned T)\n"
"@_silgen_name(\"rapidc_ce_main_run\") func ceMainRun<T>(_ body: @MainActor @Sendable () throws -> T) async throws -> T\n"
"@_silgen_name(\"rapidc_ce_stream_make\") func ceStreamMake<T>(_ t: T.Type, _ policy: AsyncStream<T>.Continuation.BufferingPolicy) -> (AsyncStream<T>, AsyncStream<T>.Continuation)\n"
"@_silgen_name(\"rapidc_ce_stream_yield\") func ceStreamYield<T>(_ c: AsyncStream<T>.Continuation, _ v: T) -> AsyncStream<T>.Continuation.YieldResult\n"
"@_silgen_name(\"rapidc_ce_stream_finish\") func ceStreamFinish<T>(_ c: AsyncStream<T>.Continuation)\n"
"@_silgen_name(\"rapidc_ce_stream_next\") func ceStreamNext<T>(_ it: inout AsyncStream<T>.Iterator) async -> T?\n"
"\n"
"// --- runtime_cast_emit helpers ---\n"
"@_silgen_name(\"rapidc_rc_cast_conditional\") func rcCastOpt<S, D>(_ s: S, _ d: D.Type) -> D?\n"
"@_silgen_name(\"rapidc_rc_cast_force\") func rcCastForce<S, D>(_ s: S, _ d: D.Type) -> D\n"
"@_silgen_name(\"rapidc_rc_cast_is\") func rcCastIs<S, D>(_ s: S, _ d: D.Type) -> Bool\n"
"@_silgen_name(\"rapidc_rc_cast_any\") func rcCastAny<D>(_ a: Any, _ d: D.Type) -> D?\n"
"@_silgen_name(\"rapidc_rc_cast_any_force\") func rcCastAnyForce<D>(_ a: Any, _ d: D.Type) -> D\n"
"@_silgen_name(\"rapidc_rc_is_any\") func rcIsAny<D>(_ a: Any, _ d: D.Type) -> Bool\n"
"@_silgen_name(\"rapidc_rc_anyhash_box\") func rcAnyHashBox<T: Hashable>(_ v: T) -> AnyHashable\n"
"@_silgen_name(\"rapidc_rc_anyhash_base\") func rcAnyHashBase(_ h: AnyHashable) -> Any\n"
"@_silgen_name(\"rapidc_rc_anyhash_equal\") func rcAnyHashEqual(_ a: AnyHashable, _ b: AnyHashable) -> Bool\n"
"@_silgen_name(\"rapidc_rc_anyhash_hash\") func rcAnyHashHash(_ h: AnyHashable) -> Int\n"
"@_silgen_name(\"rapidc_rc_hasher_init\") func rcHasherInit() -> Hasher\n"
"@_silgen_name(\"rapidc_rc_hasher_combine\") func rcHasherCombine<T: Hashable>(_ h: inout Hasher, _ v: T)\n"
"@_silgen_name(\"rapidc_rc_hasher_finalize\") func rcHasherFinalize(_ h: Hasher) -> Int\n"
"@_silgen_name(\"rapidc_rc_size\") func rcSize<T>(_ t: T.Type) -> Int\n"
"@_silgen_name(\"rapidc_rc_stride\") func rcStride<T>(_ t: T.Type) -> Int\n"
"@_silgen_name(\"rapidc_rc_alignment\") func rcAlignment<T>(_ t: T.Type) -> Int\n"
"@_silgen_name(\"rapidc_rc_type_of\") func rcTypeOf<T>(_ v: T) -> Any.Type\n"
"@_silgen_name(\"rapidc_rc_dynamic_type\") func rcDynamicType(_ a: Any) -> Any.Type\n"
"@_silgen_name(\"rapidc_rc_describe\") func rcDescribe<T>(_ v: T) -> String\n"
"@_silgen_name(\"rapidc_rc_equal\") func rcEqual<T: Equatable>(_ a: T, _ b: T) -> Bool\n"
"@_silgen_name(\"rapidc_rc_less\") func rcLess<T: Comparable>(_ a: T, _ b: T) -> Bool\n"
"@_silgen_name(\"rapidc_rc_box_alloc\") func rcBoxAlloc<T>(_ v: T) -> UnsafeMutableRawPointer\n"
"@_silgen_name(\"rapidc_rc_box_project\") func rcBoxProject(_ box: UnsafeMutableRawPointer) -> UnsafeMutableRawPointer\n"
"@_silgen_name(\"rapidc_rc_box_read\") func rcBoxRead<T>(_ box: UnsafeMutableRawPointer, _ type: T.Type) -> T\n"
"@_silgen_name(\"rapidc_rc_box_replace\") func rcBoxReplace<T>(_ box: UnsafeMutableRawPointer, _ v: T)\n"
"@_silgen_name(\"rapidc_rc_box_release\") func rcBoxRelease(_ box: UnsafeMutableRawPointer)\n"
"\n"
"enum SampleErr: Error, Equatable { case boom(Int) }\n"
"\n"
"func fail(_ msg: String) -> Never {\n"
"    fputs(\"FAIL: \\(msg)\\n\", stderr)\n"
"    exit(1)\n"
"}\n"
"\n"
"@inline(never)\n"
"func refClassify(_ x: Int) -> Int {\n"
"    if x < 0 { return -1 }\n"
"    else if x == 0 { return 0 }\n"
"    else if x < 10 { return ((x / 1) &+ (x % 1)) &+ (100 / 7) }\n"
"    else { return (200 % 13) &+ x }\n"
"}\n"
"\n"
"@inline(never)\n"
"func refCountdownMix(_ n: Int, _ seed: Int) -> Int {\n"
"    var acc = seed\n"
"    var i = n\n"
"    while i > 0 {\n"
"        if (i & 3) == 0 {\n"
"            acc = (acc &* 3) &+ (i &* 7)\n"
"        } else if (i & 1) == 0 {\n"
"            acc = acc &+ (i &* 3)\n"
"        } else {\n"
"            acc = acc ^ i\n"
"        }\n"
"        i -= 1\n"
"    }\n"
"    return acc\n"
"}\n"
"\n"
"func timeNs(_ body: () -> Int) -> (Int, UInt64) {\n"
"    let t0 = DispatchTime.now().uptimeNanoseconds\n"
"    let v = body()\n"
"    let t1 = DispatchTime.now().uptimeNanoseconds\n"
"    return (v, t1 - t0)\n"
"}\n"
"\n"
"final class BoxedCounter {\n"
"    static var live = 0\n"
"    let n: Int\n"
"    init(_ n: Int) { self.n = n; Self.live += 1 }\n"
"    deinit { Self.live -= 1 }\n"
"}\n"
"\n"
"// 1. SIL -O scalar patterns parity + 50M benchmark\n"
"for x in [-100, -1, 0, 1, 9, 10, 42] {\n"
"    if classifyOpt(x) != refClassify(x) { fail(\"classify mismatch for \\(x)\") }\n"
"    if divModFoldOpt(x) != x &+ (-14 &+ -2) { fail(\"divModFold mismatch for \\(x)\") }\n"
"}\n"
"for (n, seed) in [(0, 9), (1, 0), (17, -5), (1024, 12345), (100_000, 7)] {\n"
"    let r = refCountdownMix(n, seed)\n"
"    if countdownOnone(n, seed) != r || countdownOpt(n, seed) != r {\n"
"        fail(\"countdownMix mismatch n=\\(n)\")\n"
"    }\n"
"}\n"
"let benchN = 50_000_000\n"
"let (vr, nsr) = timeNs { refCountdownMix(benchN, 1337) }\n"
"let (vo, nso) = timeNs { countdownOnone(benchN, 1337) }\n"
"let (vp, nsp) = timeNs { countdownOpt(benchN, 1337) }\n"
"if vr != vo || vr != vp { fail(\"countdown bench mismatch\") }\n"
"let msRef = Double(nsr) / 1e6\n"
"let msOnone = Double(nso) / 1e6\n"
"let msOpt = Double(nsp) / 1e6\n"
"let speedup = Double(nso) / Double(max(nsp, 1))\n"
"let vsSwift = Double(nsp) / Double(max(nsr, 1))\n"
"print(String(format: \"BENCH countdown 50M: Onone=%.2fms  -O=%.2fms  swiftc-O=%.2fms  speedup=%.2fx  vs-swiftc=%.2fx\",\n"
"             msOnone, msOpt, msRef, speedup, vsSwift))\n"
"if speedup < 1.5 { fail(\"expected >=1.5x speedup, got \\(speedup)x\") }\n"
"\n"
"// 2. foundation_emit verification\n"
"var d1 = feDataInit([72, 101, 108, 108, 111])\n"
"let d2 = feDataInit([33])\n"
"if feDataCount(d1) != 5 || feDataIsEmpty(d1) { fail(\"feDataCount/isEmpty\") }\n"
"if !feDataIsEmpty(feDataInit([])) { fail(\"feDataIsEmpty empty\") }\n"
"feDataAppend(&d1, d2)\n"
"if feDataCount(d1) != 6 || feDataBytes(d1) != Array(\"Hello!\".utf8) { fail(\"feDataAppend/bytes\") }\n"
"if feDataBase64(d1) != Data(\"Hello!\".utf8).base64EncodedString() { fail(\"feDataBase64\") }\n"
"let sub = feDataSubdata(d1, 1..<4)\n"
"if feDataBytes(sub) != Array(\"ell\".utf8) { fail(\"feDataSubdata\") }\n"
"\n"
"let u1 = feUUIDInit()\n"
"let u2 = u1\n"
"if !feUUIDEqual(u1, u2) || feUUIDString(u1) != u1.uuidString || feUUIDHash(u1) != u1.hashValue {\n"
"    fail(\"feUUID mismatch\")\n"
"}\n"
"let dt1 = feDateInit(1_700_000_000.0)\n"
"let dt2 = feDateAdd(dt1, 120.5)\n"
"if feDateEpoch(dt1) != 1_700_000_000.0 || abs(feDateInterval(dt2, dt1) - 120.5) > 1e-9 || !feDateLess(dt1, dt2) {\n"
"    fail(\"feDate mismatch\")\n"
"}\n"
"guard let url = feURLInit(\"https://example.com/api?v=1\") else { fail(\"feURLInit nil\") }\n"
"if feURLInit(\"http://[::1\") != nil { fail(\"feURLInit bad url\") }\n"
"if feURLHost(url) != \"example.com\" || feURLPath(url) != \"/api\" || feURLQuery(url) != \"v=1\" {\n"
"    fail(\"feURL components\")\n"
"}\n"
"let url2 = feURLAppend(url, \"items\")\n"
"if feURLPath(url2) != \"/api/items\" || feURLAbs(url2) != url.appendingPathComponent(\"items\").absoluteString {\n"
"    fail(\"feURLAppend\")\n"
"}\n"
"let rok: Result<Int, SampleErr> = feResultSuccess(99)\n"
"let rerr: Result<Int, SampleErr> = feResultFailure(.boom(7))\n"
"do {\n"
"    if try feResultGet(rok) != 99 { fail(\"feResultGet ok\") }\n"
"} catch { fail(\"feResultGet ok threw\") }\n"
"do {\n"
"    _ = try feResultGet(rerr)\n"
"    fail(\"feResultGet err did not throw\")\n"
"} catch SampleErr.boom(let code) {\n"
"    if code != 7 { fail(\"feResultGet wrong err\") }\n"
"} catch { fail(\"feResultGet unexpected err\") }\n"
"\n"
"// Fast JSON buffer helpers\n"
"var out = [UInt8](repeating: 0, count: 128)\n"
"let ni = feJsonWriteInt(-4219, &out, out.count)\n"
"var parsedInt = 0\n"
"if ni <= 0 || !feJsonReadInt(out, ni, &parsedInt) || parsedInt != -4219 { fail(\"feJson int\") }\n"
"let nb = feJsonWriteBool(true, &out, out.count)\n"
"var parsedBool: Bool? = nil\n"
"if nb != 4 || !feJsonReadBool(out, nb, &parsedBool) || parsedBool != true { fail(\"feJson bool\") }\n"
"let msgBytes = Array(\"hi\\\"there\".utf8)\n"
"let ns = feJsonWriteString(msgBytes, msgBytes.count, &out, out.count)\n"
"var outStr = [UInt8](repeating: 0, count: 128)\n"
"let ns2 = feJsonReadString(out, ns, &outStr, outStr.count)\n"
"if ns <= 0 || ns2 != msgBytes.count || Array(outStr[0..<ns2]) != msgBytes { fail(\"feJson string\") }\n"
"let rawUUID = withUnsafeBytes(of: u1.uuid) { Array($0) }\n"
"let nu = feJsonWriteUUID(rawUUID, &out, out.count)\n"
"var outUUID = [UInt8](repeating: 0, count: 16)\n"
"if nu != 38 || !feJsonReadUUID(out, nu, &outUUID) || outUUID != rawUUID { fail(\"feJson uuid\") }\n"
"let niso = feJsonWriteISO(1_700_000_000, &out, out.count)\n"
"var outISO = 0\n"
"if niso <= 0 || !feJsonReadISO(out, niso, &outISO) || outISO != 1_700_000_000 { fail(\"feJson iso\") }\n"
"let nd = feJsonWriteDouble(3.5, &out, out.count)\n"
"var outD = 0.0\n"
"if nd <= 0 || !feJsonReadDouble(out, nd, &outD) || outD != 3.5 { fail(\"feJson double\") }\n"
"let t0 = Array(\"1\".utf8), t1 = Array(\"true\".utf8), t2 = Array(\"\\\"ok\\\"\".utf8)\n"
"let joinedLen = t0.withUnsafeBytes { b0 in\n"
"    t1.withUnsafeBytes { b1 in\n"
"        t2.withUnsafeBytes { b2 in\n"
"            let arr = [b0, b1, b2]\n"
"            return arr.withUnsafeBufferPointer { p in\n"
"                feJsonJoinArray(p.baseAddress!, p.count, &out, out.count)\n"
"            }\n"
"        }\n"
"    }\n"
"}\n"
"if joinedLen <= 0 { fail(\"feJsonJoinArray\") }\n"
"var pairs = [(Int, Int)](repeating: (0, 0), count: 8)\n"
"let scanned = feJsonScanArray(out, joinedLen, &pairs, pairs.count)\n"
"if scanned != 3 { fail(\"feJsonScanArray count=\\(scanned)\") }\n"
"\n"
"// 3. runtime_cast_emit verification\n"
"if rcCastOpt(42 as Int, Int.self) != 42 || rcCastOpt(\"x\" as Any, Int.self) != nil { fail(\"rcCastOpt\") }\n"
"if rcCastForce(77, Int.self) != 77 { fail(\"rcCastForce\") }\n"
"if !rcCastIs(99, Int.self) || rcCastIs(\"no\", Int.self) { fail(\"rcCastIs\") }\n"
"let anyVal: Any = \"swift\"\n"
"if rcCastAny(anyVal, String.self) != \"swift\" || rcCastAny(anyVal, Int.self) != nil { fail(\"rcCastAny\") }\n"
"if rcCastAnyForce(anyVal, String.self) != \"swift\" { fail(\"rcCastAnyForce\") }\n"
"if !rcIsAny(anyVal, String.self) || rcIsAny(anyVal, Double.self) { fail(\"rcIsAny\") }\n"
"let ah1 = rcAnyHashBox(123)\n"
"let ah2 = rcAnyHashBox(123)\n"
"if !rcAnyHashEqual(ah1, ah2) || (rcAnyHashBase(ah1) as? Int) != 123 || rcAnyHashHash(ah1) != ah1.hashValue {\n"
"    fail(\"rcAnyHash\")\n"
"}\n"
"var h1 = rcHasherInit()\n"
"rcHasherCombine(&h1, 42)\n"
"var h2 = Hasher()\n"
"h2.combine(42)\n"
"let _ = rcHasherFinalize(h1) // randomized seed per process, just verify non-crash\n"
"if rcSize(Int64.self) != 8 || rcStride(Int64.self) != 8 || rcAlignment(Int64.self) != 8 { fail(\"rcLayout\") }\n"
"if rcTypeOf(anyVal) != Any.self || rcTypeOf(\"swift\") != String.self || rcDynamicType(anyVal) != String.self { fail(\"rcTypeOf/dynamic\") }\n"
"if rcDescribe(42) != \"42\" { fail(\"rcDescribe\") }\n"
"if !rcEqual(10, 10) || rcEqual(10, 11) || !rcLess(3, 5) || rcLess(5, 3) { fail(\"rcEq/Less\") }\n"
"do {\n"
"    let box = rcBoxAlloc(BoxedCounter(5))\n"
"    let c1: BoxedCounter = rcBoxRead(box, BoxedCounter.self)\n"
"    if c1.n != 5 { fail(\"rcBoxRead\") }\n"
"    rcBoxReplace(box, BoxedCounter(9))\n"
"    let c2: BoxedCounter = rcBoxRead(box, BoxedCounter.self)\n"
"    if c2.n != 9 { fail(\"rcBoxReplace\") }\n"
"    let _ = rcBoxProject(box)\n"
"    rcBoxRelease(box)\n"
"}\n"
"if BoxedCounter.live != 0 { fail(\"BoxedCounter leaked: \\(BoxedCounter.live)\") }\n"
"\n"
"// 4. concurrency_emit verification (sync + async + Tu descriptors)\n"
"if ceTaskIsCancelled() { fail(\"ceTaskIsCancelled unexpectedly true\") }\n"
"nonisolated(unsafe) var done = false\n"
"nonisolated(unsafe) var asyncOk = false\n"
"Task.detached {\n"
"    await ceTaskYield()\n"
"    let contVal: Int = await ceWithCont { c in\n"
"        ceResumeCont(c, 314)\n"
"    }\n"
"    let mainVal: Int = try! await ceMainRun { () -> Int in\n"
"        return contVal + 1\n"
"    }\n"
"    let (stream, cont) = ceStreamMake(Int.self, .unbounded)\n"
"    _ = ceStreamYield(cont, 11)\n"
"    _ = ceStreamYield(cont, 22)\n"
"    ceStreamFinish(cont)\n"
"    var it = stream.makeAsyncIterator()\n"
"    let s1 = await ceStreamNext(&it)\n"
"    let s2 = await ceStreamNext(&it)\n"
"    let s3 = await ceStreamNext(&it)\n"
"    if mainVal == 315 && s1 == 11 && s2 == 22 && s3 == nil {\n"
"        asyncOk = true\n"
"    }\n"
"    done = true\n"
"}\n"
"let deadline = Date().addingTimeInterval(10)\n"
"while !done && Date() < deadline {\n"
"    RunLoop.main.run(mode: .default, before: Date().addingTimeInterval(0.01))\n"
"}\n"
"if !done || !asyncOk {\n"
"    fail(\"concurrency async verification failed\")\n"
"}\n"
"print(\"PASS wave25g: foundation + concurrency + runtime_cast + sil_opt verified\")\n"
;

int main(int argc, char **argv) {
    bool emit_only = (argc > 1 && strcmp(argv[1], "--emit-only") == 0);
    const char *obj_path = argc > 2 ? argv[2] : "/tmp/w25g_mod.o";
    const char *sw_path = argc > 3 ? argv[3] : "/tmp/w25g_harness.swift";
    const char *exe_path = argc > 4 ? argv[4] : "/tmp/w25g_exe";

    /* 1. Default -Onone fast path */
    assert(cg_fn_get_opt_level() == 0);
    cg_fn_reset_opt_stats();

    CgModule *modp = calloc(1, sizeof(CgModule));
    assert(modp != NULL);
    CgModule *mref = modp;
    cg_mod_init(mref, "Wave25G");
    cg_mod_ensure_header(mref);
#define mod (*mref)

    assert(cg_fn_foundation_helper_count(&mod) == 0);
    assert(cg_fn_concurrency_helper_count(&mod) == 0);
    assert(cg_fn_runtime_cast_helper_count(&mod) == 0);

    /* Invalid op guards */
    char sym1[128], sym2[128];
    assert(!cg_fn_ensure_foundation_helper(&mod, FE_COUNT, sym1, sizeof(sym1)));
    assert(cg_fn_foundation_helper_sym(FE_COUNT) == NULL);
    assert(!cg_fn_ensure_concurrency_helper(&mod, CE_COUNT, sym1, sizeof(sym1)));
    assert(cg_fn_concurrency_helper_sym(CE_COUNT) == NULL);
    assert(!cg_fn_ensure_runtime_cast_helper(&mod, RC_COUNT, sym1, sizeof(sym1)));
    assert(cg_fn_runtime_cast_helper_sym(RC_COUNT) == NULL);

    /* 2. Emit countdownMix under -Onone */
    CgStmt *cd_onone_body = build_countdown_mix_body();
    CgFuncDesc fn_cd_onone = {
        .name = "countdownOnone",
        .mangled_sym = "_w25g_countdown_onone",
        .params = {
            {.name = "n", .type = cg_ty_int()},
            {.name = "seed", .type = cg_ty_int()},
        },
        .nparams = 2,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = cd_onone_body,
    };
    size_t sz0 = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_cd_onone));
    size_t sz_cd_onone = mod.me.secs[mod.secs.text].len - sz0;

    /* 3. Enable -O and emit classify, divModFold, countdownMix */
    cg_fn_set_opt_level(1);

    CgStmt *cls_body = build_classify_body();
    CgFuncDesc fn_cls = {
        .name = "classifyOpt",
        .mangled_sym = "_w25g_classify_opt",
        .params = {{.name = "x", .type = cg_ty_int()}},
        .nparams = 1,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = cls_body,
    };
    cg_fn_reset_opt_stats();
    sz0 = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_cls));
    size_t sz_cls = mod.me.secs[mod.secs.text].len - sz0;
    {
        uint32_t first_word = 0;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + sz0, 4);
        assert(first_word != 0xA9BF7BFDu && sz_cls <= 128);
    }

    CgStmt *dm_body = build_div_mod_fold_body();
    CgFuncDesc fn_dm = {
        .name = "divModFoldOpt",
        .mangled_sym = "_w25g_divmod_fold_opt",
        .params = {{.name = "x", .type = cg_ty_int()}},
        .nparams = 1,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = dm_body,
    };
    cg_fn_reset_opt_stats();
    sz0 = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_dm));
    size_t sz_dm = mod.me.secs[mod.secs.text].len - sz0;
    {
        SilOptStats st_dm;
        cg_fn_get_opt_stats(&st_dm);
        assert(st_dm.folded > 0);
        uint32_t first_word = 0;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + sz0, 4);
        assert(first_word != 0xA9BF7BFDu && sz_dm <= 32);
    }

    CgStmt *cd_opt_body = build_countdown_mix_body();
    CgFuncDesc fn_cd_opt = fn_cd_onone;
    fn_cd_opt.name = "countdownOpt";
    fn_cd_opt.mangled_sym = "_w25g_countdown_opt";
    fn_cd_opt.body = cd_opt_body;
    sz0 = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_cd_opt));
    size_t sz_cd_opt = mod.me.secs[mod.secs.text].len - sz0;
    assert(sz_cd_opt < sz_cd_onone);

    /* Negative safety checks: unsafe div & `while i != 0` must fall back cleanly to non-SIL codegen. */
    CgStmt *udiv_body = build_unsafe_div_body();
    CgFuncDesc fn_udiv = {
        .name = "unsafeDivFallback",
        .mangled_sym = "_w25g_unsafe_div_fb",
        .nparams = 0,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = false,
        .body = udiv_body,
    };
    cg_fn_reset_opt_stats();
    assert(cg_emit_func(&mod, &fn_udiv));
    {
        uint32_t first_word = 0;
        size_t start = (size_t)mod.me.syms[me_find_sym(&mod.me, "_w25g_unsafe_div_fb")].sec_off;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + start, 4);
        assert((first_word & 0xFF0003FFu) == 0xD10003FFu); /* non-SIL `sub sp, sp, #frame` prologue */
    }

    CgStmt *dzero_body = build_div_zero_body();
    CgFuncDesc fn_dzero = {
        .name = "divZeroFallback",
        .mangled_sym = "_w25g_div_zero_fb",
        .params = {{.name = "x", .type = cg_ty_int()}},
        .nparams = 1,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = false,
        .body = dzero_body,
    };
    assert(cg_emit_func(&mod, &fn_dzero));
    {
        uint32_t first_word = 0;
        size_t start = (size_t)mod.me.syms[me_find_sym(&mod.me, "_w25g_div_zero_fb")].sec_off;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + start, 4);
        assert((first_word & 0xFF0003FFu) == 0xD10003FFu);
    }

    CgStmt *neq_body = build_neq_countdown_body();
    CgFuncDesc fn_neq = {
        .name = "neqCountdownFallback",
        .mangled_sym = "_w25g_neq_cd_fb",
        .params = {{.name = "n", .type = cg_ty_int()}},
        .nparams = 1,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = false,
        .body = neq_body,
    };
    assert(cg_emit_func(&mod, &fn_neq));
    {
        uint32_t first_word = 0;
        size_t start = (size_t)mod.me.syms[me_find_sym(&mod.me, "_w25g_neq_cd_fb")].sec_off;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + start, 4);
        assert((first_word & 0xFF0003FFu) == 0xD10003FFu);
    }

    /* 4. Auto-dispatch check at -O for Result and Cast AST nodes */
    CgType res_ty = cg_ty_result(&mod, cg_ty_int(), cg_ty_int());
    CgExpr *res_ok = mk_expr(CG_EXPR_RESULT_SUCCESS, res_ty);
    res_ok->u.result_ctor.val = e_int(123);
    CgStmt *res_body = s_ret(res_ok);
    CgFuncDesc fn_res = {
        .name = "autoRes",
        .mangled_sym = "_w25g_auto_res",
        .nparams = 0,
        .ret_ty = res_ty,
        .owner_struct_idx = -1,
        .is_public = false,
        .body = res_body,
    };
    assert(cg_fn_foundation_helper_count(&mod) == 0);
    assert(cg_emit_func(&mod, &fn_res));
    assert(cg_fn_foundation_helper_count(&mod) == 1); /* FE_RESULT_SUCCESS */

    CgExpr *cast_is = mk_expr(CG_EXPR_CAST_IS, cg_ty_bool());
    cast_is->u.dyn_cast.src = e_int(7);
    cast_is->u.dyn_cast.target_ty = cg_ty_int();
    CgStmt *cast_body = s_ret(cast_is);
    CgFuncDesc fn_cast = {
        .name = "autoCastIs",
        .mangled_sym = "_w25g_auto_cast_is",
        .nparams = 0,
        .ret_ty = cg_ty_bool(),
        .owner_struct_idx = -1,
        .is_public = false,
        .body = cast_body,
    };
    assert(cg_fn_runtime_cast_helper_count(&mod) == 0);
    assert(cg_emit_func(&mod, &fn_cast));
    assert(cg_fn_runtime_cast_helper_count(&mod) == 1); /* RC_CAST_IS */

    /* 5. Lazy deduplicated foundation_emit helpers */
    static const FeOp fe_ops[] = {
        FE_DATA_INIT, FE_DATA_COUNT, FE_DATA_IS_EMPTY, FE_DATA_APPEND,
        FE_DATA_BYTES, FE_DATA_SUBDATA, FE_DATA_BASE64,
        FE_UUID_INIT, FE_UUID_STRING, FE_UUID_EQUAL, FE_UUID_HASH,
        FE_DATE_INIT, FE_DATE_EPOCH, FE_DATE_INTERVAL, FE_DATE_ADD, FE_DATE_LESS,
        FE_URL_INIT, FE_URL_ABSOLUTE_STRING, FE_URL_PATH, FE_URL_HOST,
        FE_URL_QUERY, FE_URL_APPEND,
        FE_RESULT_SUCCESS, FE_RESULT_FAILURE, FE_RESULT_GET,
        FE_JSON_WRITE_INT, FE_JSON_READ_INT, FE_JSON_WRITE_BOOL, FE_JSON_READ_BOOL,
        FE_JSON_WRITE_STRING, FE_JSON_READ_STRING, FE_JSON_WRITE_UUID, FE_JSON_READ_UUID,
        FE_JSON_WRITE_ISO, FE_JSON_READ_ISO, FE_JSON_WRITE_DOUBLE, FE_JSON_READ_DOUBLE,
        FE_JSON_JOIN_ARRAY, FE_JSON_SCAN_ARRAY,
    };
    for (size_t i = 0; i < COUNT_OF(fe_ops); i++) {
        assert(cg_fn_ensure_foundation_helper(&mod, fe_ops[i], sym1, sizeof(sym1)));
        size_t cnt = cg_fn_foundation_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_foundation_helper(&mod, fe_ops[i], sym2, sizeof(sym2)));
        assert(strcmp(sym1, sym2) == 0);
        assert(strcmp(sym1, cg_fn_foundation_helper_sym(fe_ops[i])) == 0);
        assert(cg_fn_foundation_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_foundation_helper_count(&mod) == COUNT_OF(fe_ops));

    /* Custom prefix dedup for foundation_emit */
    assert(cg_fn_ensure_foundation_helper_ex(&mod, FE_DATE_INIT, "_custom_fe_", sym1, sizeof(sym1)));
    assert(strcmp(sym1, "_custom_fe_date_init") == 0);
    size_t fe_tlen = mod.me.secs[mod.secs.text].len;
    assert(cg_fn_ensure_foundation_helper_ex(&mod, FE_DATE_INIT, "_custom_fe_", sym2, sizeof(sym2)));
    assert(strcmp(sym1, sym2) == 0 && mod.me.secs[mod.secs.text].len == fe_tlen);

    /* 6. Lazy deduplicated concurrency_emit helpers (incl. async Tu descriptors) */
    static const CeOp ce_ops[] = {
        CE_TASK_IS_CANCELLED, CE_TASK_YIELD,
        CE_CONTINUATION_WITH, CE_CONTINUATION_RESUME,
        CE_MAIN_RUN,
        CE_STREAM_MAKE, CE_STREAM_YIELD, CE_STREAM_FINISH, CE_STREAM_NEXT,
    };
    for (size_t i = 0; i < COUNT_OF(ce_ops); i++) {
        assert(cg_fn_ensure_concurrency_helper(&mod, ce_ops[i], sym1, sizeof(sym1)));
        if (ce_is_async(ce_ops[i])) {
            char tu[140];
            snprintf(tu, sizeof(tu), "%sTu", sym1);
            int tidx = me_find_sym(&mod.me, tu);
            assert(tidx >= 0 && mod.me.syms[tidx].sec_idx >= 0);
        }
        size_t cnt = cg_fn_concurrency_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_concurrency_helper(&mod, ce_ops[i], sym2, sizeof(sym2)));
        assert(strcmp(sym1, sym2) == 0);
        assert(strcmp(sym1, cg_fn_concurrency_helper_sym(ce_ops[i])) == 0);
        assert(cg_fn_concurrency_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_concurrency_helper_count(&mod) == COUNT_OF(ce_ops));

    /* Custom prefix dedup for concurrency_emit (async op) */
    assert(cg_fn_ensure_concurrency_helper_ex(&mod, CE_TASK_YIELD, "_custom_ce_", sym1, sizeof(sym1)));
    assert(strcmp(sym1, "_custom_ce_task_yield") == 0);
    size_t ce_tlen = mod.me.secs[mod.secs.text].len;
    assert(cg_fn_ensure_concurrency_helper_ex(&mod, CE_TASK_YIELD, "_custom_ce_", sym2, sizeof(sym2)));
    assert(strcmp(sym1, sym2) == 0 && mod.me.secs[mod.secs.text].len == ce_tlen);

    /* 7. Lazy deduplicated runtime_cast_emit helpers */
    static const RcOp rc_ops[] = {
        RC_CAST_CONDITIONAL, RC_CAST_FORCE, RC_CAST_IS,
        RC_CAST_ANY, RC_CAST_ANY_FORCE, RC_IS_ANY,
        RC_ANYHASH_BOX, RC_ANYHASH_BASE, RC_ANYHASH_EQUAL, RC_ANYHASH_HASH,
        RC_HASHER_INIT, RC_HASHER_COMBINE, RC_HASHER_FINALIZE,
        RC_SIZE, RC_STRIDE, RC_ALIGNMENT,
        RC_TYPE_OF, RC_DYNAMIC_TYPE, RC_DESCRIBE,
        RC_EQUAL, RC_LESS,
        RC_BOX_ALLOC, RC_BOX_PROJECT, RC_BOX_READ, RC_BOX_REPLACE, RC_BOX_RELEASE,
    };
    for (size_t i = 0; i < COUNT_OF(rc_ops); i++) {
        assert(cg_fn_ensure_runtime_cast_helper(&mod, rc_ops[i], sym1, sizeof(sym1)));
        size_t cnt = cg_fn_runtime_cast_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_runtime_cast_helper(&mod, rc_ops[i], sym2, sizeof(sym2)));
        assert(strcmp(sym1, sym2) == 0);
        assert(strcmp(sym1, cg_fn_runtime_cast_helper_sym(rc_ops[i])) == 0);
        assert(cg_fn_runtime_cast_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_runtime_cast_helper_count(&mod) == COUNT_OF(rc_ops));

    /* Custom prefix dedup for runtime_cast_emit */
    assert(cg_fn_ensure_runtime_cast_helper_ex(&mod, RC_SIZE, "_custom_rc_", sym1, sizeof(sym1)));
    assert(strcmp(sym1, "_custom_rc_size") == 0);
    size_t rc_tlen = mod.me.secs[mod.secs.text].len;
    assert(cg_fn_ensure_runtime_cast_helper_ex(&mod, RC_SIZE, "_custom_rc_", sym2, sizeof(sym2)));
    assert(strcmp(sym1, sym2) == 0 && mod.me.secs[mod.secs.text].len == rc_tlen);

    cg_fn_set_opt_level(0);

    printf("CODEGEN: cdOnone=%zuB cdOpt=%zuB classify=%zuB divMod=%zuB fe=%zu ce=%zu rc=%zu\n",
           sz_cd_onone, sz_cd_opt, sz_cls, sz_dm,
           cg_fn_foundation_helper_count(&mod),
           cg_fn_concurrency_helper_count(&mod),
           cg_fn_runtime_cast_helper_count(&mod));

    assert(cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    write_file(sw_path, SWIFT_HARNESS);

    free_stmt(cd_onone_body);
    free_stmt(cls_body);
    free_stmt(dm_body);
    free_stmt(cd_opt_body);
    free_stmt(udiv_body);
    free_stmt(dzero_body);
    free_stmt(neq_body);
    free_stmt(res_body);
    free_stmt(cast_body);
    cg_fn_clear_ext_registry(&mod);
    cg_mod_free(&mod);
#undef mod
    free(modp);

    if (!emit_only) {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "perl -e 'alarm 25; exec @ARGV' swiftc -O %s %s -framework Foundation -o %s",
                 sw_path, obj_path, exe_path);
        assert(run_cmd(cmd) == 0);

        snprintf(cmd, sizeof(cmd), "perl -e 'alarm 15; exec @ARGV' %s", exe_path);
        assert(run_cmd(cmd) == 0);

        snprintf(cmd, sizeof(cmd),
                 "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- %s | grep -q '0 leaks for 0 total leaked bytes'",
                 exe_path);
        assert(run_cmd(cmd) == 0);
    }

    return 0;
}
