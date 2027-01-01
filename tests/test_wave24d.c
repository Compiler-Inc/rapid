/*
 * test_wave24d.c — Wave-24D differential Swift 6.4.4 mangling, arm64 ABI layout,
 * extra-inhabitant, ValueWitnessFlags, resilience, and calling-convention suite.
 *
 * Verified live against xcrun swiftc 6.4.4 (arm64-apple-macosx27.3.0).
 */
#include "../src/codegen_abi.h"
#include "../src/swift_mangle.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "  FAIL [%d]: %s\n", __LINE__, (msg)); \
    } \
} while (0)

#define CHECK_EQ_STR(got, exp, label) do { \
    if (strcmp((got), (exp)) == 0) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "  FAIL [%d] %s:\n    got: %s\n    exp: %s\n", \
                __LINE__, (label), (got), (exp)); \
    } \
} while (0)

static char *read_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    if (out_len) *out_len = n;
    return buf;
}

static bool has_symbol(const char *nm_text, const char *sym) {
    const char *p = nm_text;
    size_t slen = strlen(sym);
    while ((p = strstr(p, sym)) != NULL) {
        char before = (p == nm_text) ? '\n' : p[-1];
        char after = p[slen];
        if ((before == ' ' || before == '\t' || before == '\n') &&
            (after == '\n' || after == '\r' || after == '\0' || after == ' ')) {
            return true;
        }
        p += 1;
    }
    return false;
}

static void check_mangle_sym(const char *nm_text, const char *got, const char *label) {
    if (has_symbol(nm_text, got)) {
        g_pass++;
    } else {
        g_fail++;
        fprintf(stderr, "  FAIL [%d] mangle %s not in swiftc output:\n    got: %s\n",
                __LINE__, label, got);
    }
}

static void check_vwt_oracle(const char *out_text, const char *name, const CgAbiLayout *l) {
    uint32_t flags = cg_abi_vwt_flags(l);
    char exp[192];
    snprintf(exp, sizeof(exp), "%s: size=%u stride=%u align=%u xi=%u flags=0x%x\n",
             name, l->size, l->stride, l->align, l->xi_count, flags);
    if (strstr(out_text, exp) != NULL) {
        g_pass++;
    } else {
        g_fail++;
        char needle[128];
        snprintf(needle, sizeof(needle), "\n%s:", name);
        const char *hit = strstr(out_text, needle);
        if (!hit && strncmp(out_text, name, strlen(name)) == 0 && out_text[strlen(name)] == ':') {
            hit = out_text;
        } else if (hit) {
            hit += 1;
        }
        char line[192] = "(missing)";
        if (hit) {
            size_t i = 0;
            while (hit[i] && hit[i] != '\n' && i < sizeof(line) - 1) {
                line[i] = hit[i];
                i++;
            }
            line[i] = '\0';
        }
        fprintf(stderr, "  FAIL [%d] vwt %s:\n    got: %s: size=%u stride=%u align=%u xi=%u flags=0x%x\n    exp: %s\n",
                __LINE__, name, name, l->size, l->stride, l->align, l->xi_count, flags, line);
    }
}

static SmType st_prim(SmTypeKind k) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = k;
    return t;
}

static SmType st_nom(const char *mod, const SmNominalSeg *path, int npath) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_NOMINAL;
    t.module = mod;
    t.path = path;
    t.npath = npath;
    return t;
}

static SmType st_nom_gen(const char *mod, const SmNominalSeg *path, int npath,
                         const SmType *const *args, int nargs) {
    SmType t = st_nom(mod, path, npath);
    t.gen_args = args;
    t.ngen_args = nargs;
    return t;
}

static SmType st_gp(int depth, int idx) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_GENERIC_PARAM;
    t.gp_depth = depth;
    t.gp_index = idx;
    return t;
}

static SmType st_dep(const SmType *base, const char *name) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_DEP_MEMBER;
    t.dep_base = base;
    t.dep_name = name;
    return t;
}

static SmType st_inout(const SmType *inner) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_INOUT;
    t.inner = inner;
    return t;
}

static SmType st_tuple(const SmTupleElem *elems, int nelems) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_TUPLE;
    t.tuple_elems = elems;
    t.ntuple_elems = nelems;
    return t;
}

static SmType st_closure(const SmType *const *params, int nparams, const SmType *ret,
                         bool esc, bool send, bool ma, bool is_async, bool is_thr,
                         const SmType *err_ty) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = SM_TY_CLOSURE;
    t.fn_params = params;
    t.nfn_params = nparams;
    t.fn_ret = ret;
    t.fn_escaping = esc;
    t.fn_sendable = send;
    t.fn_main_actor = ma;
    t.fn_async = is_async;
    t.fn_throws = is_thr;
    t.fn_error_ty = err_ty;
    return t;
}

