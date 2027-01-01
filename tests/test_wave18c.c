/*
 * test_wave18c.c -- Verification for Wave-18C:
 *   1. Bidirectional rapidc_v6 <-> swiftc arm64 struct-method ABI:
 *      - 1/2/3/5-field POD & String structs (direct_self <= 32B/4 regs & indirect x20 > 32B)
 *      - 0/1/2/3 explicit params (Int, Double, String), mutating & non-mutating
 *      - self-to-self non-mutating direct_self method call inside a struct method
 *      - Exact Swift 6.4.4 stdout parity & 0 leaked bytes
 *   2. CG_EXPR_SET_LIT without hidden _$ss27_finalizeUninitializedArrayySayxGABnlF:
 *      - Verified absent from nm symbols, links cleanly with direct clang + libswiftCore
 *      - Int & String (heap-allocated) Set literals, contains, count, isEmpty, 0 leaks
 *   3. typecheck.c value-position lookup for CGSize, CGPoint, CGRect, CGVector,
 *      CGAffineTransform, UIEdgeInsets, EdgeInsets (both with RSWK2 and fallback mode)
 */
#include "../src/codegen_fn.h"
#include "../src/parser.h"
#include "../src/sema.h"
#include "../src/typecheck.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = '\0';
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void get_sdk_path(char *sdk_path, size_t cap) {
    run_cmd_capture("xcrun --sdk macosx --show-sdk-path", sdk_path, cap);
    size_t sl = strlen(sdk_path);
    while (sl > 0 && (sdk_path[sl - 1] == '\n' || sdk_path[sl - 1] == '\r')) sdk_path[--sl] = '\0';
}

static bool check_leaks(const char *name, const char *exe_path) {
    char cmd[512], leak_out[4096];
    snprintf(cmd, sizeof(cmd),
             "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- %s 2>&1", exe_path);
    int rc = run_cmd_capture(cmd, leak_out, sizeof(leak_out));
    if (rc != 0 || strstr(leak_out, "0 leaks for 0 total leaked bytes") == NULL) {
        printf("[FAIL] %s: leak check failed (rc=%d):\n%s\n", name, rc, leak_out);
        g_fail++;
        return false;
    }
    return true;
}

static const char *k_struct_lib_src =
    "public struct S1 {\n"
    "    public var a: Int\n"
    "    public init(a: Int) { self.a = a }\n"
    "    public func m0() -> Int { return a }\n"
    "    public func m1(_ k: Int) -> Int { return a * 10 + k }\n"
    "    public func m2(_ k: Int, _ j: Int) -> Int { return a * 100 + k * 10 + j }\n"
    "    public func m3(_ k: Int, _ j: Int, _ l: Int) -> Int { return a * 1000 + k * 100 + j * 10 + l }\n"
    "    public func m1d(_ d: Double) -> Double { return Double(a) + d }\n"
    "    public func m1s(_ s: String) -> Int { return a * 100 + s.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { a = a + k; return a }\n"
    "}\n"
    "public struct S2 {\n"
    "    public var a: Int\n"
    "    public var b: Int\n"
    "    public init(a: Int, b: Int) { self.a = a; self.b = b }\n"
    "    public func m0() -> Int { return a * 10 + b }\n"
    "    public func m1(_ k: Int) -> Int { return a * 100 + b * 10 + k }\n"
    "    public func m2(_ k: Int, _ j: Int) -> Int { return a * 1000 + b * 100 + k * 10 + j }\n"
    "    public func m3(_ k: Int, _ j: Int, _ l: Int) -> Int { return a * 10000 + b * 1000 + k * 100 + j * 10 + l }\n"
    "    public func m1d(_ d: Double) -> Double { return Double(a + b) + d }\n"
    "    public func m1s(_ s: String) -> Int { return a * 1000 + b * 100 + s.count }\n"
    "    public func mMix(_ k: Int, _ d: Double, _ s: String) -> Double { return Double(a * 100 + b * 10 + k + s.count) + d }\n"
    "    public func outer(_ k: Int) -> Int { return self.m1(k) + a + b }\n"
    "    public mutating func mut1(_ k: Int) -> Int { a = a + k; b = b + k * 2; return a * 100 + b }\n"
    "    public mutating func mut2(_ k: Int, _ d: Double) -> Double { a = a + k; return Double(a + b) + d }\n"
    "}\n"
    "public struct S3 {\n"
    "    public var a: Int\n"
    "    public var b: Int\n"
    "    public var c: Int\n"
    "    public init(a: Int, b: Int, c: Int) { self.a = a; self.b = b; self.c = c }\n"
    "    public func m0() -> Int { return a * 100 + b * 10 + c }\n"
    "    public func m1(_ k: Int) -> Int { return a * 1000 + b * 100 + c * 10 + k }\n"
    "    public func m2(_ k: Int, _ j: Int) -> Int { return a * 10000 + b * 1000 + c * 100 + k * 10 + j }\n"
    "    public func m3(_ k: Int, _ j: Int, _ l: Int) -> Int { return a * 100000 + b * 10000 + c * 1000 + k * 100 + j * 10 + l }\n"
    "    public func m1d(_ d: Double) -> Double { return Double(a + b + c) + d }\n"
    "    public func m1s(_ s: String) -> Int { return a * 1000 + b * 100 + c * 10 + s.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { c = c + k; return a * 100 + b * 10 + c }\n"
    "}\n"
    "public struct S5 {\n"
    "    public var a: Int\n"
    "    public var b: Int\n"
    "    public var c: Int\n"
    "    public var d: Int\n"
    "    public var e: Int\n"
    "    public init(a: Int, b: Int, c: Int, d: Int, e: Int) { self.a = a; self.b = b; self.c = c; self.d = d; self.e = e }\n"
    "    public func m0() -> Int { return a + b + c + d + e }\n"
    "    public func m1(_ k: Int) -> Int { return a * 10000 + b * 1000 + c * 100 + d * 10 + e + k }\n"
    "    public func m2(_ k: Int, _ j: Int) -> Int { return a + b + c + d + e + k * 10 + j }\n"
    "    public func m3(_ k: Int, _ j: Int, _ l: Int) -> Int { return a + b + c + d + e + k * 100 + j * 10 + l }\n"
    "    public func m1d(_ x: Double) -> Double { return Double(a + b + c + d + e) + x }\n"
    "    public func m1s(_ s: String) -> Int { return a + b + c + d + e + s.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { e = e + k; return a + b + c + d + e }\n"
    "}\n"
    "public struct SStr1 {\n"
    "    public var s: String\n"
    "    public init(s: String) { self.s = s }\n"
    "    public func m0() -> Int { return s.count }\n"
    "    public func m1(_ k: Int) -> Int { return s.count * 10 + k }\n"
    "    public func m1s(_ t: String) -> Int { return s.count * 100 + t.count }\n"
    "    public func m3(_ k: Int, _ d: Double, _ t: String) -> Double { return Double(s.count * 100 + k * 10 + t.count) + d }\n"
    "    public mutating func mut1(_ t: String) -> Int { s = t; return s.count }\n"
    "}\n"
    "public struct SStr2 {\n"
    "    public var a: Int\n"
    "    public var s: String\n"
    "    public init(a: Int, s: String) { self.a = a; self.s = s }\n"
    "    public func m0() -> Int { return a * 100 + s.count }\n"
    "    public func m1(_ k: Int) -> Int { return a * 1000 + s.count * 10 + k }\n"
    "    public func m1s(_ t: String) -> Int { return a * 10000 + s.count * 100 + t.count }\n"
    "    public func m2(_ k: Int, _ t: String) -> Int { return a * 10000 + k * 1000 + s.count * 100 + t.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { a = a + k; return a * 100 + s.count }\n"
    "}\n"
    "public struct SStr3 {\n"
    "    public var s1: String\n"
    "    public var s2: String\n"
    "    public init(s1: String, s2: String) { self.s1 = s1; self.s2 = s2 }\n"
    "    public func m0() -> Int { return s1.count * 100 + s2.count }\n"
    "    public func m1(_ k: Int) -> Int { return s1.count * 1000 + s2.count * 10 + k }\n"
    "    public func m2(_ k: Int, _ t: String) -> Int { return s1.count * 10000 + s2.count * 100 + k * 10 + t.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { return s1.count * 100 + s2.count + k }\n"
    "}\n"
    "public struct SStr5 {\n"
    "    public var a: Int\n"
    "    public var b: Int\n"
    "    public var c: Int\n"
    "    public var s: String\n"
    "    public init(a: Int, b: Int, c: Int, s: String) { self.a = a; self.b = b; self.c = c; self.s = s }\n"
    "    public func m0() -> Int { return a * 100 + b * 10 + c + s.count }\n"
    "    public func m1(_ k: Int) -> Int { return a * 1000 + b * 100 + c * 10 + s.count + k }\n"
    "    public func m1s(_ t: String) -> Int { return a + b + c + s.count * 100 + t.count }\n"
    "    public mutating func mut1(_ k: Int) -> Int { a = a + k; return a * 100 + b * 10 + c + s.count }\n"
    "}\n";

