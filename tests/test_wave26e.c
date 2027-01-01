/*
 * test_wave26e.c -- Wave-26E end-to-end verification for codegen_fn.{h,c}:
 *   1. CGFloat / fixed-int / Optional / Array repeated substitution mangling
 *      verified byte-for-byte against Swift 6.4.4 (incl. A2E, AeG, AE_AE,
 *      labeled funcs, struct methods, struct memberwise init) and linked live.
 *   2. Lazy MeBuilder-deduplicated dispatch APIs for:
 *        - math_simd_emit.h   (130 ops, "_rapidc_ms_")
 *        - text_format_emit.h (60 ops,  "_rapidc_tf_")
 *        - system_io_emit.h   (72 ops,  "_rapidc_sio_")
 *      including live Swift 6.4.4 execution across all three families.
 *   3. Reusable willSet/didSet observer setter emitter (cg_fn_emit_observed_setter):
 *        - class ARC String & class-ref properties with re-entrant willSet mutation
 *        - pre-willSet oldValue semantics in didSet
 *        - willSet-only, didSet-only, didSet-without-oldValue, and struct observers
 *        - exact ARC balance (BoxedCounter.live == 0) and 0 leaked bytes.
 */
#include "codegen_fn.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

static CgStmt *s_ret(CgExpr *e) {
    CgStmt *s = mk_stmt(CG_STMT_RETURN);
    s->u.ret_expr = e;
    return s;
}

static void free_expr(CgExpr *e) {
    if (!e) return;
    if (e->kind == CG_EXPR_BINOP) {
        free_expr(e->u.binop.lhs);
        free_expr(e->u.binop.rhs);
    }
    free(e);
}

static void free_stmt(CgStmt *s) {
    if (!s) return;
    if (s->kind == CG_STMT_RETURN) free_expr(s->u.ret_expr);
    free(s);
}

