/*
 * test_wave23i.c — Exhaustive Swift 6.4.4 mangling, arm64 ABI layout, and
 * call-classification parity suite verified directly against real xcrun swiftc 6.4.4.
 *
 * Verifies:
 *   - 105+ tricky Swift 6.4.4 mangled symbols (byte-for-byte vs real swiftc + nm)
 *   - 55+ MemoryLayout<T>.size/stride/alignment cases (exact vs real swiftc runtime)
 *   - 25+ cg_abi_classify_call checks (HFA 1..4, GP/FP <=4, x8 sret, x20 self, x21 swifterror)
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

static void check_layout_oracle(const char *out_text, const char *name,
                                const CgAbiLayout *l) {
    char exp[128];
    snprintf(exp, sizeof(exp), "%s: size=%u stride=%u align=%u\n",
             name, l->size, l->stride, l->align);
    if (strstr(out_text, exp) != NULL) {
        g_pass++;
    } else {
        g_fail++;
        const char *hit = strstr(out_text, name);
        char line[128] = "(missing)";
        if (hit) {
            size_t i = 0;
            while (hit[i] && hit[i] != '\n' && i < sizeof(line) - 1) {
                line[i] = hit[i];
                i++;
            }
            line[i] = '\0';
        }
        fprintf(stderr, "  FAIL [%d] layout %s:\n    got: %s: size=%u stride=%u align=%u\n    exp: %s\n",
                __LINE__, name, name, l->size, l->stride, l->align, line);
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

static SmType st_wrap(SmTypeKind k, const SmType *inner) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = k;
    t.inner = inner;
    return t;
}

static SmType st_wrap2(SmTypeKind k, const SmType *a, const SmType *b) {
    SmType t;
    memset(&t, 0, sizeof(t));
    t.kind = k;
    t.inner = a;
    t.val = b;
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

static int run_mangle_oracle_tests(void) {
    const char *swift_path = "/tmp/w23i_mangle_oracle.swift";
    const char *obj_path   = "/tmp/w23i_mangle_oracle.o";
    const char *nm_path    = "/tmp/w23i_mangle_oracle.nm";

    FILE *f = fopen(swift_path, "wb");
    if (!f) return 1;
    fputs(
        "import CoreGraphics\n"
        "public protocol ProtoA { func ping() -> Int }\n"
        "public protocol ProtoB {}\n"
        "public enum MyErr: Error { case bad }\n"
        "public struct Outer {\n"
        "    public struct Inner {\n"
        "        public var x: Int\n"
        "        public var y: Double\n"
        "        public init(x: Int, y: Double) { self.x = x; self.y = y }\n"
        "        public var comp: Int { get { x } set { x = newValue } }\n"
        "        public var ro: Int { _read { yield x } _modify { yield &x } }\n"
        "    }\n"
        "    public enum Kind { case alpha, beta }\n"
        "}\n"
        "extension Outer.Inner {\n"
        "    public func sum3(a: Int, b: Int, c: Int) -> Int { a + b + c }\n"
        "}\n"
        "public extension Array where Element == Int {\n"
        "    func totalSum() -> Int { 0 }\n"
        "}\n"
        "public struct Impl: ProtoA { public func ping() -> Int { 1 } }\n"
        "public struct Pair<A, B> { public var a: A; public var b: B; public init(a: A, b: B) { self.a = a; self.b = b } }\n"
        "public class Node {\n"
        "    public var count: Int\n"
        "    public static var sharedCount: Int = 7\n"
        "    public init(count: Int) { self.count = count }\n"
        "    deinit {}\n"
        "}\n"
        "public struct Store {\n"
        "    public var value: Int = 0\n"
        "    public var item: Int { get { 0 } set {} _modify { var v = 0; yield &v } }\n"
        "    public static var globalFlag: Bool = false\n"
        "    public init() {}\n"
        "}\n"
        "public struct T01 {}; public struct T02 {}; public struct T03 {}; public struct T04 {}\n"
        "public struct T05 {}; public struct T06 {}; public struct T07 {}; public struct T08 {}\n"
        "public struct T09 {}; public struct T10 {}; public struct T11 {}; public struct T12 {}\n"
        "public struct T13 {}; public struct T14 {}; public struct T15 {}\n"
        "public func m_empty() {}\n"
        "public func m_fixed(_ a: Int8, _ b: Int16, _ c: Int32, _ d: Int64, _ e: UInt, _ f: UInt8, _ g: UInt16, _ h: UInt32, _ i: UInt64) -> CGFloat { 0 }\n"
        "public func m_scalar_ext(_ a: Float, _ b: Unicode.Scalar, _ c: StaticString, _ d: Bool, _ e: String) {}\n"
        "public func m_runs(_ a: Int, _ b: Int, _ c: Int, _ d: String, _ e: String, _ f: Double, _ g: Double, _ h: Bool, _ i: Bool, _ j: UInt, _ k: UInt, _ l: Float, _ m: Float) {}\n"
        "public func m_ptrs(_ a: UnsafeRawPointer, _ b: UnsafeMutableRawPointer, _ c: UnsafePointer<Int>, _ d: UnsafeMutablePointer<Int>, _ e: UnsafeRawBufferPointer, _ f: UnsafeMutableRawBufferPointer, _ g: UnsafeBufferPointer<Int>, _ h: UnsafeMutableBufferPointer<Int>) {}\n"
        "public func m_cols(_ a: [Int], _ b: [Int], _ c: [String: Int], _ d: [String: Int], _ e: Set<Int>, _ f: Set<Int>, _ g: Result<Int, MyErr>) {}\n"
        "public func m_opts(_ a: Int?, _ b: Int?, _ c: String?, _ d: String?, _ e: Bool?, _ f: Outer.Inner?) {}\n"
        "public func m_tuple(_ t: (x: Int, y: Double, z: String)) -> (ok: Bool, val: Int) { (true, t.x) }\n"
        "public func m_tuple_unlab(_ t: (Int, Bool, String)) -> (Double, Int) { (0, t.0) }\n"
        "public func m_opaque() -> some ProtoA { Impl() }\n"
        "public func m_exist(_ x: any ProtoA) -> Int { x.ping() }\n"
        "public func m_exist2(_ x: any ProtoA & ProtoB) -> Int { x.ping() }\n"
        "public func m_any(_ x: Any) -> Any { x }\n"
        "public func m_anyobj(_ x: AnyObject) -> AnyObject { x }\n"
        "public func m_inout(_ x: inout Int, _ y: inout String) { x += 1 }\n"
        "public func m_async_thr(_ x: Int) async throws -> String { \"\" }\n"
        "public func m_typed_thr(_ x: Int) throws(MyErr) -> Int { x }\n"
        "public func m_cb_noesc(_ cb: (Int) -> Int) -> Int { cb(1) }\n"
        "public func m_cb_esc(_ cb: @escaping (Int) -> Int) -> Int { cb(1) }\n"
        "public func m_cb_send(_ cb: @escaping @Sendable (Int) -> Int) -> Int { cb(1) }\n"
        "public func m_cb_ma(_ cb: @escaping @MainActor () -> Void) {}\n"
        "public func m_cb_at(_ cb: @escaping () async throws -> Int) async throws -> Int { try await cb() }\n"
        "public func m_cb_send_at(_ cb: @escaping @Sendable (Int, String) async throws -> Double) async throws -> Double { try await cb(1, \"\") }\n"
        "public func m_cb_inout(_ cb: (inout Int) -> Void) {}\n"
        "public func m_cb_thr(_ cb: () throws -> Int) rethrows -> Int { try cb() }\n"
        "public func m_cb_tthr(_ cb: () throws(MyErr) -> Int) throws(MyErr) -> Int { try cb() }\n"
        "public func m_gen1<T: ProtoA>(_ x: T) -> T { x }\n"
        "public func m_gen2<A, B>(_ a: A, _ b: B) -> (A, B) { (a, b) }\n"
        "public func m_gen5<A, B, C, D, E>(_ a: A, _ b: B, _ c: C, _ d: D, _ e: E, _ f: A, _ g: B, _ h: C) {}\n"
        "public func m_gen_spec(_ p: Pair<Int, String>, _ p2: Pair<Int, String>) {}\n"
        "public func m_sub_repeat(_ a: Outer.Inner, _ b: Outer.Inner, _ c: Outer.Kind, _ d: Outer.Kind, _ e: Outer.Inner) {}\n"
        "public func m_sub_26(\n"
        "    _ a1: T01, _ a2: T02, _ a3: T03, _ a4: T04, _ a5: T05,\n"
        "    _ a6: T06, _ a7: T07, _ a8: T08, _ a9: T09, _ a10: T10,\n"
        "    _ a11: T11, _ a12: T12, _ a13: T13, _ a14: T14, _ a15: T15,\n"
        "    _ b12: T12, _ b13: T13, _ b14: T14, _ b15: T15, _ b1: T01\n"
        ") {}\n"
        "public func m_words(\n"
        "    FOOBar: Int, URL2HTTP: Int, a_b_c: Int, B04: Int, xURL: Int,\n"
        "    my2ndItem: Int, iOS26App: Int, _private: Int, getHTTPResponseCode: Int,\n"
        "    FOOBarAgain: Int, URL2HTTPAgain: Int, getHTTPResponseCodeAgain: Int,\n"
        "    my2ndItemAgain: Int, iOS26AppAgain: Int, xURLAgain: Int, B04Again: Int,\n"
        "    __double: Int, A1B2C3: Int, A1B2C3Again: Int\n"
        ") {}\n"
        "public func m_self_rep(BarBar: Int, fooBarfoo: Int, UserProfile: Int, UserProfileId: Int) {}\n"
        "public func m_static_meta(_ a: Outer.Inner.Type) {}\n",
        f);
    fclose(f);

    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -module-name W23TOrc -parse-as-library -emit-object -o %s %s && nm %s > %s",
             obj_path, swift_path, obj_path, nm_path);
    int rc = system(cmd);
    CHECK(rc == 0, "compile swiftc mangling oracle");
    if (rc != 0) return 1;

    size_t nmlen = 0;
    char *nm = read_entire_file(nm_path, &nmlen);
    CHECK(nm != NULL && nmlen > 0, "read nm output");
    if (!nm) return 1;

    const char *M = "W23TOrc";
    SmType ty_v   = st_prim(SM_TY_VOID);
    SmType ty_i   = st_prim(SM_TY_INT);
    SmType ty_d   = st_prim(SM_TY_DOUBLE);
    SmType ty_f   = st_prim(SM_TY_FLOAT);
    SmType ty_cg  = st_prim(SM_TY_CGFLOAT);
    SmType ty_b   = st_prim(SM_TY_BOOL);
    SmType ty_s   = st_prim(SM_TY_STRING);
    SmType ty_u   = st_prim(SM_TY_UINT);
    SmType ty_i8  = st_prim(SM_TY_INT8);
    SmType ty_i16 = st_prim(SM_TY_INT16);
    SmType ty_i32 = st_prim(SM_TY_INT32);
    SmType ty_i64 = st_prim(SM_TY_INT64);
    SmType ty_u8  = st_prim(SM_TY_UINT8);
    SmType ty_u16 = st_prim(SM_TY_UINT16);
    SmType ty_u32 = st_prim(SM_TY_UINT32);
    SmType ty_u64 = st_prim(SM_TY_UINT64);
    SmType ty_us  = st_prim(SM_TY_UNICODE_SCALAR);
    SmType ty_ss  = st_prim(SM_TY_STATIC_STRING);
    SmType ty_any = st_prim(SM_TY_ANY);
    SmType ty_ao  = st_prim(SM_TY_ANYOBJECT);
    SmType ty_opq = st_prim(SM_TY_OPAQUE);
    SmType ty_rp  = st_prim(SM_TY_RAW_PTR);
    SmType ty_mrp = st_prim(SM_TY_MUT_RAW_PTR);
    SmType ty_rbp = st_prim(SM_TY_RAW_BUF_PTR);
    SmType ty_mrbp= st_prim(SM_TY_MUT_RAW_BUF_PTR);
    SmType ty_pi  = st_wrap(SM_TY_PTR, &ty_i);
    SmType ty_mpi = st_wrap(SM_TY_MUT_PTR, &ty_i);
    SmType ty_bi  = st_wrap(SM_TY_BUF_PTR, &ty_i);
    SmType ty_mbi = st_wrap(SM_TY_MUT_BUF_PTR, &ty_i);
    SmType ty_ioi = st_wrap(SM_TY_INOUT, &ty_i);
    SmType ty_ios = st_wrap(SM_TY_INOUT, &ty_s);

    SmNominalSeg seg_outer_inner[] = { { "Outer", 'V' }, { "Inner", 'V' } };
    SmNominalSeg seg_outer_kind[]  = { { "Outer", 'V' }, { "Kind", 'O' } };
    SmNominalSeg seg_protoA[]      = { { "ProtoA", 'P' } };
    SmNominalSeg seg_protoB[]      = { { "ProtoB", 'P' } };
    SmNominalSeg seg_err[]         = { { "MyErr", 'O' } };
    SmNominalSeg seg_node[]        = { { "Node", 'C' } };
    SmNominalSeg seg_store[]       = { { "Store", 'V' } };
    SmNominalSeg seg_pair[]        = { { "Pair", 'V' } };
    SmType ty_inner = st_nom(M, seg_outer_inner, 2);
    SmType ty_kind  = st_nom(M, seg_outer_kind, 2);
    SmType ty_pA    = st_nom(M, seg_protoA, 1);
    SmType ty_pB    = st_nom(M, seg_protoB, 1);
    SmType ty_err   = st_nom(M, seg_err, 1);
    SmType ty_node  = st_nom(M, seg_node, 1);
    SmType ty_meta_inner = st_wrap(SM_TY_METATYPE, &ty_inner);

    char got[512];

    /* 1. Accessors (every required kind!) */
    {
        SmParamSpec init_ps[] = { { "x", &ty_i }, { "y", &ty_d } };
        SmParamSpec node_ps[] = { { "count", &ty_i } };
        struct {
            const char *label;
            SmAccessorSpec spec;
        } accs[] = {
            { "Inner.x.vg",         { M, seg_outer_inner, 2, "x", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Inner.x.vs",         { M, seg_outer_inner, 2, "x", &ty_i, SM_ACC_VS, NULL, 0 } },
            { "Inner.x.vM",         { M, seg_outer_inner, 2, "x", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Inner.x.vpMV",       { M, seg_outer_inner, 2, "x", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Inner.y.vg",         { M, seg_outer_inner, 2, "y", &ty_d, SM_ACC_VG, NULL, 0 } },
            { "Inner.y.vs",         { M, seg_outer_inner, 2, "y", &ty_d, SM_ACC_VS, NULL, 0 } },
            { "Inner.y.vM",         { M, seg_outer_inner, 2, "y", &ty_d, SM_ACC_VM, NULL, 0 } },
            { "Inner.y.vpMV",       { M, seg_outer_inner, 2, "y", &ty_d, SM_ACC_VPMV, NULL, 0 } },
            { "Inner.comp.vg",      { M, seg_outer_inner, 2, "comp", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Inner.comp.vs",      { M, seg_outer_inner, 2, "comp", &ty_i, SM_ACC_VS, NULL, 0 } },
            { "Inner.comp.vM",      { M, seg_outer_inner, 2, "comp", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Inner.comp.vpMV",    { M, seg_outer_inner, 2, "comp", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Inner.ro.vr",        { M, seg_outer_inner, 2, "ro", &ty_i, SM_ACC_VR, NULL, 0 } },
            { "Inner.ro.vg",        { M, seg_outer_inner, 2, "ro", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Inner.ro.vM",        { M, seg_outer_inner, 2, "ro", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Inner.ro.vpMV",      { M, seg_outer_inner, 2, "ro", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Inner.init.cfC",     { M, seg_outer_inner, 2, NULL, NULL, SM_ACC_ALLOC_INIT, init_ps, 2 } },
            { "Store.value.vg",     { M, seg_store, 1, "value", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Store.value.vs",     { M, seg_store, 1, "value", &ty_i, SM_ACC_VS, NULL, 0 } },
            { "Store.value.vM",     { M, seg_store, 1, "value", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Store.value.vpfi",   { M, seg_store, 1, "value", &ty_i, SM_ACC_VPFI, NULL, 0 } },
            { "Store.value.vpMV",   { M, seg_store, 1, "value", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Store.item.vg",      { M, seg_store, 1, "item", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Store.item.vs",      { M, seg_store, 1, "item", &ty_i, SM_ACC_VS, NULL, 0 } },
            { "Store.item.vM",      { M, seg_store, 1, "item", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Store.item.vpMV",    { M, seg_store, 1, "item", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Store.init.cfC",     { M, seg_store, 1, NULL, NULL, SM_ACC_ALLOC_INIT, NULL, 0 } },
            { "Store.flag.vgZ",     { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VGZ, NULL, 0 } },
            { "Store.flag.vsZ",     { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VSZ, NULL, 0 } },
            { "Store.flag.vMZ",     { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VMZ, NULL, 0 } },
            { "Store.flag.vau",     { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VAU, NULL, 0 } },
            { "Store.flag.vpZ",     { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VPZ, NULL, 0 } },
            { "Store.flag.vpZMV",   { M, seg_store, 1, "globalFlag", &ty_b, SM_ACC_VPZMV, NULL, 0 } },
            { "Node.count.vg",      { M, seg_node, 1, "count", &ty_i, SM_ACC_VG, NULL, 0 } },
            { "Node.count.vs",      { M, seg_node, 1, "count", &ty_i, SM_ACC_VS, NULL, 0 } },
            { "Node.count.vM",      { M, seg_node, 1, "count", &ty_i, SM_ACC_VM, NULL, 0 } },
            { "Node.count.vpWvd",   { M, seg_node, 1, "count", &ty_i, SM_ACC_VPWVD, NULL, 0 } },
            { "Node.count.vpMV",    { M, seg_node, 1, "count", &ty_i, SM_ACC_VPMV, NULL, 0 } },
            { "Node.shared.vgZ",    { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VGZ, NULL, 0 } },
            { "Node.shared.vsZ",    { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VSZ, NULL, 0 } },
            { "Node.shared.vMZ",    { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VMZ, NULL, 0 } },
            { "Node.shared.vau",    { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VAU, NULL, 0 } },
            { "Node.shared.vpZ",    { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VPZ, NULL, 0 } },
            { "Node.shared.vpZMV",  { M, seg_node, 1, "sharedCount", &ty_i, SM_ACC_VPZMV, NULL, 0 } },
            { "Node.init.cfC",      { M, seg_node, 1, NULL, NULL, SM_ACC_ALLOC_INIT, node_ps, 1 } },
            { "Node.init.fc",       { M, seg_node, 1, NULL, NULL, SM_ACC_INIT_IMPL, node_ps, 1 } },
            { "Node.deinit.fd",     { M, seg_node, 1, NULL, NULL, SM_ACC_DEINIT, NULL, 0 } },
            { "Node.dealloc.fD",    { M, seg_node, 1, NULL, NULL, SM_ACC_DEALLOC, NULL, 0 } },
        };
        for (size_t i = 0; i < sizeof(accs) / sizeof(accs[0]); i++) {
            bool ok = sm_mangle_accessor(got, sizeof(got), &accs[i].spec);
            CHECK(ok, accs[i].label);
            check_mangle_sym(nm, got, accs[i].label);
        }
        /* Also test Wz, WZ, fC string formats directly against Swift 6.4.4 rules. */
        SmAccessorSpec wz = { M, seg_node, 1, "sharedCount", NULL, SM_ACC_WZ, NULL, 0 };
        SmAccessorSpec wZ = { M, seg_node, 1, "sharedCount", NULL, SM_ACC_WZ_INIT, NULL, 0 };
        SmAccessorSpec fC = { M, seg_outer_inner, 2, NULL, NULL, SM_ACC_INIT, init_ps, 2 };
        CHECK(sm_mangle_accessor(got, sizeof(got), &wz), "Node.shared.Wz");
        CHECK_EQ_STR(got, "_$s7W23TOrc4NodeC11sharedCountWz", "Node.shared.Wz");
        CHECK(sm_mangle_accessor(got, sizeof(got), &wZ), "Node.shared.WZ");
        CHECK_EQ_STR(got, "_$s7W23TOrc4NodeC11sharedCountWZ", "Node.shared.WZ");
        CHECK(sm_mangle_accessor(got, sizeof(got), &fC), "Inner.init.fC");
        CHECK_EQ_STR(got, "_$s7W23TOrc5OuterV5InnerV1x1yAESi_SdtfC", "Inner.init.fC");
    }

    /* 2. Type metadata / context descriptor symbols */
    {
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_inner, M, "N"), "Inner N");
        check_mangle_sym(nm, got, "Inner N");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_inner, M, "Mn"), "Inner Mn");
        check_mangle_sym(nm, got, "Inner Mn");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_inner, M, "Ma"), "Inner Ma");
        check_mangle_sym(nm, got, "Inner Ma");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_kind, M, "N"), "Kind N");
        check_mangle_sym(nm, got, "Kind N");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_kind, M, "Mn"), "Kind Mn");
        check_mangle_sym(nm, got, "Kind Mn");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_kind, M, "Ma"), "Kind Ma");
        check_mangle_sym(nm, got, "Kind Ma");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_node, M, "N"), "Node N");
        check_mangle_sym(nm, got, "Node N");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_node, M, "Mn"), "Node Mn");
        check_mangle_sym(nm, got, "Node Mn");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_node, M, "Mm"), "Node Mm");
        check_mangle_sym(nm, got, "Node Mm");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_node, M, "Ma"), "Node Ma");
        check_mangle_sym(nm, got, "Node Ma");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_pA, M, "Mp"), "ProtoA Mp");
        check_mangle_sym(nm, got, "ProtoA Mp");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_pB, M, "Mp"), "ProtoB Mp");
        check_mangle_sym(nm, got, "ProtoB Mp");
        CHECK(sm_mangle_type_symbol(got, sizeof(got), &ty_err, M, "Mn"), "MyErr Mn");
        check_mangle_sym(nm, got, "MyErr Mn");
    }

    /* 3. Functions: extensions, generics, opaque, existentials, closures, tuples, fixed ints, runs, subs, words */
    {
        SmParamSpec p_empty[] = { { NULL, &ty_v } };
        (void)p_empty;
        SmFuncSpec f_empty = { M, NULL, 0, false, NULL, NULL, 0, "m_empty", NULL, 0, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_empty), "m_empty");
        check_mangle_sym(nm, got, "m_empty");

        SmParamSpec p_sum3[] = { { "a", &ty_i }, { "b", &ty_i }, { "c", &ty_i } };
        SmFuncSpec f_sum3 = { M, seg_outer_inner, 2, false, NULL, NULL, 0, "sum3", p_sum3, 3, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_sum3), "Inner.sum3");
        check_mangle_sym(nm, got, "Inner.sum3");

        SmType arr_bare = st_wrap(SM_TY_ARRAY, NULL);
        SmType gp0 = st_gp(0, 0);
        SmGenReqSpec ext_req[] = { { &gp0, &ty_i, true } };
        SmFuncSpec f_ext = { M, NULL, 0, true, &arr_bare, ext_req, 1, "totalSum", NULL, 0, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_ext), "Array<Int>.totalSum");
        check_mangle_sym(nm, got, "Array<Int>.totalSum");

        SmParamSpec p_fixed[] = {
            { NULL, &ty_i8 }, { NULL, &ty_i16 }, { NULL, &ty_i32 }, { NULL, &ty_i64 },
            { NULL, &ty_u }, { NULL, &ty_u8 }, { NULL, &ty_u16 }, { NULL, &ty_u32 }, { NULL, &ty_u64 }
        };
        SmFuncSpec f_fixed = { M, NULL, 0, false, NULL, NULL, 0, "m_fixed", p_fixed, 9, &ty_cg, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_fixed), "m_fixed");
        check_mangle_sym(nm, got, "m_fixed");

        SmParamSpec p_scext[] = { { NULL, &ty_f }, { NULL, &ty_us }, { NULL, &ty_ss }, { NULL, &ty_b }, { NULL, &ty_s } };
        SmFuncSpec f_scext = { M, NULL, 0, false, NULL, NULL, 0, "m_scalar_ext", p_scext, 5, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_scext), "m_scalar_ext");
        check_mangle_sym(nm, got, "m_scalar_ext");

        SmParamSpec p_runs[] = {
            { NULL, &ty_i }, { NULL, &ty_i }, { NULL, &ty_i },
            { NULL, &ty_s }, { NULL, &ty_s },
            { NULL, &ty_d }, { NULL, &ty_d },
            { NULL, &ty_b }, { NULL, &ty_b },
            { NULL, &ty_u }, { NULL, &ty_u },
            { NULL, &ty_f }, { NULL, &ty_f },
        };
        SmFuncSpec f_runs = { M, NULL, 0, false, NULL, NULL, 0, "m_runs", p_runs, 13, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_runs), "m_runs");
        check_mangle_sym(nm, got, "m_runs");

        SmParamSpec p_ptrs[] = {
            { NULL, &ty_rp }, { NULL, &ty_mrp }, { NULL, &ty_pi }, { NULL, &ty_mpi },
            { NULL, &ty_rbp }, { NULL, &ty_mrbp }, { NULL, &ty_bi }, { NULL, &ty_mbi }
        };
        SmFuncSpec f_ptrs = { M, NULL, 0, false, NULL, NULL, 0, "m_ptrs", p_ptrs, 8, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_ptrs), "m_ptrs");
        check_mangle_sym(nm, got, "m_ptrs");

        SmType ty_ai  = st_wrap(SM_TY_ARRAY, &ty_i);
        SmType ty_dsi = st_wrap2(SM_TY_DICT, &ty_s, &ty_i);
        SmType ty_si  = st_wrap(SM_TY_SET, &ty_i);
        SmType ty_res = st_wrap2(SM_TY_RESULT, &ty_i, &ty_err);
        SmParamSpec p_cols[] = {
            { NULL, &ty_ai }, { NULL, &ty_ai }, { NULL, &ty_dsi }, { NULL, &ty_dsi },
            { NULL, &ty_si }, { NULL, &ty_si }, { NULL, &ty_res }
        };
        SmFuncSpec f_cols = { M, NULL, 0, false, NULL, NULL, 0, "m_cols", p_cols, 7, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_cols), "m_cols");
        check_mangle_sym(nm, got, "m_cols");

        SmType ty_oi  = st_wrap(SM_TY_OPTIONAL, &ty_i);
        SmType ty_os  = st_wrap(SM_TY_OPTIONAL, &ty_s);
        SmType ty_ob  = st_wrap(SM_TY_OPTIONAL, &ty_b);
        SmType ty_oin = st_wrap(SM_TY_OPTIONAL, &ty_inner);
        SmParamSpec p_opts[] = {
            { NULL, &ty_oi }, { NULL, &ty_oi }, { NULL, &ty_os }, { NULL, &ty_os },
            { NULL, &ty_ob }, { NULL, &ty_oin }
        };
        SmFuncSpec f_opts = { M, NULL, 0, false, NULL, NULL, 0, "m_opts", p_opts, 6, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_opts), "m_opts");
        check_mangle_sym(nm, got, "m_opts");

        SmTupleElem tup_in_e[] = { { "x", &ty_i }, { "y", &ty_d }, { "z", &ty_s } };
        SmTupleElem tup_out_e[] = { { "ok", &ty_b }, { "val", &ty_i } };
        SmType ty_tin; memset(&ty_tin, 0, sizeof(ty_tin));
        ty_tin.kind = SM_TY_TUPLE; ty_tin.tuple_elems = tup_in_e; ty_tin.ntuple_elems = 3;
        SmType ty_tout; memset(&ty_tout, 0, sizeof(ty_tout));
        ty_tout.kind = SM_TY_TUPLE; ty_tout.tuple_elems = tup_out_e; ty_tout.ntuple_elems = 2;
        SmParamSpec p_tup[] = { { NULL, &ty_tin } };
        SmFuncSpec f_tup = { M, NULL, 0, false, NULL, NULL, 0, "m_tuple", p_tup, 1, &ty_tout, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_tup), "m_tuple");
        check_mangle_sym(nm, got, "m_tuple");

        SmTupleElem tup_ui[] = { { NULL, &ty_i }, { NULL, &ty_b }, { NULL, &ty_s } };
        SmTupleElem tup_uo[] = { { NULL, &ty_d }, { NULL, &ty_i } };
        SmType ty_tui; memset(&ty_tui, 0, sizeof(ty_tui));
        ty_tui.kind = SM_TY_TUPLE; ty_tui.tuple_elems = tup_ui; ty_tui.ntuple_elems = 3;
        SmType ty_tuo; memset(&ty_tuo, 0, sizeof(ty_tuo));
        ty_tuo.kind = SM_TY_TUPLE; ty_tuo.tuple_elems = tup_uo; ty_tuo.ntuple_elems = 2;
        SmParamSpec p_tuu[] = { { NULL, &ty_tui } };
        SmFuncSpec f_tuu = { M, NULL, 0, false, NULL, NULL, 0, "m_tuple_unlab", p_tuu, 1, &ty_tuo, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_tuu), "m_tuple_unlab");
        check_mangle_sym(nm, got, "m_tuple_unlab");

        /* Opaque return + descriptor */
        SmFuncSpec f_opq = { M, NULL, 0, false, NULL, NULL, 0, "m_opaque", NULL, 0, &ty_opq, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_opq), "m_opaque");
        check_mangle_sym(nm, got, "m_opaque");
        strncat(got, "QOMQ", sizeof(got) - strlen(got) - 1);
        check_mangle_sym(nm, got, "m_opaque QOMQ");

        /* Existentials */
        const SmType *ex1_ps[] = { &ty_pA };
        const SmType *ex2_ps[] = { &ty_pA, &ty_pB };
        SmType ty_ex1; memset(&ty_ex1, 0, sizeof(ty_ex1));
        ty_ex1.kind = SM_TY_EXISTENTIAL; ty_ex1.protos = ex1_ps; ty_ex1.nprotos = 1;
        SmType ty_ex2; memset(&ty_ex2, 0, sizeof(ty_ex2));
        ty_ex2.kind = SM_TY_EXISTENTIAL; ty_ex2.protos = ex2_ps; ty_ex2.nprotos = 2;
        SmParamSpec p_ex1[] = { { NULL, &ty_ex1 } };
        SmParamSpec p_ex2[] = { { NULL, &ty_ex2 } };
        SmFuncSpec f_ex1 = { M, NULL, 0, false, NULL, NULL, 0, "m_exist", p_ex1, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec f_ex2 = { M, NULL, 0, false, NULL, NULL, 0, "m_exist2", p_ex2, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_ex1), "m_exist");
        check_mangle_sym(nm, got, "m_exist");
        CHECK(sm_mangle_func(got, sizeof(got), &f_ex2), "m_exist2");
        check_mangle_sym(nm, got, "m_exist2");

        /* Any / AnyObject / inout / async throws / typed throws */
        SmParamSpec p_any[] = { { NULL, &ty_any } };
        SmParamSpec p_ao[]  = { { NULL, &ty_ao } };
        SmParamSpec p_io[]  = { { NULL, &ty_ioi }, { NULL, &ty_ios } };
        SmParamSpec p_at[]  = { { NULL, &ty_i } };
        SmFuncSpec f_any = { M, NULL, 0, false, NULL, NULL, 0, "m_any", p_any, 1, &ty_any, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec f_ao  = { M, NULL, 0, false, NULL, NULL, 0, "m_anyobj", p_ao, 1, &ty_ao, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec f_io  = { M, NULL, 0, false, NULL, NULL, 0, "m_inout", p_io, 2, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec f_at  = { M, NULL, 0, false, NULL, NULL, 0, "m_async_thr", p_at, 1, &ty_s, false, true, true, NULL, 0, NULL, 0 };
        SmFuncSpec f_tt  = { M, NULL, 0, false, NULL, NULL, 0, "m_typed_thr", p_at, 1, &ty_i, false, false, true, &ty_err, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_any), "m_any"); check_mangle_sym(nm, got, "m_any");
        CHECK(sm_mangle_func(got, sizeof(got), &f_ao),  "m_anyobj"); check_mangle_sym(nm, got, "m_anyobj");
        CHECK(sm_mangle_func(got, sizeof(got), &f_io),  "m_inout"); check_mangle_sym(nm, got, "m_inout");
        CHECK(sm_mangle_func(got, sizeof(got), &f_at),  "m_async_thr"); check_mangle_sym(nm, got, "m_async_thr");
        strncat(got, "Tu", sizeof(got) - strlen(got) - 1);
        check_mangle_sym(nm, got, "m_async_thr Tu");
        CHECK(sm_mangle_func(got, sizeof(got), &f_tt),  "m_typed_thr"); check_mangle_sym(nm, got, "m_typed_thr");

        /* Closures: noesc, esc, @Sendable, @MainActor, async throws, @Sendable async throws, inout, throws, typed throws */
        const SmType *cb1_ps[] = { &ty_i };
        const SmType *cb_is[]  = { &ty_i, &ty_s };
        const SmType *cb_io[]  = { &ty_ioi };
        SmType cb_noesc; memset(&cb_noesc, 0, sizeof(cb_noesc));
        cb_noesc.kind = SM_TY_CLOSURE; cb_noesc.fn_params = cb1_ps; cb_noesc.nfn_params = 1; cb_noesc.fn_ret = &ty_i;
        SmType cb_esc = cb_noesc; cb_esc.fn_escaping = true;
        SmType cb_send = cb_esc; cb_send.fn_sendable = true;
        SmType cb_ma; memset(&cb_ma, 0, sizeof(cb_ma));
        cb_ma.kind = SM_TY_CLOSURE; cb_ma.fn_ret = &ty_v; cb_ma.fn_escaping = true; cb_ma.fn_main_actor = true;
        SmType cb_at; memset(&cb_at, 0, sizeof(cb_at));
        cb_at.kind = SM_TY_CLOSURE; cb_at.fn_ret = &ty_i; cb_at.fn_escaping = true; cb_at.fn_async = true; cb_at.fn_throws = true;
        SmType cb_sat; memset(&cb_sat, 0, sizeof(cb_sat));
        cb_sat.kind = SM_TY_CLOSURE; cb_sat.fn_params = cb_is; cb_sat.nfn_params = 2; cb_sat.fn_ret = &ty_d;
        cb_sat.fn_escaping = true; cb_sat.fn_sendable = true; cb_sat.fn_async = true; cb_sat.fn_throws = true;
        SmType cb_inout; memset(&cb_inout, 0, sizeof(cb_inout));
        cb_inout.kind = SM_TY_CLOSURE; cb_inout.fn_params = cb_io; cb_inout.nfn_params = 1; cb_inout.fn_ret = &ty_v;
        SmType cb_thr; memset(&cb_thr, 0, sizeof(cb_thr));
        cb_thr.kind = SM_TY_CLOSURE; cb_thr.fn_ret = &ty_i; cb_thr.fn_throws = true;
        SmType cb_tthr = cb_thr; cb_tthr.fn_error_ty = &ty_err;

        SmParamSpec pc1[] = { { NULL, &cb_noesc } };
        SmParamSpec pc2[] = { { NULL, &cb_esc } };
        SmParamSpec pc3[] = { { NULL, &cb_send } };
        SmParamSpec pc4[] = { { NULL, &cb_ma } };
        SmParamSpec pc5[] = { { NULL, &cb_at } };
        SmParamSpec pc6[] = { { NULL, &cb_sat } };
        SmParamSpec pc7[] = { { NULL, &cb_inout } };
        SmParamSpec pc8[] = { { NULL, &cb_thr } };
        SmParamSpec pc9[] = { { NULL, &cb_tthr } };

        SmFuncSpec fc1 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_noesc", pc1, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec fc2 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_esc", pc2, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec fc3 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_send", pc3, 1, &ty_i, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec fc4 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_ma", pc4, 1, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec fc5 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_at", pc5, 1, &ty_i, false, true, true, NULL, 0, NULL, 0 };
        SmFuncSpec fc6 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_send_at", pc6, 1, &ty_d, false, true, true, NULL, 0, NULL, 0 };
        SmFuncSpec fc7 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_inout", pc7, 1, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        SmFuncSpec fc8 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_thr", pc8, 1, &ty_i, false, false, true, NULL, 0, NULL, 0 };
        SmFuncSpec fc9 = { M, NULL, 0, false, NULL, NULL, 0, "m_cb_tthr", pc9, 1, &ty_i, false, false, true, &ty_err, 0, NULL, 0 };

        CHECK(sm_mangle_func(got, sizeof(got), &fc1), "m_cb_noesc"); check_mangle_sym(nm, got, "m_cb_noesc");
        CHECK(sm_mangle_func(got, sizeof(got), &fc2), "m_cb_esc"); check_mangle_sym(nm, got, "m_cb_esc");
        CHECK(sm_mangle_func(got, sizeof(got), &fc3), "m_cb_send"); check_mangle_sym(nm, got, "m_cb_send");
        CHECK(sm_mangle_func(got, sizeof(got), &fc4), "m_cb_ma"); check_mangle_sym(nm, got, "m_cb_ma");
        CHECK(sm_mangle_func(got, sizeof(got), &fc5), "m_cb_at"); check_mangle_sym(nm, got, "m_cb_at");
        CHECK(sm_mangle_func(got, sizeof(got), &fc6), "m_cb_send_at"); check_mangle_sym(nm, got, "m_cb_send_at");
        CHECK(sm_mangle_func(got, sizeof(got), &fc7), "m_cb_inout"); check_mangle_sym(nm, got, "m_cb_inout");
        CHECK(sm_mangle_func(got, sizeof(got), &fc8), "m_cb_thr"); check_mangle_sym(nm, got, "m_cb_thr");
        CHECK(sm_mangle_func(got, sizeof(got), &fc9), "m_cb_tthr"); check_mangle_sym(nm, got, "m_cb_tthr");

        /* Generics & generic specializations */
        SmType g0 = st_gp(0, 0), g1 = st_gp(0, 1), g2 = st_gp(0, 2), g3 = st_gp(0, 3), g4 = st_gp(0, 4);
        SmGenReqSpec g1_req[] = { { &g0, &ty_pA, false } };
        SmParamSpec pg1[] = { { NULL, &g0 } };
        SmFuncSpec fg1 = { M, NULL, 0, false, NULL, NULL, 0, "m_gen1", pg1, 1, &g0, false, false, false, NULL, 1, g1_req, 1 };
        CHECK(sm_mangle_func(got, sizeof(got), &fg1), "m_gen1"); check_mangle_sym(nm, got, "m_gen1");

        SmTupleElem tg2[] = { { NULL, &g0 }, { NULL, &g1 } };
        SmType ty_tg2; memset(&ty_tg2, 0, sizeof(ty_tg2));
        ty_tg2.kind = SM_TY_TUPLE; ty_tg2.tuple_elems = tg2; ty_tg2.ntuple_elems = 2;
        SmParamSpec pg2[] = { { NULL, &g0 }, { NULL, &g1 } };
        SmFuncSpec fg2 = { M, NULL, 0, false, NULL, NULL, 0, "m_gen2", pg2, 2, &ty_tg2, false, false, false, NULL, 2, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &fg2), "m_gen2"); check_mangle_sym(nm, got, "m_gen2");

        SmParamSpec pg5[] = {
            { NULL, &g0 }, { NULL, &g1 }, { NULL, &g2 }, { NULL, &g3 }, { NULL, &g4 },
            { NULL, &g0 }, { NULL, &g1 }, { NULL, &g2 }
        };
        SmFuncSpec fg5 = { M, NULL, 0, false, NULL, NULL, 0, "m_gen5", pg5, 8, &ty_v, false, false, false, NULL, 5, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &fg5), "m_gen5"); check_mangle_sym(nm, got, "m_gen5");

        const SmType *pair_args[] = { &ty_i, &ty_s };
        SmType ty_pair = st_nom_gen(M, seg_pair, 1, pair_args, 2);
        SmParamSpec p_gs[] = { { NULL, &ty_pair }, { NULL, &ty_pair } };
        SmFuncSpec f_gs = { M, NULL, 0, false, NULL, NULL, 0, "m_gen_spec", p_gs, 2, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_gs), "m_gen_spec"); check_mangle_sym(nm, got, "m_gen_spec");

        /* Substitution coalescing + >26 A_/A0_/A2_/A4_ */
        SmParamSpec p_sr[] = {
            { NULL, &ty_inner }, { NULL, &ty_inner }, { NULL, &ty_kind }, { NULL, &ty_kind }, { NULL, &ty_inner }
        };
        SmFuncSpec f_sr = { M, NULL, 0, false, NULL, NULL, 0, "m_sub_repeat", p_sr, 5, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_sr), "m_sub_repeat"); check_mangle_sym(nm, got, "m_sub_repeat");

        SmNominalSeg ts[15][1] = {
            {{"T01",'V'}}, {{"T02",'V'}}, {{"T03",'V'}}, {{"T04",'V'}}, {{"T05",'V'}},
            {{"T06",'V'}}, {{"T07",'V'}}, {{"T08",'V'}}, {{"T09",'V'}}, {{"T10",'V'}},
            {{"T11",'V'}}, {{"T12",'V'}}, {{"T13",'V'}}, {{"T14",'V'}}, {{"T15",'V'}}
        };
        SmType tt[15];
        for (int i = 0; i < 15; i++) tt[i] = st_nom(M, ts[i], 1);
        SmParamSpec p_s26[] = {
            {NULL,&tt[0]},{NULL,&tt[1]},{NULL,&tt[2]},{NULL,&tt[3]},{NULL,&tt[4]},
            {NULL,&tt[5]},{NULL,&tt[6]},{NULL,&tt[7]},{NULL,&tt[8]},{NULL,&tt[9]},
            {NULL,&tt[10]},{NULL,&tt[11]},{NULL,&tt[12]},{NULL,&tt[13]},{NULL,&tt[14]},
            {NULL,&tt[11]},{NULL,&tt[12]},{NULL,&tt[13]},{NULL,&tt[14]},{NULL,&tt[0]}
        };
        SmFuncSpec f_s26 = { M, NULL, 0, false, NULL, NULL, 0, "m_sub_26", p_s26, 20, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_s26), "m_sub_26"); check_mangle_sym(nm, got, "m_sub_26");

        /* Tricky word splitting */
        SmParamSpec p_w[] = {
            {"FOOBar",&ty_i}, {"URL2HTTP",&ty_i}, {"a_b_c",&ty_i}, {"B04",&ty_i}, {"xURL",&ty_i},
            {"my2ndItem",&ty_i}, {"iOS26App",&ty_i}, {"_private",&ty_i}, {"getHTTPResponseCode",&ty_i},
            {"FOOBarAgain",&ty_i}, {"URL2HTTPAgain",&ty_i}, {"getHTTPResponseCodeAgain",&ty_i},
            {"my2ndItemAgain",&ty_i}, {"iOS26AppAgain",&ty_i}, {"xURLAgain",&ty_i}, {"B04Again",&ty_i},
            {"__double",&ty_i}, {"A1B2C3",&ty_i}, {"A1B2C3Again",&ty_i}
        };
        SmFuncSpec f_w = { M, NULL, 0, false, NULL, NULL, 0, "m_words", p_w, 19, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_w), "m_words"); check_mangle_sym(nm, got, "m_words");

        SmParamSpec p_selfrep[] = {
            {"BarBar",&ty_i}, {"fooBarfoo",&ty_i}, {"UserProfile",&ty_i}, {"UserProfileId",&ty_i}
        };
        SmFuncSpec f_selfrep = { M, NULL, 0, false, NULL, NULL, 0, "m_self_rep", p_selfrep, 4, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_selfrep), "m_self_rep"); check_mangle_sym(nm, got, "m_self_rep");

        SmParamSpec p_meta[] = { { NULL, &ty_meta_inner } };
        SmFuncSpec f_meta = { M, NULL, 0, false, NULL, NULL, 0, "m_static_meta", p_meta, 1, &ty_v, false, false, false, NULL, 0, NULL, 0 };
        CHECK(sm_mangle_func(got, sizeof(got), &f_meta), "m_static_meta"); check_mangle_sym(nm, got, "m_static_meta");
    }

    free(nm);
    return 0;
}