static const char *k_struct_caller_src =
    "import W18CLib\n"
    "let hs = String(repeating: \"x\", count: 23)\n"
    "let ht = String(repeating: \"y\", count: 19)\n"
    "var s1: S1 = unsafeBitCast(3, to: S1.self)\n"
    "print(s1.m0(), s1.m1(7), s1.m2(4, 9), s1.m3(1, 2, 5), Int(s1.m1d(2.5) * 2), s1.m1s(hs), s1.mut1(4), s1.a)\n"
    "var s2 = S2(a: 2, b: 5)\n"
    "print(s2.m0(), s2.m1(9), s2.m2(3, 7), s2.m3(1, 4, 8), Int(s2.m1d(1.5) * 2), s2.m1s(hs), Int(s2.mMix(6, 0.5, hs) * 2), s2.outer(9))\n"
    "print(s2.mut1(3), s2.a, s2.b, Int(s2.mut2(2, 0.5) * 2))\n"
    "var s3: S3 = unsafeBitCast((1, 2, 3), to: S3.self)\n"
    "print(s3.m0(), s3.m1(4), s3.m2(5, 6), s3.m3(7, 8, 9), Int(s3.m1d(0.5) * 2), s3.m1s(hs), s3.mut1(2), s3.c)\n"
    "var s5: S5 = unsafeBitCast((1, 2, 3, 4, 5), to: S5.self)\n"
    "print(s5.m0(), s5.m1(6), s5.m2(2, 3), s5.m3(1, 2, 3), Int(s5.m1d(2.5) * 2), s5.m1s(hs), s5.mut1(10), s5.e)\n"
    "var ss1: SStr1 = unsafeBitCast(hs, to: SStr1.self)\n"
    "print(ss1.m0(), ss1.m1(5), ss1.m1s(ht), Int(ss1.m3(3, 0.5, ht) * 2), ss1.mut1(ht), ss1.s.count)\n"
    "var ss2 = SStr2(a: 4, s: hs)\n"
    "print(ss2.m0(), ss2.m1(7), ss2.m1s(ht), ss2.m2(3, ht), ss2.mut1(2), ss2.a)\n"
    "var ss3 = SStr3(s1: hs, s2: ht)\n"
    "print(ss3.m0(), ss3.m1(6), ss3.m2(2, \"abc\"), ss3.mut1(5))\n"
    "var ss5: SStr5 = unsafeBitCast((2, 3, 4, hs), to: SStr5.self)\n"
    "print(ss5.m0(), ss5.m1(8), ss5.m1s(ht), ss5.mut1(3), ss5.a)\n";