static bool has_def_sym(const CgModule *mod, const char *sym) {
    int idx = me_find_sym(&mod->me, sym);
    if (idx < 0 || mod->me.syms[idx].sec_idx < 0) {
        fprintf(stderr, "MISSING expected symbol: %s\n", sym);
        return false;
    }
    return true;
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

static bool emit_stub_fn(CgModule *mod, const char *name, int owner_struct_idx,
                         const CgParam *params, int nparams,
                         const bool *is_inout, CgType ret_ty,
                         CgStmt *body, const char *expect_sym) {
    CgFuncDesc fn;
    memset(&fn, 0, sizeof(fn));
    fn.name = name;
    fn.owner_struct_idx = owner_struct_idx;
    fn.is_method = (owner_struct_idx >= 0);
    fn.is_public = true;
    fn.nparams = nparams;
    for (int i = 0; i < nparams; i++) {
        fn.params[i] = params[i];
        if (is_inout) fn.param_is_inout[i] = is_inout[i];
    }
    fn.ret_ty = ret_ty;
    fn.body = body;
    if (!cg_emit_func(mod, &fn)) return false;
    return has_def_sym(mod, expect_sym);
}

static const char *SWIFT_HARNESS =
"import Foundation\n"
"import CoreGraphics\n"
"import os\n"
"\n"
"func fail(_ msg: String) -> Never {\n"
"    fputs(\"FAIL: \\(msg)\\n\", stderr)\n"
"    exit(1)\n"
"}\n"
"\n"
"// 1. Exact Swift 6.4.4 CGFloat mangled symbols (no custom @_silgen_name overrides!)\n"
"@_silgen_name(\"$s9QuickWins6subOney12CoreGraphics7CGFloatVAEF\") func qwSubOne(_ w: CGFloat) -> CGFloat\n"
"@_silgen_name(\"$s9QuickWins4add2y12CoreGraphics7CGFloatVAE_AEtF\") func qwAdd2(_ a: CGFloat, _ b: CGFloat) -> CGFloat\n"
"@_silgen_name(\"$s9QuickWins4mix1y12CoreGraphics7CGFloatVSi_A2EtF\") func qwMix1(_ a: Int, _ b: CGFloat, _ c: CGFloat) -> CGFloat\n"
"@_silgen_name(\"$s9QuickWins8labeled25width6height12CoreGraphics7CGFloatVAG_AGtF\") func qwLabeled2(_ w: CGFloat, _ h: CGFloat) -> CGFloat\n"
"\n"
"// 2. math_simd_emit representative bindings\n"
"@_silgen_name(\"rapidc_ms_point_offset\") func msPointOffset(_ p: CGPoint, _ dx: CGFloat, _ dy: CGFloat) -> CGPoint\n"
"@_silgen_name(\"rapidc_ms_point_equal\") func msPointEqual(_ p: CGPoint, _ q: CGPoint) -> Bool\n"
"@_silgen_name(\"rapidc_ms_rect_contains_point\") func msRectContainsPoint(_ r: CGRect, _ p: CGPoint) -> Bool\n"
"@_silgen_name(\"rapidc_ms_float3_dot\") func msFloat3Dot(_ a: SIMD3<Float>, _ b: SIMD3<Float>) -> Float\n"
"@_silgen_name(\"rapidc_ms_float3_cross\") func msFloat3Cross(_ a: SIMD3<Float>, _ b: SIMD3<Float>) -> SIMD3<Float>\n"
"@_silgen_name(\"rapidc_ms_decimal_add\") func msDecimalAdd(_ a: Decimal, _ b: Decimal) -> Decimal\n"
"@_silgen_name(\"rapidc_ms_decimal_to_string\") func msDecimalToString(_ x: Decimal) -> String\n"
"@_silgen_name(\"rapidc_ms_cgfloat_clamp\") func msCGFloatClamp(_ x: CGFloat, _ lo: CGFloat, _ hi: CGFloat) -> CGFloat\n"
"@_silgen_name(\"rapidc_ms_cgfloat_lerp\") func msCGFloatLerp(_ a: CGFloat, _ b: CGFloat, _ t: CGFloat) -> CGFloat\n"
"@_silgen_name(\"rapidc_ms_data_sha256\") func msDataSha256(_ d: Data) -> Data\n"
"@_silgen_name(\"rapidc_ms_data_base64\") func msDataBase64(_ d: Data) -> String\n"
"@_silgen_name(\"rapidc_ms_data_hex\") func msDataHex(_ d: Data) -> String\n"
"\n"
"// 3. text_format_emit representative bindings\n"
"@_silgen_name(\"rapidc_tf_regex_compile\") func tfRegexCompile(_ p: String) throws -> NSRegularExpression\n"
"@_silgen_name(\"rapidc_tf_regex_contains\") func tfRegexContains(_ r: NSRegularExpression, _ s: String) -> Bool\n"
"@_silgen_name(\"rapidc_tf_regex_first\") func tfRegexFirst(_ r: NSRegularExpression, _ s: String) -> NSTextCheckingResult?\n"
"@_silgen_name(\"rapidc_tf_replace\") func tfReplace(_ s: String, _ t: String, _ r: String) -> String\n"
"@_silgen_name(\"rapidc_tf_utf8_count\") func tfUtf8Count(_ s: String) -> Int\n"
"@_silgen_name(\"rapidc_tf_set_digits\") func tfSetDigits() -> CharacterSet\n"
"@_silgen_name(\"rapidc_tf_components_parse\") func tfComponentsParse(_ s: String) -> URLComponents?\n"
"@_silgen_name(\"rapidc_tf_query_parse\") func tfQueryParse(_ s: String) -> [URLQueryItem]?\n"
"@_silgen_name(\"rapidc_tf_query_encode\") func tfQueryEncode(_ a: [URLQueryItem]) -> String?\n"
"\n"
"// 4. system_io_emit representative bindings\n"
"@_silgen_name(\"rapidc_sio_file_default\") func sioFileDefault() -> FileManager\n"
"@_silgen_name(\"rapidc_sio_file_temporary_directory\") func sioTempDir(_ fm: FileManager) -> URL\n"
"@_silgen_name(\"rapidc_sio_file_exists\") func sioFileExists(_ fm: FileManager, _ path: String) -> Bool\n"
"@_silgen_name(\"rapidc_sio_defaults_suite\") func sioDefaultsSuite(_ name: String) -> UserDefaults?\n"
"@_silgen_name(\"rapidc_sio_defaults_set_int\") func sioDefaultsSetInt(_ d: UserDefaults, _ k: String, _ v: Int)\n"
"@_silgen_name(\"rapidc_sio_defaults_get_int\") func sioDefaultsGetInt(_ d: UserDefaults, _ k: String) -> Int\n"
"@_silgen_name(\"rapidc_sio_defaults_remove\") func sioDefaultsRemove(_ d: UserDefaults, _ k: String)\n"
"@_silgen_name(\"rapidc_sio_defaults_clear_suite\") func sioDefaultsClearSuite(_ d: UserDefaults, _ name: String)\n"
"@_silgen_name(\"rapidc_sio_center_create\") func sioCenterCreate() -> NotificationCenter\n"
"@_silgen_name(\"rapidc_sio_notification_post\") func sioNotifyPost(_ c: NotificationCenter, _ name: Notification.Name, _ sender: AnyObject?)\n"
"@_silgen_name(\"rapidc_sio_queue_main\") func sioQueueMain() -> DispatchQueue\n"
"@_silgen_name(\"rapidc_sio_queue_serial\") func sioQueueSerial(_ label: String) -> DispatchQueue\n"
"@_silgen_name(\"rapidc_sio_queue_sync\") func sioQueueSync(_ q: DispatchQueue, _ work: @convention(block) @Sendable () -> Void)\n"
"@_silgen_name(\"rapidc_sio_group_create\") func sioGroupCreate() -> DispatchGroup\n"
"@_silgen_name(\"rapidc_sio_group_wait\") func sioGroupWait(_ g: DispatchGroup, _ deadline: DispatchTime) -> Bool\n"
"@_silgen_name(\"rapidc_sio_log_default\") func sioLogDefault() -> OSLog\n"
"@_silgen_name(\"rapidc_sio_log_enabled\") func sioLogEnabled(_ l: OSLog, _ t: OSLogType) -> Bool\n"
"@_silgen_name(\"rapidc_sio_process_info\") func sioProcessInfo() -> ProcessInfo\n"
"@_silgen_name(\"rapidc_sio_process_name\") func sioProcessName(_ p: ProcessInfo) -> String\n"
"@_silgen_name(\"rapidc_sio_process_id\") func sioProcessID(_ p: ProcessInfo) -> Int32\n"
"\n"
"// 5. Observer setter harnesses (real Swift @convention(method) ABI: self in x20!)\n"
"final class TagBox {\n"
"    var tag: String = \"init\" // offset 16 (after isa+refcount)\n"
"    var log: [String] = []\n"
"    var reenter: Bool = false\n"
"    @_silgen_name(\"w26e_set_tag_both\") func setTagBoth(_ v: __owned String)\n"
"    @_silgen_name(\"w26e_set_tag_did_only\") func setTagDidOnly(_ v: __owned String)\n"
"    @_silgen_name(\"w26e_set_tag_will_only\") func setTagWillOnly(_ v: __owned String)\n"
"    @_silgen_name(\"w26e_set_tag_did_no_old\") func setTagDidNoOld(_ v: __owned String)\n"
"    @_silgen_name(\"w26e_tag_will\") func tagWill(_ newValue: String) {\n"
"        self.log.append(\"will:\\(newValue):cur=\\(self.tag)\")\n"
"        if self.reenter {\n"
"            self.reenter = false\n"
"            self.tag = \"mid\"\n"
"        }\n"
"    }\n"
"    @_silgen_name(\"w26e_tag_did\") func tagDid(_ oldValue: String) {\n"
"        self.log.append(\"did:\\(oldValue):cur=\\(self.tag)\")\n"
"    }\n"
"    @_silgen_name(\"w26e_tag_did_no_old\") func tagDidNoOld() {\n"
"        self.log.append(\"didNoOld:cur=\\(self.tag)\")\n"
"    }\n"
"}\n"
"\n"
"final class CounterNode {\n"
"    nonisolated(unsafe) static var live = 0\n"
"    let id: Int\n"
"    init(_ id: Int) { self.id = id; Self.live += 1 }\n"
"    deinit { Self.live -= 1 }\n"
"}\n"
"final class NodeBox {\n"
"    var node: CounterNode // offset 16\n"
"    var log: [String] = []\n"
"    var reenter: Bool = false\n"
"    init(_ n: CounterNode) { self.node = n }\n"
"    @_silgen_name(\"w26e_set_node_both\") func setNodeBoth(_ v: __owned CounterNode)\n"
"    @_silgen_name(\"w26e_node_will\") func nodeWill(_ newVal: CounterNode) {\n"
"        self.log.append(\"will:\\(newVal.id):cur=\\(self.node.id)\")\n"
"        if self.reenter {\n"
"            self.reenter = false\n"
"            self.node = CounterNode(555)\n"
"        }\n"
"    }\n"
"    @_silgen_name(\"w26e_node_did\") func nodeDid(_ oldVal: CounterNode) {\n"
"        self.log.append(\"did:\\(oldVal.id):cur=\\(self.node.id)\")\n"
"    }\n"
"}\n"
"\n"
"struct ValHolder {\n"
"    var num: Int = 10\n"
"    var cg: CGFloat = 2.5\n"
"    var log: [String] = []\n"
"    @_silgen_name(\"w26e_set_struct_val\") mutating func setVal(_ v: Int)\n"
"    @_silgen_name(\"w26e_set_struct_cg\") mutating func setCG(_ v: CGFloat)\n"
"    @_silgen_name(\"w26e_val_will\") mutating func valWill(_ nv: Int) {\n"
"        self.log.append(\"vw:\\(nv):\\(self.num)\")\n"
"    }\n"
"    @_silgen_name(\"w26e_val_did\") mutating func valDid(_ ov: Int) {\n"
"        self.log.append(\"vd:\\(ov):\\(self.num)\")\n"
"    }\n"
"    @_silgen_name(\"w26e_cg_will\") mutating func cgWill(_ nv: CGFloat) {\n"
"        self.log.append(\"cw:\\(Int(nv * 10)):\\(Int(self.cg * 10))\")\n"
"    }\n"
"    @_silgen_name(\"w26e_cg_did\") mutating func cgDid(_ ov: CGFloat) {\n"
"        self.log.append(\"cd:\\(Int(ov * 10)):\\(Int(self.cg * 10))\")\n"
"    }\n"
"}\n"
"\n"
"// --- Test 1: CGFloat mangled funcs ---\n"
"if qwSubOne(10) != 10 { fail(\"qwSubOne\") }\n"
"if qwAdd2(3.5, 4.5) != 8.0 { fail(\"qwAdd2\") }\n"
"if qwMix1(99, 2.25, 5.75) != 8.0 { fail(\"qwMix1\") }\n"
"if qwLabeled2(1.5, 2.5) != 4.0 { fail(\"qwLabeled2\") }\n"
"\n"
"// --- Test 2: math_simd_emit ---\n"
"let p = msPointOffset(CGPoint(x: 3, y: 4), 10, -2)\n"
"if !msPointEqual(p, CGPoint(x: 13, y: 2)) { fail(\"msPointOffset/Equal\") }\n"
"if !msRectContainsPoint(CGRect(x: 0, y: 0, width: 20, height: 20), p) { fail(\"msRectContainsPoint\") }\n"
"if abs(msFloat3Dot(SIMD3<Float>(1, 2, 3), SIMD3<Float>(4, 5, 6)) - 32.0) > 1e-5 { fail(\"msFloat3Dot\") }\n"
"let cr = msFloat3Cross(SIMD3<Float>(1, 0, 0), SIMD3<Float>(0, 1, 0))\n"
"if cr != SIMD3<Float>(0, 0, 1) { fail(\"msFloat3Cross\") }\n"
"let dsum = msDecimalAdd(Decimal(string: \"12.34\")!, Decimal(string: \"0.66\")!)\n"
"if msDecimalToString(dsum) != \"13\" { fail(\"msDecimalAdd/toString\") }\n"
"if msCGFloatClamp(15, 0, 10) != 10 || msCGFloatLerp(10, 20, 0.25) != 12.5 { fail(\"msCGFloat\") }\n"
"let msg = Data(\"abc\".utf8)\n"
"let sha = msDataSha256(msg)\n"
"if sha.count != 32 || msDataHex(sha) != \"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\" {\n"
"    fail(\"msDataSha256/Hex\")\n"
"}\n"
"if msDataBase64(msg) != msg.base64EncodedString() { fail(\"msDataBase64\") }\n"
"\n"
"// --- Test 3: text_format_emit ---\n"
"do {\n"
"    _ = try tfRegexCompile(\"[\")\n"
"    fail(\"tfRegexCompile invalid did not throw\")\n"
"} catch {}\n"
"let rx = try! tfRegexCompile(\"[0-9]+\")\n"
"if !tfRegexContains(rx, \"id=42\") || tfRegexContains(rx, \"none\") { fail(\"tfRegexContains\") }\n"
"if tfRegexFirst(rx, \"id=42\")?.range != NSRange(location: 3, length: 2) { fail(\"tfRegexFirst\") }\n"
"if tfReplace(\"a-b-c\", \"-\", \":\") != \"a:b:c\" { fail(\"tfReplace\") }\n"
"if tfUtf8Count(\"hello\") != 5 || !tfSetDigits().contains(\"7\") { fail(\"tfUtf8Count/Digits\") }\n"
"guard let comps = tfComponentsParse(\"https://example.com/p?a=1&b=2\") else { fail(\"tfComponentsParse\") }\n"
"if comps.host != \"example.com\" { fail(\"tfComponentsParse host\") }\n"
"guard let qitems = tfQueryParse(\"a=1&b=two%20words\") else { fail(\"tfQueryParse\") }\n"
"if qitems.count != 2 || qitems[1].value != \"two words\" { fail(\"tfQueryParse items\") }\n"
"if tfQueryEncode(qitems) != \"a=1&b=two%20words\" { fail(\"tfQueryEncode\") }\n"
"\n"
"// --- Test 4: system_io_emit ---\n"
"let fm = sioFileDefault()\n"
"let tmpUrl = sioTempDir(fm)\n"
"if !sioFileExists(fm, tmpUrl.path) { fail(\"sioFileExists\") }\n"
"let suiteName = \"com.rapidc.w26e.\\(sioProcessID(sioProcessInfo()))\"\n"
"guard let ud = sioDefaultsSuite(suiteName) else { fail(\"sioDefaultsSuite\") }\n"
"sioDefaultsSetInt(ud, \"k\", 777)\n"
"if sioDefaultsGetInt(ud, \"k\") != 777 { fail(\"sioDefaultsGetInt\") }\n"
"sioDefaultsRemove(ud, \"k\")\n"
"sioDefaultsClearSuite(ud, suiteName)\n"
"let nc = sioCenterCreate()\n"
"sioNotifyPost(nc, Notification.Name(\"w26e.ping\"), nil)\n"
"_ = sioQueueMain()\n"
"let sq = sioQueueSerial(\"com.rapidc.w26e.q\")\n"
"nonisolated(unsafe) var ran = 0\n"
"sioQueueSync(sq) { ran = 42 }\n"
"if ran != 42 { fail(\"sioQueueSync\") }\n"
"let grp = sioGroupCreate()\n"
"if !sioGroupWait(grp, .now()) { fail(\"sioGroupWait\") }\n"
"_ = sioLogEnabled(sioLogDefault(), .info)\n"
"if sioProcessName(sioProcessInfo()).isEmpty { fail(\"sioProcessName\") }\n"
"\n"
"// --- Test 5: cg_fn_emit_observed_setter (incl. re-entrant willSet & ARC balance) ---\n"
"do {\n"
"    let tb = TagBox()\n"
"    tb.tag = String(repeating: \"a\", count: 32) // heap-allocated String (ARC nontrivial!)\n"
"    let orig = tb.tag\n"
"    tb.reenter = true\n"
"    tb.setTagBoth(String(repeating: \"z\", count: 32))\n"
"    if tb.tag != String(repeating: \"z\", count: 32) { fail(\"tag final mismatch\") }\n"
"    let expectLog = [\n"
"        \"will:\\(String(repeating: \"z\", count: 32)):cur=\\(orig)\",\n"
"        \"did:\\(orig):cur=\\(String(repeating: \"z\", count: 32))\",\n"
"    ]\n"
"    if tb.log != expectLog { fail(\"tag both+reenter log: \\(tb.log)\") }\n"
"    tb.log.removeAll()\n"
"    tb.setTagDidOnly(String(repeating: \"d\", count: 32))\n"
"    if tb.log != [\"did:\\(String(repeating: \"z\", count: 32)):cur=\\(String(repeating: \"d\", count: 32))\"] { fail(\"tag didOnly\") }\n"
"    tb.log.removeAll()\n"
"    tb.setTagWillOnly(String(repeating: \"w\", count: 32))\n"
"    if tb.log != [\"will:\\(String(repeating: \"w\", count: 32)):cur=\\(String(repeating: \"d\", count: 32))\"] { fail(\"tag willOnly\") }\n"
"    tb.log.removeAll()\n"
"    tb.setTagDidNoOld(String(repeating: \"q\", count: 32))\n"
"    if tb.log != [\"didNoOld:cur=\\(String(repeating: \"q\", count: 32))\"] { fail(\"tag didNoOld\") }\n"
"}\n"
"do {\n"
"    let nb = NodeBox(CounterNode(1))\n"
"    nb.reenter = true\n"
"    nb.setNodeBoth(CounterNode(2))\n"
"    if nb.node.id != 2 { fail(\"node final mismatch\") }\n"
"    if nb.log != [\"will:2:cur=1\", \"did:1:cur=2\"] { fail(\"node log: \\(nb.log)\") }\n"
"    if CounterNode.live != 1 { fail(\"CounterNode leaked while live: \\(CounterNode.live)\") }\n"
"}\n"
"if CounterNode.live != 0 { fail(\"CounterNode leaked after scope: \\(CounterNode.live)\") }\n"
"do {\n"
"    var vh = ValHolder()\n"
"    vh.setVal(99)\n"
"    vh.setCG(7.5)\n"
"    if vh.num != 99 || vh.cg != 7.5 || vh.log != [\"vw:99:10\", \"vd:10:99\", \"cw:75:25\", \"cd:25:75\"] {\n"
"        fail(\"struct observer mismatch: \\(vh.log)\")\n"
"    }\n"
"}\n"
"print(\"PASS wave26e: CGFloat mangling + ms(130)/tf(60)/sio(72) + observed setters verified\")\n"
;

int main(int argc, char **argv) {
    bool emit_only = (argc > 1 && strcmp(argv[1], "--emit-only") == 0);
    const char *obj_path = argc > 2 ? argv[2] : "/tmp/w26e_mod.o";
    const char *sw_path  = argc > 3 ? argv[3] : "/tmp/w26e_harness.swift";
    const char *exe_path = argc > 4 ? argv[4] : "/tmp/w26e_exe";

    CgModule *modp = calloc(1, sizeof(CgModule));
    assert(modp != NULL);
    CgModule *mref = modp;
    cg_mod_init(mref, "QuickWins");
    cg_mod_ensure_header(mref);
#define mod (*mref)

    /* =================================================================
     * 1. CGFloat / fixed-int / Optional / Array Swift 6.4.4 mangling
     * ================================================================= */
    CgType t_cg  = cg_ty_cgfloat();
    CgType t_int = cg_ty_int();
    CgType t_str = cg_ty_string();
    CgType t_i8  = cg_ty_int8();
    CgType t_ocg = cg_ty_optional(t_cg);
    CgType t_oint = cg_ty_optional(t_int);
    CgType t_ostr = cg_ty_optional(t_str);
    CgType t_acg = cg_ty_array(t_cg);
    CgType t_aint = cg_ty_array(t_int);
    CgType t_tup2_cg = cg_ty_tuple2(t_cg, t_cg);

    /* subOne(_ w: CGFloat) -> CGFloat */
    {
        CgParam p[] = {{ "w", "_", t_cg }};
        CgStmt *b = s_ret(e_var("w", t_cg));
        assert(emit_stub_fn(&mod, "subOne", -1, p, 1, NULL, t_cg, b,
                            "_$s9QuickWins6subOney12CoreGraphics7CGFloatVAEF"));
        free_stmt(b);
    }
    /* add2(_ a: CGFloat, _ b: CGFloat) -> CGFloat */
    {
        CgParam p[] = {{ "a", "_", t_cg }, { "b", "_", t_cg }};
        CgStmt *b = s_ret(e_bin(CG_OP_ADD, e_var("a", t_cg), e_var("b", t_cg), t_cg));
        assert(emit_stub_fn(&mod, "add2", -1, p, 2, NULL, t_cg, b,
                            "_$s9QuickWins4add2y12CoreGraphics7CGFloatVAE_AEtF"));
        free_stmt(b);
    }
    /* mix1(_ a: Int, _ b: CGFloat, _ c: CGFloat) -> CGFloat -> Si_A2EtF */
    {
        CgParam p[] = {{ "a", "_", t_int }, { "b", "_", t_cg }, { "c", "_", t_cg }};
        CgStmt *b = s_ret(e_bin(CG_OP_ADD, e_var("b", t_cg), e_var("c", t_cg), t_cg));
        assert(emit_stub_fn(&mod, "mix1", -1, p, 3, NULL, t_cg, b,
                            "_$s9QuickWins4mix1y12CoreGraphics7CGFloatVSi_A2EtF"));
        free_stmt(b);
    }
    /* labeled(width: CGFloat) -> CGFloat -> AF_tF */
    {
        CgParam p[] = {{ "width", "width", t_cg }};
        CgStmt *b = s_ret(e_var("width", t_cg));
        assert(emit_stub_fn(&mod, "labeled", -1, p, 1, NULL, t_cg, b,
                            "_$s9QuickWins7labeled5width12CoreGraphics7CGFloatVAF_tF"));
        free_stmt(b);
    }
    /* labeled2(width: CGFloat, height: CGFloat) -> CGFloat -> AG_AGtF */
    {
        CgParam p[] = {{ "width", "width", t_cg }, { "height", "height", t_cg }};
        CgStmt *b = s_ret(e_bin(CG_OP_ADD, e_var("width", t_cg), e_var("height", t_cg), t_cg));
        assert(emit_stub_fn(&mod, "labeled2", -1, p, 2, NULL, t_cg, b,
                            "_$s9QuickWins8labeled25width6height12CoreGraphics7CGFloatVAG_AGtF"));
        free_stmt(b);
    }
    /* retVoid(_ a: CGFloat, _ b: CGFloat) -> Void */
    {
        CgParam p[] = {{ "a", "_", t_cg }, { "b", "_", t_cg }};
        CgStmt *b = s_ret(NULL);
        assert(emit_stub_fn(&mod, "retVoid", -1, p, 2, NULL, cg_ty_void(), b,
                            "_$s9QuickWins7retVoidyy12CoreGraphics7CGFloatV_AEtF"));
        free_stmt(b);
    }
    /* optCG(_ a: CGFloat?, _ b: CGFloat?) -> CGFloat? */
    {
        CgParam p[] = {{ "a", "_", t_ocg }, { "b", "_", t_ocg }};
        CgStmt *b = s_ret(e_var("a", t_ocg));
        assert(emit_stub_fn(&mod, "optCG", -1, p, 2, NULL, t_ocg, b,
                            "_$s9QuickWins5optCGy12CoreGraphics7CGFloatVSgAF_AFtF"));
        free_stmt(b);
    }
    /* arrCG(_ a: [CGFloat], _ b: CGFloat) -> CGFloat */
    {
        CgParam p[] = {{ "a", "_", t_acg }, { "b", "_", t_cg }};
        CgStmt *b = s_ret(e_var("b", t_cg));
        assert(emit_stub_fn(&mod, "arrCG", -1, p, 2, NULL, t_cg, b,
                            "_$s9QuickWins5arrCGy12CoreGraphics7CGFloatVSayAEG_AEtF"));
        free_stmt(b);
    }
    /* mixFixed(_ a: CGFloat, _ b: Int8, _ c: CGFloat, _ d: Int8) -> CGFloat -> AeGtF */
    {
        CgParam p[] = {{ "a", "_", t_cg }, { "b", "_", t_i8 }, { "c", "_", t_cg }, { "d", "_", t_i8 }};
        CgStmt *b = s_ret(e_var("a", t_cg));
        assert(emit_stub_fn(&mod, "mixFixed", -1, p, 4, NULL, t_cg, b,
                            "_$s9QuickWins8mixFixedy12CoreGraphics7CGFloatVAE_s4Int8VAeGtF"));
        free_stmt(b);
    }
    /* cgFirstInout(_ a: inout CGFloat, _ b: CGFloat) -> CGFloat -> AEz_AEtF */
    {
        CgParam p[] = {{ "a", "_", t_cg }, { "b", "_", t_cg }};
        bool io[] = { true, false };
        CgStmt *b = s_ret(e_var("b", t_cg));
        assert(emit_stub_fn(&mod, "cgFirstInout", -1, p, 2, io, t_cg, b,
                            "_$s9QuickWins12cgFirstInouty12CoreGraphics7CGFloatVAEz_AEtF"));
        free_stmt(b);
    }
    /* cgAndTuple(_ a: (CGFloat, CGFloat), _ b: CGFloat) -> CGFloat -> AE_AEt_AEtF */
    {
        CgParam p[] = {{ "a", "_", t_tup2_cg }, { "b", "_", t_cg }};
        CgStmt *b = s_ret(e_var("b", t_cg));
        assert(emit_stub_fn(&mod, "cgAndTuple", -1, p, 2, NULL, t_cg, b,
                            "_$s9QuickWins10cgAndTupley12CoreGraphics7CGFloatVAE_AEt_AEtF"));
        free_stmt(b);
    }
    /* fOptInt / fOptStr / fArrInt */
    {
        CgParam p[] = {{ "a", "_", t_oint }, { "b", "_", t_oint }};
        CgStmt *b = s_ret(e_var("a", t_oint));
        assert(emit_stub_fn(&mod, "fOptInt", -1, p, 2, NULL, t_oint, b,
                            "_$s9QuickWins7fOptIntySiSgAC_ACtF"));
        free_stmt(b);
    }
    {
        CgParam p[] = {{ "a", "_", t_ostr }, { "b", "_", t_ostr }};
        CgStmt *b = s_ret(e_var("a", t_ostr));
        assert(emit_stub_fn(&mod, "fOptStr", -1, p, 2, NULL, t_ostr, b,
                            "_$s9QuickWins7fOptStrySSSgAC_ACtF"));
        free_stmt(b);
    }
    {
        CgParam p[] = {{ "a", "_", t_aint }, { "b", "_", t_aint }};
        CgStmt *b = s_ret(e_var("a", t_aint));
        assert(emit_stub_fn(&mod, "fArrInt", -1, p, 2, NULL, t_aint, b,
                            "_$s9QuickWins7fArrIntySaySiGAC_ACtF"));
        free_stmt(b);
    }
    /* struct Box { var x: CGFloat; var y: CGFloat; func scale/scale2 } */
    {
        CgStructDesc box = {0};
        box.name = "Box";
        box.is_public = true;
        box.fields[0] = (CgField){ "x", t_cg, 0, true };
        box.fields[1] = (CgField){ "y", t_cg, 0, true };
        box.nfields = 2;
        int bidx = cg_mod_add_struct(&mod, &box);
        assert(bidx >= 0);
        assert(cg_emit_struct_accessors(&mod, bidx));
        assert(has_def_sym(&mod, "_$s9QuickWins3BoxV1x1yAC12CoreGraphics7CGFloatV_AHtcfC"));

        CgParam p1[] = {{ "k", "_", t_cg }};
        CgStmt *b1 = s_ret(e_var("k", t_cg));
        assert(emit_stub_fn(&mod, "scale", bidx, p1, 1, NULL, t_cg, b1,
                            "_$s9QuickWins3BoxV5scaley12CoreGraphics7CGFloatVAGF"));
        free_stmt(b1);

        CgParam p2[] = {{ "a", "_", t_cg }, { "b", "_", t_cg }};
        CgStmt *b2 = s_ret(e_var("a", t_cg));
        assert(emit_stub_fn(&mod, "scale2", bidx, p2, 2, NULL, t_cg, b2,
                            "_$s9QuickWins3BoxV6scale2y12CoreGraphics7CGFloatVAG_AGtF"));
        free_stmt(b2);
    }

    /* =================================================================
     * 2. Lazy MeBuilder-deduplicated math_simd, text_format, system_io
     * ================================================================= */
    assert(MS_COUNT == 130);
    assert(TF_COUNT == 60);
    assert(SIO_COUNT == 72);

    assert(cg_fn_math_simd_helper_count(&mod) == 0);
    assert(cg_fn_text_format_helper_count(&mod) == 0);
    assert(cg_fn_system_io_helper_count(&mod) == 0);

    char s1[128], s2[128];
    assert(!cg_fn_ensure_math_simd_helper(&mod, MS_COUNT, s1, sizeof(s1)));
    assert(cg_fn_math_simd_helper_sym(MS_COUNT) == NULL);
    assert(!cg_fn_ensure_text_format_helper(&mod, TF_COUNT, s1, sizeof(s1)));
    assert(cg_fn_text_format_helper_sym(TF_COUNT) == NULL);
    assert(!cg_fn_ensure_system_io_helper(&mod, SIO_COUNT, s1, sizeof(s1)));
    assert(cg_fn_system_io_helper_sym(SIO_COUNT) == NULL);

    for (int i = 0; i < MS_COUNT; i++) {
        assert(cg_fn_ensure_math_simd_helper(&mod, (MsOp)i, s1, sizeof(s1)));
        size_t cnt = cg_fn_math_simd_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_math_simd_helper(&mod, (MsOp)i, s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0);
        assert(strcmp(s1, cg_fn_math_simd_helper_sym((MsOp)i)) == 0);
        assert(cg_fn_math_simd_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_math_simd_helper_count(&mod) == MS_COUNT);
    assert(cg_fn_ensure_math_simd_helper_ex(&mod, MS_FLOAT_SQRT, "_custom_ms_", s1, sizeof(s1)));
    assert(strcmp(s1, "_custom_ms_float_sqrt") == 0);
    {
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_math_simd_helper_ex(&mod, MS_FLOAT_SQRT, "_custom_ms_", s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0 && mod.me.secs[mod.secs.text].len == tlen);
    }

    for (int i = 0; i < TF_COUNT; i++) {
        assert(cg_fn_ensure_text_format_helper(&mod, (TfOp)i, s1, sizeof(s1)));
        size_t cnt = cg_fn_text_format_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_text_format_helper(&mod, (TfOp)i, s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0);
        assert(strcmp(s1, cg_fn_text_format_helper_sym((TfOp)i)) == 0);
        assert(cg_fn_text_format_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_text_format_helper_count(&mod) == TF_COUNT);
    assert(cg_fn_ensure_text_format_helper_ex(&mod, TF_REPLACE, "_custom_tf_", s1, sizeof(s1)));
    assert(strcmp(s1, "_custom_tf_replace") == 0);
    {
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_text_format_helper_ex(&mod, TF_REPLACE, "_custom_tf_", s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0 && mod.me.secs[mod.secs.text].len == tlen);
    }

    for (int i = 0; i < SIO_COUNT; i++) {
        assert(cg_fn_ensure_system_io_helper(&mod, (SioOp)i, s1, sizeof(s1)));
        size_t cnt = cg_fn_system_io_helper_count(&mod);
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_system_io_helper(&mod, (SioOp)i, s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0);
        assert(strcmp(s1, cg_fn_system_io_helper_sym((SioOp)i)) == 0);
        assert(cg_fn_system_io_helper_count(&mod) == cnt);
        assert(mod.me.secs[mod.secs.text].len == tlen);
    }
    assert(cg_fn_system_io_helper_count(&mod) == SIO_COUNT);
    assert(cg_fn_ensure_system_io_helper_ex(&mod, SIO_PROCESS_ID, "_custom_sio_", s1, sizeof(s1)));
    assert(strcmp(s1, "_custom_sio_process_id") == 0);
    {
        size_t tlen = mod.me.secs[mod.secs.text].len;
        assert(cg_fn_ensure_system_io_helper_ex(&mod, SIO_PROCESS_ID, "_custom_sio_", s2, sizeof(s2)));
        assert(strcmp(s1, s2) == 0 && mod.me.secs[mod.secs.text].len == tlen);
    }

    /* =================================================================
     * 3. cg_fn_emit_observed_setter
     * ================================================================= */
    assert(!cg_fn_emit_observed_setter(NULL, NULL));
    assert(!cg_fn_emit_observed_setter(&mod, NULL));

    CgObservedSetterDesc d_both = {
        .setter_sym = "_w26e_set_tag_both",
        .field_ty = t_str,
        .field_offset = 16,
        .is_class = true,
        .is_public = true,
        .will_set_sym = "_w26e_tag_will",
        .will_set_takes_value = true,
        .did_set_sym = "_w26e_tag_did",
        .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_both));
    assert(!cg_fn_emit_observed_setter(&mod, &d_both)); /* duplicate rejected */

    CgObservedSetterDesc d_did_only = {
        .setter_sym = "_w26e_set_tag_did_only",
        .field_ty = t_str,
        .field_offset = 16,
        .is_class = true,
        .is_public = true,
        .did_set_sym = "_w26e_tag_did",
        .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_did_only));

    CgObservedSetterDesc d_will_only = {
        .setter_sym = "_w26e_set_tag_will_only",
        .field_ty = t_str,
        .field_offset = 16,
        .is_class = true,
        .is_public = true,
        .will_set_sym = "_w26e_tag_will",
        .will_set_takes_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_will_only));

    CgObservedSetterDesc d_did_no_old = {
        .setter_sym = "_w26e_set_tag_did_no_old",
        .field_ty = t_str,
        .field_offset = 16,
        .is_class = true,
        .is_public = true,
        .did_set_sym = "_w26e_tag_did_no_old",
        .did_set_takes_old_value = false,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_did_no_old));

    CgClassDesc node_cls = {0};
    node_cls.name = "CounterNode";
    int n_cidx = cg_fn_add_class(&mod, &node_cls);
    CgType t_node = cg_ty_class(n_cidx);
    CgObservedSetterDesc d_node = {
        .setter_sym = "_w26e_set_node_both",
        .field_ty = t_node,
        .field_offset = 16,
        .is_class = true,
        .is_public = true,
        .will_set_sym = "_w26e_node_will",
        .will_set_takes_value = true,
        .did_set_sym = "_w26e_node_did",
        .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_node));

    CgObservedSetterDesc d_struct_val = {
        .setter_sym = "_w26e_set_struct_val",
        .field_ty = t_int,
        .field_offset = 0,
        .is_class = false,
        .is_public = true,
        .will_set_sym = "_w26e_val_will",
        .will_set_takes_value = true,
        .did_set_sym = "_w26e_val_did",
        .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_struct_val));

    CgObservedSetterDesc d_struct_cg = {
        .setter_sym = "_w26e_set_struct_cg",
        .field_ty = t_cg,
        .field_offset = 8,
        .is_class = false,
        .is_public = true,
        .will_set_sym = "_w26e_cg_will",
        .will_set_takes_value = true,
        .did_set_sym = "_w26e_cg_did",
        .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_setter(&mod, &d_struct_cg));

    printf("CODEGEN: cgfloat_syms=17 ms=%zu tf=%zu sio=%zu observers=7\n",
           cg_fn_math_simd_helper_count(&mod),
           cg_fn_text_format_helper_count(&mod),
           cg_fn_system_io_helper_count(&mod));

    assert(cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    write_file(sw_path, SWIFT_HARNESS);

    cg_fn_clear_ext_registry(&mod);
    cg_mod_free(&mod);
#undef mod
    free(modp);

    if (!emit_only) {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "perl -e 'alarm 30; exec @ARGV' swiftc -O %s %s -o %s",
                 sw_path, obj_path, exe_path);
        assert(run_cmd(cmd) == 0);

        snprintf(cmd, sizeof(cmd), "perl -e 'alarm 20; exec @ARGV' %s", exe_path);
        assert(run_cmd(cmd) == 0);

        snprintf(cmd, sizeof(cmd),
                 "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- %s | grep -q '0 leaks for 0 total leaked bytes'",
                 exe_path);
        assert(run_cmd(cmd) == 0);
    }

    return 0;
}