static int run_layout_oracle_tests(void) {
    const char *swift_path = "/tmp/w23i_layout_oracle.swift";
    const char *bin_path   = "/tmp/w23i_layout_oracle";
    const char *out_path   = "/tmp/w23i_layout_oracle.out";

    FILE *f = fopen(swift_path, "wb");
    if (!f) return 1;
    fputs(
        "class C {}\n"
        "enum E1 { case a }\n"
        "enum E2 { case a, b }\n"
        "enum E4 { case a, b, c, d }\n"
        "enum EBool1 { case v(Bool); case e1 }\n"
        "enum EBool2 { case v(Bool); case e1, e2 }\n"
        "enum EInt1 { case v(Int); case e1 }\n"
        "enum EInt2 { case v(Int); case e1, e2 }\n"
        "enum EStr1 { case v(String); case e1 }\n"
        "enum EStr2 { case v(String); case e1, e2 }\n"
        "enum ECls1 { case v(C); case e1 }\n"
        "enum ECls2 { case v(C); case e1, e2 }\n"
        "enum EPtr1 { case v(UnsafeRawPointer); case e1 }\n"
        "enum EPtr2 { case v(UnsafeRawPointer); case e1, e2 }\n"
        "enum EOptBool { case v(Bool?); case e1 }\n"
        "enum EOptInt { case v(Int?); case e1 }\n"
        "enum EOptStr { case v(String?); case e1 }\n"
        "enum EOptCls { case v(C?); case e1 }\n"
        "enum EOptPtr { case v(UnsafeRawPointer?); case e1 }\n"
        "enum MP_IntStrE { case i(Int); case s(String); case e }\n"
        "enum MP_IntDbl { case i(Int); case d(Double) }\n"
        "enum MP_IntDblE { case i(Int); case d(Double); case e }\n"
        "enum MP_BoolBool { case a(Bool); case b(Bool) }\n"
        "enum MP_BoolBoolE { case a(Bool); case b(Bool); case e }\n"
        "enum MP_BoolBool3 { case a(Bool); case b(Bool); case c(Bool) }\n"
        "enum MP_BoolInt8 { case a(Bool); case b(Int8) }\n"
        "enum MP_ClsCls { case a(C); case b(C) }\n"
        "enum MP_ClsClsE { case a(C); case b(C); case e }\n"
        "enum MP_ClsInt { case a(C); case b(Int) }\n"
        "enum MP_ClsStr { case a(C); case b(String) }\n"
        "enum MP_StrStr { case a(String); case b(String) }\n"
        "enum MP_OptClsOptCls { case a(C?); case b(C?) }\n"
        "struct S_Empty {}\n"
        "struct S_BoolInt { var a: Bool; var b: Int }\n"
        "struct S_IntBool { var a: Int; var b: Bool }\n"
        "struct S_BoolStr { var a: Bool; var b: String }\n"
        "struct S_BoolCls { var a: Bool; var b: C }\n"
        "struct S_PairBool { var a: Bool; var b: Bool }\n"
        "enum MP_PairBool { case a(S_PairBool); case b(S_PairBool) }\n"
        "struct S_I8I16I32 { var a: Int8; var b: Int16; var c: Int32 }\n"
        "struct S_F3 { var a: Float; var b: Float; var c: Float }\n"
        "struct S_F4 { var a: Float; var b: Float; var c: Float; var d: Float }\n"
        "struct S_F5 { var a: Float; var b: Float; var c: Float; var d: Float; var e: Float }\n"
        "struct S_D2 { var a: Double; var b: Double }\n"
        "struct S_1F1D { var a: Float; var b: Double }\n"
        "struct S_PtrBool { var a: UnsafeRawPointer; var b: Bool }\n"
        "struct S_PtrInt { var a: UnsafeRawPointer; var b: Int }\n"
        "func show<T>(_ name: String, _ t: T.Type) {\n"
        "    print(\"\\(name): size=\\(MemoryLayout<T>.size) stride=\\(MemoryLayout<T>.stride) align=\\(MemoryLayout<T>.alignment)\")\n"
        "}\n"
        "show(\"Bool\", Bool.self)\n"
        "show(\"Int8\", Int8.self)\n"
        "show(\"Int16\", Int16.self)\n"
        "show(\"Int32\", Int32.self)\n"
        "show(\"Int64\", Int64.self)\n"
        "show(\"UInt\", UInt.self)\n"
        "show(\"UInt8\", UInt8.self)\n"
        "show(\"UInt16\", UInt16.self)\n"
        "show(\"UInt32\", UInt32.self)\n"
        "show(\"UInt64\", UInt64.self)\n"
        "show(\"Float\", Float.self)\n"
        "show(\"Double\", Double.self)\n"
        "show(\"Int\", Int.self)\n"
        "show(\"String\", String.self)\n"
        "show(\"StaticString\", StaticString.self)\n"
        "show(\"Unicode.Scalar\", Unicode.Scalar.self)\n"
        "show(\"Any\", Any.self)\n"
        "show(\"AnyObject\", AnyObject.self)\n"
        "show(\"E1\", E1.self)\n"
        "show(\"E2\", E2.self)\n"
        "show(\"E4\", E4.self)\n"
        "show(\"EBool1\", EBool1.self)\n"
        "show(\"EBool2\", EBool2.self)\n"
        "show(\"EInt1\", EInt1.self)\n"
        "show(\"EInt2\", EInt2.self)\n"
        "show(\"EStr1\", EStr1.self)\n"
        "show(\"EStr2\", EStr2.self)\n"
        "show(\"ECls1\", ECls1.self)\n"
        "show(\"ECls2\", ECls2.self)\n"
        "show(\"EPtr1\", EPtr1.self)\n"
        "show(\"EPtr2\", EPtr2.self)\n"
        "show(\"EOptBool\", EOptBool.self)\n"
        "show(\"EOptInt\", EOptInt.self)\n"
        "show(\"EOptStr\", EOptStr.self)\n"
        "show(\"EOptCls\", EOptCls.self)\n"
        "show(\"EOptPtr\", EOptPtr.self)\n"
        "show(\"Bool?\", Bool?.self)\n"
        "show(\"Bool??\", Bool??.self)\n"
        "show(\"Int?\", Int?.self)\n"
        "show(\"Int??\", Int??.self)\n"
        "show(\"String?\", String?.self)\n"
        "show(\"String??\", String??.self)\n"
        "show(\"C?\", C?.self)\n"
        "show(\"C??\", C??.self)\n"
        "show(\"Ptr?\", UnsafeRawPointer?.self)\n"
        "show(\"Ptr??\", UnsafeRawPointer??.self)\n"
        "show(\"MP_IntStrE\", MP_IntStrE.self)\n"
        "show(\"MP_IntDbl\", MP_IntDbl.self)\n"
        "show(\"MP_IntDblE\", MP_IntDblE.self)\n"
        "show(\"MP_BoolBool\", MP_BoolBool.self)\n"
        "show(\"MP_BoolBoolE\", MP_BoolBoolE.self)\n"
        "show(\"MP_BoolBool3\", MP_BoolBool3.self)\n"
        "show(\"MP_BoolInt8\", MP_BoolInt8.self)\n"
        "show(\"MP_ClsCls\", MP_ClsCls.self)\n"
        "show(\"MP_ClsClsE\", MP_ClsClsE.self)\n"
        "show(\"MP_ClsInt\", MP_ClsInt.self)\n"
        "show(\"MP_ClsStr\", MP_ClsStr.self)\n"
        "show(\"MP_StrStr\", MP_StrStr.self)\n"
        "show(\"MP_OptClsOptCls\", MP_OptClsOptCls.self)\n"
        "show(\"MP_PairBool\", MP_PairBool.self)\n"
        "show(\"S_Empty\", S_Empty.self)\n"
        "show(\"S_Empty?\", S_Empty?.self)\n"
        "show(\"S_BoolInt\", S_BoolInt.self)\n"
        "show(\"S_BoolInt?\", S_BoolInt?.self)\n"
        "show(\"S_IntBool\", S_IntBool.self)\n"
        "show(\"S_BoolStr\", S_BoolStr.self)\n"
        "show(\"S_BoolStr?\", S_BoolStr?.self)\n"
        "show(\"S_BoolCls\", S_BoolCls.self)\n"
        "show(\"S_BoolCls?\", S_BoolCls?.self)\n"
        "show(\"S_PairBool\", S_PairBool.self)\n"
        "show(\"S_I8I16I32\", S_I8I16I32.self)\n"
        "show(\"S_F3\", S_F3.self)\n"
        "show(\"S_F4\", S_F4.self)\n"
        "show(\"S_F5\", S_F5.self)\n"
        "show(\"S_D2\", S_D2.self)\n"
        "show(\"S_1F1D\", S_1F1D.self)\n"
        "show(\"S_PtrBool\", S_PtrBool.self)\n"
        "show(\"S_PtrBool?\", S_PtrBool?.self)\n"
        "show(\"S_PtrInt\", S_PtrInt.self)\n"
        "show(\"S_PtrInt?\", S_PtrInt?.self)\n"
        "show(\"Unicode.Scalar?\", Unicode.Scalar?.self)\n"
        "show(\"StaticString?\", StaticString?.self)\n"
        "show(\"Any?\", Any?.self)\n"
        "show(\"AnyObject?\", AnyObject?.self)\n"
        "show(\"AnyObject??\", AnyObject??.self)\n"
        "show(\"Closure?\", (() -> Void)?.self)\n"
        "show(\"Closure??\", (() -> Void)??.self)\n"
        "show(\"Array?\", [Int]?.self)\n"
        "show(\"Array??\", [Int]??.self)\n"
        "show(\"Dict?\", [String: Int]?.self)\n"
        "show(\"Set?\", Set<Int>?.self)\n"
        "show(\"MP_IntStrE?\", MP_IntStrE?.self)\n"
        "show(\"MP_ClsCls?\", MP_ClsCls?.self)\n"
        "show(\"MP_ClsInt?\", MP_ClsInt?.self)\n"
        "show(\"MP_StrStr?\", MP_StrStr?.self)\n",
        f);
    fclose(f);

    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc %s -o %s && perl -e 'alarm 5; exec @ARGV' %s > %s",
             swift_path, bin_path, bin_path, out_path);
    int rc = system(cmd);
    CHECK(rc == 0, "compile and run swiftc layout oracle");
    if (rc != 0) return 1;

    char *out = read_entire_file(out_path, NULL);
    CHECK(out != NULL, "read layout oracle output");
    if (!out) return 1;

    CgAbiType t_b   = cg_abi_type_prim(CG_ABI_BOOL);
    CgAbiType t_i8  = cg_abi_type_prim(CG_ABI_INT8);
    CgAbiType t_u8  = cg_abi_type_prim(CG_ABI_UINT8);
    CgAbiType t_i16 = cg_abi_type_prim(CG_ABI_INT16);
    CgAbiType t_u16 = cg_abi_type_prim(CG_ABI_UINT16);
    CgAbiType t_i32 = cg_abi_type_prim(CG_ABI_INT32);
    CgAbiType t_u32 = cg_abi_type_prim(CG_ABI_UINT32);
    CgAbiType t_i64 = cg_abi_type_prim(CG_ABI_INT64);
    CgAbiType t_u64 = cg_abi_type_prim(CG_ABI_UINT64);
    CgAbiType t_u   = cg_abi_type_prim(CG_ABI_UINT);
    CgAbiType t_i   = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType t_f   = cg_abi_type_prim(CG_ABI_FLOAT);
    CgAbiType t_d   = cg_abi_type_prim(CG_ABI_DOUBLE);
    CgAbiType t_s   = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiType t_ss  = cg_abi_type_prim(CG_ABI_STATIC_STRING);
    CgAbiType t_us  = cg_abi_type_prim(CG_ABI_UNICODE_SCALAR);
    CgAbiType t_c   = cg_abi_type_prim(CG_ABI_CLASS);
    CgAbiType t_p   = cg_abi_type_prim(CG_ABI_POINTER);
    CgAbiType t_any = cg_abi_type_prim(CG_ABI_ANY);
    CgAbiType t_ao  = cg_abi_type_prim(CG_ABI_ANYOBJECT);
    CgAbiType t_cl  = cg_abi_type_prim(CG_ABI_CLOSURE);
    CgAbiType t_arr = cg_abi_type_prim(CG_ABI_ARRAY);
    CgAbiType t_dic = cg_abi_type_prim(CG_ABI_DICT);
    CgAbiType t_set = cg_abi_type_prim(CG_ABI_SET);

    check_layout_oracle(out, "Bool", &t_b.layout);
    check_layout_oracle(out, "Int8", &t_i8.layout);
    check_layout_oracle(out, "Int16", &t_i16.layout);
    check_layout_oracle(out, "Int32", &t_i32.layout);
    check_layout_oracle(out, "Int64", &t_i64.layout);
    check_layout_oracle(out, "UInt", &t_u.layout);
    check_layout_oracle(out, "UInt8", &t_u8.layout);
    check_layout_oracle(out, "UInt16", &t_u16.layout);
    check_layout_oracle(out, "UInt32", &t_u32.layout);
    check_layout_oracle(out, "UInt64", &t_u64.layout);
    check_layout_oracle(out, "Float", &t_f.layout);
    check_layout_oracle(out, "Double", &t_d.layout);
    check_layout_oracle(out, "Int", &t_i.layout);
    check_layout_oracle(out, "String", &t_s.layout);
    check_layout_oracle(out, "StaticString", &t_ss.layout);
    check_layout_oracle(out, "Unicode.Scalar", &t_us.layout);
    check_layout_oracle(out, "Any", &t_any.layout);
    check_layout_oracle(out, "AnyObject", &t_ao.layout);

    CgAbiLayout l;
    CgAbiEnumCase e1[] = { { false, {0} } };
    CgAbiEnumCase e2[] = { { false, {0} }, { false, {0} } };
    CgAbiEnumCase e4[] = { { false, {0} }, { false, {0} }, { false, {0} }, { false, {0} } };
    cg_abi_layout_enum(e1, 1, &l); check_layout_oracle(out, "E1", &l);
    cg_abi_layout_enum(e2, 2, &l); check_layout_oracle(out, "E2", &l);
    cg_abi_layout_enum(e4, 4, &l); check_layout_oracle(out, "E4", &l);

    CgAbiEnumCase eb1[] = { { true, t_b }, { false, {0} } };
    CgAbiEnumCase eb2[] = { { true, t_b }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase ei1[] = { { true, t_i }, { false, {0} } };
    CgAbiEnumCase ei2[] = { { true, t_i }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase es1[] = { { true, t_s }, { false, {0} } };
    CgAbiEnumCase es2[] = { { true, t_s }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase ec1[] = { { true, t_c }, { false, {0} } };
    CgAbiEnumCase ec2[] = { { true, t_c }, { false, {0} }, { false, {0} } };
    CgAbiEnumCase ep1[] = { { true, t_p }, { false, {0} } };
    CgAbiEnumCase ep2[] = { { true, t_p }, { false, {0} }, { false, {0} } };
    cg_abi_layout_enum(eb1, 2, &l); check_layout_oracle(out, "EBool1", &l);
    cg_abi_layout_enum(eb2, 3, &l); check_layout_oracle(out, "EBool2", &l);
    cg_abi_layout_enum(ei1, 2, &l); check_layout_oracle(out, "EInt1", &l);
    cg_abi_layout_enum(ei2, 3, &l); check_layout_oracle(out, "EInt2", &l);
    cg_abi_layout_enum(es1, 2, &l); check_layout_oracle(out, "EStr1", &l);
    cg_abi_layout_enum(es2, 3, &l); check_layout_oracle(out, "EStr2", &l);
    cg_abi_layout_enum(ec1, 2, &l); check_layout_oracle(out, "ECls1", &l);
    cg_abi_layout_enum(ec2, 3, &l); check_layout_oracle(out, "ECls2", &l);
    cg_abi_layout_enum(ep1, 2, &l); check_layout_oracle(out, "EPtr1", &l);
    cg_abi_layout_enum(ep2, 3, &l); check_layout_oracle(out, "EPtr2", &l);

    CgAbiLayout l_ob, l_oi, l_os, l_oc, l_op;
    cg_abi_layout_optional(&t_b, &l_ob); check_layout_oracle(out, "Bool?", &l_ob);
    cg_abi_layout_optional(&t_i, &l_oi); check_layout_oracle(out, "Int?", &l_oi);
    cg_abi_layout_optional(&t_s, &l_os); check_layout_oracle(out, "String?", &l_os);
    cg_abi_layout_optional(&t_c, &l_oc); check_layout_oracle(out, "C?", &l_oc);
    cg_abi_layout_optional(&t_p, &l_op); check_layout_oracle(out, "Ptr?", &l_op);

    CgAbiType tw_ob = cg_abi_type_enum_val(&l_ob);
    CgAbiType tw_oi = cg_abi_type_enum_val(&l_oi);
    CgAbiType tw_os = cg_abi_type_enum_val(&l_os);
    CgAbiType tw_oc = cg_abi_type_enum_val(&l_oc);
    CgAbiType tw_op = cg_abi_type_enum_val(&l_op);

    cg_abi_layout_optional(&tw_ob, &l); check_layout_oracle(out, "Bool??", &l);
    cg_abi_layout_optional(&tw_oi, &l); check_layout_oracle(out, "Int??", &l);
    cg_abi_layout_optional(&tw_os, &l); check_layout_oracle(out, "String??", &l);
    cg_abi_layout_optional(&tw_oc, &l); check_layout_oracle(out, "C??", &l);
    cg_abi_layout_optional(&tw_op, &l); check_layout_oracle(out, "Ptr??", &l);

    CgAbiEnumCase eob[] = { { true, tw_ob }, { false, {0} } };
    CgAbiEnumCase eoi[] = { { true, tw_oi }, { false, {0} } };
    CgAbiEnumCase eos[] = { { true, tw_os }, { false, {0} } };
    CgAbiEnumCase eoc[] = { { true, tw_oc }, { false, {0} } };
    CgAbiEnumCase eop[] = { { true, tw_op }, { false, {0} } };
    cg_abi_layout_enum(eob, 2, &l); check_layout_oracle(out, "EOptBool", &l);
    cg_abi_layout_enum(eoi, 2, &l); check_layout_oracle(out, "EOptInt", &l);
    cg_abi_layout_enum(eos, 2, &l); check_layout_oracle(out, "EOptStr", &l);
    cg_abi_layout_enum(eoc, 2, &l); check_layout_oracle(out, "EOptCls", &l);
    cg_abi_layout_enum(eop, 2, &l); check_layout_oracle(out, "EOptPtr", &l);

    CgAbiEnumCase mp_ise[] = { { true, t_i }, { true, t_s }, { false, {0} } };
    CgAbiEnumCase mp_id[]  = { { true, t_i }, { true, t_d } };
    CgAbiEnumCase mp_ide[] = { { true, t_i }, { true, t_d }, { false, {0} } };
    CgAbiEnumCase mp_bb[]  = { { true, t_b }, { true, t_b } };
    CgAbiEnumCase mp_bbe[] = { { true, t_b }, { true, t_b }, { false, {0} } };
    CgAbiEnumCase mp_bb3[] = { { true, t_b }, { true, t_b }, { true, t_b } };
    CgAbiEnumCase mp_bi8[] = { { true, t_b }, { true, t_i8 } };
    CgAbiEnumCase mp_cc[]  = { { true, t_c }, { true, t_c } };
    CgAbiEnumCase mp_cce[] = { { true, t_c }, { true, t_c }, { false, {0} } };
    CgAbiEnumCase mp_ci[]  = { { true, t_c }, { true, t_i } };
    CgAbiEnumCase mp_cs[]  = { { true, t_c }, { true, t_s } };
    CgAbiEnumCase mp_ss[]  = { { true, t_s }, { true, t_s } };
    CgAbiEnumCase mp_ococ[]= { { true, tw_oc }, { true, tw_oc } };
    CgAbiLayout l_ise, l_cc, l_ci, l_ss;
    cg_abi_layout_enum(mp_ise, 3, &l_ise); check_layout_oracle(out, "MP_IntStrE", &l_ise);
    cg_abi_layout_enum(mp_id, 2, &l);      check_layout_oracle(out, "MP_IntDbl", &l);
    cg_abi_layout_enum(mp_ide, 3, &l);     check_layout_oracle(out, "MP_IntDblE", &l);
    cg_abi_layout_enum(mp_bb, 2, &l);      check_layout_oracle(out, "MP_BoolBool", &l);
    cg_abi_layout_enum(mp_bbe, 3, &l);     check_layout_oracle(out, "MP_BoolBoolE", &l);
    cg_abi_layout_enum(mp_bb3, 3, &l);     check_layout_oracle(out, "MP_BoolBool3", &l);
    cg_abi_layout_enum(mp_bi8, 2, &l);     check_layout_oracle(out, "MP_BoolInt8", &l);
    cg_abi_layout_enum(mp_cc, 2, &l_cc);   check_layout_oracle(out, "MP_ClsCls", &l_cc);
    cg_abi_layout_enum(mp_cce, 3, &l);     check_layout_oracle(out, "MP_ClsClsE", &l);
    cg_abi_layout_enum(mp_ci, 2, &l_ci);   check_layout_oracle(out, "MP_ClsInt", &l_ci);
    cg_abi_layout_enum(mp_cs, 2, &l);      check_layout_oracle(out, "MP_ClsStr", &l);
    cg_abi_layout_enum(mp_ss, 2, &l_ss);   check_layout_oracle(out, "MP_StrStr", &l_ss);
    cg_abi_layout_enum(mp_ococ, 2, &l);    check_layout_oracle(out, "MP_OptClsOptCls", &l);

    CgAbiLayout l_se, l_bi, l_ib, l_bs, l_bc, l_pb, l_i81632, l_f3, l_f4, l_f5, l_d2, l_1f1d, l_pbool, l_pint;
    CgAbiType f_bi[]     = { t_b, t_i };
    CgAbiType f_ib[]     = { t_i, t_b };
    CgAbiType f_bs[]     = { t_b, t_s };
    CgAbiType f_bc[]     = { t_b, t_c };
    CgAbiType f_pb[]     = { t_b, t_b };
    CgAbiType f_i81632[] = { t_i8, t_i16, t_i32 };
    CgAbiType f_f3[]     = { t_f, t_f, t_f };
    CgAbiType f_f4[]     = { t_f, t_f, t_f, t_f };
    CgAbiType f_f5[]     = { t_f, t_f, t_f, t_f, t_f };
    CgAbiType f_d2[]     = { t_d, t_d };
    CgAbiType f_1f1d[]   = { t_f, t_d };
    CgAbiType f_pbool[]  = { t_p, t_b };
    CgAbiType f_pint[]   = { t_p, t_i };
    cg_abi_layout_struct(NULL, 0, &l_se);        check_layout_oracle(out, "S_Empty", &l_se);
    cg_abi_layout_struct(f_bi, 2, &l_bi);        check_layout_oracle(out, "S_BoolInt", &l_bi);
    cg_abi_layout_struct(f_ib, 2, &l_ib);        check_layout_oracle(out, "S_IntBool", &l_ib);
    cg_abi_layout_struct(f_bs, 2, &l_bs);        check_layout_oracle(out, "S_BoolStr", &l_bs);
    cg_abi_layout_struct(f_bc, 2, &l_bc);        check_layout_oracle(out, "S_BoolCls", &l_bc);
    cg_abi_layout_struct(f_pb, 2, &l_pb);        check_layout_oracle(out, "S_PairBool", &l_pb);
    cg_abi_layout_struct(f_i81632, 3, &l_i81632);check_layout_oracle(out, "S_I8I16I32", &l_i81632);
    cg_abi_layout_struct(f_f3, 3, &l_f3);        check_layout_oracle(out, "S_F3", &l_f3);
    cg_abi_layout_struct(f_f4, 4, &l_f4);        check_layout_oracle(out, "S_F4", &l_f4);
    cg_abi_layout_struct(f_f5, 5, &l_f5);        check_layout_oracle(out, "S_F5", &l_f5);
    cg_abi_layout_struct(f_d2, 2, &l_d2);        check_layout_oracle(out, "S_D2", &l_d2);
    cg_abi_layout_struct(f_1f1d, 2, &l_1f1d);    check_layout_oracle(out, "S_1F1D", &l_1f1d);
    cg_abi_layout_struct(f_pbool, 2, &l_pbool);  check_layout_oracle(out, "S_PtrBool", &l_pbool);
    cg_abi_layout_struct(f_pint, 2, &l_pint);    check_layout_oracle(out, "S_PtrInt", &l_pint);

    CgAbiType tw_pb = cg_abi_type_struct_val(&l_pb);
    CgAbiEnumCase mp_pb[] = { { true, tw_pb }, { true, tw_pb } };
    cg_abi_layout_enum(mp_pb, 2, &l); check_layout_oracle(out, "MP_PairBool", &l);

    CgAbiType tw_se = cg_abi_type_struct_val(&l_se);
    CgAbiType tw_bi = cg_abi_type_struct_val(&l_bi);
    CgAbiType tw_bs = cg_abi_type_struct_val(&l_bs);
    CgAbiType tw_bc = cg_abi_type_struct_val(&l_bc);
    CgAbiType tw_pbool = cg_abi_type_struct_val(&l_pbool);
    CgAbiType tw_pint  = cg_abi_type_struct_val(&l_pint);
    CgAbiType tw_ise = cg_abi_type_enum_val(&l_ise);
    CgAbiType tw_cc  = cg_abi_type_enum_val(&l_cc);
    CgAbiType tw_ci  = cg_abi_type_enum_val(&l_ci);
    CgAbiType tw_ss  = cg_abi_type_enum_val(&l_ss);

    cg_abi_layout_optional(&tw_se, &l);    check_layout_oracle(out, "S_Empty?", &l);
    cg_abi_layout_optional(&tw_bi, &l);    check_layout_oracle(out, "S_BoolInt?", &l);
    cg_abi_layout_optional(&tw_bs, &l);    check_layout_oracle(out, "S_BoolStr?", &l);
    cg_abi_layout_optional(&tw_bc, &l);    check_layout_oracle(out, "S_BoolCls?", &l);
    cg_abi_layout_optional(&tw_pbool, &l); check_layout_oracle(out, "S_PtrBool?", &l);
    cg_abi_layout_optional(&tw_pint, &l);  check_layout_oracle(out, "S_PtrInt?", &l);
    cg_abi_layout_optional(&t_us, &l);     check_layout_oracle(out, "Unicode.Scalar?", &l);
    cg_abi_layout_optional(&t_ss, &l);     check_layout_oracle(out, "StaticString?", &l);
    cg_abi_layout_optional(&t_any, &l);    check_layout_oracle(out, "Any?", &l);
    cg_abi_layout_optional(&t_ao, &l);     check_layout_oracle(out, "AnyObject?", &l);
    CgAbiType tw_oao = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&tw_oao, &l);   check_layout_oracle(out, "AnyObject??", &l);
    cg_abi_layout_optional(&t_cl, &l);     check_layout_oracle(out, "Closure?", &l);
    CgAbiType tw_ocl = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&tw_ocl, &l);   check_layout_oracle(out, "Closure??", &l);
    cg_abi_layout_optional(&t_arr, &l);    check_layout_oracle(out, "Array?", &l);
    CgAbiType tw_oarr = cg_abi_type_enum_val(&l);
    cg_abi_layout_optional(&tw_oarr, &l);  check_layout_oracle(out, "Array??", &l);
    cg_abi_layout_optional(&t_dic, &l);    check_layout_oracle(out, "Dict?", &l);
    cg_abi_layout_optional(&t_set, &l);    check_layout_oracle(out, "Set?", &l);
    cg_abi_layout_optional(&tw_ise, &l);   check_layout_oracle(out, "MP_IntStrE?", &l);
    cg_abi_layout_optional(&tw_cc, &l);    check_layout_oracle(out, "MP_ClsCls?", &l);
    cg_abi_layout_optional(&tw_ci, &l);    check_layout_oracle(out, "MP_ClsInt?", &l);
    cg_abi_layout_optional(&tw_ss, &l);    check_layout_oracle(out, "MP_StrStr?", &l);

    free(out);
    return 0;
}