static void test_struct_methods_rapidc_to_swiftc(void) {
    const char *lib_sw = "/tmp/w18c_lib.swift";
    const char *caller_sw = "/tmp/w18c_caller.swift";
    const char *rc_obj = "/tmp/w18c_lib_rc.o";
    const char *sc_obj = "/tmp/w18c_lib_sc.o";
    const char *mod_dir = "/tmp/w18c_mod";
    const char *exe_rc = "/tmp/w18c_r2s_rc";
    const char *exe_sc = "/tmp/w18c_r2s_sc";
    char cmd[1024], out_rc[4096], out_sc[4096], reason[256] = {0};

    unlink(rc_obj); unlink(sc_obj); unlink(exe_rc); unlink(exe_sc);
    write_text(lib_sw, k_struct_lib_src);
    write_text(caller_sw, k_struct_caller_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W18CLib";
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    if (access("sdk/ios_sim_swift_sdk_full.bin", R_OK) == 0) {
        opts.sdk_table_path = "sdk/ios_sim_swift_sdk_full.bin";
    }
    SemaContext sctx;
    sema_init(&sctx, &opts);
    const char *in[1] = { lib_sw };
    bool ok = sema_load_inputs(&sctx, in, 1) && sema_resolve(&sctx) &&
              sema_emit_file(&sctx, 0, rc_obj, reason, sizeof(reason));
    sema_free(&sctx);
    if (!ok) {
        printf("[FAIL] rapidc_to_swiftc: rapidc emit failed: %s\n", reason);
        g_fail++;
        return;
    }

    snprintf(cmd, sizeof(cmd),
             "rm -rf %s && mkdir -p %s && "
             "swiftc -parse-as-library -emit-module -emit-object -module-name W18CLib -emit-module-path %s/W18CLib.swiftmodule %s -o %s 2>&1",
             mod_dir, mod_dir, mod_dir, lib_sw, sc_obj);
    int rc = run_cmd_capture(cmd, out_sc, sizeof(out_sc));
    if (rc != 0) {
        printf("[FAIL] rapidc_to_swiftc: swiftc lib build failed:\n%s\n", out_sc);
        g_fail++;
        return;
    }

    snprintf(cmd, sizeof(cmd),
             "swiftc -I %s %s %s -o %s 2>&1", mod_dir, caller_sw, rc_obj, exe_rc);
    rc = run_cmd_capture(cmd, out_rc, sizeof(out_rc));
    if (rc != 0) {
        printf("[FAIL] rapidc_to_swiftc: link vs rapidc obj failed:\n%s\n", out_rc);
        g_fail++;
        return;
    }

    snprintf(cmd, sizeof(cmd),
             "swiftc -I %s %s %s -o %s 2>&1", mod_dir, caller_sw, sc_obj, exe_sc);
    rc = run_cmd_capture(cmd, out_sc, sizeof(out_sc));
    if (rc != 0) {
        printf("[FAIL] rapidc_to_swiftc: link vs swiftc obj failed:\n%s\n", out_sc);
        g_fail++;
        return;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe_rc);
    int r1 = run_cmd_capture(cmd, out_rc, sizeof(out_rc));
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe_sc);
    int r2 = run_cmd_capture(cmd, out_sc, sizeof(out_sc));
    if (r1 != 0 || r2 != 0 || strcmp(out_rc, out_sc) != 0) {
        printf("[FAIL] rapidc_to_swiftc: stdout mismatch (r1=%d r2=%d)\n  swiftc:\n%s  rapidc:\n%s\n",
               r1, r2, out_sc, out_rc);
        g_fail++;
        return;
    }

    if (!check_leaks("rapidc_to_swiftc", exe_rc)) return;
    printf("[PASS] rapidc_to_swiftc (1/2/3/5-field POD & String, 0-3 params, mut/nonmut, self-call, 0 leaks)\n");
    g_pass++;
}

static CgExpr *ex_alloc(CgExprKind k, CgType ty) {
    CgExpr *e = calloc(1, sizeof(*e));
    assert(e != NULL);
    e->kind = k;
    e->type = ty;
    return e;
}
static CgExpr *mk_int(int64_t v) {
    CgExpr *e = ex_alloc(CG_EXPR_INT_LIT, cg_ty_int());
    e->u.int_val = v;
    return e;
}
static CgExpr *mk_dbl(double v) {
    CgExpr *e = ex_alloc(CG_EXPR_DOUBLE_LIT, cg_ty_double());
    e->u.double_val = v;
    return e;
}
static CgExpr *mk_str(const char *s) {
    CgExpr *e = ex_alloc(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
    return e;
}
static CgExpr *mk_var(const char *name, CgType ty) {
    CgExpr *e = ex_alloc(CG_EXPR_VAR, ty);
    e->u.var_name = name;
    return e;
}
static CgExpr *mk_self_expr(CgType ty) {
    return ex_alloc(CG_EXPR_SELF, ty);
}
static CgExpr *mk_field(CgExpr *base, const char *fname, CgType ty) {
    CgExpr *e = ex_alloc(CG_EXPR_FIELD, ty);
    e->u.field.base = base;
    e->u.field.field_name = fname;
    return e;
}
static CgExpr *mk_bin(CgBinOp op, CgExpr *lhs, CgExpr *rhs, CgType ty) {
    CgExpr *e = ex_alloc(CG_EXPR_BINOP, ty);
    e->u.binop.op = op;
    e->u.binop.lhs = lhs;
    e->u.binop.rhs = rhs;
    return e;
}
static CgExpr *mk_mcall(const char *tvar, bool is_self, bool direct_self, int sidx,
                        const char *sym, CgType ret_ty, int nargs,
                        CgExpr **args, CgType *atys) {
    CgExpr *e = ex_alloc(CG_EXPR_METHOD_CALL, ret_ty);
    e->u.method_call.target_var = tvar;
    e->u.method_call.is_self = is_self;
    e->u.method_call.direct_self = direct_self;
    e->u.method_call.owner_struct_idx = sidx;
    e->u.method_call.sym = sym;
    e->u.method_call.ret_ty = ret_ty;
    e->u.method_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.method_call.args[i] = args[i];
        e->u.method_call.arg_tys[i] = atys[i];
    }
    return e;
}
static CgExpr *mk_sinit(int sidx, CgType sty, int nargs, CgExpr **args) {
    CgExpr *e = ex_alloc(CG_EXPR_STRUCT_INIT, sty);
    e->u.struct_init.struct_idx = sidx;
    e->u.struct_init.nargs = nargs;
    for (int i = 0; i < nargs; i++) e->u.struct_init.args[i] = args[i];
    return e;
}
static CgStmt *st_alloc(CgStmtKind k) {
    CgStmt *s = calloc(1, sizeof(*s));
    assert(s != NULL);
    s->kind = k;
    return s;
}
static CgStmt *mk_block(CgStmt **stmts, int n) {
    CgStmt *b = st_alloc(CG_STMT_BLOCK);
    b->u.block.stmts = stmts;
    b->u.block.count = n;
    return b;
}
static CgStmt *mk_var_decl(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *st = st_alloc(CG_STMT_VAR);
    st->u.var_decl.name = name;
    st->u.var_decl.type = ty;
    st->u.var_decl.init = init;
    st->u.var_decl.is_var = is_var;
    return st;
}
static CgStmt *mk_print(CgExpr *val) {
    CgExpr *p = ex_alloc(CG_EXPR_PRINT, cg_ty_void());
    p->u.print_call.nargs = 1;
    p->u.print_call.args[0] = val;
    p->u.print_call.arg_tys[0] = val->type;
    CgStmt *st = st_alloc(CG_STMT_EXPR);
    st->u.expr = p;
    return st;
}
static CgStmt *mk_ret(CgExpr *val) {
    CgStmt *st = st_alloc(CG_STMT_RETURN);
    st->u.expr = val;
    return st;
}

