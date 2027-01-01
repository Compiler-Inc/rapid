/*
 * test_wave24c.c -- Wave-24C end-to-end verification for sil_opt + stdlib_emit
 *                   wired into codegen_fn.{h,c}.
 *
 * Verifies:
 *   1. Default -Onone fast path leaves opt_level == 0 and opt_stats zeroed.
 *   2. -O automatic CgFuncDesc -> SilFunction -> sil_optimize -> sil_lower_arm64
 *      -> sil_optimize_arm64 pipeline:
 *        - integer while loop & for-range loop with nested branch
 *        - constant folding, copy prop, CSE, dead code, leaf frame elimination
 *        - bit-exact parity vs -Onone and real swiftc 6.4.4 -O
 *        - real wall-clock speedup on 50M-iteration integer loop
 *   3. cg_fn_emit_sil_func:
 *        - ARC retain/release pair elision on nonescaping borrowed SIL_PTR
 *        - negative tests: escaping param & call barrier preserve retain/release
 *        - inlining of small pure callee (zero BL relocs)
 *        - real Swift class lifecycle + 0 leaked bytes
 *   4. Lazy deduplicated stdlib_emit dispatch via cg_fn_ensure_stdlib_helper:
 *        - per-MeBuilder symbol dedup & invalid-op rejection & custom prefix
 *        - 16 explicit SeOp helpers + auto-dispatched SE_STRING_CONTAINS &
 *          SE_NUMBER_PARSE_INT from cg_emit_func at -O (17 unique SeOp total)
 *        - linked & executed natively via swiftc 6.4.4 -O harness with parity
 *          against real Swift stdlib + Foundation + 0 leaked bytes.
 */
#include "codegen_fn.h"

#include <assert.h>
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

static CgExpr *e_str(const char *s) {
    CgExpr *e = mk_expr(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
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
    case CG_EXPR_STR_CONTAINS:
        free_expr(e->u.str_binop.str);
        free_expr(e->u.str_binop.arg);
        break;
    case CG_EXPR_INT_FROM_STR:
        free_expr(e->u.str_operand);
        break;
    case CG_EXPR_COALESCE:
        free_expr(e->u.coalesce.opt);
        free_expr(e->u.coalesce.fallback);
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
    case CG_STMT_FOR_RANGE:
        free_expr(s->u.for_range.start);
        free_expr(s->u.for_range.end);
        free_stmt(s->u.for_range.body);
        break;
    default:
        break;
    }
    free(s);
}

/* Build:
 * func sumLoop(n: Int, seed: Int) -> Int {
 *     var acc = seed
 *     var i = 0
 *     while i < n {
 *         acc = (acc &* 3) &+ (i &^ (acc & 7))
 *         i = i &+ 1
 *     }
 *     return acc
 * }
 */
static CgStmt *build_sum_loop_body(void) {
    CgStmt *wbody_items[] = {
        s_assign("acc",
                 e_bin(CG_OP_WRAP_ADD,
                       e_bin(CG_OP_WRAP_MUL, e_var("acc", cg_ty_int()), e_int(3), cg_ty_int()),
                       e_bin(CG_OP_BXOR,
                             e_var("i", cg_ty_int()),
                             e_bin(CG_OP_BAND, e_var("acc", cg_ty_int()), e_int(7), cg_ty_int()),
                             cg_ty_int()),
                       cg_ty_int())),
        s_comp("i", CG_OP_WRAP_ADD, e_int(1)),
    };
    CgStmt *ws = mk_stmt(CG_STMT_WHILE);
    ws->u.while_stmt.cond = e_bin(CG_OP_LT, e_var("i", cg_ty_int()), e_var("n", cg_ty_int()), cg_ty_bool());
    ws->u.while_stmt.body = s_block(wbody_items, 2);

    CgStmt *items[] = {
        s_var("acc", cg_ty_int(), e_var("seed", cg_ty_int()), true),
        s_var("i", cg_ty_int(), e_int(0), true),
        ws,
        s_ret(e_var("acc", cg_ty_int())),
    };
    return s_block(items, 4);
}

/* Build:
 * func branchyFor(n: Int, seed: Int) -> Int {
 *     var acc = seed
 *     for i in 0..<n {
 *         if (i & 1) == 0 {
 *             acc = acc &+ (i &* 5)
 *         } else {
 *             acc = acc &- i
 *         }
 *     }
 *     return acc
 * }
 */