static void run_mangle_oracle_tests(void) {
    const char *swift_path = "/tmp/w24d_mangle_oracle.swift";
    const char *obj_path   = "/tmp/w24d_mangle_oracle.o";
    const char *nm_path    = "/tmp/w24d_mangle_oracle.nm";

    FILE *f = fopen(swift_path, "wb");
    CHECK(f != NULL, "open mangle oracle swift file");
    if (!f) return;

    fputs(
        "postfix operator ++\n"
        "infix operator &&&\n"
        "infix operator ...\n"
        "public struct Vec {\n"
        "    public var x: Int\n"
        "    public var y: Int\n"
        "    public init(x: Int, y: Int) { self.x = x; self.y = y }\n"
        "    public static func + (lhs: Vec, rhs: Vec) -> Vec { Vec(x: lhs.x + rhs.x, y: lhs.y + rhs.y) }\n"
        "    public static func - (lhs: Vec, rhs: Vec) -> Vec { Vec(x: lhs.x - rhs.x, y: lhs.y - rhs.y) }\n"
        "    public static func * (lhs: Vec, rhs: Int) -> Vec { Vec(x: lhs.x * rhs, y: lhs.y * rhs) }\n"
        "    public static func / (lhs: Vec, rhs: Int) -> Vec { Vec(x: lhs.x / rhs, y: lhs.y / rhs) }\n"
        "    public static func % (lhs: Vec, rhs: Int) -> Vec { Vec(x: lhs.x % rhs, y: lhs.y % rhs) }\n"
        "    public static func == (lhs: Vec, rhs: Vec) -> Bool { lhs.x == rhs.x && lhs.y == rhs.y }\n"
        "    public static func != (lhs: Vec, rhs: Vec) -> Bool { !(lhs == rhs) }\n"
        "    public static func < (lhs: Vec, rhs: Vec) -> Bool { lhs.x < rhs.x }\n"
        "    public static func <= (lhs: Vec, rhs: Vec) -> Bool { lhs.x <= rhs.x }\n"
        "    public static func > (lhs: Vec, rhs: Vec) -> Bool { lhs.x > rhs.x }\n"
        "    public static func >= (lhs: Vec, rhs: Vec) -> Bool { lhs.x >= rhs.x }\n"
        "    public static func += (lhs: inout Vec, rhs: Vec) { lhs.x += rhs.x; lhs.y += rhs.y }\n"
        "    public static prefix func - (v: Vec) -> Vec { Vec(x: -v.x, y: -v.y) }\n"
        "    public static prefix func ! (v: Vec) -> Bool { v.x == 0 }\n"
        "    public static postfix func ++ (v: Vec) -> Vec { Vec(x: v.x + 1, y: v.y + 1) }\n"
        "    public static func &&& (lhs: Vec, rhs: Vec) -> Vec { lhs }\n"
        "    public static func ... (lhs: Vec, rhs: Vec) -> Vec { lhs }\n"
        "}\n"
        "public func withDefaults(a: Int = 1, b: String = \"hi\", c: Bool = false) -> Int { a }\n"
        "public struct SDef {\n"
        "    public func m(x: Int = 10, y: Double = 2.5) -> Double { Double(x) + y }\n"
        "    public init(p: Int = 0, q: String = \"\") {}\n"
        "}\n"
        "public struct Outer {\n"
        "    public struct Inner {\n"
        "        public enum Kind { case a, b(Int) }\n"
        "        public func f(_ k: Kind) -> Int { 0 }\n"
        "    }\n"
        "    public struct GenInner<T> {\n"
        "        public var value: T\n"
        "        public func get() -> T { value }\n"
        "    }\n"
        "}\n"
        "public struct OuterGen<A> {\n"
        "    public struct InnerGen<B> { public var a: A; public var b: B }\n"
        "}\n"
        "public struct Pair<A, B> {\n"
        "    public var first: A\n"
        "    public var second: B\n"
        "    public func swap() -> Pair<B, A> { Pair<B, A>(first: second, second: first) }\n"
        "}\n"
        "public struct Triple<A, B, C> {\n"
        "    public var a: A; public var b: B; public var c: C\n"
        "    public func take() -> (A, B, C) { (a, b, c) }\n"
        "}\n"
        "public func useMultiGen(_ p: Pair<Int, String>, _ t: Triple<Bool, Double, Int>) -> Pair<String, Int> {\n"
        "    Pair<String, Int>(first: p.second, second: p.first)\n"
        "}\n"
        "public func useNestedGen(_ g: Outer.GenInner<Pair<Int, Bool>>) -> Int { 0 }\n"
        "public func useDoubleGen(_ g: OuterGen<Int>.InnerGen<String>) -> Int { 0 }\n"
        "public func useNestedType(_ k: Outer.Inner.Kind) -> Outer.Inner { Outer.Inner() }\n"
        "public protocol Drawable {\n"
        "    associatedtype Canvas\n"
        "    func draw(on canvas: Canvas) -> Int\n"
        "    var area: Double { get }\n"
        "}\n"
        "extension Vec: Drawable {\n"
        "    public typealias Canvas = String\n"
        "    public func draw(on canvas: String) -> Int { x + y }\n"
        "    public var area: Double { Double(x * y) }\n"
        "}\n"
        "public protocol Printable { func render() -> String }\n"
        "public protocol Named: Printable { var name: String { get } }\n"
        "extension Outer.Inner: Printable { public func render() -> String { \"inner\" } }\n"
        "public func genericDraw<T: Drawable>(_ item: T, on c: T.Canvas) -> Int { item.draw(on: c) }\n"
        "public func multiConstraint<T: Drawable, U: Printable>(_ a: T, _ b: U) -> String where T.Canvas == String { b.render() }\n"
        "public func makeOpaque() -> some Printable { Outer.Inner() }\n"
        "public func makeOpaqueAsync() async -> some Printable { Outer.Inner() }\n"
        "public struct OpaqueHolder {\n"
        "    public var view: some Printable { Outer.Inner() }\n"
        "    public func make(flag: Bool) -> some Printable { Outer.Inner() }\n"
        "}\n"
        "public enum MyErr: Error { case bad }\n"
        "public func asyncFn(_ x: Int) async -> String { \"\" }\n"
        "public func throwsFn(_ x: Int) throws -> Int { x }\n"
        "public func asyncThrowsFn(_ x: Int) async throws -> String { \"\" }\n"
        "public func typedThrowsFn(_ x: Int) throws(MyErr) -> Int { x }\n"
        "public func asyncTypedThrowsFn(_ x: Int) async throws(MyErr) -> Int { x }\n"
        "public func rethrowsFn(_ f: () throws -> Int) rethrows -> Int { try f() }\n"
        "public func useClosures(\n"
        "    a: @escaping (Int, String) -> Bool,\n"
        "    b: (Double) -> Void,\n"
        "    c: @escaping () async throws -> Int,\n"
        "    d: @escaping @Sendable (Int) -> Int\n"
        ") -> Int { 0 }\n"
        "public struct Calc {\n"
        "    public var base: Int\n"
        "    public func add(_ x: Int) -> Int { base + x }\n"
        "    public static func mul(_ a: Int, _ b: Int) -> Int { a * b }\n"
        "}\n"
        "public func makeCurry(_ c: Calc) -> (Int) -> Int { c.add }\n"
        "public func makeUnboundCurry() -> (Calc) -> (Int) -> Int { Calc.add }\n"
        "public func makeStaticCurry() -> (Int, Int) -> Int { Calc.mul }\n",
        f);
    fclose(f);

    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -module-name W24DOrc -parse-as-library -Onone -emit-object -o %s %s && nm %s > %s",
             obj_path, swift_path, obj_path, nm_path);
    int rc = system(cmd);
    CHECK(rc == 0, "compile swiftc mangling oracle");
    if (rc != 0) return;

    size_t nmlen = 0;
    char *nm = read_entire_file(nm_path, &nmlen);
    CHECK(nm != NULL && nmlen > 0, "read nm output");
    if (!nm) return;

    const char *M = "W24DOrc";
    char got[512];

    SmType ty_v  = st_prim(SM_TY_VOID);
    SmType ty_i  = st_prim(SM_TY_INT);
    SmType ty_d  = st_prim(SM_TY_DOUBLE);
    SmType ty_b  = st_prim(SM_TY_BOOL);
    SmType ty_s  = st_prim(SM_TY_STRING);
    SmType ty_qr = st_prim(SM_TY_OPAQUE);
    SmType g0    = st_gp(0, 0);
    SmType g1    = st_gp(0, 1);

    SmNominalSeg seg_vec[]   = { { "Vec", 'V' } };
    SmNominalSeg seg_sdef[]  = { { "SDef", 'V' } };
    SmNominalSeg seg_outer[] = { { "Outer", 'V' } };
    SmNominalSeg seg_inner[] = { { "Outer", 'V' }, { "Inner", 'V' } };
    SmNominalSeg seg_kind[]  = { { "Outer", 'V' }, { "Inner", 'V' }, { "Kind", 'O' } };
    SmNominalSeg seg_genin[] = { { "Outer", 'V' }, { "GenInner", 'V' } };
    SmNominalSeg seg_ogen[]  = { { "OuterGen", 'V' }, { "InnerGen", 'V' } };
    SmNominalSeg seg_pair[]  = { { "Pair", 'V' } };
    SmNominalSeg seg_tri[]   = { { "Triple", 'V' } };
    SmNominalSeg seg_oph[]   = { { "OpaqueHolder", 'V' } };
    SmNominalSeg seg_err[]   = { { "MyErr", 'O' } };
    SmNominalSeg seg_calc[]  = { { "Calc", 'V' } };
    SmNominalSeg seg_draw[]  = { { "Drawable", 'P' } };
    SmNominalSeg seg_print[] = { { "Printable", 'P' } };

    SmType ty_vec   = st_nom(M, seg_vec, 1);
    SmType ty_vec_z = st_inout(&ty_vec);
    SmType ty_inner = st_nom(M, seg_inner, 2);
    SmType ty_kind  = st_nom(M, seg_kind, 3);
    SmType ty_err   = st_nom(M, seg_err, 1);
    SmType ty_calc  = st_nom(M, seg_calc, 1);
    SmType ty_draw  = st_nom(M, seg_draw, 1);
    SmType ty_print = st_nom(M, seg_print, 1);

    /* 1. Operator character encoding unit checks */
    char openc[32];
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "+") && strcmp(openc, "p") == 0, "op + -> p");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "-") && strcmp(openc, "s") == 0, "op - -> s");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "*") && strcmp(openc, "m") == 0, "op * -> m");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "/") && strcmp(openc, "d") == 0, "op / -> d");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "%") && strcmp(openc, "r") == 0, "op % -> r");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "==") && strcmp(openc, "ee") == 0, "op == -> ee");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "!=") && strcmp(openc, "ne") == 0, "op != -> ne");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "<=") && strcmp(openc, "le") == 0, "op <= -> le");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), ">=") && strcmp(openc, "ge") == 0, "op >= -> ge");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "&&&") && strcmp(openc, "aaa") == 0, "op &&& -> aaa");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "...") && strcmp(openc, "zzz") == 0, "op ... -> zzz");
    CHECK(sm_mangle_operator_name(openc, sizeof(openc), "~^|?") && strcmp(openc, "txoq") == 0, "op ~^|? -> txoq");
    CHECK(!sm_mangle_operator_name(openc, sizeof(openc), "a"), "invalid op char rejected");

    /* 2. Operator functions (17 live symbols!) */
    SmParamSpec p_vv[] = { { NULL, &ty_vec }, { NULL, &ty_vec } };
    SmParamSpec p_vi[] = { { NULL, &ty_vec }, { NULL, &ty_i } };
    SmParamSpec p_zv[] = { { NULL, &ty_vec_z }, { NULL, &ty_vec } };
    SmParamSpec p_v1[] = { { NULL, &ty_vec } };

    struct { const char *op; SmOperatorKind ok; const SmParamSpec *ps; int np; const SmType *ret; const char *lbl; } ops[] = {
        { "+",   SM_OP_INFIX,   p_vv, 2, &ty_vec, "Vec.+" },
        { "-",   SM_OP_INFIX,   p_vv, 2, &ty_vec, "Vec.-" },
        { "*",   SM_OP_INFIX,   p_vi, 2, &ty_vec, "Vec.*" },
        { "/",   SM_OP_INFIX,   p_vi, 2, &ty_vec, "Vec./" },
        { "%",   SM_OP_INFIX,   p_vi, 2, &ty_vec, "Vec.%" },
        { "==",  SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.==" },
        { "!=",  SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.!=" },
        { "<",   SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.<" },
        { "<=",  SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.<=" },
        { ">",   SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.>" },
        { ">=",  SM_OP_INFIX,   p_vv, 2, &ty_b,   "Vec.>=" },
        { "+=",  SM_OP_INFIX,   p_zv, 2, &ty_v,   "Vec.+=" },
        { "-",   SM_OP_PREFIX,  p_v1, 1, &ty_vec, "Vec.prefix-" },
        { "!",   SM_OP_PREFIX,  p_v1, 1, &ty_b,   "Vec.prefix!" },
        { "++",  SM_OP_POSTFIX, p_v1, 1, &ty_vec, "Vec.postfix++" },
        { "&&&", SM_OP_INFIX,   p_vv, 2, &ty_vec, "Vec.&&&" },
        { "...", SM_OP_INFIX,   p_vv, 2, &ty_vec, "Vec...." },
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        SmFuncSpec fo = { M, seg_vec, 1, false, NULL, NULL, 0, ops[i].op, ops[i].ps, ops[i].np, ops[i].ret, true, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_operator_func(got, sizeof(got), &fo, ops[i].op, ops[i].ok), ops[i].lbl);
        check_mangle_sym(nm, got, ops[i].lbl);
    }

    /* 3. Default argument generators (7 live symbols!) */
    SmParamSpec p_def[] = { { "a", &ty_i }, { "b", &ty_s }, { "c", &ty_b } };
    SmFuncSpec f_def = { M, NULL, 0, false, NULL, NULL, 0, "withDefaults", p_def, 3, &ty_i, false, false, false, NULL, 0, NULL, 0 };
    CHECK(sm_mangle_default_arg_gen(got, sizeof(got), &f_def, 0), "withDefaults def 0"); check_mangle_sym(nm, got, "withDefaults def 0");
    CHECK(sm_mangle_default_arg_gen(got, sizeof(got), &f_def, 1), "withDefaults def 1"); check_mangle_sym(nm, got, "withDefaults def 1");
    CHECK(sm_mangle_default_arg_gen(got, sizeof(got), &f_def, 2), "withDefaults def 2"); check_mangle_sym(nm, got, "withDefaults def 2");

    SmParamSpec p_mdef[] = { { "x", &ty_i }, { "y", &ty_d } };
    SmFuncSpec f_mdef = { M, seg_sdef, 1, false, NULL, NULL, 0, "m", p_mdef, 2, &ty_d, false, false, false, NULL, 0, NULL, 0 };
    CHECK(sm_mangle_default_arg_gen(got, sizeof(got), &f_mdef, 0), "SDef.m def 0"); check_mangle_sym(nm, got, "SDef.m def 0");
    CHECK(sm_mangle_default_arg_gen(got, sizeof(got), &f_mdef, 1), "SDef.m def 1"); check_mangle_sym(nm, got, "SDef.m def 1");

    SmParamSpec p_idef[] = { { "p", &ty_i }, { "q", &ty_s } };
    SmAccessorSpec a_idef = { M, seg_sdef, 1, NULL, NULL, SM_ACC_INIT_IMPL, p_idef, 2 };
    CHECK(sm_mangle_init_default_arg_gen(got, sizeof(got), &a_idef, 0), "SDef.init def 0"); check_mangle_sym(nm, got, "SDef.init def 0");
    CHECK(sm_mangle_init_default_arg_gen(got, sizeof(got), &a_idef, 1), "SDef.init def 1"); check_mangle_sym(nm, got, "SDef.init def 1");

    /* 4. Multi-arg & nested generic instantiations */
    {
        const SmType *is_args[] = { &ty_i, &ty_s };
        const SmType *si_args[] = { &ty_s, &ty_i };
        const SmType *bdi_args[] = { &ty_b, &ty_d, &ty_i };
        SmType ty_p_is = st_nom_gen(M, seg_pair, 1, is_args, 2);
        SmType ty_p_si = st_nom_gen(M, seg_pair, 1, si_args, 2);
        SmType ty_t_bdi = st_nom_gen(M, seg_tri, 1, bdi_args, 3);
        SmParamSpec pm[] = { { NULL, &ty_p_is }, { NULL, &ty_t_bdi } };
        SmFuncSpec f_mg = { M, NULL, 0, false, NULL, NULL, 0, "useMultiGen", pm, 2, &ty_p_si, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_mg), "useMultiGen"); check_mangle_sym(nm, got, "useMultiGen");

        const SmType *ib_args[] = { &ty_i, &ty_b };
        SmType ty_p_ib = st_nom_gen(M, seg_pair, 1, ib_args, 2);
        const SmType *ng_args[] = { &ty_p_ib };
        SmType ty_ng = st_nom_gen(M, seg_genin, 2, ng_args, 1);
        ty_ng.gen_empty_outer = true;
        SmParamSpec png[] = { { NULL, &ty_ng } };
        SmFuncSpec f_ng = { M, NULL, 0, false, NULL, NULL, 0, "useNestedGen", png, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_ng), "useNestedGen"); check_mangle_sym(nm, got, "useNestedGen");

        const SmType *og_out[] = { &ty_i };
        const SmType *og_in[]  = { &ty_s };
        SmType ty_dg = st_nom_gen(M, seg_ogen, 2, og_in, 1);
        ty_dg.gen_outer_args = og_out;
        ty_dg.ngen_outer_args = 1;
        SmParamSpec pdg[] = { { NULL, &ty_dg } };
        SmFuncSpec f_dg = { M, NULL, 0, false, NULL, NULL, 0, "useDoubleGen", pdg, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_dg), "useDoubleGen"); check_mangle_sym(nm, got, "useDoubleGen");

        SmParamSpec pnt[] = { { NULL, &ty_kind } };
        SmFuncSpec f_nt = { M, NULL, 0, false, NULL, NULL, 0, "useNestedType", pnt, 1, &ty_inner, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_nt), "useNestedType"); check_mangle_sym(nm, got, "useNestedType");

        const SmType *ba_args[] = { &g1, &g0 };
        SmType ty_p_ba = st_nom_gen(M, seg_pair, 1, ba_args, 2);
        SmFuncSpec f_sw = { M, seg_pair, 1, false, NULL, NULL, 0, "swap", NULL, 0, &ty_p_ba, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_sw), "Pair.swap"); check_mangle_sym(nm, got, "Pair.swap");

        SmType g2 = st_gp(0, 2);
        SmTupleElem take_elems[] = { { NULL, &g0 }, { NULL, &g1 }, { NULL, &g2 } };
        SmType ty_take_ret = st_tuple(take_elems, 3);
        SmFuncSpec f_tk = { M, seg_tri, 1, false, NULL, NULL, 0, "take", NULL, 0, &ty_take_ret, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_tk), "Triple.take"); check_mangle_sym(nm, got, "Triple.take");

        SmParamSpec pof[] = { { NULL, &ty_kind } };
        SmFuncSpec f_of = { M, seg_inner, 2, false, NULL, NULL, 0, "f", pof, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_of), "Outer.Inner.f"); check_mangle_sym(nm, got, "Outer.Inner.f");
    }

    /* 5. Generic functions with associated types & multi-constraints */
    {
        SmType t_canvas = st_dep(&g0, "Canvas");
        SmParamSpec pgd[] = { { NULL, &g0 }, { "on", &t_canvas } };
        SmGenReqSpec r_gd[] = { { &g0, &ty_draw, false } };
        SmFuncSpec f_gd = { M, NULL, 0, false, NULL, NULL, 0, "genericDraw", pgd, 2, &ty_i, false, false, false, NULL, 1, r_gd, 1 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_gd), "genericDraw"); check_mangle_sym(nm, got, "genericDraw");

        SmParamSpec pmc[] = { { NULL, &g0 }, { NULL, &g1 } };
        SmGenReqSpec r_mc[] = {
            { &g0, &ty_draw, false },
            { &g1, &ty_print, false },
            { &t_canvas, &ty_s, true },
        };
        SmFuncSpec f_mc = { M, NULL, 0, false, NULL, NULL, 0, "multiConstraint", pmc, 2, &ty_s, false, false, false, NULL, 2, r_mc, 3 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_mc), "multiConstraint"); check_mangle_sym(nm, got, "multiConstraint");
    }

    /* 6. Protocol descriptors, conformances, witness tables & witness thunks */
    CHECK(sm_mangle_protocol_desc(got, sizeof(got), M, "Drawable", "Mp"), "Drawable.Mp"); check_mangle_sym(nm, got, "Drawable.Mp");
    CHECK(sm_mangle_protocol_desc(got, sizeof(got), M, "Drawable", "TL"), "Drawable.TL"); check_mangle_sym(nm, got, "Drawable.TL");
    CHECK(sm_mangle_protocol_desc(got, sizeof(got), M, "Printable", "Mp"), "Printable.Mp"); check_mangle_sym(nm, got, "Printable.Mp");
    CHECK(sm_mangle_protocol_desc(got, sizeof(got), M, "Named", "Mp"), "Named.Mp"); check_mangle_sym(nm, got, "Named.Mp");
    CHECK(sm_mangle_assoc_type_desc(got, sizeof(got), "Canvas", M, "Drawable"), "Drawable.Canvas.PTl"); check_mangle_sym(nm, got, "Drawable.Canvas.PTl");
    CHECK(sm_mangle_base_proto_desc(got, sizeof(got), M, "Named", M, "Printable"), "Named:Printable.Tb"); check_mangle_sym(nm, got, "Named:Printable.Tb");

    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_vec, 1, M, "Drawable", "Mc", false), "Vec:Drawable.Mc"); check_mangle_sym(nm, got, "Vec:Drawable.Mc");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_vec, 1, M, "Drawable", "WP", false), "Vec:Drawable.WP"); check_mangle_sym(nm, got, "Vec:Drawable.WP");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_vec, 1, M, "Drawable", "MA", false), "Vec:Drawable.MA"); check_mangle_sym(nm, got, "Vec:Drawable.MA");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_inner, 2, M, "Printable", "Mc", false), "Inner:Printable.Mc"); check_mangle_sym(nm, got, "Inner:Printable.Mc");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_inner, 2, M, "Printable", "WP", false), "Inner:Printable.WP"); check_mangle_sym(nm, got, "Inner:Printable.WP");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_err, 1, "Swift", "Equatable", "Mc", false), "MyErr:SQ.Mc"); check_mangle_sym(nm, got, "MyErr:SQ.Mc");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_err, 1, "Swift", "Hashable", "Mc", false), "MyErr:SH.Mc"); check_mangle_sym(nm, got, "MyErr:SH.Mc");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_err, 1, "Swift", "Error", "Mc", false), "MyErr:Error.Mc"); check_mangle_sym(nm, got, "MyErr:Error.Mc");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_err, 1, "Swift", "Equatable", "Wl", true), "MyErr:SQ.Wl"); check_mangle_sym(nm, got, "MyErr:SQ.Wl");
    CHECK(sm_mangle_conformance_sym(got, sizeof(got), M, seg_err, 1, "Swift", "Hashable", "Wl", true), "MyErr:SH.Wl"); check_mangle_sym(nm, got, "MyErr:SH.Wl");
    CHECK(sm_mangle_base_conf_getter(got, sizeof(got), M, seg_err, 1, "Swift", "Hashable", "Swift", "Equatable"), "MyErr:SH->SQ.Wb"); check_mangle_sym(nm, got, "MyErr:SH->SQ.Wb");

    {
        SmParamSpec p_vd[] = { { "on", &ty_s } };
        SmFuncSpec f_vd = { M, seg_vec, 1, false, NULL, NULL, 0, "draw", p_vd, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_vd), "Vec.draw(on:)");
        check_mangle_sym(nm, got, "Vec.draw(on:)");

        SmType t_canvas = st_dep(&g0, "Canvas");
        SmParamSpec p_dr[] = { { "on", &t_canvas } };
        SmFuncSpec f_dr = { M, NULL, 0, false, NULL, NULL, 0, "draw", p_dr, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_vec, 1, M, "Drawable", &f_dr, false), "Vec:Drawable.draw TW");
        check_mangle_sym(nm, got, "Vec:Drawable.draw TW");

        SmFuncSpec f_ar = { M, NULL, 0, false, NULL, NULL, 0, "area", NULL, 0, &ty_d, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_vec, 1, M, "Drawable", &f_ar, true), "Vec:Drawable.area vgTW");
        check_mangle_sym(nm, got, "Vec:Drawable.area vgTW");

        SmFuncSpec f_rn = { M, NULL, 0, false, NULL, NULL, 0, "render", NULL, 0, &ty_s, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_inner, 2, M, "Printable", &f_rn, false), "Inner:Printable.render TW");
        check_mangle_sym(nm, got, "Inner:Printable.render TW");

        SmParamSpec p_eq[] = { { NULL, &g0 }, { NULL, &g0 } };
        SmFuncSpec f_eq = { M, NULL, 0, false, NULL, NULL, 0, "==", p_eq, 2, &ty_b, true, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_op_thunk(got, sizeof(got), M, seg_err, 1, "Swift", "Equatable", "==", SM_OP_INFIX, &f_eq), "MyErr:SQ.== TW");
        check_mangle_sym(nm, got, "MyErr:SQ.== TW");

        SmFuncSpec f_hv = { M, NULL, 0, false, NULL, NULL, 0, "hashValue", NULL, 0, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_err, 1, "Swift", "Hashable", &f_hv, true), "MyErr:SH.hashValue vgTW");
        check_mangle_sym(nm, got, "MyErr:SH.hashValue vgTW");

        SmFuncSpec f_dm = { M, NULL, 0, false, NULL, NULL, 0, "_domain", NULL, 0, &ty_s, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_err, 1, "Swift", "Error", &f_dm, true), "MyErr:Error._domain vgTW");
        check_mangle_sym(nm, got, "MyErr:Error._domain vgTW");

        SmFuncSpec f_cd = { M, NULL, 0, false, NULL, NULL, 0, "_code", NULL, 0, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_protocol_witness_thunk(got, sizeof(got), M, seg_err, 1, "Swift", "Error", &f_cd, true), "MyErr:Error._code vgTW");
        check_mangle_sym(nm, got, "MyErr:Error._code vgTW");
    }

    /* 7. Opaque return descriptors (QOMQ, vpQOMQ) */
    {
        SmFuncSpec f_op = { M, NULL, 0, false, NULL, NULL, 0, "makeOpaque", NULL, 0, &ty_qr, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_op), "makeOpaque"); check_mangle_sym(nm, got, "makeOpaque");
        CHECK(sm_mangle_opaque_desc(got, sizeof(got), &f_op), "makeOpaque QOMQ"); check_mangle_sym(nm, got, "makeOpaque QOMQ");

        SmFuncSpec f_oa = { M, NULL, 0, false, NULL, NULL, 0, "makeOpaqueAsync", NULL, 0, &ty_qr, false, true, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_oa), "makeOpaqueAsync"); check_mangle_sym(nm, got, "makeOpaqueAsync");
        CHECK(sm_mangle_async_tu(got, sizeof(got), &f_oa), "makeOpaqueAsync Tu"); check_mangle_sym(nm, got, "makeOpaqueAsync Tu");
        CHECK(sm_mangle_async_resume(got, sizeof(got), &f_oa, 0), "makeOpaqueAsync TY0_"); check_mangle_sym(nm, got, "makeOpaqueAsync TY0_");
        CHECK(sm_mangle_opaque_desc(got, sizeof(got), &f_oa), "makeOpaqueAsync QOMQ"); check_mangle_sym(nm, got, "makeOpaqueAsync QOMQ");

        SmAccessorSpec a_view = { M, seg_oph, 1, "view", &ty_qr, SM_ACC_VG, NULL, 0 };
        CHECK(sm_mangle_accessor(got, sizeof(got), &a_view), "OpaqueHolder.view vg"); check_mangle_sym(nm, got, "OpaqueHolder.view vg");
        CHECK(sm_mangle_opaque_prop_desc(got, sizeof(got), &a_view), "OpaqueHolder.view vpQOMQ"); check_mangle_sym(nm, got, "OpaqueHolder.view vpQOMQ");

        SmParamSpec p_om[] = { { "flag", &ty_b } };
        SmFuncSpec f_om = { M, seg_oph, 1, false, NULL, NULL, 0, "make", p_om, 1, &ty_qr, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_om), "OpaqueHolder.make"); check_mangle_sym(nm, got, "OpaqueHolder.make");
        CHECK(sm_mangle_opaque_desc(got, sizeof(got), &f_om), "OpaqueHolder.make QOMQ"); check_mangle_sym(nm, got, "OpaqueHolder.make QOMQ");
    }

    /* 8. Async / throws / typed throws / rethrows / closures */
    {
        SmParamSpec pi1[] = { { NULL, &ty_i } };
        SmFuncSpec fa = { M, NULL, 0, false, NULL, NULL, 0, "asyncFn", pi1, 1, &ty_s, false, true, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &fa), "asyncFn"); check_mangle_sym(nm, got, "asyncFn");
        CHECK(sm_mangle_async_tu(got, sizeof(got), &fa), "asyncFn Tu"); check_mangle_sym(nm, got, "asyncFn Tu");
        CHECK(sm_mangle_async_resume(got, sizeof(got), &fa, 0), "asyncFn TY0_"); check_mangle_sym(nm, got, "asyncFn TY0_");

        SmFuncSpec ft = { M, NULL, 0, false, NULL, NULL, 0, "throwsFn", pi1, 1, &ty_i, false, false, true, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &ft), "throwsFn"); check_mangle_sym(nm, got, "throwsFn");

        SmFuncSpec fat = { M, NULL, 0, false, NULL, NULL, 0, "asyncThrowsFn", pi1, 1, &ty_s, false, true, true, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &fat), "asyncThrowsFn"); check_mangle_sym(nm, got, "asyncThrowsFn");
        CHECK(sm_mangle_async_tu(got, sizeof(got), &fat), "asyncThrowsFn Tu"); check_mangle_sym(nm, got, "asyncThrowsFn Tu");
        CHECK(sm_mangle_async_resume(got, sizeof(got), &fat, 0), "asyncThrowsFn TY0_"); check_mangle_sym(nm, got, "asyncThrowsFn TY0_");

        SmFuncSpec ftt = { M, NULL, 0, false, NULL, NULL, 0, "typedThrowsFn", pi1, 1, &ty_i, false, false, false, &ty_err, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &ftt), "typedThrowsFn"); check_mangle_sym(nm, got, "typedThrowsFn");

        SmFuncSpec fatt = { M, NULL, 0, false, NULL, NULL, 0, "asyncTypedThrowsFn", pi1, 1, &ty_i, false, true, false, &ty_err, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &fatt), "asyncTypedThrowsFn"); check_mangle_sym(nm, got, "asyncTypedThrowsFn");
        CHECK(sm_mangle_async_tu(got, sizeof(got), &fatt), "asyncTypedThrowsFn Tu"); check_mangle_sym(nm, got, "asyncTypedThrowsFn Tu");

        SmType cb_rt = st_closure(NULL, 0, &ty_i, false, false, false, false, true, NULL);
        SmParamSpec p_rt[] = { { NULL, &cb_rt } };
        SmFuncSpec f_rt = { M, NULL, 0, false, NULL, NULL, 0, "rethrowsFn", p_rt, 1, &ty_i, false, false, true, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_rt), "rethrowsFn"); check_mangle_sym(nm, got, "rethrowsFn");

        const SmType *c1p[] = { &ty_i, &ty_s };
        const SmType *c2p[] = { &ty_d };
        const SmType *c4p[] = { &ty_i };
        SmType c1 = st_closure(c1p, 2, &ty_b, true,  false, false, false, false, NULL);
        SmType c2 = st_closure(c2p, 1, &ty_v, false, false, false, false, false, NULL);
        SmType c3 = st_closure(NULL, 0, &ty_i, true, false, false, true,  true,  NULL);
        SmType c4 = st_closure(c4p, 1, &ty_i, true,  true,  false, false, false, NULL);
        SmParamSpec p_uc[] = { { "a", &c1 }, { "b", &c2 }, { "c", &c3 }, { "d", &c4 } };
        SmFuncSpec f_uc = { M, NULL, 0, false, NULL, NULL, 0, "useClosures", p_uc, 4, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_uc), "useClosures"); check_mangle_sym(nm, got, "useClosures");
    }

    /* 9. Curry & partial apply thunks (verify exact symbols!) */
    {
        const SmType *ii_p[] = { &ty_i };
        SmType cl_ii = st_closure(ii_p, 1, &ty_i, true, false, false, false, false, NULL);
        const SmType *iii_p[] = { &ty_i, &ty_i };
        SmType cl_iii = st_closure(iii_p, 2, &ty_i, true, false, false, false, false, NULL);
        SmParamSpec p_mc[] = { { NULL, &ty_calc } };
        SmFuncSpec f_mc = { M, NULL, 0, false, NULL, NULL, 0, "makeCurry", p_mc, 1, &cl_ii, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_mc), "makeCurry"); check_mangle_sym(nm, got, "makeCurry");

        SmFuncSpec f_sc = { M, NULL, 0, false, NULL, NULL, 0, "makeStaticCurry", NULL, 0, &cl_iii, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_sc), "makeStaticCurry"); check_mangle_sym(nm, got, "makeStaticCurry");
        CHECK(sm_mangle_curry_thunk(got, sizeof(got), &f_sc, &cl_iii, 0, false), "makeStaticCurry cfu_");
        check_mangle_sym(nm, got, "makeStaticCurry cfu_");

        /* Double-curry partial apply forwarder check */
        const char *exp_mc_cfu = "_$s7W24DOrc9makeCurryyS2icAA4CalcVFS2icADcfu_";
        check_mangle_sym(nm, exp_mc_cfu, "oracle has makeCurry cfu_");
        const char *exp_mc_ta = "_$s7W24DOrc9makeCurryyS2icAA4CalcVFS2icADcfu_S2icfu0_TA";
        check_mangle_sym(nm, exp_mc_ta, "oracle has makeCurry TA");

        /* Verify repeat-run substitution compression directly */
        SmTypeSubTable st;
        sm_tsub_init(&st);
        char sbuf[32];
        size_t spos = 0;
        sbuf[0] = '\0';
        CHECK(sm_tsub_emit(sbuf, sizeof(sbuf), &spos, &st, 0), "emit A");
        CHECK(sm_tsub_emit(sbuf, sizeof(sbuf), &spos, &st, 0), "emit A (2x)");
        CHECK_EQ_STR(sbuf, "A2A", "AA + AA -> A2A");
        CHECK(sm_tsub_emit(sbuf, sizeof(sbuf), &spos, &st, 3), "emit D after A2A");
        CHECK_EQ_STR(sbuf, "A2aD", "AA + AA + AD -> A2aD");
        CHECK(sm_tsub_emit(sbuf, sizeof(sbuf), &spos, &st, 3), "emit D repeat");
        CHECK_EQ_STR(sbuf, "A2a2D", "A2aD + AD -> A2a2D");
    }

    (void)seg_outer;
    free(nm);
}