static void run_call_classify_tests(void) {
    CgAbiType t_v  = cg_abi_type_prim(CG_ABI_VOID);
    CgAbiType t_i  = cg_abi_type_prim(CG_ABI_INT);
    CgAbiType t_f  = cg_abi_type_prim(CG_ABI_FLOAT);
    CgAbiType t_d  = cg_abi_type_prim(CG_ABI_DOUBLE);
    CgAbiType t_s  = cg_abi_type_prim(CG_ABI_STRING);
    CgAbiType t_c  = cg_abi_type_prim(CG_ABI_CLASS);

    CgAbiLayout l_f3, l_f4, l_f5, l_d4, l_d5, l_1f1d, l_nested, l_big5, l_mix4;
    CgAbiType ff3[] = { t_f, t_f, t_f };
    CgAbiType ff4[] = { t_f, t_f, t_f, t_f };
    CgAbiType ff5[] = { t_f, t_f, t_f, t_f, t_f };
    CgAbiType fd2[] = { t_d, t_d };
    CgAbiType fd4[] = { t_d, t_d, t_d, t_d };
    CgAbiType fd5[] = { t_d, t_d, t_d, t_d, t_d };
    CgAbiType f11[] = { t_f, t_d };
    CgAbiType fbig5[] = { t_i, t_i, t_i, t_i, t_i };
    CgAbiType fmix4[] = { t_i, t_d, t_i, t_d };
    cg_abi_layout_struct(ff3, 3, &l_f3);
    cg_abi_layout_struct(ff4, 4, &l_f4);
    cg_abi_layout_struct(ff5, 5, &l_f5);
    cg_abi_layout_struct(fd4, 4, &l_d4);
    cg_abi_layout_struct(fd5, 5, &l_d5);
    cg_abi_layout_struct(f11, 2, &l_1f1d);
    CgAbiLayout l_d2;
    cg_abi_layout_struct(fd2, 2, &l_d2);
    CgAbiType fnested[] = { cg_abi_type_struct_val(&l_d2), cg_abi_type_struct_val(&l_d2) };
    cg_abi_layout_struct(fnested, 2, &l_nested);
    cg_abi_layout_struct(fbig5, 5, &l_big5);
    cg_abi_layout_struct(fmix4, 4, &l_mix4);

    /* HFA detection checks */
    CHECK(l_f3.is_hfa && l_f3.hfa_elem_kind == 1 && l_f3.hfa_count == 3, "F3 is HFA(float,3)");
    CHECK(l_f4.is_hfa && l_f4.hfa_elem_kind == 1 && l_f4.hfa_count == 4, "F4 is HFA(float,4)");
    CHECK(!l_f5.is_hfa, "F5 is NOT HFA (>4 floats)");
    CHECK(l_d4.is_hfa && l_d4.hfa_elem_kind == 2 && l_d4.hfa_count == 4, "D4 is HFA(double,4)");
    CHECK(!l_d5.is_hfa, "D5 is NOT HFA (>4 doubles)");
    CHECK(!l_1f1d.is_hfa, "1F1D is NOT HFA (mixed elem kinds)");
    CHECK(l_nested.is_hfa && l_nested.hfa_elem_kind == 2 && l_nested.hfa_count == 4, "nested D2+D2 is HFA(double,4)");

    /* Call classification: HFA4 return in v0..v3 */
    CgAbiType ty_f4 = cg_abi_type_struct_val(&l_f4);
    CgAbiType ty_f5 = cg_abi_type_struct_val(&l_f5);
    CgAbiType ty_big5 = cg_abi_type_struct_val(&l_big5);
    CgAbiType ty_mix4 = cg_abi_type_struct_val(&l_mix4);
    CgAbiCallClass cc;

    CHECK(cg_abi_classify_call(&ty_f4, NULL, 0, false, false, &cc), "classify F4 ret");
    CHECK(!cc.has_sret && cc.ret.loc == CG_LOC_DIRECT_FP && cc.ret.fp_count == 4 && cc.ret.hfa_count == 4,
          "F4 returns directly in v0..v3");

    /* F5 (5 FP regs > 4 budget) -> indirect x8 sret! */
    CHECK(cg_abi_classify_call(&ty_f5, NULL, 0, false, false, &cc), "classify F5 ret");
    CHECK(cc.has_sret && cc.ret.loc == CG_LOC_INDIRECT_SRET && cc.ret.reg_idx == 8,
          "F5 uses x8 sret");

    /* Big5 (40B > 32B) -> indirect x8 sret + indirect param ptr! */
    CgAbiParamDesc ps_big[] = {
        { ty_big5, false, false, false },
        { t_i, false, false, false },
        { ty_f4, false, false, false },
        { ty_mix4, false, false, false },
        { t_s, true, false, false },
        { t_c, false, true, true },
    };
    CHECK(cg_abi_classify_call(&ty_big5, ps_big, 6, true, true, &cc), "classify complex throwing async method");
    CHECK(cc.has_sret && cc.ret.reg_idx == 8, "Big5 sret in x8");
    CHECK(cc.has_self_x20 && cc.params[5].loc == CG_LOC_SELF_X20 && cc.params[5].reg_idx == 20 && cc.params[5].is_indirect,
          "mutating self in x20");
    CHECK(cc.has_swifterror && cc.is_async, "swifterror x21 + async flagged");
    CHECK(cc.params[0].loc == CG_LOC_INDIRECT_PTR && cc.params[0].reg_idx == 0, "Big5 param indirect in x0");
    CHECK(cc.params[1].loc == CG_LOC_DIRECT_GP && cc.params[1].reg_idx == 1, "Int param in x1");
    CHECK(cc.params[2].loc == CG_LOC_DIRECT_FP && cc.params[2].fp_reg_idx == 0 && cc.params[2].fp_count == 4,
          "F4 HFA param in v0..v3");
    CHECK(cc.params[3].loc == CG_LOC_DIRECT_MIXED && cc.params[3].reg_idx == 2 && cc.params[3].fp_reg_idx == 4,
          "Mix4 param in x2..x3 + v4..v5");
    CHECK(cc.params[4].loc == CG_LOC_INDIRECT_PTR && cc.params[4].reg_idx == 4 && cc.params[4].is_inout,
          "inout String param indirect in x4");
    CHECK(cc.gp_used == 5 && cc.fp_used == 6, "gp_used=5 fp_used=6");

    /* Stack spill past 8 GP regs */
    CgAbiParamDesc ps_spill[10];
    for (int i = 0; i < 10; i++) {
        ps_spill[i].type = t_i;
        ps_spill[i].is_inout = false;
        ps_spill[i].is_self = false;
        ps_spill[i].is_mutating_self = false;
    }
    CHECK(cg_abi_classify_call(&t_v, ps_spill, 10, false, false, &cc), "classify 10 Int spill");
    CHECK(cc.ret.loc == CG_LOC_NONE, "Void ret is NONE");
    CHECK(cc.gp_used == 8 && cc.params[7].loc == CG_LOC_DIRECT_GP && cc.params[7].reg_idx == 7, "8th Int in x7");
    CHECK(cc.params[8].loc == CG_LOC_STACK && cc.params[8].stack_offset == 0, "9th Int on stack+0");
    CHECK(cc.params[9].loc == CG_LOC_STACK && cc.params[9].stack_offset == 8 && cc.stack_bytes == 16, "10th Int on stack+8");

    /* Large non-mutating struct self still goes in x20 as indirect pointer */
    CgAbiParamDesc ps_lself[] = { { ty_big5, false, true, false } };
    CHECK(cg_abi_classify_call(&t_i, ps_lself, 1, false, false, &cc), "classify large self");
    CHECK(cc.has_self_x20 && cc.params[0].loc == CG_LOC_SELF_X20 && cc.params[0].is_indirect,
          "large self indirect in x20");
}

int main(void) {
    printf("=== test_wave23i: Swift 6.4.4 mangling + arm64 ABI parity ===\n");
    run_mangle_oracle_tests();
    run_layout_oracle_tests();
    run_call_classify_tests();
    printf("=== test_wave23i: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