static CgStmt *build_branchy_for_body(void) {
    CgStmt *ifs = mk_stmt(CG_STMT_IF);
    ifs->u.if_stmt.cond = e_bin(CG_OP_EQ,
                                e_bin(CG_OP_BAND, e_var("i", cg_ty_int()), e_int(1), cg_ty_int()),
                                e_int(0),
                                cg_ty_bool());
    ifs->u.if_stmt.then_br = s_comp("acc", CG_OP_WRAP_ADD,
                                    e_bin(CG_OP_WRAP_MUL, e_var("i", cg_ty_int()), e_int(5), cg_ty_int()));
    ifs->u.if_stmt.else_br = s_comp("acc", CG_OP_WRAP_SUB, e_var("i", cg_ty_int()));

    CgStmt *fs = mk_stmt(CG_STMT_FOR_RANGE);
    fs->u.for_range.iter_name = "i";
    fs->u.for_range.start = e_int(0);
    fs->u.for_range.end = e_var("n", cg_ty_int());
    fs->u.for_range.inclusive = false;
    fs->u.for_range.body = ifs;

    CgStmt *items[] = {
        s_var("acc", cg_ty_int(), e_var("seed", cg_ty_int()), true),
        fs,
        s_ret(e_var("acc", cg_ty_int())),
    };
    return s_block(items, 3);
}

/* Build leaf function with constant folding, CSE, dead code:
 * func foldLeaf(x: Int, y: Int) -> Int {
 *     let c = (10 &+ 20) &* 2
 *     let a = (x &+ y) &+ c
 *     let b = (x &+ y) &+ c
 *     let dead = x &^ y
 *     return a &+ b
 * }
 */
static CgStmt *build_fold_leaf_body(void) {
    CgStmt *items[] = {
        s_var("c", cg_ty_int(),
              e_bin(CG_OP_WRAP_MUL,
                    e_bin(CG_OP_WRAP_ADD, e_int(10), e_int(20), cg_ty_int()),
                    e_int(2),
                    cg_ty_int()),
              false),
        s_var("a", cg_ty_int(),
              e_bin(CG_OP_WRAP_ADD,
                    e_bin(CG_OP_WRAP_ADD, e_var("x", cg_ty_int()), e_var("y", cg_ty_int()), cg_ty_int()),
                    e_var("c", cg_ty_int()),
                    cg_ty_int()),
              false),
        s_var("b", cg_ty_int(),
              e_bin(CG_OP_WRAP_ADD,
                    e_bin(CG_OP_WRAP_ADD, e_var("x", cg_ty_int()), e_var("y", cg_ty_int()), cg_ty_int()),
                    e_var("c", cg_ty_int()),
                    cg_ty_int()),
              false),
        s_var("dead", cg_ty_int(),
              e_bin(CG_OP_BXOR, e_var("x", cg_ty_int()), e_var("y", cg_ty_int()), cg_ty_int()),
              false),
        s_ret(e_bin(CG_OP_WRAP_ADD, e_var("a", cg_ty_int()), e_var("b", cg_ty_int()), cg_ty_int())),
    };
    return s_block(items, 5);
}