static void run_vwt_and_xi_oracle_tests(void) {
    const char *swift_path = "/tmp/w24d_vwt_oracle.swift";
    const char *bin_path   = "/tmp/w24d_vwt_oracle";
    const char *out_path   = "/tmp/w24d_vwt_oracle.out";

    FILE *f = fopen(swift_path, "wb");
    CHECK(f != NULL, "open vwt oracle swift file");
    if (!f) return;

    fputs(
        "import CoreGraphics\n"
        "class Cls { var x: Int = 0 }\n"
        "struct Empty {}\n"
        "struct SBool { var b: Bool }\n"
        "struct SStr { var s: String }\n"
        "struct SBoolInt { var b: Bool; var i: Int }\n"
        "struct SIntBool { var i: Int; var b: Bool }\n"
        "struct SBoolStr { var b: Bool; var s: String }\n"
        "struct SStrBool { var s: String; var b: Bool }\n"
        "struct SCls { var c: Cls }\n"
        "struct SClsBool { var c: Cls; var b: Bool }\n"
        "struct SPairBB { var a: Bool; var b: Bool }\n"
        "struct B3 { var a: Bool; var b: Bool; var c: Bool }\n"
        "struct SNestedBool { var inner: SBool; var x: Int }\n"
        "struct SNestedStr { var x: Int; var inner: SStr }\n"
        "struct SNestedEmpty { var e: Empty; var b: Bool }\n"
        "struct SF2 { var a: Float; var b: Float }\n"
        "struct SFloatPair { var a: SF2; var b: SF2 }\n"
        "struct SCG2 { var a: CGFloat; var b: CGFloat }\n"
        "struct SCG3 { var a: CGFloat; var b: CGFloat; var c: CGFloat }\n"
        "struct SCG4 { var a: CGFloat; var b: CGFloat; var c: CGFloat; var d: CGFloat }\n"
        "struct SCGD2 { var a: CGFloat; var b: Double }\n"
        "struct Big32 { var a: Int; var b: Int; var c: Int; var d: Int }\n"
        "struct Str2 { var a: String; var b: String }\n"
        "enum NoPay0 { case a }\n"
        "enum NoPay2 { case a, b }\n"
        "enum NoPay5 { case a, b, c, d, e }\n"
        "enum SingleBool { case v(Bool), e1, e2 }\n"
        "enum SingleNoPay { case v(NoPay5), e1, e2 }\n"
        "enum SingleInt { case v(Int), e1 }\n"
        "enum SingleStr { case v(String), e1, e2, e3 }\n"
        "enum SingleStrWrap { case w(SingleStr), x1, x2 }\n"
        "enum MBB2 { case a(Bool), b(Bool) }\n"
        "enum MBB3 { case a(Bool), b(Bool), c(Bool) }\n"
        "enum MBB4 { case a(Bool), b(Bool), c(Bool), d(Bool) }\n"
        "enum MBB2e1 { case a(Bool), b(Bool), c }\n"
        "enum MBB2e2 { case a(Bool), b(Bool), c, d }\n"
        "enum MBB2e3 { case a(Bool), b(Bool), c, d, e }\n"
        "enum MCC2 { case a(Cls), b(Cls) }\n"
        "enum MCC2e1 { case a(Cls), b(Cls), c }\n"
        "enum MCC2e2 { case a(Cls), b(Cls), c, d }\n"
        "enum MCC3 { case a(Cls), b(Cls), c(Cls) }\n"
        "enum MCC4 { case a(Cls), b(Cls), c(Cls), d(Cls) }\n"
        "enum MB3_2 { case a(B3), b(B3) }\n"
        "enum MB3_2e { case a(B3), b(B3), c }\n"
        "enum MNP2 { case a(NoPay5), b(NoPay5) }\n"
        "enum MNP2e { case a(NoPay5), b(NoPay5), c }\n"
        "enum MultiPair { case a(SPairBB), b(SPairBB), c }\n"
        "enum MultiCS { case a(Cls), b(String) }\n"
        "enum MultiID { case a(Int), b(Double), c }\n"
        "enum NestedSingle { case a(SingleBool), e1, e2 }\n"
        "enum NestedStructBool { case a(SBoolInt), e1, e2 }\n"
        "enum NestedStructStr { case a(SStrBool), e1, e2 }\n"
        "enum NestedTupleBool { case a((Int, Bool)), e1 }\n"
        "enum NestedTupleStr { case a((Bool, String)), e1 }\n"
        "func dump<T>(_ name: String, _ t: T.Type) {\n"
        "    let ptr = unsafeBitCast(t, to: UnsafeRawPointer.self)\n"
        "    let vwt = ptr.load(fromByteOffset: -8, as: UnsafeRawPointer.self)\n"
        "    let size = vwt.load(fromByteOffset: 64, as: Int.self)\n"
        "    let stride = vwt.load(fromByteOffset: 72, as: Int.self)\n"
        "    let flags = vwt.load(fromByteOffset: 80, as: UInt32.self)\n"
        "    let xi = vwt.load(fromByteOffset: 84, as: UInt32.self)\n"
        "    let align = Int(flags & 0xFF) + 1\n"
        "    print(\"\\(name): size=\\(size) stride=\\(stride) align=\\(align) xi=\\(xi) flags=0x\\(String(flags, radix: 16))\")\n"
        "}\n"
        "dump(\"Bool\", Bool.self)\n"
        "dump(\"Bool?\", Bool?.self)\n"
        "dump(\"Bool??\", Bool??.self)\n"
        "dump(\"Bool???\", Bool???.self)\n"
        "dump(\"Int\", Int.self)\n"
        "dump(\"Int?\", Int?.self)\n"
        "dump(\"Int??\", Int??.self)\n"
        "dump(\"Float\", Float.self)\n"
        "dump(\"Float?\", Float?.self)\n"
        "dump(\"Double\", Double.self)\n"
        "dump(\"CGFloat\", CGFloat.self)\n"
        "dump(\"String\", String.self)\n"
        "dump(\"String?\", String?.self)\n"
        "dump(\"String??\", String??.self)\n"
        "dump(\"Cls\", Cls.self)\n"
        "dump(\"Cls?\", Cls?.self)\n"
        "dump(\"Any\", Any.self)\n"
        "dump(\"AnyObject\", AnyObject.self)\n"
        "dump(\"Empty\", Empty.self)\n"
        "dump(\"Empty?\", Empty?.self)\n"
        "dump(\"SBool\", SBool.self)\n"
        "dump(\"SBool?\", SBool?.self)\n"
        "dump(\"SStr\", SStr.self)\n"
        "dump(\"SStr?\", SStr?.self)\n"
        "dump(\"SBoolInt\", SBoolInt.self)\n"
        "dump(\"SBoolInt?\", SBoolInt?.self)\n"
        "dump(\"SIntBool\", SIntBool.self)\n"
        "dump(\"SBoolStr\", SBoolStr.self)\n"
        "dump(\"SStrBool\", SStrBool.self)\n"
        "dump(\"SCls\", SCls.self)\n"
        "dump(\"SClsBool\", SClsBool.self)\n"
        "dump(\"SPairBB\", SPairBB.self)\n"
        "dump(\"B3\", B3.self)\n"
        "dump(\"SNestedBool\", SNestedBool.self)\n"
        "dump(\"SNestedBool?\", SNestedBool?.self)\n"
        "dump(\"SNestedStr\", SNestedStr.self)\n"
        "dump(\"SNestedStr?\", SNestedStr?.self)\n"
        "dump(\"SNestedEmpty\", SNestedEmpty.self)\n"
        "dump(\"SFloatPair\", SFloatPair.self)\n"
        "dump(\"SCG2\", SCG2.self)\n"
        "dump(\"SCG3\", SCG3.self)\n"
        "dump(\"SCG4\", SCG4.self)\n"
        "dump(\"SCGD2\", SCGD2.self)\n"
        "dump(\"Big32\", Big32.self)\n"
        "dump(\"Str2\", Str2.self)\n"
        "dump(\"NoPay0\", NoPay0.self)\n"
        "dump(\"NoPay0?\", NoPay0?.self)\n"
        "dump(\"NoPay2\", NoPay2.self)\n"
        "dump(\"NoPay2?\", NoPay2?.self)\n"
        "dump(\"NoPay5\", NoPay5.self)\n"
        "dump(\"NoPay5?\", NoPay5?.self)\n"
        "dump(\"SingleBool\", SingleBool.self)\n"
        "dump(\"SingleBool?\", SingleBool?.self)\n"
        "dump(\"SingleNoPay\", SingleNoPay.self)\n"
        "dump(\"SingleNoPay?\", SingleNoPay?.self)\n"
        "dump(\"SingleInt\", SingleInt.self)\n"
        "dump(\"SingleInt?\", SingleInt?.self)\n"
        "dump(\"SingleStr\", SingleStr.self)\n"
        "dump(\"SingleStr?\", SingleStr?.self)\n"
        "dump(\"SingleStrWrap\", SingleStrWrap.self)\n"
        "dump(\"MBB2\", MBB2.self)\n"
        "dump(\"MBB2?\", MBB2?.self)\n"
        "dump(\"MBB3\", MBB3.self)\n"
        "dump(\"MBB4\", MBB4.self)\n"
        "dump(\"MBB2e1\", MBB2e1.self)\n"
        "dump(\"MBB2e1?\", MBB2e1?.self)\n"
        "dump(\"MBB2e2\", MBB2e2.self)\n"
        "dump(\"MBB2e3\", MBB2e3.self)\n"
        "dump(\"MCC2\", MCC2.self)\n"
        "dump(\"MCC2?\", MCC2?.self)\n"
        "dump(\"MCC2e1\", MCC2e1.self)\n"
        "dump(\"MCC2e2\", MCC2e2.self)\n"
        "dump(\"MCC3\", MCC3.self)\n"
        "dump(\"MCC4\", MCC4.self)\n"
        "dump(\"MB3_2\", MB3_2.self)\n"
        "dump(\"MB3_2e\", MB3_2e.self)\n"
        "dump(\"MNP2\", MNP2.self)\n"
        "dump(\"MNP2e\", MNP2e.self)\n"
        "dump(\"MultiPair\", MultiPair.self)\n"
        "dump(\"MultiPair?\", MultiPair?.self)\n"
        "dump(\"MultiCS\", MultiCS.self)\n"
        "dump(\"MultiCS?\", MultiCS?.self)\n"
        "dump(\"MultiID\", MultiID.self)\n"
        "dump(\"MultiID?\", MultiID?.self)\n"
        "dump(\"NestedSingle\", NestedSingle.self)\n"
        "dump(\"NestedSingle?\", NestedSingle?.self)\n"
        "dump(\"NestedStructBool\", NestedStructBool.self)\n"
        "dump(\"NestedStructStr\", NestedStructStr.self)\n"
        "dump(\"NestedTupleBool\", NestedTupleBool.self)\n"
        "dump(\"NestedTupleStr\", NestedTupleStr.self)\n"
        "dump(\"Tuple_BB\", (Bool, Bool).self)\n"
        "dump(\"Tuple_BB?\", (Bool, Bool)?.self)\n"
        "dump(\"Tuple_IB\", (Int, Bool).self)\n"
        "dump(\"Tuple_BS\", (Bool, String).self)\n"
        "dump(\"Tuple_SB\", (String, Bool).self)\n"
        "dump(\"Tuple_CC\", (Cls, Cls).self)\n"
        "dump(\"Tuple_F4\", (Float, Float, Float, Float).self)\n"
        "dump(\"Tuple_DCG\", (Double, CGFloat).self)\n"
        "dump(\"Tuple_SSTR_B\", (SingleStr, Bool).self)\n"
        "dump(\"Tuple_MBB_B\", (MBB2, Bool).self)\n"
        "dump(\"Tuple_NP5_B\", (NoPay5, Bool).self)\n"
        "dump(\"Tuple_NP5_NP5\", (NoPay5, NoPay5).self)\n",
        f);
    fclose(f);

    char cmd[512];
    snprintf(cmd, sizeof(cmd), "xcrun swiftc -Onone %s -o %s && %s > %s",
             swift_path, bin_path, bin_path, out_path);
    int rc = system(cmd);
    CHECK(rc == 0, "compile and run vwt oracle");
    if (rc != 0) return;

    char *out = read_entire_file(out_path, NULL);
    CHECK(out != NULL, "read vwt oracle output");
    if (!out) return;

    CgAbiType tb = cg_abi_type_prim(CG_ABI_BOOL);
    CgAbiType ti = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType tf = cg_abi_type_prim(CG_ABI_FLOAT);
    CgAbiType td = cg_abi_type_prim(CG_ABI_DOUBLE);
    CgAbiType tcg = cg_abi_type_prim(CG_ABI_CGFLOAT);
    CgAbiType ts = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiType tc = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiType tany = cg_abi_type_prim(CG_ABI_ANY);
    CgAbiType tao = cg_abi_type_prim(CG_ABI_ANYOBJECT);

    CgAbiLayout l, l2, l3;
    check_vwt_oracle(out, "Bool", &tb.layout);
    cg_abi_layout_optional(&tb, &l); check_vwt_oracle(out, "Bool?", &l);
    CgAbiType tob = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&tob, &l2); check_vwt_oracle(out, "Bool??", &l2);
    CgAbiType toob = cg_abi_type_enum_val(&l2);
    cg_abi_layout_optional(&toob, &l3); check_vwt_oracle(out, "Bool???", &l3);

    check_vwt_oracle(out, "Int", &ti.layout);
    cg_abi_layout_optional(&ti, &l); check_vwt_oracle(out, "Int?", &l);
    CgAbiType toi = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&toi, &l2); check_vwt_oracle(out, "Int??", &l2);

    check_vwt_oracle(out, "Float", &tf.layout);
    cg_abi_layout_optional(&tf, &l); check_vwt_oracle(out, "Float?", &l);
    check_vwt_oracle(out, "Double", &td.layout);
    check_vwt_oracle(out, "CGFloat", &tcg.layout);

    check_vwt_oracle(out, "String", &ts.layout);
    cg_abi_layout_optional(&ts, &l); check_vwt_oracle(out, "String?", &l);
    CgAbiType tos = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&tos, &l2); check_vwt_oracle(out, "String??", &l2);

    check_vwt_oracle(out, "Cls", &tc.layout);
    cg_abi_layout_optional(&tc, &l); check_vwt_oracle(out, "Cls?", &l);
    check_vwt_oracle(out, "Any", &tany.layout);
    check_vwt_oracle(out, "AnyObject", &tao.layout);

    CgAbiLayout l_emp;
    cg_abi_layout_struct(NULL, 0, &l_emp); check_vwt_oracle(out, "Empty", &l_emp);
    CgAbiType temp = cg_abi_type_struct_val(&l_emp);
    cg_abi_layout_optional(&temp, &l); check_vwt_oracle(out, "Empty?", &l);

    CgAbiType f_sb[] = { tb };
    CgAbiLayout l_sb; cg_abi_layout_struct(f_sb, 1, &l_sb); check_vwt_oracle(out, "SBool", &l_sb);
    CgAbiType tsb = cg_abi_type_struct_val(&l_sb);
    cg_abi_layout_optional(&tsb, &l); check_vwt_oracle(out, "SBool?", &l);

    CgAbiType f_ss[] = { ts };
    CgAbiLayout l_ss; cg_abi_layout_struct(f_ss, 1, &l_ss); check_vwt_oracle(out, "SStr", &l_ss);
    CgAbiType tss = cg_abi_type_struct_val(&l_ss);
    cg_abi_layout_optional(&tss, &l); check_vwt_oracle(out, "SStr?", &l);

    CgAbiType f_bi[] = { tb, ti };
    CgAbiLayout l_bi; cg_abi_layout_struct(f_bi, 2, &l_bi); check_vwt_oracle(out, "SBoolInt", &l_bi);
    CgAbiType tbi = cg_abi_type_struct_val(&l_bi);
    cg_abi_layout_optional(&tbi, &l); check_vwt_oracle(out, "SBoolInt?", &l);

    CgAbiType f_ib[] = { ti, tb };
    CgAbiLayout l_ib; cg_abi_layout_struct(f_ib, 2, &l_ib); check_vwt_oracle(out, "SIntBool", &l_ib);

    CgAbiType f_bs[] = { tb, ts };
    CgAbiLayout l_bs; cg_abi_layout_struct(f_bs, 2, &l_bs); check_vwt_oracle(out, "SBoolStr", &l_bs);

    CgAbiType f_sbl[] = { ts, tb };
    CgAbiLayout l_sbl; cg_abi_layout_struct(f_sbl, 2, &l_sbl); check_vwt_oracle(out, "SStrBool", &l_sbl);
    CgAbiType tsbl = cg_abi_type_struct_val(&l_sbl);

    CgAbiType f_sc[] = { tc };
    CgAbiLayout l_sc; cg_abi_layout_struct(f_sc, 1, &l_sc); check_vwt_oracle(out, "SCls", &l_sc);
    CgAbiType f_scb[] = { tc, tb };
    CgAbiLayout l_scb; cg_abi_layout_struct(f_scb, 2, &l_scb); check_vwt_oracle(out, "SClsBool", &l_scb);

    CgAbiType f_pbb[] = { tb, tb };
    CgAbiLayout l_pbb; cg_abi_layout_struct(f_pbb, 2, &l_pbb); check_vwt_oracle(out, "SPairBB", &l_pbb);
    CgAbiType tpbb = cg_abi_type_struct_val(&l_pbb);

    CgAbiType f_b3[] = { tb, tb, tb };
    CgAbiLayout l_b3; cg_abi_layout_struct(f_b3, 3, &l_b3); check_vwt_oracle(out, "B3", &l_b3);
    CgAbiType tb3 = cg_abi_type_struct_val(&l_b3);

    CgAbiType f_nb[] = { tsb, ti };
    CgAbiLayout l_nb; cg_abi_layout_struct(f_nb, 2, &l_nb); check_vwt_oracle(out, "SNestedBool", &l_nb);
    CgAbiType tnb = cg_abi_type_struct_val(&l_nb);
    cg_abi_layout_optional(&tnb, &l); check_vwt_oracle(out, "SNestedBool?", &l);

    CgAbiType f_ns[] = { ti, tss };
    CgAbiLayout l_ns; cg_abi_layout_struct(f_ns, 2, &l_ns); check_vwt_oracle(out, "SNestedStr", &l_ns);
    CgAbiType tns = cg_abi_type_struct_val(&l_ns);
    cg_abi_layout_optional(&tns, &l); check_vwt_oracle(out, "SNestedStr?", &l);

    CgAbiType f_ne[] = { temp, tb };
    CgAbiLayout l_ne; cg_abi_layout_struct(f_ne, 2, &l_ne); check_vwt_oracle(out, "SNestedEmpty", &l_ne);

    CgAbiType f_f2[] = { tf, tf };
    CgAbiLayout l_f2; cg_abi_layout_struct(f_f2, 2, &l_f2);
    CgAbiType tf2 = cg_abi_type_struct_val(&l_f2);
    CgAbiType f_fp[] = { tf2, tf2 };
    CgAbiLayout l_fp; cg_abi_layout_struct(f_fp, 2, &l_fp); check_vwt_oracle(out, "SFloatPair", &l_fp);

    CgAbiType f_cg2[] = { tcg, tcg };
    CgAbiLayout l_cg2; cg_abi_layout_struct(f_cg2, 2, &l_cg2); check_vwt_oracle(out, "SCG2", &l_cg2);
    CgAbiType f_cg3[] = { tcg, tcg, tcg };
    CgAbiLayout l_cg3; cg_abi_layout_struct(f_cg3, 3, &l_cg3); check_vwt_oracle(out, "SCG3", &l_cg3);
    CgAbiType f_cg4[] = { tcg, tcg, tcg, tcg };
    CgAbiLayout l_cg4; cg_abi_layout_struct(f_cg4, 4, &l_cg4); check_vwt_oracle(out, "SCG4", &l_cg4);
    CgAbiType f_cgd2[] = { tcg, td };
    CgAbiLayout l_cgd2; cg_abi_layout_struct(f_cgd2, 2, &l_cgd2); check_vwt_oracle(out, "SCGD2", &l_cgd2);

    CgAbiType f_big32[] = { ti, ti, ti, ti };
    CgAbiLayout l_big32; cg_abi_layout_struct(f_big32, 4, &l_big32); check_vwt_oracle(out, "Big32", &l_big32);
    CgAbiType f_str2[] = { ts, ts };
    CgAbiLayout l_str2; cg_abi_layout_struct(f_str2, 2, &l_str2); check_vwt_oracle(out, "Str2", &l_str2);

    /* Enums */
    CgAbiEnumCase np0[] = { { false, {0} } };
    CgAbiEnumCase np2[] = { { false, {0} }, { false, {0} } };
    CgAbiEnumCase np5[] = { { false, {0} }, { false, {0} }, { false, {0} }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_np0, l_np2, l_np5;
    cg_abi_layout_enum(np0, 1, &l_np0); check_vwt_oracle(out, "NoPay0", &l_np0);
    CgAbiType tnp0 = cg_abi_type_enum_val(&l_np0);
    cg_abi_layout_optional(&tnp0, &l); check_vwt_oracle(out, "NoPay0?", &l);
    cg_abi_layout_enum(np2, 2, &l_np2); check_vwt_oracle(out, "NoPay2", &l_np2);
    CgAbiType tnp2 = cg_abi_type_enum_val(&l_np2);
    cg_abi_layout_optional(&tnp2, &l); check_vwt_oracle(out, "NoPay2?", &l);
    cg_abi_layout_enum(np5, 5, &l_np5); check_vwt_oracle(out, "NoPay5", &l_np5);
    CgAbiType tnp5 = cg_abi_type_enum_val(&l_np5);
    cg_abi_layout_optional(&tnp5, &l); check_vwt_oracle(out, "NoPay5?", &l);

    CgAbiEnumCase c_sb[] = { { true, tb }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_sbe; cg_abi_layout_enum(c_sb, 3, &l_sbe); check_vwt_oracle(out, "SingleBool", &l_sbe);
    CgAbiType tsbe = cg_abi_type_enum_val(&l_sbe);
    cg_abi_layout_optional(&tsbe, &l); check_vwt_oracle(out, "SingleBool?", &l);

    CgAbiEnumCase c_snp[] = { { true, tnp5 }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_snp; cg_abi_layout_enum(c_snp, 3, &l_snp); check_vwt_oracle(out, "SingleNoPay", &l_snp);
    CgAbiType tsnp = cg_abi_type_enum_val(&l_snp);
    cg_abi_layout_optional(&tsnp, &l); check_vwt_oracle(out, "SingleNoPay?", &l);

    CgAbiEnumCase c_si[] = { { true, ti }, { false, {0} } };
    CgAbiLayout l_si; cg_abi_layout_enum(c_si, 2, &l_si); check_vwt_oracle(out, "SingleInt", &l_si);
    CgAbiType tsi = cg_abi_type_enum_val(&l_si);
    cg_abi_layout_optional(&tsi, &l); check_vwt_oracle(out, "SingleInt?", &l);

    CgAbiEnumCase c_sst[] = { { true, ts }, { false, {0} }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_sst; cg_abi_layout_enum(c_sst, 4, &l_sst); check_vwt_oracle(out, "SingleStr", &l_sst);
    CgAbiType tsst = cg_abi_type_enum_val(&l_sst);
    cg_abi_layout_optional(&tsst, &l); check_vwt_oracle(out, "SingleStr?", &l);

    CgAbiEnumCase c_ssw[] = { { true, tsst }, { false, {0} }, { false, {0} } };
    cg_abi_layout_enum(c_ssw, 3, &l); check_vwt_oracle(out, "SingleStrWrap", &l);

    CgAbiEnumCase mbb2[]   = { { true, tb }, { true, tb } };
    CgAbiEnumCase mbb3[]   = { { true, tb }, { true, tb }, { true, tb } };
    CgAbiEnumCase mbb4[]   = { { true, tb }, { true, tb }, { true, tb }, { true, tb } };
    CgAbiEnumCase mbb2e1[] = { { true, tb }, { true, tb }, { false, {0} } };
    CgAbiEnumCase mbb2e2[] = { { true, tb }, { true, tb }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase mbb2e3[] = { { true, tb }, { true, tb }, { false, {0} }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_mbb2, l_mbb2e1;
    cg_abi_layout_enum(mbb2, 2, &l_mbb2); check_vwt_oracle(out, "MBB2", &l_mbb2);
    CgAbiType tmbb2 = cg_abi_type_enum_val(&l_mbb2);
    cg_abi_layout_optional(&tmbb2, &l); check_vwt_oracle(out, "MBB2?", &l);
    cg_abi_layout_enum(mbb3, 3, &l); check_vwt_oracle(out, "MBB3", &l);
    cg_abi_layout_enum(mbb4, 4, &l); check_vwt_oracle(out, "MBB4", &l);
    cg_abi_layout_enum(mbb2e1, 3, &l_mbb2e1); check_vwt_oracle(out, "MBB2e1", &l_mbb2e1);
    CgAbiType tmbb2e1 = cg_abi_type_enum_val(&l_mbb2e1);
    cg_abi_layout_optional(&tmbb2e1, &l); check_vwt_oracle(out, "MBB2e1?", &l);
    cg_abi_layout_enum(mbb2e2, 4, &l); check_vwt_oracle(out, "MBB2e2", &l);
    cg_abi_layout_enum(mbb2e3, 5, &l); check_vwt_oracle(out, "MBB2e3", &l);

    CgAbiEnumCase mcc2[]   = { { true, tc }, { true, tc } };
    CgAbiEnumCase mcc2e1[] = { { true, tc }, { true, tc }, { false, {0} } };
    CgAbiEnumCase mcc2e2[] = { { true, tc }, { true, tc }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase mcc3[]   = { { true, tc }, { true, tc }, { true, tc } };
    CgAbiEnumCase mcc4[]   = { { true, tc }, { true, tc }, { true, tc }, { true, tc } };
    CgAbiLayout l_mcc2;
    cg_abi_layout_enum(mcc2, 2, &l_mcc2); check_vwt_oracle(out, "MCC2", &l_mcc2);
    CgAbiType tmcc2 = cg_abi_type_enum_val(&l_mcc2);
    cg_abi_layout_optional(&tmcc2, &l); check_vwt_oracle(out, "MCC2?", &l);
    cg_abi_layout_enum(mcc2e1, 3, &l); check_vwt_oracle(out, "MCC2e1", &l);
    cg_abi_layout_enum(mcc2e2, 4, &l); check_vwt_oracle(out, "MCC2e2", &l);
    cg_abi_layout_enum(mcc3, 3, &l); check_vwt_oracle(out, "MCC3", &l);
    cg_abi_layout_enum(mcc4, 4, &l); check_vwt_oracle(out, "MCC4", &l);

    CgAbiEnumCase mb32[]  = { { true, tb3 }, { true, tb3 } };
    CgAbiEnumCase mb32e[] = { { true, tb3 }, { true, tb3 }, { false, {0} } };
    cg_abi_layout_enum(mb32, 2, &l); check_vwt_oracle(out, "MB3_2", &l);
    cg_abi_layout_enum(mb32e, 3, &l); check_vwt_oracle(out, "MB3_2e", &l);

    CgAbiEnumCase mnp2[]  = { { true, tnp5 }, { true, tnp5 } };
    CgAbiEnumCase mnp2e[] = { { true, tnp5 }, { true, tnp5 }, { false, {0} } };
    cg_abi_layout_enum(mnp2, 2, &l); check_vwt_oracle(out, "MNP2", &l);
    cg_abi_layout_enum(mnp2e, 3, &l); check_vwt_oracle(out, "MNP2e", &l);

    CgAbiEnumCase mp_pbb[] = { { true, tpbb }, { true, tpbb }, { false, {0} } };
    CgAbiLayout l_mp_pbb; cg_abi_layout_enum(mp_pbb, 3, &l_mp_pbb); check_vwt_oracle(out, "MultiPair", &l_mp_pbb);
    CgAbiType tmp_pbb = cg_abi_type_enum_val(&l_mp_pbb);
    cg_abi_layout_optional(&tmp_pbb, &l); check_vwt_oracle(out, "MultiPair?", &l);

    CgAbiEnumCase mp_cs[] = { { true, tc }, { true, ts } };
    CgAbiLayout l_mp_cs; cg_abi_layout_enum(mp_cs, 2, &l_mp_cs); check_vwt_oracle(out, "MultiCS", &l_mp_cs);
    CgAbiType tmp_cs = cg_abi_type_enum_val(&l_mp_cs);
    cg_abi_layout_optional(&tmp_cs, &l); check_vwt_oracle(out, "MultiCS?", &l);

    CgAbiEnumCase mp_id[] = { { true, ti }, { true, td }, { false, {0} } };
    CgAbiLayout l_mp_id; cg_abi_layout_enum(mp_id, 3, &l_mp_id); check_vwt_oracle(out, "MultiID", &l_mp_id);
    CgAbiType tmp_id = cg_abi_type_enum_val(&l_mp_id);
    cg_abi_layout_optional(&tmp_id, &l); check_vwt_oracle(out, "MultiID?", &l);

    CgAbiEnumCase c_nsing[] = { { true, tsbe }, { false, {0} }, { false, {0} } };
    CgAbiLayout l_nsing; cg_abi_layout_enum(c_nsing, 3, &l_nsing); check_vwt_oracle(out, "NestedSingle", &l_nsing);
    CgAbiType tnsing = cg_abi_type_enum_val(&l_nsing);
    cg_abi_layout_optional(&tnsing, &l); check_vwt_oracle(out, "NestedSingle?", &l);

    CgAbiEnumCase c_nstb[] = { { true, tbi }, { false, {0} }, { false, {0} } };
    cg_abi_layout_enum(c_nstb, 3, &l); check_vwt_oracle(out, "NestedStructBool", &l);
    CgAbiEnumCase c_nsts[] = { { true, tsbl }, { false, {0} }, { false, {0} } };
    cg_abi_layout_enum(c_nsts, 3, &l); check_vwt_oracle(out, "NestedStructStr", &l);

    CgAbiType tup_ib_e[] = { ti, tb };
    CgAbiLayout l_tib; cg_abi_layout_tuple(tup_ib_e, 2, &l_tib);
    CgAbiType ttib = cg_abi_type_struct_val(&l_tib);
    CgAbiEnumCase c_ntib[] = { { true, ttib }, { false, {0} } };
    cg_abi_layout_enum(c_ntib, 2, &l); check_vwt_oracle(out, "NestedTupleBool", &l);

    CgAbiType tup_bs_e[] = { tb, ts };
    CgAbiLayout l_tbs; cg_abi_layout_tuple(tup_bs_e, 2, &l_tbs);
    CgAbiType ttbs = cg_abi_type_struct_val(&l_tbs);
    CgAbiEnumCase c_ntbs[] = { { true, ttbs }, { false, {0} } };
    cg_abi_layout_enum(c_ntbs, 2, &l); check_vwt_oracle(out, "NestedTupleStr", &l);

    /* Tuples */
    CgAbiType tu_bb[] = { tb, tb };
    CgAbiLayout l_tubb; cg_abi_layout_tuple(tu_bb, 2, &l_tubb); check_vwt_oracle(out, "Tuple_BB", &l_tubb);
    CgAbiType ttubb = cg_abi_type_struct_val(&l_tubb);
    cg_abi_layout_optional(&ttubb, &l); check_vwt_oracle(out, "Tuple_BB?", &l);
    check_vwt_oracle(out, "Tuple_IB", &l_tib);
    check_vwt_oracle(out, "Tuple_BS", &l_tbs);
    CgAbiType tu_sb[] = { ts, tb };
    cg_abi_layout_tuple(tu_sb, 2, &l); check_vwt_oracle(out, "Tuple_SB", &l);
    CgAbiType tu_cc[] = { tc, tc };
    cg_abi_layout_tuple(tu_cc, 2, &l); check_vwt_oracle(out, "Tuple_CC", &l);
    CgAbiType tu_f4[] = { tf, tf, tf, tf };
    cg_abi_layout_tuple(tu_f4, 4, &l); check_vwt_oracle(out, "Tuple_F4", &l);
    CgAbiType tu_dcg[] = { td, tcg };
    cg_abi_layout_tuple(tu_dcg, 2, &l); check_vwt_oracle(out, "Tuple_DCG", &l);
    CgAbiType tu_ssb[] = { tsst, tb };
    cg_abi_layout_tuple(tu_ssb, 2, &l); check_vwt_oracle(out, "Tuple_SSTR_B", &l);
    CgAbiType tu_mb[] = { tmbb2, tb };
    cg_abi_layout_tuple(tu_mb, 2, &l); check_vwt_oracle(out, "Tuple_MBB_B", &l);
    CgAbiType tu_nb[] = { tnp5, tb };
    cg_abi_layout_tuple(tu_nb, 2, &l); check_vwt_oracle(out, "Tuple_NP5_B", &l);
    CgAbiType tu_nn[] = { tnp5, tnp5 };
    cg_abi_layout_tuple(tu_nn, 2, &l); check_vwt_oracle(out, "Tuple_NP5_NP5", &l);

    free(out);
}

static void run_cc_and_resilience_tests(void) {
    CgAbiType tv  = cg_abi_type_prim(CG_ABI_VOID);
    CgAbiType ti  = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType tf  = cg_abi_type_prim(CG_ABI_FLOAT);
    CgAbiType td  = cg_abi_type_prim(CG_ABI_DOUBLE);
    CgAbiType tcg = cg_abi_type_prim(CG_ABI_CGFLOAT);
    CgAbiType tc  = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiType tres = cg_abi_type_resilient();

    CgAbiLayout l_emp, l_ef2, l_cg3, l_cg4, l_cgd2, l_cg5, l_optf;
    cg_abi_layout_struct(NULL, 0, &l_emp);
    CgAbiType temp = cg_abi_type_struct_val(&l_emp);
    CgAbiType f_ef2[] = { temp, tf, tf };
    CgAbiType f_cg3[] = { tcg, tcg, tcg };
    CgAbiType f_cg4[] = { tcg, tcg, tcg, tcg };
    CgAbiType f_cgd2[] = { tcg, td };
    CgAbiType f_cg5[] = { tcg, tcg, tcg, tcg, tcg };
    cg_abi_layout_tuple(f_ef2, 3, &l_ef2);
    cg_abi_layout_tuple(f_cg3, 3, &l_cg3);
    cg_abi_layout_tuple(f_cg4, 4, &l_cg4);
    cg_abi_layout_tuple(f_cgd2, 2, &l_cgd2);
    cg_abi_layout_tuple(f_cg5, 5, &l_cg5);
    cg_abi_layout_optional(&tf, &l_optf);

    CHECK(l_ef2.is_hfa && l_ef2.hfa_elem_kind == 1 && l_ef2.hfa_count == 2, "(Empty,Float,Float) is HFA(float,2)");
    CHECK(l_cg3.is_hfa && l_cg3.hfa_elem_kind == 2 && l_cg3.hfa_count == 3, "(CGFloat,CGFloat,CGFloat) is HFA(double,3)");
    CHECK(l_cg4.is_hfa && l_cg4.hfa_elem_kind == 2 && l_cg4.hfa_count == 4, "(CGFloat,CGFloat,CGFloat,CGFloat) is HFA(double,4)");
    CHECK(l_cgd2.is_hfa && l_cgd2.hfa_elem_kind == 2 && l_cgd2.hfa_count == 2, "(CGFloat,Double) is HFA(double,2)");
    CHECK(!l_cg5.is_hfa, "5xCGFloat is NOT HFA");
    CHECK(!l_optf.is_hfa, "Float? is NOT HFA");

    /* Explicit swiftself (x20), swifterror (x21), swiftasync (x22) */
    CgAbiCallClass cc;
    CgAbiParamDesc p_plain[] = { { ti, false, false, false } };
    CHECK(cg_abi_classify_call(&ti, p_plain, 1, false, false, &cc), "plain call");
    CHECK(!cc.has_self_x20 && cc.self_reg == 0xFF, "no self_x20");
    CHECK(!cc.has_swifterror && cc.error_reg == 0xFF && cc.error_loc.loc == CG_LOC_NONE, "no swifterror");
    CHECK(!cc.has_async_x22 && cc.async_reg == 0xFF && cc.async_loc.loc == CG_LOC_NONE, "no swiftasync");
    CHECK(!cc.is_resilient_sig, "fixed sig");

    CgAbiParamDesc p_method[] = { { tcg, false, false, false }, { tc, false, true, false } };
    CHECK(cg_abi_classify_call(&tv, p_method, 2, true, true, &cc), "async throwing method");
    CHECK(cc.has_self_x20 && cc.self_reg == 20 && cc.params[1].loc == CG_LOC_SELF_X20, "self in x20");
    CHECK(cc.has_swifterror && cc.error_reg == 21 && cc.error_loc.loc == CG_LOC_ERROR_X21 && cc.error_loc.reg_idx == 21, "error in x21");
    CHECK(cc.has_async_x22 && cc.is_async && cc.async_reg == 22 && cc.async_loc.loc == CG_LOC_ASYNC_X22 && cc.async_loc.reg_idx == 22, "async in x22");

    /* Resilient types: always indirect x8 sret & pointer param, INCOMPLETE | NON_INLINE VWT flags */
    uint32_t rflags = cg_abi_vwt_flags(&tres.layout);
    CHECK((rflags & CG_ABI_VWT_INCOMPLETE) != 0 && (rflags & CG_ABI_VWT_NON_INLINE) != 0, "resilient VWT flags");
    CHECK(tres.layout.resilience == CG_ABI_RESILIENT && tres.layout.is_resilient, "resilient metadata flag");

    CgAbiParamDesc p_res[] = { { tres, false, false, false }, { tres, false, true, false } };
    CHECK(cg_abi_classify_call(&tres, p_res, 2, false, false, &cc), "resilient call");
    CHECK(cc.is_resilient_sig, "is_resilient_sig set");
    CHECK(cc.has_sret && cc.ret.loc == CG_LOC_INDIRECT_SRET && cc.ret.reg_idx == 8, "resilient ret in x8");
    CHECK(cc.params[0].loc == CG_LOC_INDIRECT_PTR && cc.params[0].reg_idx == 0 && cc.params[0].is_indirect, "resilient param indirect in x0");
    CHECK(cc.params[1].loc == CG_LOC_SELF_X20 && cc.params[1].is_indirect, "resilient self indirect in x20");

    /* Struct wrapping resilient field becomes resilient */
    CgAbiType f_wrap_res[] = { ti, tres };
    CgAbiLayout l_wrap_res;
    cg_abi_layout_struct(f_wrap_res, 2, &l_wrap_res);
    CHECK(l_wrap_res.is_resilient && l_wrap_res.xi_count == 0, "struct containing resilient field is resilient");
    CgAbiType tw_res = cg_abi_type_struct_val(&l_wrap_res);
    CHECK(cg_abi_classify_call(&tw_res, NULL, 0, false, false, &cc) && cc.has_sret && cc.is_resilient_sig, "wrapped resilient uses sret");

    /* Enum wrapping resilient payload becomes resilient */
    CgAbiEnumCase c_res[] = { { true, tres }, { false, {0} } };
    CgAbiLayout l_eres;
    cg_abi_layout_enum(c_res, 2, &l_eres);
    CHECK(l_eres.is_resilient && (cg_abi_vwt_flags(&l_eres) & CG_ABI_VWT_HAS_ENUM_WITNESSES) != 0, "resilient enum flags");

    /* FP register spill past v0..v7 (3x HFA3 = 9 doubles) */
    CgAbiType t_cg3 = cg_abi_type_struct_val(&l_cg3);
    CgAbiParamDesc p_fp_spill[] = {
        { t_cg3, false, false, false },
        { t_cg3, false, false, false },
        { t_cg3, false, false, false },
    };
    CHECK(cg_abi_classify_call(&t_cg3, p_fp_spill, 3, false, false, &cc), "classify FP spill");
    CHECK(cc.ret.loc == CG_LOC_DIRECT_FP && cc.ret.fp_count == 3, "HFA3 returns in v0..v2");
    CHECK(cc.params[0].loc == CG_LOC_DIRECT_FP && cc.params[0].fp_reg_idx == 0, "1st HFA3 in v0..v2");
    CHECK(cc.params[1].loc == CG_LOC_DIRECT_FP && cc.params[1].fp_reg_idx == 3, "2nd HFA3 in v3..v5");
    CHECK(cc.params[2].loc == CG_LOC_STACK && cc.params[2].stack_offset == 0 && cc.stack_bytes == 24, "3rd HFA3 spills to stack+0 (24B)");
}

int main(void) {
    printf("=== test_wave24d: Swift 6.4.4 ABI + mangling Wave-24D ===\n");
    run_mangle_oracle_tests();
    run_vwt_and_xi_oracle_tests();
    run_cc_and_resilience_tests();
    printf("=== test_wave24d: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