static void free_expr(CgExpr *e) {
    if (!e) return;
    switch (e->kind) {
    case CG_EXPR_BINOP: free_expr(e->u.binop.lhs); free_expr(e->u.binop.rhs); break;
    case CG_EXPR_FIELD: free_expr(e->u.field.base); break;
    case CG_EXPR_METHOD_CALL:
        for (int i = 0; i < e->u.method_call.nargs; i++) free_expr(e->u.method_call.args[i]);
        break;
    case CG_EXPR_STRUCT_INIT:
        for (int i = 0; i < e->u.struct_init.nargs; i++) free_expr(e->u.struct_init.args[i]);
        break;
    case CG_EXPR_PRINT:
        for (int i = 0; i < e->u.print_call.nargs; i++) free_expr(e->u.print_call.args[i]);
        break;
    case CG_EXPR_SET_LIT:
        for (int i = 0; i < e->u.set_lit.count; i++) free_expr(e->u.set_lit.elems[i]);
        break;
    case CG_EXPR_SET_CONTAINS:
        free_expr(e->u.set_contains.set); free_expr(e->u.set_contains.elem); break;
    case CG_EXPR_SET_COUNT:
    case CG_EXPR_SET_IS_EMPTY:
        free_expr(e->u.set_operand.set); break;
    default: break;
    }
    free(e);
}

static void free_stmt(CgStmt *s) {
    if (!s) return;
    switch (s->kind) {
    case CG_STMT_BLOCK:
        for (int i = 0; i < s->u.block.count; i++) free_stmt(s->u.block.stmts[i]);
        break;
    case CG_STMT_VAR: free_expr(s->u.var_decl.init); break;
    case CG_STMT_RETURN:
    case CG_STMT_EXPR: free_expr(s->u.expr); break;
    default: break;
    }
    free(s);
}

static int add_struct_n(CgModule *mod, const char *name, const CgField *fields, int n) {
    CgStructDesc d;
    memset(&d, 0, sizeof(d));
    d.name = name;
    d.nfields = n;
    for (int i = 0; i < n; i++) d.fields[i] = fields[i];
    return cg_mod_add_struct(mod, &d);
}