static size_t count_relocs_since(const MeBuilder *m, int text_sec, size_t start_nrels,
                                 const char *target_sym) {
    const MeSec *s = &m->secs[text_sec];
    size_t count = 0;
    for (size_t i = start_nrels; i < s->nrels; i++) {
        if (!s->rels[i].r_extern) continue;
        const char *name = m->syms[s->rels[i].r_symbolnum].name;
        if (!target_sym || strcmp(name, target_sym) == 0) count++;
    }
    return count;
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
"@_silgen_name(\"w24c_sum_onone\") func sumOnone(_ n: Int, _ seed: Int) -> Int\n"
"@_silgen_name(\"w24c_sum_opt\") func sumOpt(_ n: Int, _ seed: Int) -> Int\n"
"@_silgen_name(\"w24c_branchy_opt\") func branchyOpt(_ n: Int, _ seed: Int) -> Int\n"
"@_silgen_name(\"w24c_fold_leaf\") func foldLeaf(_ x: Int, _ y: Int) -> Int\n"
"@_silgen_name(\"w24c_arc_elided\") func arcElided(_ obj: AnyObject)\n"
"@_silgen_name(\"w24c_arc_escaping\") func arcEscaping(_ obj: AnyObject)\n"
"@_silgen_name(\"w24c_arc_barrier\") func arcBarrier(_ obj: AnyObject)\n"
"@_silgen_name(\"w24c_sil_inline\") func silInline(_ a: Int, _ b: Int) -> Int\n"
"@_silgen_name(\"w24c_str_contains_opt\") func strContainsOpt() -> Bool\n"
"@_silgen_name(\"w24c_int_parse_opt\") func intParseOpt() -> Int\n"
"\n"
"var gBarrierCalls = 0\n"
"@_cdecl(\"w24c_barrier_hook\")\n"
"public func barrierHook() -> Int {\n"
"    gBarrierCalls += 1\n"
"    return gBarrierCalls\n"
"}\n"
"\n"
"// 16 native arm64 stdlib_emit helpers dispatched via cg_fn_ensure_stdlib_helper\n"
"@_silgen_name(\"rapidc_se_array_map\") func seMap(_ a: [Int], _ f: @convention(thin) (Int) -> Int, _ ctx: UnsafeRawPointer?) -> [Int]\n"
"@_silgen_name(\"rapidc_se_array_filter\") func seFilter(_ a: [Int], _ f: @convention(thin) (Int) -> Bool, _ ctx: UnsafeRawPointer?) -> [Int]\n"
"@_silgen_name(\"rapidc_se_array_compact_map\") func seCompactMap(_ a: [Int], _ f: @convention(thin) (Int) -> Int?, _ ctx: UnsafeRawPointer?) -> [Int]\n"
"@_silgen_name(\"rapidc_se_array_reduce\") func seReduce(_ a: [Int], _ initVal: Int, _ f: @convention(thin) (Int, Int) -> Int, _ ctx: UnsafeRawPointer?) -> Int\n"
"@_silgen_name(\"rapidc_se_array_sorted\") func seSorted(_ a: [Int], _ f: @convention(thin) (Int, Int) -> Bool, _ ctx: UnsafeRawPointer?) -> [Int]\n"
"@_silgen_name(\"rapidc_se_array_contains\") func seContains(_ a: [Int], _ f: @convention(thin) (Int) -> Bool, _ ctx: UnsafeRawPointer?) -> Bool\n"
"@_silgen_name(\"rapidc_se_array_first\") func seFirst(_ a: [Int], _ f: @convention(thin) (Int) -> Bool, _ ctx: UnsafeRawPointer?) -> Int?\n"
"@_silgen_name(\"rapidc_se_string_joined\") func seJoined(_ a: [String], _ sep: String) -> String\n"
"@_silgen_name(\"rapidc_se_string_uppercased\") func seUpper(_ s: String) -> String\n"
"@_silgen_name(\"rapidc_se_string_lowercased\") func seLower(_ s: String) -> String\n"
"@_silgen_name(\"rapidc_se_string_split\") func seSplit(_ s: String, _ sep: Character) -> [Substring]\n"
"@_silgen_name(\"rapidc_se_string_trimmed\") func seTrim(_ s: String) -> String\n"
"@_silgen_name(\"rapidc_se_number_parse_int\") func seParseInt(_ s: String) -> Int?\n"
"@_silgen_name(\"rapidc_se_number_parse_double\") func seParseDouble(_ s: String) -> Double?\n"
"@_silgen_name(\"rapidc_se_range_clamp\") func seClamp(_ x: Int, _ lo: Int, _ hi: Int) -> Int\n"
"@_silgen_name(\"rapidc_se_range_stride\") func seStride(_ from: Int, _ to: Int, _ by: Int) -> [Int]\n"
"\n"
"@inline(never)\n"
"func refSumLoop(_ n: Int, _ seed: Int) -> Int {\n"
"    var acc = seed\n"
"    var i = 0\n"
"    while i < n {\n"
"        acc = (acc &* 3) &+ (i ^ (acc & 7))\n"
"        i &+= 1\n"
"    }\n"
"    return acc\n"
"}\n"
"\n"
"@inline(never)\n"
"func refBranchyFor(_ n: Int, _ seed: Int) -> Int {\n"
"    var acc = seed\n"
"    for i in 0..<n {\n"
"        if (i & 1) == 0 {\n"
"            acc = acc &+ (i &* 5)\n"
"        } else {\n"
"            acc = acc &- i\n"
"        }\n"
"    }\n"
"    return acc\n"
"}\n"
"\n"
"final class TrackedObj {\n"
"    static var liveCount = 0\n"
"    let id: Int\n"
"    init(_ id: Int) { self.id = id; Self.liveCount += 1 }\n"
"    deinit { Self.liveCount -= 1 }\n"
"}\n"
"\n"
"func timeNs(_ body: () -> Int) -> (Int, UInt64) {\n"
"    let t0 = DispatchTime.now().uptimeNanoseconds\n"
"    let v = body()\n"
"    let t1 = DispatchTime.now().uptimeNanoseconds\n"
"    return (v, t1 - t0)\n"
"}\n"
"\n"
"func fail(_ msg: String) -> Never {\n"
"    fputs(\"FAIL: \\(msg)\\n\", stderr)\n"
"    exit(1)\n"
"}\n"
"\n"
"// 1. Parity across edge cases\n"
"let testCases: [(Int, Int)] = [(0, 42), (1, 0), (17, -9), (1000, 12345), (100_000, Int.max)]\n"
"for (n, seed) in testCases {\n"
"    let r = refSumLoop(n, seed)\n"
"    let a = sumOnone(n, seed)\n"
"    let b = sumOpt(n, seed)\n"
"    if a != r || b != r { fail(\"sumLoop mismatch n=\\(n) seed=\\(seed): ref=\\(r) onone=\\(a) opt=\\(b)\") }\n"
"    let br = refBranchyFor(n, seed)\n"
"    let bo = branchyOpt(n, seed)\n"
"    if bo != br { fail(\"branchyFor mismatch n=\\(n) seed=\\(seed): ref=\\(br) opt=\\(bo)\") }\n"
"}\n"
"if foldLeaf(5, 7) != 144 { fail(\"foldLeaf(5,7) != 144\") }\n"
"if foldLeaf(-100, 40) != 0 { fail(\"foldLeaf(-100,40) != 0\") }\n"
"if silInline(9, 5) != 17 { fail(\"silInline(9,5) != 17\") }\n"
"if !strContainsOpt() { fail(\"strContainsOpt returned false\") }\n"
"if intParseOpt() != 427 { fail(\"intParseOpt != 427\") }\n"
"\n"
"// 2. Speedup benchmark on 50M-iteration integer loop\n"
"let benchN = 50_000_000\n"
"let benchSeed = 1337\n"
"let (vRef, nsRef) = timeNs { refSumLoop(benchN, benchSeed) }\n"
"let (vOnone, nsOnone) = timeNs { sumOnone(benchN, benchSeed) }\n"
"let (vOpt, nsOpt) = timeNs { sumOpt(benchN, benchSeed) }\n"
"if vRef != vOnone || vRef != vOpt { fail(\"bench mismatch: ref=\\(vRef) onone=\\(vOnone) opt=\\(vOpt)\") }\n"
"let msRef = Double(nsRef) / 1e6\n"
"let msOnone = Double(nsOnone) / 1e6\n"
"let msOpt = Double(nsOpt) / 1e6\n"
"let speedup = Double(nsOnone) / Double(max(nsOpt, 1))\n"
"let ratioVsSwift = Double(nsOpt) / Double(max(nsRef, 1))\n"
"print(String(format: \"BENCH 50M: Onone=%.2fms  -O=%.2fms  swiftc-O=%.2fms  speedup=%.2fx  vs-swiftc=%.2fx\",\n"
"             msOnone, msOpt, msRef, speedup, ratioVsSwift))\n"
"if speedup < 1.5 { fail(\"expected >=1.5x speedup over -Onone, got \\(speedup)x\") }\n"
"\n"
"// 3. ARC lifecycle checks (elided, escaping, barrier)\n"
"do {\n"
"    let obj = TrackedObj(7)\n"
"    for _ in 0..<100 {\n"
"        arcElided(obj)\n"
"        arcEscaping(obj)\n"
"        arcBarrier(obj)\n"
"    }\n"
"    if TrackedObj.liveCount != 1 { fail(\"liveCount=\\(TrackedObj.liveCount) while alive\") }\n"
"    if gBarrierCalls != 100 { fail(\"barrierCalls=\\(gBarrierCalls)\") }\n"
"}\n"
"if TrackedObj.liveCount != 0 { fail(\"liveCount=\\(TrackedObj.liveCount) after scope\") }\n"
"\n"
"// 4. All 16 explicit SeOp native arm64 stdlib helpers\n"
"let nums = [5, -2, 8, 1, 4, 8, 3]\n"
"let mapped = seMap(nums, { x in x &* 2 &+ 1 }, nil)\n"
"if mapped != nums.map({ $0 &* 2 &+ 1 }) { fail(\"seMap mismatch: \\(mapped)\") }\n"
"let filtered = seFilter(nums, { x in x >= 3 }, nil)\n"
"if filtered != nums.filter({ $0 >= 3 }) { fail(\"seFilter mismatch: \\(filtered)\") }\n"
"let compacted = seCompactMap(nums, { x in x > 0 ? x * 10 : nil }, nil)\n"
"if compacted != nums.compactMap({ $0 > 0 ? $0 * 10 : nil }) { fail(\"seCompactMap mismatch: \\(compacted)\") }\n"
"let reduced = seReduce(nums, 100, { acc, x in acc &+ x }, nil)\n"
"if reduced != nums.reduce(100, &+) { fail(\"seReduce mismatch: \\(reduced)\") }\n"
"let sorted = seSorted(nums, { a, b in a < b }, nil)\n"
"if sorted != nums.sorted() { fail(\"seSorted mismatch: \\(sorted)\") }\n"
"if !seContains(nums, { x in x == 8 }, nil) || seContains(nums, { x in x == 99 }, nil) { fail(\"seContains mismatch\") }\n"
"if seFirst(nums, { x in x == 8 }, nil) != 8 || seFirst(nums, { x in x == 99 }, nil) != nil { fail(\"seFirst mismatch\") }\n"
"let words = [\"alpha\", \"beta\", \"gamma\"]\n"
"if seJoined(words, \", \") != words.joined(separator: \", \") { fail(\"seJoined mismatch\") }\n"
"if seUpper(\"café hello\") != \"café hello\".uppercased() { fail(\"seUpper mismatch\") }\n"
"if seLower(\"CAFÉ WORLD\") != \"CAFÉ WORLD\".lowercased() { fail(\"seLower mismatch\") }\n"
"let parts = seSplit(\"a,b,,c\", \",\")\n"
"if parts != \"a,b,,c\".split(separator: \",\") { fail(\"seSplit mismatch: \\(parts)\") }\n"
"if seTrim(\"  \\t hello world \\n  \") != \"  \\t hello world \\n  \".trimmingCharacters(in: .whitespacesAndNewlines) { fail(\"seTrim mismatch\") }\n"
"if seParseInt(\"-98765\") != Int(\"-98765\") || seParseInt(\"nope\") != nil { fail(\"seParseInt mismatch\") }\n"
"if seParseDouble(\"3.25\") != Double(\"3.25\") || seParseDouble(\"xyz\") != nil { fail(\"seParseDouble mismatch\") }\n"
"if seClamp(-5, 0, 10) != 0 || seClamp(5, 0, 10) != 5 || seClamp(20, 0, 10) != 10 { fail(\"seClamp mismatch\") }\n"
"let strided = seStride(10, 0, -3)\n"
"if strided != Array(stride(from: 10, to: 0, by: -3)) { fail(\"seStride mismatch: \\(strided)\") }\n"
"print(\"PASS wave24c: parity + speedup + ARC elision + 17 SeOp helpers verified\")\n"
;

int main(int argc, char **argv) {
    bool emit_only = (argc > 1 && strcmp(argv[1], "--emit-only") == 0);
    const char *obj_path = argc > 2 ? argv[2] : "/tmp/w24c_mod.o";
    const char *sw_path = argc > 3 ? argv[3] : "/tmp/w24c_harness.swift";
    const char *exe_path = argc > 4 ? argv[4] : "/tmp/w24c_exe";

    /* 1. Default opt level must be 0 (-Onone) */
    assert(cg_fn_get_opt_level() == 0);
    cg_fn_reset_opt_stats();

    CgModule *modp = calloc(1, sizeof(CgModule));
    assert(modp != NULL);
    CgModule *mref = modp;
    cg_mod_init(mref, "Wave24C");
    cg_mod_ensure_header(mref);
#define mod (*mref)

    /* 2. Emit sumLoop under -Onone (default fast path) */
    CgStmt *sum_body_onone = build_sum_loop_body();
    CgFuncDesc fn_onone = {
        .name = "sumOnone",
        .mangled_sym = "_w24c_sum_onone",
        .params = {
            {.name = "n", .type = cg_ty_int()},
            {.name = "seed", .type = cg_ty_int()},
        },
        .nparams = 2,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = sum_body_onone,
    };
    assert(cg_fn_is_sil_eligible(&fn_onone));
    size_t sz_before = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_onone));
    size_t sz_onone = mod.me.secs[mod.secs.text].len - sz_before;

    SilOptStats st_onone;
    cg_fn_get_opt_stats(&st_onone);
    assert(st_onone.folded == 0 && st_onone.copies == 0 && st_onone.dead == 0 &&
           st_onone.arc_pairs == 0 && st_onone.frames_removed == 0);

    /* 3. Enable -O and emit sumLoop, branchyFor, foldLeaf */
    cg_fn_set_opt_level(1);
    assert(cg_fn_get_opt_level() == 1);

    CgStmt *sum_body_opt = build_sum_loop_body();
    CgFuncDesc fn_opt = fn_onone;
    fn_opt.name = "sumOpt";
    fn_opt.mangled_sym = "_w24c_sum_opt";
    fn_opt.body = sum_body_opt;
    sz_before = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_opt));
    size_t sz_opt = mod.me.secs[mod.secs.text].len - sz_before;
    assert(sz_opt < sz_onone);

    CgStmt *branchy_body = build_branchy_for_body();
    CgFuncDesc fn_branchy = {
        .name = "branchyOpt",
        .mangled_sym = "_w24c_branchy_opt",
        .params = {
            {.name = "n", .type = cg_ty_int()},
            {.name = "seed", .type = cg_ty_int()},
        },
        .nparams = 2,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = branchy_body,
    };
    assert(cg_emit_func(&mod, &fn_branchy));

    CgStmt *fold_body = build_fold_leaf_body();
    CgFuncDesc fn_fold = {
        .name = "foldLeaf",
        .mangled_sym = "_w24c_fold_leaf",
        .params = {
            {.name = "x", .type = cg_ty_int()},
            {.name = "y", .type = cg_ty_int()},
        },
        .nparams = 2,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = fold_body,
    };
    cg_fn_reset_opt_stats();
    size_t fold_start = mod.me.secs[mod.secs.text].len;
    assert(cg_emit_func(&mod, &fn_fold));
    size_t fold_sz = mod.me.secs[mod.secs.text].len - fold_start;
    SilOptStats st_fold;
    cg_fn_get_opt_stats(&st_fold);
    assert(st_fold.folded > 0);
    assert(st_fold.commoned > 0);
    assert(st_fold.dead > 0);
    /* sil_lower_arm64 omits the frame altogether for pure register leaves (or ph_leaf strips it). */
    {
        uint32_t first_word = 0;
        memcpy(&first_word, mod.me.secs[mod.secs.text].data + fold_start, 4);
        assert(first_word != 0xA9BF7BFDu && fold_sz <= 32);
    }

    /* 4. Auto-dispatched stdlib helpers inside cg_emit_func at -O */
    CgExpr *contains_expr = mk_expr(CG_EXPR_STR_CONTAINS, cg_ty_bool());
    contains_expr->u.str_binop.str = e_str("swift-arm64-rapidc");
    contains_expr->u.str_binop.arg = e_str("arm64");
    CgStmt *contains_body = s_ret(contains_expr);
    CgFuncDesc fn_str_contains = {
        .name = "strContainsOpt",
        .mangled_sym = "_w24c_str_contains_opt",
        .nparams = 0,
        .ret_ty = cg_ty_bool(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = contains_body,
    };
    assert(cg_fn_stdlib_helper_count(&mod) == 0);
    assert(cg_emit_func(&mod, &fn_str_contains));
    assert(cg_fn_stdlib_helper_count(&mod) == 1);

    CgExpr *parse_expr = mk_expr(CG_EXPR_INT_FROM_STR, cg_ty_optional(cg_ty_int()));
    parse_expr->u.str_operand = e_str("427");
    CgExpr *coal = mk_expr(CG_EXPR_COALESCE, cg_ty_int());
    coal->u.coalesce.opt = parse_expr;
    coal->u.coalesce.fallback = e_int(-1);
    CgStmt *parse_body = s_ret(coal);
    CgFuncDesc fn_int_parse = {
        .name = "intParseOpt",
        .mangled_sym = "_w24c_int_parse_opt",
        .nparams = 0,
        .ret_ty = cg_ty_int(),
        .owner_struct_idx = -1,
        .is_public = true,
        .body = parse_body,
    };
    assert(cg_emit_func(&mod, &fn_int_parse));
    assert(cg_fn_stdlib_helper_count(&mod) == 2);

    /* 5. cg_fn_emit_sil_func: ARC pair elision + negative tests + inlining */
    {
        const SilFunction barrier_ext = {.result = SIL_I64};
        const SilFunction *barrier_callees[] = {&barrier_ext};
        const char *barrier_syms[] = {"_w24c_barrier_hook"};

        SilInst elided_code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0},
            {SIL_RETAIN, SIL_VOID, 0, 0, 0},
            {SIL_RELEASE, SIL_VOID, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 0, 0, 0},
        };
        SilBlock elided_blk = {0, COUNT_OF(elided_code)};
        SilFunction arc_elided = {
            .insts = elided_code, .count = COUNT_OF(elided_code),
            .capacity = COUNT_OF(elided_code), .blocks = &elided_blk, .block_count = 1,
            .result = SIL_VOID, .params = {SIL_PTR}, .param_count = 1,
            .nonescaping = 1u,
        };
        cg_fn_reset_opt_stats();
        size_t r0 = mod.me.secs[mod.secs.text].nrels;
        assert(cg_fn_emit_sil_func(&mod, "_w24c_arc_elided", &arc_elided,
                                   NULL, NULL, NULL, true));
        SilOptStats st_arc;
        cg_fn_get_opt_stats(&st_arc);
        assert(st_arc.arc_pairs == 1);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_retain") == 0);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_release") == 0);

        SilInst esc_code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0},
            {SIL_RETAIN, SIL_VOID, 0, 0, 0},
            {SIL_RELEASE, SIL_VOID, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 0, 0, 0},
        };
        SilBlock esc_blk = {0, COUNT_OF(esc_code)};
        SilFunction arc_esc = {
            .insts = esc_code, .count = COUNT_OF(esc_code),
            .capacity = COUNT_OF(esc_code), .blocks = &esc_blk, .block_count = 1,
            .result = SIL_VOID, .params = {SIL_PTR}, .param_count = 1,
            .nonescaping = 0u,
        };
        cg_fn_reset_opt_stats();
        r0 = mod.me.secs[mod.secs.text].nrels;
        assert(cg_fn_emit_sil_func(&mod, "_w24c_arc_escaping", &arc_esc,
                                   NULL, NULL, NULL, true));
        cg_fn_get_opt_stats(&st_arc);
        assert(st_arc.arc_pairs == 0);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_retain") == 1);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_release") == 1);

        SilInst bar_code[] = {
            {SIL_ARG, SIL_PTR, 0, 0, 0},
            {SIL_RETAIN, SIL_VOID, 0, 0, 0},
            {SIL_CALL, SIL_I64, 0, 0, 0},
            {SIL_RELEASE, SIL_VOID, 0, 0, 0},
            {SIL_RETURN, SIL_VOID, 0, 0, 0},
        };
        SilBlock bar_blk = {0, COUNT_OF(bar_code)};
        SilFunction arc_bar = {
            .insts = bar_code, .count = COUNT_OF(bar_code),
            .capacity = COUNT_OF(bar_code), .blocks = &bar_blk, .block_count = 1,
            .result = SIL_VOID, .params = {SIL_PTR}, .param_count = 1,
            .nonescaping = 1u, .callees = barrier_callees, .callee_count = 1,
        };
        cg_fn_reset_opt_stats();
        r0 = mod.me.secs[mod.secs.text].nrels;
        assert(cg_fn_emit_sil_func(&mod, "_w24c_arc_barrier", &arc_bar,
                                   barrier_syms, NULL, NULL, true));
        cg_fn_get_opt_stats(&st_arc);
        assert(st_arc.arc_pairs == 0);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_retain") == 1);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_swift_release") == 1);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, "_w24c_barrier_hook") == 1);

        /* Pure callee inlining */
        SilInst callee_code[] = {
            {SIL_ARG, SIL_I64, 0, 0, 0},
            {SIL_ARG, SIL_I64, 0, 0, 1},
            {SIL_SUB, SIL_I64, 0, 1, 0},
            {SIL_CONST, SIL_I64, 0, 0, 3},
            {SIL_MUL, SIL_I64, 2, 3, 0},
            {SIL_RETURN, SIL_VOID, 4, 0, 0},
        };
        SilBlock callee_blk = {0, COUNT_OF(callee_code)};
        SilFunction callee = {
            .insts = callee_code, .count = COUNT_OF(callee_code),
            .capacity = COUNT_OF(callee_code), .blocks = &callee_blk, .block_count = 1,
            .result = SIL_I64, .params = {SIL_I64, SIL_I64}, .param_count = 2,
        };
        const SilFunction *inline_targets[] = {&callee};
        SilInst caller_code[24] = {
            {SIL_ARG, SIL_I64, 0, 0, 0},
            {SIL_ARG, SIL_I64, 0, 0, 1},
            {SIL_CALL, SIL_I64, 0, 1, 0},
            {SIL_ADD, SIL_I64, 2, 1, 0},
            {SIL_RETURN, SIL_VOID, 3, 0, 0},
        };
        SilBlock caller_blk = {0, 5};
        SilFunction caller = {
            .insts = caller_code, .count = 5, .capacity = COUNT_OF(caller_code),
            .blocks = &caller_blk, .block_count = 1, .result = SIL_I64,
            .params = {SIL_I64, SIL_I64}, .param_count = 2,
            .callees = inline_targets, .callee_count = 1,
        };
        cg_fn_reset_opt_stats();
        r0 = mod.me.secs[mod.secs.text].nrels;
        assert(cg_fn_emit_sil_func(&mod, "_w24c_sil_inline", &caller,
                                   NULL, NULL, NULL, true));
        SilOptStats st_in;
        cg_fn_get_opt_stats(&st_in);
        assert(st_in.inlined == 1);
        assert(count_relocs_since(&mod.me, mod.secs.text, r0, NULL) == 0);
    }

    /* 6. Lazy deduplicated stdlib_emit helper dispatch (16 explicit ops) */
    static const SeOp ops[] = {
        SE_ARRAY_MAP,
        SE_ARRAY_FILTER,
        SE_ARRAY_COMPACT_MAP,
        SE_ARRAY_REDUCE,
        SE_ARRAY_SORTED,
        SE_ARRAY_CONTAINS,
        SE_ARRAY_FIRST,
        SE_STRING_JOINED,
        SE_STRING_UPPERCASED,
        SE_STRING_LOWERCASED,
        SE_STRING_SPLIT,
        SE_STRING_TRIMMED,
        SE_NUMBER_PARSE_INT,
        SE_NUMBER_PARSE_DOUBLE,
        SE_RANGE_CLAMP,
        SE_RANGE_STRIDE,
    };
    char sym1[128], sym2[128];
    assert(!cg_fn_ensure_stdlib_helper(&mod, SE_COUNT, sym1, sizeof(sym1)));
    assert(cg_fn_stdlib_helper_sym(SE_COUNT) == NULL);

    for (size_t i = 0; i < COUNT_OF(ops); i++) {
        assert(cg_fn_ensure_stdlib_helper(&mod, ops[i], sym1, sizeof(sym1)));
        size_t cnt_after_first = cg_fn_stdlib_helper_count(&mod);
        /* Second request MUST deduplicate to the exact same symbol with zero growth. */
        assert(cg_fn_ensure_stdlib_helper(&mod, ops[i], sym2, sizeof(sym2)));
        assert(strcmp(sym1, sym2) == 0);
        assert(strcmp(sym1, cg_fn_stdlib_helper_sym(ops[i])) == 0);
        assert(cg_fn_stdlib_helper_count(&mod) == cnt_after_first);
    }
    /* 16 explicit ops + SE_STRING_CONTAINS from auto-dispatch = 17 unique helpers */
    assert(cg_fn_stdlib_helper_count(&mod) == 17);

    /* Custom prefix dedup check */
    char csym1[128], csym2[128];
    assert(cg_fn_ensure_stdlib_helper_ex(&mod, SE_RANGE_CLAMP, "_custom_se_", csym1, sizeof(csym1)));
    assert(strcmp(csym1, "_custom_se_range_clamp") == 0);
    size_t text_len_after = mod.me.secs[mod.secs.text].len;
    assert(cg_fn_ensure_stdlib_helper_ex(&mod, SE_RANGE_CLAMP, "_custom_se_", csym2, sizeof(csym2)));
    assert(strcmp(csym1, csym2) == 0);
    assert(mod.me.secs[mod.secs.text].len == text_len_after);

    /* Reset opt level back to default -Onone */
    cg_fn_set_opt_level(0);

    printf("CODEGEN: sumOnone=%zuB sumOpt=%zuB fold(folded=%zu commoned=%zu dead=%zu frames=%zu) se_helpers=%zu\n",
           sz_onone, sz_opt, st_fold.folded, st_fold.commoned, st_fold.dead,
           st_fold.frames_removed, cg_fn_stdlib_helper_count(&mod));

    assert(cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    write_file(sw_path, SWIFT_HARNESS);

    /* Cleanup AST and module allocations cleanly for ASan/leaks */
    free_stmt(sum_body_onone);
    free_stmt(sum_body_opt);
    free_stmt(branchy_body);
    free_stmt(fold_body);
    free_stmt(contains_body);
    free_stmt(parse_body);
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