static void test_struct_methods_swiftc_to_rapidc(void) {
    const char *lib_sw = "/tmp/w18c_s2r_lib.swift";
    const char *lib_obj = "/tmp/w18c_s2r_lib.o";
    const char *rc_obj = "/tmp/w18c_s2r_rc.o";
    const char *exe = "/tmp/w18c_s2r_exe";
    const char *ref_sw = "/tmp/w18c_s2r_ref.swift";
    const char *ref_exe = "/tmp/w18c_s2r_ref";
    char sdk_path[256] = {0}, cmd[1024], out_rc[4096], out_ref[4096];

    write_text(lib_sw, k_struct_lib_src);
    unlink(lib_obj); unlink(rc_obj); unlink(exe); unlink(ref_exe);

    snprintf(cmd, sizeof(cmd),
             "swiftc -parse-as-library -emit-object -module-name W18CLib %s -o %s 2>&1", lib_sw, lib_obj);
    if (run_cmd_capture(cmd, out_rc, sizeof(out_rc)) != 0) {
        printf("[FAIL] swiftc_to_rapidc: swiftc lib compile failed:\n%s\n", out_rc);
        g_fail++;
        return;
    }

    CgModule mod;
    cg_mod_init(&mod, "W18CLib");
    cg_fn_clear_ext_registry(&mod);

    CgField f_s1[] = { { "a", cg_ty_int(), 0, true } };
    int s1_i = add_struct_n(&mod, "S1", f_s1, 1);
    CgType s1_t = cg_ty_struct(&mod, s1_i);

    CgField f_s2[] = { { "a", cg_ty_int(), 0, true }, { "b", cg_ty_int(), 0, true } };
    int s2_i = add_struct_n(&mod, "S2", f_s2, 2);
    CgType s2_t = cg_ty_struct(&mod, s2_i);

    CgField f_s3[] = { { "a", cg_ty_int(), 0, true }, { "b", cg_ty_int(), 0, true }, { "c", cg_ty_int(), 0, true } };
    int s3_i = add_struct_n(&mod, "S3", f_s3, 3);
    CgType s3_t = cg_ty_struct(&mod, s3_i);

    CgField f_s5[] = {
        { "a", cg_ty_int(), 0, true }, { "b", cg_ty_int(), 0, true }, { "c", cg_ty_int(), 0, true },
        { "d", cg_ty_int(), 0, true }, { "e", cg_ty_int(), 0, true }
    };
    int s5_i = add_struct_n(&mod, "S5", f_s5, 5);
    CgType s5_t = cg_ty_struct(&mod, s5_i);

    CgField f_ss1[] = { { "s", cg_ty_string(), 0, true } };
    int ss1_i = add_struct_n(&mod, "SStr1", f_ss1, 1);
    CgType ss1_t = cg_ty_struct(&mod, ss1_i);

    CgField f_ss2[] = { { "a", cg_ty_int(), 0, true }, { "s", cg_ty_string(), 0, true } };
    int ss2_i = add_struct_n(&mod, "SStr2", f_ss2, 2);
    CgType ss2_t = cg_ty_struct(&mod, ss2_i);

    CgField f_ss3[] = { { "s1", cg_ty_string(), 0, true }, { "s2", cg_ty_string(), 0, true } };
    int ss3_i = add_struct_n(&mod, "SStr3", f_ss3, 2);
    CgType ss3_t = cg_ty_struct(&mod, ss3_i);

    CgField f_ss5[] = {
        { "a", cg_ty_int(), 0, true }, { "b", cg_ty_int(), 0, true },
        { "c", cg_ty_int(), 0, true }, { "s", cg_ty_string(), 0, true }
    };
    int ss5_i = add_struct_n(&mod, "SStr5", f_ss5, 4);
    CgType ss5_t = cg_ty_struct(&mod, ss5_i);

    const char *hs = "xxxxxxxxxxxxxxxxxxxxxxx";
    const char *ht = "yyyyyyyyyyyyyyyyyyy";

    /* rapidc_v6 method on S2 calling swiftc's S2.m1(k) via is_self=true, direct_self=true */
    CgExpr *self_m1_args[] = { mk_var("k", cg_ty_int()) };
    CgType self_m1_tys[] = { cg_ty_int() };
    CgExpr *self_m1_call = mk_mcall(NULL, true, true, s2_i, "_$s7W18CLib2S2V2m1yS2iF",
                                    cg_ty_int(), 1, self_m1_args, self_m1_tys);
    CgExpr *sum_expr = mk_bin(CG_OP_ADD, self_m1_call,
                              mk_field(mk_self_expr(s2_t), "a", cg_ty_int()), cg_ty_int());
    CgStmt *helper_body_s[] = { mk_ret(sum_expr) };
    CgFuncDesc helper_fn;
    memset(&helper_fn, 0, sizeof(helper_fn));
    helper_fn.name = "rcCallSelfM1";
    helper_fn.mangled_sym = "_$s7W18CLib2S2V12rcCallSelfM1yS2iF";
    helper_fn.owner_struct_idx = s2_i;
    helper_fn.is_method = true;
    helper_fn.is_mutating = false;
    helper_fn.nparams = 1;
    helper_fn.params[0].name = "k";
    helper_fn.params[0].type = cg_ty_int();
    helper_fn.ret_ty = cg_ty_int();
    helper_fn.body = mk_block(helper_body_s, 1);
    assert(cg_emit_func(&mod, &helper_fn));
    free_stmt(helper_fn.body);

    CgStmt *stmts[64];
    int ns = 0;

    CgExpr *a_s1[] = { mk_int(3) };
    stmts[ns++] = mk_var_decl("s1", s1_t, mk_sinit(s1_i, s1_t, 1, a_s1), true);
    stmts[ns++] = mk_print(mk_mcall("s1", false, true, s1_i, "_$s7W18CLib2S1V2m0SiyF", cg_ty_int(), 0, NULL, NULL));
    { CgExpr *a[] = { mk_int(7) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s1", false, true, s1_i, "_$s7W18CLib2S1V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(1), mk_int(2), mk_int(5) }; CgType t[] = { cg_ty_int(), cg_ty_int(), cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s1", false, true, s1_i, "_$s7W18CLib2S1V2m3yS2i_S2itF", cg_ty_int(), 3, a, t)); }
    { CgExpr *a[] = { mk_dbl(2.5) }; CgType t[] = { cg_ty_double() };
      stmts[ns++] = mk_print(mk_mcall("s1", false, true, s1_i, "_$s7W18CLib2S1V3m1dyS2dF", cg_ty_double(), 1, a, t)); }
    { CgExpr *a[] = { mk_str(hs) }; CgType t[] = { cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("s1", false, true, s1_i, "_$s7W18CLib2S1V3m1sySiSSF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(4) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s1", false, false, s1_i, "_$s7W18CLib2S1V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_s2[] = { mk_int(2), mk_int(5) };
    stmts[ns++] = mk_var_decl("s2", s2_t, mk_sinit(s2_i, s2_t, 2, a_s2), true);
    { CgExpr *a[] = { mk_int(9) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s2", false, true, s2_i, "_$s7W18CLib2S2V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(6), mk_dbl(0.5), mk_str(hs) };
      CgType t[] = { cg_ty_int(), cg_ty_double(), cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("s2", false, true, s2_i, "_$s7W18CLib2S2V4mMixySdSi_SdSStF", cg_ty_double(), 3, a, t)); }
    { CgExpr *a[] = { mk_int(9) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s2", false, true, s2_i, "_$s7W18CLib2S2V12rcCallSelfM1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(3) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s2", false, false, s2_i, "_$s7W18CLib2S2V4mut1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(2), mk_dbl(0.5) }; CgType t[] = { cg_ty_int(), cg_ty_double() };
      stmts[ns++] = mk_print(mk_mcall("s2", false, false, s2_i, "_$s7W18CLib2S2V4mut2ySdSi_SdtF", cg_ty_double(), 2, a, t)); }

    CgExpr *a_s3[] = { mk_int(1), mk_int(2), mk_int(3) };
    stmts[ns++] = mk_var_decl("s3", s3_t, mk_sinit(s3_i, s3_t, 3, a_s3), true);
    { CgExpr *a[] = { mk_int(4) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s3", false, true, s3_i, "_$s7W18CLib2S3V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_str(hs) }; CgType t[] = { cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("s3", false, true, s3_i, "_$s7W18CLib2S3V3m1sySiSSF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(2) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s3", false, false, s3_i, "_$s7W18CLib2S3V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_s5[] = { mk_int(1), mk_int(2), mk_int(3), mk_int(4), mk_int(5) };
    stmts[ns++] = mk_var_decl("s5", s5_t, mk_sinit(s5_i, s5_t, 5, a_s5), true);
    stmts[ns++] = mk_print(mk_mcall("s5", false, false, s5_i, "_$s7W18CLib2S5V2m0SiyF", cg_ty_int(), 0, NULL, NULL));
    { CgExpr *a[] = { mk_int(6) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s5", false, false, s5_i, "_$s7W18CLib2S5V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(10) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("s5", false, false, s5_i, "_$s7W18CLib2S5V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_ss1[] = { mk_str(hs) };
    stmts[ns++] = mk_var_decl("ss1", ss1_t, mk_sinit(ss1_i, ss1_t, 1, a_ss1), true);
    { CgExpr *a[] = { mk_int(5) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss1", false, true, ss1_i, "_$s7W18CLib5SStr1V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(3), mk_dbl(0.5), mk_str(ht) };
      CgType t[] = { cg_ty_int(), cg_ty_double(), cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("ss1", false, true, ss1_i, "_$s7W18CLib5SStr1V2m3ySdSi_SdSStF", cg_ty_double(), 3, a, t)); }
    { CgExpr *a[] = { mk_str(ht) }; CgType t[] = { cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("ss1", false, false, ss1_i, "_$s7W18CLib5SStr1V4mut1ySiSSF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_ss2[] = { mk_int(4), mk_str(hs) };
    stmts[ns++] = mk_var_decl("ss2", ss2_t, mk_sinit(ss2_i, ss2_t, 2, a_ss2), true);
    { CgExpr *a[] = { mk_int(7) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss2", false, true, ss2_i, "_$s7W18CLib5SStr2V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(3), mk_str(ht) }; CgType t[] = { cg_ty_int(), cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("ss2", false, true, ss2_i, "_$s7W18CLib5SStr2V2m2yS2i_SStF", cg_ty_int(), 2, a, t)); }
    { CgExpr *a[] = { mk_int(2) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss2", false, false, ss2_i, "_$s7W18CLib5SStr2V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_ss3[] = { mk_str(hs), mk_str(ht) };
    stmts[ns++] = mk_var_decl("ss3", ss3_t, mk_sinit(ss3_i, ss3_t, 2, a_ss3), true);
    { CgExpr *a[] = { mk_int(6) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss3", false, true, ss3_i, "_$s7W18CLib5SStr3V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(2), mk_str("abc") }; CgType t[] = { cg_ty_int(), cg_ty_string() };
      stmts[ns++] = mk_print(mk_mcall("ss3", false, true, ss3_i, "_$s7W18CLib5SStr3V2m2yS2i_SStF", cg_ty_int(), 2, a, t)); }
    { CgExpr *a[] = { mk_int(5) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss3", false, false, ss3_i, "_$s7W18CLib5SStr3V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgExpr *a_ss5[] = { mk_int(2), mk_int(3), mk_int(4), mk_str(hs) };
    stmts[ns++] = mk_var_decl("ss5", ss5_t, mk_sinit(ss5_i, ss5_t, 4, a_ss5), true);
    stmts[ns++] = mk_print(mk_mcall("ss5", false, false, ss5_i, "_$s7W18CLib5SStr5V2m0SiyF", cg_ty_int(), 0, NULL, NULL));
    { CgExpr *a[] = { mk_int(8) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss5", false, false, ss5_i, "_$s7W18CLib5SStr5V2m1yS2iF", cg_ty_int(), 1, a, t)); }
    { CgExpr *a[] = { mk_int(3) }; CgType t[] = { cg_ty_int() };
      stmts[ns++] = mk_print(mk_mcall("ss5", false, false, ss5_i, "_$s7W18CLib5SStr5V4mut1yS2iF", cg_ty_int(), 1, a, t)); }

    CgStmt *main_body = mk_block(stmts, ns);
    assert(cg_fn_emit_script_main(&mod, main_body));
    assert(cg_mod_write_obj(&mod, rc_obj, CG_PLAT_MACOS));
    free_stmt(main_body);
    cg_mod_free(&mod);

    get_sdk_path(sdk_path, sizeof(sdk_path));
    snprintf(cmd, sizeof(cmd),
             "clang -arch arm64 -isysroot %s -L %s/usr/lib/swift -Wl,-rpath,/usr/lib/swift "
             "-framework Foundation %s %s -lswiftCore -lswiftSwiftOnoneSupport -o %s 2>&1",
             sdk_path, sdk_path, rc_obj, lib_obj, exe);
    if (run_cmd_capture(cmd, out_rc, sizeof(out_rc)) != 0) {
        printf("[FAIL] swiftc_to_rapidc: link failed:\n%s\n", out_rc);
        g_fail++;
        return;
    }

    char ref_src[8192];
    snprintf(ref_src, sizeof(ref_src),
             "%s\n"
             "let hs = \"%s\"\n"
             "let ht = \"%s\"\n"
             "var s1 = S1(a: 3)\n"
             "print(s1.m0())\nprint(s1.m1(7))\nprint(s1.m3(1, 2, 5))\nprint(s1.m1d(2.5))\nprint(s1.m1s(hs))\nprint(s1.mut1(4))\n"
             "var s2 = S2(a: 2, b: 5)\n"
             "print(s2.m1(9))\nprint(s2.mMix(6, 0.5, hs))\nprint(s2.m1(9) + s2.a)\nprint(s2.mut1(3))\nprint(s2.mut2(2, 0.5))\n"
             "var s3 = S3(a: 1, b: 2, c: 3)\n"
             "print(s3.m1(4))\nprint(s3.m1s(hs))\nprint(s3.mut1(2))\n"
             "var s5 = S5(a: 1, b: 2, c: 3, d: 4, e: 5)\n"
             "print(s5.m0())\nprint(s5.m1(6))\nprint(s5.mut1(10))\n"
             "var ss1 = SStr1(s: hs)\n"
             "print(ss1.m1(5))\nprint(ss1.m3(3, 0.5, ht))\nprint(ss1.mut1(ht))\n"
             "var ss2 = SStr2(a: 4, s: hs)\n"
             "print(ss2.m1(7))\nprint(ss2.m2(3, ht))\nprint(ss2.mut1(2))\n"
             "var ss3 = SStr3(s1: hs, s2: ht)\n"
             "print(ss3.m1(6))\nprint(ss3.m2(2, \"abc\"))\nprint(ss3.mut1(5))\n"
             "var ss5 = SStr5(a: 2, b: 3, c: 4, s: hs)\n"
             "print(ss5.m0())\nprint(ss5.m1(8))\nprint(ss5.mut1(3))\n",
             k_struct_lib_src, hs, ht);
    write_text(ref_sw, ref_src);
    snprintf(cmd, sizeof(cmd), "swiftc %s -o %s 2>&1", ref_sw, ref_exe);
    if (run_cmd_capture(cmd, out_ref, sizeof(out_ref)) != 0) {
        printf("[FAIL] swiftc_to_rapidc: ref compile failed:\n%s\n", out_ref);
        g_fail++;
        return;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe);
    int r1 = run_cmd_capture(cmd, out_rc, sizeof(out_rc));
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", ref_exe);
    int r2 = run_cmd_capture(cmd, out_ref, sizeof(out_ref));
    if (r1 != 0 || r2 != 0 || strcmp(out_rc, out_ref) != 0) {
        printf("[FAIL] swiftc_to_rapidc: stdout mismatch (r1=%d r2=%d)\n  swiftc:\n%s  rapidc:\n%s\n",
               r1, r2, out_ref, out_rc);
        g_fail++;
        return;
    }

    if (!check_leaks("swiftc_to_rapidc", exe)) return;
    printf("[PASS] swiftc_to_rapidc (direct & indirect swiftc callees + is_self call, 0 leaks)\n");
    g_pass++;
}

static void test_set_lit_direct_clang_link(void) {
    const char *obj = "/tmp/w18c_set_lit.o";
    const char *exe = "/tmp/w18c_set_lit";
    const char *ref_sw = "/tmp/w18c_set_lit_ref.swift";
    const char *ref_exe = "/tmp/w18c_set_lit_ref";
    char sdk_path[256] = {0}, cmd[1024], nm_out[4096], out_rc[4096], out_ref[4096];

    unlink(obj); unlink(exe); unlink(ref_exe);

    CgModule mod;
    cg_mod_init(&mod, "W18CSet");
    cg_fn_clear_ext_registry(&mod);

    CgType si_ty = cg_ty_set(&mod, cg_ty_int());
    CgType ss_ty = cg_ty_set(&mod, cg_ty_string());

    CgExpr *i_elems[] = { mk_int(10), mk_int(20), mk_int(10), mk_int(30) };
    CgExpr *i_lit = ex_alloc(CG_EXPR_SET_LIT, si_ty);
    i_lit->u.set_lit.count = 4;
    i_lit->u.set_lit.elems = i_elems;
    i_lit->u.set_lit.elem_hashable_wp = "_$sSiSHsWP";

    CgExpr *s_elems[] = {
        mk_str("alpha_heap_string_0001"),
        mk_str("beta_heap_string_0002"),
        mk_str("alpha_heap_string_0001")
    };
    CgExpr *s_lit = ex_alloc(CG_EXPR_SET_LIT, ss_ty);
    s_lit->u.set_lit.count = 3;
    s_lit->u.set_lit.elems = s_elems;
    s_lit->u.set_lit.elem_hashable_wp = "_$sSSSHsWP";

    CgExpr *i_cnt = ex_alloc(CG_EXPR_SET_COUNT, cg_ty_int());
    i_cnt->u.set_operand.set = mk_var("iset", si_ty);
    i_cnt->u.set_operand.elem_hashable_wp = "_$sSiSHsWP";

    CgExpr *i_has = ex_alloc(CG_EXPR_SET_CONTAINS, cg_ty_bool());
    i_has->u.set_contains.set = mk_var("iset", si_ty);
    i_has->u.set_contains.elem = mk_int(20);
    i_has->u.set_contains.elem_hashable_wp = "_$sSiSHsWP";

    CgExpr *i_miss = ex_alloc(CG_EXPR_SET_CONTAINS, cg_ty_bool());
    i_miss->u.set_contains.set = mk_var("iset", si_ty);
    i_miss->u.set_contains.elem = mk_int(99);
    i_miss->u.set_contains.elem_hashable_wp = "_$sSiSHsWP";

    CgExpr *s_cnt = ex_alloc(CG_EXPR_SET_COUNT, cg_ty_int());
    s_cnt->u.set_operand.set = mk_var("sset", ss_ty);
    s_cnt->u.set_operand.elem_hashable_wp = "_$sSSSHsWP";

    CgExpr *s_has = ex_alloc(CG_EXPR_SET_CONTAINS, cg_ty_bool());
    s_has->u.set_contains.set = mk_var("sset", ss_ty);
    s_has->u.set_contains.elem = mk_str("beta_heap_string_0002");
    s_has->u.set_contains.elem_hashable_wp = "_$sSSSHsWP";

    CgExpr *s_empty = ex_alloc(CG_EXPR_SET_IS_EMPTY, cg_ty_bool());
    s_empty->u.set_operand.set = mk_var("sset", ss_ty);
    s_empty->u.set_operand.elem_hashable_wp = "_$sSSSHsWP";

    CgStmt *stmts[] = {
        mk_var_decl("iset", si_ty, i_lit, false),
        mk_print(i_cnt),
        mk_print(i_has),
        mk_print(i_miss),
        mk_var_decl("sset", ss_ty, s_lit, false),
        mk_print(s_cnt),
        mk_print(s_has),
        mk_print(s_empty),
    };
    CgStmt *body = mk_block(stmts, 8);
    assert(cg_fn_emit_script_main(&mod, body));
    assert(cg_mod_write_obj(&mod, obj, CG_PLAT_MACOS));
    free_stmt(body);
    cg_mod_free(&mod);

    snprintf(cmd, sizeof(cmd), "nm %s 2>&1", obj);
    assert(run_cmd_capture(cmd, nm_out, sizeof(nm_out)) == 0);
    if (strstr(nm_out, "_$ss27_finalizeUninitializedArrayySayxGABnlF") != NULL) {
        printf("[FAIL] set_lit_direct_clang_link: found hidden _finalizeUninitializedArray symbol!\n%s\n", nm_out);
        g_fail++;
        return;
    }

    get_sdk_path(sdk_path, sizeof(sdk_path));
    snprintf(cmd, sizeof(cmd),
             "clang -arch arm64 -isysroot %s -L %s/usr/lib/swift -Wl,-rpath,/usr/lib/swift "
             "-framework Foundation %s -lswiftCore -lswiftSwiftOnoneSupport -o %s 2>&1",
             sdk_path, sdk_path, obj, exe);
    if (run_cmd_capture(cmd, out_rc, sizeof(out_rc)) != 0) {
        printf("[FAIL] set_lit_direct_clang_link: direct clang link failed:\n%s\n", out_rc);
        g_fail++;
        return;
    }

    write_text(ref_sw,
               "let iset: Set<Int> = [10, 20, 10, 30]\n"
               "print(iset.count)\nprint(iset.contains(20))\nprint(iset.contains(99))\n"
               "let sset: Set<String> = [\"alpha_heap_string_0001\", \"beta_heap_string_0002\", \"alpha_heap_string_0001\"]\n"
               "print(sset.count)\nprint(sset.contains(\"beta_heap_string_0002\"))\nprint(sset.isEmpty)\n");
    snprintf(cmd, sizeof(cmd), "swiftc %s -o %s 2>&1", ref_sw, ref_exe);
    assert(run_cmd_capture(cmd, out_ref, sizeof(out_ref)) == 0);

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", exe);
    int r1 = run_cmd_capture(cmd, out_rc, sizeof(out_rc));
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", ref_exe);
    int r2 = run_cmd_capture(cmd, out_ref, sizeof(out_ref));
    if (r1 != 0 || r2 != 0 || strcmp(out_rc, out_ref) != 0) {
        printf("[FAIL] set_lit_direct_clang_link: stdout mismatch\n  swiftc:\n%s  ours:\n%s\n",
               out_ref, out_rc);
        g_fail++;
        return;
    }

    if (!check_leaks("set_lit_direct_clang_link", exe)) return;
    printf("[PASS] set_lit_direct_clang_link (no _finalizeUninitializedArray, direct clang link, 0 leaks)\n");
    g_pass++;
}

static bool tc_run(const char *src, const SdkSwiftV2 *v2, uint32_t *out_errs, char *first_err, size_t ecap) {
    Arena arena;
    arena_init(&arena, 64 * 1024);
    ParseResult pres;
    memset(&pres, 0, sizeof(pres));
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pres);
    assert(sf != NULL && pres.ok);

    TcOptions tco;
    memset(&tco, 0, sizeof(tco));
    tco.sdk_v2 = v2;
    tco.print_diags = false;
    tco.check_missing_return = true;
    tco.max_errors = 32;

    TcContext *tc = tc_create(&tco);
    assert(tc != NULL);
    TcResult res;
    memset(&res, 0, sizeof(res));
    bool ok = tc_check_file(tc, sf, &res);
    if (out_errs) *out_errs = res.error_count;
    /* The checker may also say that it cannot type a use. Such a file is not accepted either. */
    uint32_t gaps = tc_gap_count(tc);
    if (first_err && ecap > 0) {
        first_err[0] = '\0';
        uint32_t nd = tc_diag_count(tc);
        for (uint32_t i = 0; i < nd; i++) {
            const TcDiag *d = tc_diag_at(tc, i);
            if (d && d->severity == TC_DIAG_ERROR && d->msg) {
                snprintf(first_err, ecap, "%s", d->msg);
                break;
            }
        }
    }
    tc_destroy(tc);
    arena_free(&arena);
    return ok && res.error_count == 0 && gaps == 0;
}

static void check_tc_suite(const char *mode_name, const SdkSwiftV2 *v2) {
    const char *valid_src =
        "import CoreGraphics\n"
        "import UIKit\n"
        "import SwiftUI\n"
        "func testAll() -> CGFloat {\n"
        "    let cgf: CGFloat = 5\n"
        "    let s0 = CGSize()\n"
        "    let s1 = CGSize(width: 12, height: 24)\n"
        "    let s2 = CGSize(width: 12.5, height: 24.5)\n"
        "    let s3 = CGSize(width: cgf, height: cgf)\n"
        "    let sz: CGSize = .zero\n"
        "    let p0 = CGPoint()\n"
        "    let p1 = CGPoint(x: 1, y: 2)\n"
        "    let p2 = CGPoint(x: 1.5, y: 2.5)\n"
        "    let p3 = CGPoint(x: cgf, y: cgf)\n"
        "    let pz: CGPoint = .zero\n"
        "    let r0 = CGRect()\n"
        "    let r1 = CGRect(origin: p1, size: s1)\n"
        "    let r2 = CGRect(x: 1, y: 2, width: 3, height: 4)\n"
        "    let r3 = CGRect(x: 1.0, y: 2.0, width: 3.0, height: 4.0)\n"
        "    let r4 = CGRect(x: cgf, y: cgf, width: cgf, height: cgf)\n"
        "    let rz: CGRect = .zero\n"
        "    let rn = CGRect.null\n"
        "    let ri = CGRect.infinite\n"
        "    let v0 = CGVector()\n"
        "    let v1 = CGVector(dx: 3, dy: 4)\n"
        "    let v2 = CGVector(dx: 3.5, dy: 4.5)\n"
        "    let v3 = CGVector(dx: cgf, dy: cgf)\n"
        "    let vz: CGVector = .zero\n"
        "    let xf0 = CGAffineTransform()\n"
        "    let xf1 = CGAffineTransform(a: 1, b: 0, c: 0, d: 1, tx: 5, ty: 6)\n"
        "    let xf2 = CGAffineTransform(translationX: 10, y: 20)\n"
        "    let xf3 = CGAffineTransform(scaleX: 2, y: 3)\n"
        "    let xf4 = CGAffineTransform(rotationAngle: 0.5)\n"
        "    let xfi: CGAffineTransform = .identity\n"
        "    let ui0 = UIEdgeInsets()\n"
        "    let ui1 = UIEdgeInsets(top: 1, left: 2, bottom: 3, right: 4)\n"
        "    let uiz: UIEdgeInsets = .zero\n"
        "    let ei0 = EdgeInsets()\n"
        "    let ei1 = EdgeInsets(top: 1, leading: 2, bottom: 3, trailing: 4)\n"
        "    return s0.width + s1.height + s2.width + s3.height + sz.width +\n"
        "           p0.x + p1.y + p2.x + p3.y + pz.x +\n"
        "           r0.origin.x + r1.size.height + r2.width + r3.height + r4.minX +\n"
        "           rz.midX + rn.maxX + ri.minY + r1.midY + r1.maxY +\n"
        "           v0.dx + v1.dy + v2.dx + v3.dy + vz.dx +\n"
        "           xf0.a + xf1.b + xf2.c + xf3.d + xf4.tx + xfi.ty +\n"
        "           ui0.top + ui1.left + ui1.bottom + ui1.right + uiz.top +\n"
        "           ei0.top + ei1.leading + ei1.bottom + ei1.trailing\n"
        "}\n";

    uint32_t errs = 0;
    char msg[256];
    if (!tc_run(valid_src, v2, &errs, msg, sizeof(msg))) {
        printf("[FAIL] typecheck_geom (%s valid): errs=%u first='%s'\n", mode_name, errs, msg);
        g_fail++;
        return;
    }

    const char *invalids[] = {
        "import CoreGraphics\nlet x = CGSize(bad: 1, height: 2)\n",
        "import CoreGraphics\nlet x = CGSize(width: \"nope\", height: 2)\n",
        "import CoreGraphics\nlet x = CGSize.nonexistent\n",
        "import CoreGraphics\nlet s = CGSize(width: 1, height: 2)\nlet y = s.depth\n",
        "import CoreGraphics\nlet x = CGPoint(x: 1)\n",
        "import CoreGraphics\nlet x = CGRect(origin: 1, size: 2)\n",
        "import CoreGraphics\nlet x = CGVector(dx: \"a\", dy: 2)\n",
        "import CoreGraphics\nlet x = CGAffineTransform(translationX: 10, bad: 20)\n",
        "import UIKit\nlet x = UIEdgeInsets(top: 1, leading: 2, bottom: 3, trailing: 4)\n",
        "import SwiftUI\nlet x = EdgeInsets(top: 1, left: 2, bottom: 3, right: 4)\n",
        "import SwiftUI\nlet x = EdgeInsets.zero\n",
    };
    for (size_t i = 0; i < sizeof(invalids) / sizeof(invalids[0]); i++) {
        if (tc_run(invalids[i], v2, &errs, msg, sizeof(msg))) {
            printf("[FAIL] typecheck_geom (%s invalid #%zu): unexpectedly passed!\n%s\n",
                   mode_name, i, invalids[i]);
            g_fail++;
            return;
        }
    }

    printf("[PASS] typecheck_geom_%s (all 7 structs valid + %zu invalid checks)\n",
           mode_name, sizeof(invalids) / sizeof(invalids[0]));
    g_pass++;
}

static void test_typecheck_geom_structs(void) {
    check_tc_suite("fallback", NULL);
    if (access("sdk/ios_sim_swift_sdk_full.bin", R_OK) == 0) {
        SdkSwiftV2 *v2 = sdk_v2_open("sdk/ios_sim_swift_sdk_full.bin");
        assert(v2 != NULL);
        check_tc_suite("rswk2", v2);
        sdk_v2_close(v2);
    } else {
        printf("[SKIP] typecheck_geom_rswk2 (no sdk bin)\n");
    }
}

int main(void) {
    test_struct_methods_rapidc_to_swiftc();
    test_struct_methods_swiftc_to_rapidc();
    test_set_lit_direct_clang_link();
    test_typecheck_geom_structs();
    printf("\n=== test_wave18c: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
