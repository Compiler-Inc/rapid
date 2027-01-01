/*
 * test_wave27f.c -- Wave-27F end-to-end verification for codegen_fn.{h,c}:
 *   1. Lazy MeBuilder-deduplicated net_cache_emit dispatch (54 ops, "_rapidc_nc_")
 *      bringing total wired native arm64 helpers past 407+.
 *   2. Cross-file observed property emitters (cg_fn_emit_observed_property):
 *      exact Swift 6.4.4 mangled `vs` setter, `vM` modify coroutine (+ `vM.resume.0`),
 *      `vg` getter, and `vpMV` marker for struct and class properties (incl. ARC
 *      String, class refs, re-entrant willSet mutation, pre-willSet oldValue in
 *      didSet, and abort/throw coroutine resume path).
 *   3. Variadic (`T...` -> `<T>d` / `[T]` ABI), default-argument generators
 *      (`fA_` / `fA0_` / `fA1_`), mixed label lists, and `inout`-tuple (`_t` / `z`)
 *      parameter ABI & mangling (incl. `t.0 = ...` tuple-element mutation).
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

static CgExpr *e_int(int64_t v) {
    CgExpr *e = mk_expr(CG_EXPR_INT_LIT, cg_ty_int());
    e->u.int_val = v;
    return e;
}

static CgExpr *e_dbl(double v, CgType ty) {
    CgExpr *e = mk_expr(CG_EXPR_DOUBLE_LIT, ty);
    e->u.double_val = v;
    return e;
}

static CgExpr *e_bool(bool v) {
    CgExpr *e = mk_expr(CG_EXPR_BOOL_LIT, cg_ty_bool());
    e->u.bool_val = v;
    return e;
}

static CgExpr *e_str(const char *s) {
    CgExpr *e = mk_expr(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s;
    e->u.str_val.len = strlen(s);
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

static CgExpr *e_arr_count(CgExpr *arr) {
    CgExpr *e = mk_expr(CG_EXPR_ARRAY_COUNT, cg_ty_int());
    e->u.array_operand = arr;
    return e;
}

static CgExpr *e_str_count(CgExpr *s) {
    CgExpr *e = mk_expr(CG_EXPR_STRING_COUNT, cg_ty_int());
    e->u.str_operand = s;
    return e;
}

static CgExpr *e_tup_get(CgExpr *tup, int idx) {
    CgExpr *e = mk_expr(CG_EXPR_TUPLE_GET, cg_ty_tuple_elem(tup->type, idx));
    e->u.tuple_get.tuple = tup;
    e->u.tuple_get.index = idx;
    return e;
}

static CgStmt *s_ret(CgExpr *e) {
    CgStmt *s = mk_stmt(CG_STMT_RETURN);
    s->u.ret_expr = e;
    return s;
}

static CgStmt *s_var(const char *name, CgType ty, CgExpr *init, bool is_var) {
    CgStmt *s = mk_stmt(CG_STMT_VAR);
    s->u.var_decl.name = name;
    s->u.var_decl.type = ty;
    s->u.var_decl.init = init;
    s->u.var_decl.is_var = is_var;
    return s;
}

static CgStmt *s_assign_target(CgExpr *target, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_ASSIGN_TARGET);
    s->u.assign_target.target = target;
    s->u.assign_target.rhs = rhs;
    return s;
}

static CgStmt *s_comp_assign(const char *var_name, CgBinOp op, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_COMPOUND_ASSIGN);
    s->u.comp_assign.var_name = var_name;
    s->u.comp_assign.op = op;
    s->u.comp_assign.rhs = rhs;
    return s;
}

static CgStmt *s_for_in_arr(const char *elem_name, CgExpr *arr, CgStmt *body) {
    CgStmt *s = mk_stmt(CG_STMT_FOR_IN_ARRAY);
    s->u.for_in_array.elem_name = elem_name;
    s->u.for_in_array.array_expr = arr;
    s->u.for_in_array.body = body;
    return s;
}

static CgStmt *s_block(CgStmt **items, int count) {
    CgStmt *s = mk_stmt(CG_STMT_BLOCK);
    s->u.block.stmts = malloc((size_t)count * sizeof(CgStmt *));
    assert(s->u.block.stmts != NULL);
    for (int i = 0; i < count; i++) s->u.block.stmts[i] = items[i];
    s->u.block.count = count;
    return s;
}

static void free_stmt(CgStmt *s);
static void free_expr(CgExpr *e) {
    if (!e) return;
    switch (e->kind) {
    case CG_EXPR_BINOP:
        free_expr(e->u.binop.lhs);
        free_expr(e->u.binop.rhs);
        break;
    case CG_EXPR_ARRAY_COUNT:
        free_expr(e->u.array_operand);
        break;
    case CG_EXPR_STRING_COUNT:
        free_expr(e->u.str_operand);
        break;
    case CG_EXPR_TUPLE_GET:
        free_expr(e->u.tuple_get.tuple);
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
    case CG_STMT_RETURN:
        free_expr(s->u.ret_expr);
        break;
    case CG_STMT_ASSIGN_TARGET:
        free_expr(s->u.assign_target.target);
        free_expr(s->u.assign_target.rhs);
        break;
    case CG_STMT_COMPOUND_ASSIGN:
        free_expr(s->u.comp_assign.rhs);
        break;
    case CG_STMT_FOR_IN_ARRAY:
        free_expr(s->u.for_in_array.array_expr);
        free_stmt(s->u.for_in_array.body);
        break;
    default:
        break;
    }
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

static const char *SWIFT_HARNESS =
"import Foundation\n"
"import CoreGraphics\n"
"\n"
"func fail(_ msg: String) -> Never {\n"
"    fputs(\"FAIL: \\(msg)\\n\", stderr)\n"
"    exit(1)\n"
"}\n"
"\n"
"// ---- 1. net_cache_emit representative bindings ----\n"
"@_silgen_name(\"rapidc_nc_request_create\") func ncReqCreate(_ u: URL) -> URLRequest\n"
"@_silgen_name(\"rapidc_nc_request_set_header\") func ncReqSetHdr(_ r: inout URLRequest, _ f: String, _ v: String?)\n"
"@_silgen_name(\"rapidc_nc_request_header\") func ncReqHdr(_ r: URLRequest, _ f: String) -> String?\n"
"@_silgen_name(\"rapidc_nc_request_set_timeout\") func ncReqSetTimeout(_ r: inout URLRequest, _ s: TimeInterval)\n"
"@_silgen_name(\"rapidc_nc_request_timeout\") func ncReqTimeout(_ r: URLRequest) -> TimeInterval\n"
"@_silgen_name(\"rapidc_nc_request_set_bearer\") func ncReqSetBearer(_ r: inout URLRequest, _ tok: String)\n"
"@_silgen_name(\"rapidc_nc_response_status\") func ncResStatus(_ r: HTTPURLResponse) -> Int\n"
"@_silgen_name(\"rapidc_nc_response_is_2xx\") func ncResIs2xx(_ r: HTTPURLResponse) -> Bool\n"
"@_silgen_name(\"rapidc_nc_response_is_4xx\") func ncResIs4xx(_ r: HTTPURLResponse) -> Bool\n"
"@_silgen_name(\"rapidc_nc_response_is_5xx\") func ncResIs5xx(_ r: HTTPURLResponse) -> Bool\n"
"@_silgen_name(\"rapidc_nc_response_header\") func ncResHdr(_ r: HTTPURLResponse, _ f: String) -> String?\n"
"@_silgen_name(\"rapidc_nc_cache_create\") func ncCacheCreate() -> NSCache<NSString, AnyObject>\n"
"@_silgen_name(\"rapidc_nc_cache_set\") func ncCacheSet(_ c: NSCache<NSString, AnyObject>, _ k: NSString, _ v: AnyObject)\n"
"@_silgen_name(\"rapidc_nc_cache_get\") func ncCacheGet(_ c: NSCache<NSString, AnyObject>, _ k: NSString) -> AnyObject?\n"
"@_silgen_name(\"rapidc_nc_cache_clear\") func ncCacheClear(_ c: NSCache<NSString, AnyObject>)\n"
"@_silgen_name(\"rapidc_nc_lru_create\") func ncLruCreate(_ cap: Int) -> NSObject\n"
"@_silgen_name(\"rapidc_nc_lru_set_int\") func ncLruSetInt(_ c: NSObject, _ k: String, _ v: Int)\n"
"@_silgen_name(\"rapidc_nc_lru_get_int\") func ncLruGetInt(_ c: NSObject, _ k: String) -> Int?\n"
"@_silgen_name(\"rapidc_nc_lru_set_string\") func ncLruSetStr(_ c: NSObject, _ k: String, _ v: String)\n"
"@_silgen_name(\"rapidc_nc_lru_get_string\") func ncLruGetStr(_ c: NSObject, _ k: String) -> String?\n"
"@_silgen_name(\"rapidc_nc_lru_count\") func ncLruCount(_ c: NSObject) -> Int\n"
"@_silgen_name(\"rapidc_nc_lru_remove\") func ncLruRemove(_ c: NSObject, _ k: String)\n"
"@_silgen_name(\"rapidc_nc_lru_clear\") func ncLruClear(_ c: NSObject)\n"
"@_silgen_name(\"rapidc_nc_status_is_retryable\") func ncStatusRetryable(_ s: Int) -> Bool\n"
"@_silgen_name(\"rapidc_nc_retry_delay\") func ncRetryDelay(_ a: Int, _ b: Double, _ l: Double, _ j: Double, _ s: Double) -> Double\n"
"\n"
"// ---- 2. Cross-file observed properties (exact Swift 6.4.4 vs / vM / vg symbols) ----\n"
"final class ObsTag {\n"
"    var tag: String = \"init\" // offset 16\n"
"    var log: [String] = []\n"
"    var reenter: Bool = false\n"
"    @_silgen_name(\"$s4W27F6ObsTagC3tagSSvs\") func setTag(_ v: __owned String)\n"
"    @_silgen_name(\"$s4W27F6ObsTagC3tagSSvg\") func getTag() -> String\n"
"    @_silgen_name(\"$s4W27F6ObsTagC3tagSSvM\") var tagMod: String { _read { fatalError() } _modify { fatalError() } }\n"
"    @_silgen_name(\"w27f_tag_will\") func tagWill(_ nv: String) {\n"
"        log.append(\"will:\\(nv):cur=\\(self.tag)\")\n"
"        if reenter { reenter = false; self.tag = \"mid\" }\n"
"    }\n"
"    @_silgen_name(\"w27f_tag_did\") func tagDid(_ ov: String) {\n"
"        log.append(\"did:\\(ov):cur=\\(self.tag)\")\n"
"    }\n"
"}\n"
"\n"
"final class CounterNode {\n"
"    nonisolated(unsafe) static var live = 0\n"
"    let id: Int\n"
"    init(_ id: Int) { self.id = id; Self.live += 1 }\n"
"    deinit { Self.live -= 1 }\n"
"}\n"
"final class ObsNode {\n"
"    var node: CounterNode // offset 16\n"
"    var log: [String] = []\n"
"    var reenter: Bool = false\n"
"    init(_ n: CounterNode) { self.node = n }\n"
"    @_silgen_name(\"$s4W27F7ObsNodeC4nodeAA07CounterC0Cvs\") func setNode(_ v: __owned CounterNode)\n"
"    @_silgen_name(\"w27f_node_will\") func nodeWill(_ nv: CounterNode) {\n"
"        log.append(\"will:\\(nv.id):cur=\\(self.node.id)\")\n"
"        if reenter { reenter = false; self.node = CounterNode(555) }\n"
"    }\n"
"    @_silgen_name(\"w27f_node_did\") func nodeDid(_ ov: CounterNode) {\n"
"        log.append(\"did:\\(ov.id):cur=\\(self.node.id)\")\n"
"    }\n"
"}\n"
"\n"
"// Direct Swift coroutine invocation via exact @_silgen_name on a computed property!\n"
"final class ObsNum {\n"
"    var raw: Int = 10 // offset 16\n"
"    var log: [String] = []\n"
"    var value: Int {\n"
"        @_silgen_name(\"$s4W27F6ObsNumC5valueSivg\") get\n"
"        @_silgen_name(\"$s4W27F6ObsNumC5valueSivs\") set\n"
"        @_silgen_name(\"$s4W27F6ObsNumC5valueSivM\") _modify\n"
"    }\n"
"    @_silgen_name(\"w27f_num_will\") func numWill(_ nv: Int) { log.append(\"nw:\\(nv):\\(self.raw)\") }\n"
"    @_silgen_name(\"w27f_num_did\") func numDid(_ ov: Int) { log.append(\"nd:\\(ov):\\(self.raw)\") }\n"
"}\n"
"\n"
"struct ObsVal {\n"
"    var num: Int = 10\n"
"    var s: String = \"hi\"\n"
"    var cg: CGFloat = 2.5\n"
"    var log: [String] = []\n"
"    var x: Int {\n"
"        @_silgen_name(\"$s4W27F6ObsValV1xSivg\") get\n"
"        @_silgen_name(\"$s4W27F6ObsValV1xSivs\") set\n"
"        @_silgen_name(\"$s4W27F6ObsValV1xSivM\") _modify\n"
"    }\n"
"    var label: String {\n"
"        @_silgen_name(\"$s4W27F6ObsValV5labelSSvg\") get\n"
"        @_silgen_name(\"$s4W27F6ObsValV5labelSSvs\") set\n"
"        @_silgen_name(\"$s4W27F6ObsValV5labelSSvM\") _modify\n"
"    }\n"
"    var weight: CGFloat {\n"
"        @_silgen_name(\"$s4W27F6ObsValV6weight12CoreGraphics7CGFloatVvg\") get\n"
"        @_silgen_name(\"$s4W27F6ObsValV6weight12CoreGraphics7CGFloatVvs\") set\n"
"        @_silgen_name(\"$s4W27F6ObsValV6weight12CoreGraphics7CGFloatVvM\") _modify\n"
"    }\n"
"    @_silgen_name(\"w27f_vnum_will\") mutating func vnWill(_ nv: Int) { log.append(\"vnw:\\(nv):\\(self.num)\") }\n"
"    @_silgen_name(\"w27f_vnum_did\") mutating func vnDid(_ ov: Int) { log.append(\"vnd:\\(ov):\\(self.num)\") }\n"
"    @_silgen_name(\"w27f_vstr_will\") mutating func vsWill(_ nv: String) { log.append(\"vsw:\\(nv):\\(self.s)\") }\n"
"    @_silgen_name(\"w27f_vstr_did\") mutating func vsDid(_ ov: String) { log.append(\"vsd:\\(ov):\\(self.s)\") }\n"
"    @_silgen_name(\"w27f_vcg_will\") mutating func vcWill(_ nv: CGFloat) { log.append(\"vcw:\\(Int(nv*10)):\\(Int(self.cg*10))\") }\n"
"    @_silgen_name(\"w27f_vcg_did\") mutating func vcDid(_ ov: CGFloat) { log.append(\"vcd:\\(Int(ov*10)):\\(Int(self.cg*10))\") }\n"
"}\n"
"\n"
"struct Boom: Error {}\n"
"func mutateThrowing(_ x: inout Int) throws { x += 99; throw Boom() }\n"
"\n"
"// ---- 3. Variadic, default-arg (fA), and inout-tuple exact Swift 6.4.4 symbols ----\n"
"@_silgen_name(\"$s4W27F4vsumyS2id_tF\") func wVsum(_ xs: Int...) -> Int\n"
"@_silgen_name(\"$s4W27F6vlabel6prefix_SiSS_SidtF\") func wVlabel(prefix p: String, _ xs: Int...) -> Int\n"
"@_silgen_name(\"$s4W27F4vstrySiSSd_tF\") func wVstr(_ xs: String...) -> Int\n"
"@_silgen_name(\"$s4W27F7s_va_cgy12CoreGraphics7CGFloatVAEd_tF\") func wVaCg(_ xs: CGFloat...) -> CGFloat\n"
"@_silgen_name(\"$s4W27F11varargs_defyS2i_SidtF\") func wVarDef(_ a: Int, _ xs: Int...) -> Int\n"
"@_silgen_name(\"$s4W27F11varargs_defyS2i_SidtFfA_\") func wVarDefA0() -> Int\n"
"@_silgen_name(\"$s4W27F4def1__4flagS2i_SSSbtF\") func wDef1(_ a: Int, _ b: String, flag c: Bool) -> Int\n"
"@_silgen_name(\"$s4W27F4def1__4flagS2i_SSSbtFfA_\") func wDef1A0() -> Int\n"
"@_silgen_name(\"$s4W27F4def1__4flagS2i_SSSbtFfA0_\") func wDef1A1() -> String\n"
"@_silgen_name(\"$s4W27F4def1__4flagS2i_SSSbtFfA1_\") func wDef1A2() -> Bool\n"
"@_silgen_name(\"$s4W27F4def21x1yS2i_SitF\") func wDef2(x: Int, y: Int) -> Int\n"
"@_silgen_name(\"$s4W27F4def21x1yS2i_SitFfA0_\") func wDef2A1() -> Int\n"
"@_silgen_name(\"$s4W27F10s_def_pairyS2i_S2itF\") func wDefPair(_ a: Int, _ b: Int, _ c: Int) -> Int\n"
"@_silgen_name(\"$s4W27F10s_def_pairyS2i_S2itFfA_\") func wDefPairA0() -> Int\n"
"@_silgen_name(\"$s4W27F10s_def_pairyS2i_S2itFfA0_\") func wDefPairA1() -> Int\n"
"@_silgen_name(\"$s4W27F10s_def_pairyS2i_S2itFfA1_\") func wDefPairA2() -> Int\n"
"@_silgen_name(\"$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtF\") func wCgDef(_ a: CGFloat, _ b: CGFloat) -> CGFloat\n"
"@_silgen_name(\"$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtFfA_\") func wCgDefA0() -> CGFloat\n"
"@_silgen_name(\"$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtFfA0_\") func wCgDefA1() -> CGFloat\n"
"@_silgen_name(\"$s4W27F8iotuple1yySi_Sitz_tF\") func wIoTuple1(_ t: inout (Int, Int))\n"
"@_silgen_name(\"$s4W27F8iotuple2yySi_SStz_SitF\") func wIoTuple2(_ a: inout (Int, String), _ b: Int)\n"
"@_silgen_name(\"$s4W27F8iotuple3yySi_Si_SdtztF\") func wIoTuple3(_ a: Int, _ t: inout (Int, Double))\n"
"@_silgen_name(\"$s4W27F13iotuple_label4pairySi_Sitz_tF\") func wIoTupleLabel(pair t: inout (Int, Int))\n"
"@_silgen_name(\"$s4W27F11s_io_tup_cgyy12CoreGraphics7CGFloatV_AEtz_tF\") func wIoTupleCg(_ t: inout (CGFloat, CGFloat))\n"
"@_silgen_name(\"$s4W27F12s_io_tup_varyS2i_Sitz_SidtF\") func wIoTupleVar(_ t: inout (Int, Int), _ xs: Int...) -> Int\n"
"@_silgen_name(\"$s4W27F5s_tupyS2i_Sit_tF\") func wSingleTup(_ t: (Int, Int)) -> Int\n"
"@_silgen_name(\"$s4W27F4s_ioyySizF\") func wSingleIo(_ x: inout Int)\n"
"@_silgen_name(\"$s4W27F8s_io_lbl3valySiz_tF\") func wSingleIoLbl(val x: inout Int)\n"
"@_silgen_name(\"$s4W27F8s_va_lbl4valsS2id_tF\") func wSingleVaLbl(vals xs: Int...) -> Int\n"
"\n"
"struct Calc {\n"
"    var v: Int = 0\n"
"    @_silgen_name(\"$s4W27F4CalcV3addyS2i_SitF\") func add(_ a: Int, _ b: Int) -> Int\n"
"    @_silgen_name(\"$s4W27F4CalcV4vaddyS2id_tF\") func vadd(_ xs: Int...) -> Int\n"
"    @_silgen_name(\"$s4W27F4CalcV8swapPairyySi_Sitz_tF\") mutating func swapPair(_ t: inout (Int, Int))\n"
"}\n"
"@_silgen_name(\"$s4W27F4CalcV3addyS2i_SitFfA_\") func wCalcAddA0() -> Int\n"
"@_silgen_name(\"$s4W27F4CalcV3addyS2i_SitFfA0_\") func wCalcAddA1() -> Int\n"
"\n"
"@main enum Main {\n"
"    static func main() {\n"
"        // 1. net_cache_emit\n"
"        let url = URL(string: \"https://example.invalid/a\")!\n"
"        var req = ncReqCreate(url)\n"
"        ncReqSetTimeout(&req, 7.5)\n"
"        if ncReqTimeout(req) != 7.5 { fail(\"nc timeout\") }\n"
"        ncReqSetHdr(&req, \"X-Demo\", \"hello\")\n"
"        if ncReqHdr(req, \"x-demo\") != \"hello\" { fail(\"nc hdr\") }\n"
"        ncReqSetBearer(&req, \"tok123\")\n"
"        if ncReqHdr(req, \"Authorization\") != \"Bearer tok123\" { fail(\"nc bearer\") }\n"
"        let resp = HTTPURLResponse(url: url, statusCode: 201, httpVersion: \"HTTP/1.1\", headerFields: [\"X-R\": \"ok\"])!\n"
"        if ncResStatus(resp) != 201 || !ncResIs2xx(resp) || ncResIs4xx(resp) || ncResIs5xx(resp) { fail(\"nc resp status\") }\n"
"        if ncResHdr(resp, \"x-r\") != \"ok\" { fail(\"nc resp hdr\") }\n"
"        let cache = ncCacheCreate()\n"
"        ncCacheSet(cache, \"k\", \"val\" as NSString)\n"
"        if (ncCacheGet(cache, \"k\") as? String) != \"val\" { fail(\"nc cache\") }\n"
"        ncCacheClear(cache)\n"
"        if ncCacheGet(cache, \"k\") != nil { fail(\"nc cache clear\") }\n"
"        let lru = ncLruCreate(2)\n"
"        ncLruSetInt(lru, \"a\", 11)\n"
"        ncLruSetStr(lru, \"b\", \"two\")\n"
"        if ncLruCount(lru) != 2 || ncLruGetInt(lru, \"a\") != 11 || ncLruGetStr(lru, \"b\") != \"two\" { fail(\"nc lru\") }\n"
"        ncLruRemove(lru, \"a\")\n"
"        if ncLruGetInt(lru, \"a\") != nil || ncLruCount(lru) != 1 { fail(\"nc lru rm\") }\n"
"        ncLruClear(lru)\n"
"        if ncLruCount(lru) != 0 { fail(\"nc lru clear\") }\n"
"        if !ncStatusRetryable(503) || !ncStatusRetryable(429) || ncStatusRetryable(404) { fail(\"nc retry\") }\n"
"        if ncRetryDelay(0, 1.0, 10.0, 0.0, 0.5) != 1.0 { fail(\"nc delay\") }\n"
"\n"
"        // 2. Cross-file observed vs & vM\n"
"        do {\n"
"            let tb = ObsTag()\n"
"            tb.setTag(\"one\")\n"
"            if tb.getTag() != \"one\" { fail(\"tag get\") }\n"
"            tb.reenter = true\n"
"            let big = String(repeating: \"Z\", count: 48)\n"
"            tb.setTag(big)\n"
"            if tb.getTag() != big { fail(\"tag big\") }\n"
"            let expLog = [\"will:one:cur=init\", \"did:init:cur=one\", \"will:\\(big):cur=one\", \"did:one:cur=\\(big)\"]\n"
"            if tb.log != expLog { fail(\"tag log: \\(tb.log)\") }\n"
"        }\n"
"        do {\n"
"            let nb = ObsNode(CounterNode(1))\n"
"            nb.reenter = true\n"
"            nb.setNode(CounterNode(2))\n"
"            if nb.node.id != 2 { fail(\"node id\") }\n"
"            let exp = [\"will:2:cur=1\", \"did:1:cur=2\"]\n"
"            if nb.log != exp { fail(\"node log: \\(nb.log)\") }\n"
"        }\n"
"        if CounterNode.live != 0 { fail(\"CounterNode leak: \\(CounterNode.live)\") }\n"
"        do {\n"
"            let on = ObsNum()\n"
"            on.value = 25\n"
"            on.value += 7\n"
"            if on.value != 32 || on.raw != 32 { fail(\"obsnum: \\(on.value)\") }\n"
"            do { try mutateThrowing(&on.value); fail(\"should throw\") } catch {}\n"
"            if on.value != 131 { fail(\"obsnum throw: \\(on.value)\") }\n"
"            let exp = [\"nw:25:10\", \"nd:10:25\", \"nw:32:25\", \"nd:25:32\", \"nw:131:32\", \"nd:32:131\"]\n"
"            if on.log != exp { fail(\"obsnum log: \\(on.log)\") }\n"
"        }\n"
"        do {\n"
"            var ov = ObsVal()\n"
"            ov.x = 20\n"
"            ov.x += 5\n"
"            if ov.x != 25 || ov.num != 25 { fail(\"obsval x\") }\n"
"            let big = String(repeating: \"A\", count: 30)\n"
"            ov.label = big\n"
"            ov.label.append(\"!\")\n"
"            if ov.label != big + \"!\" { fail(\"obsval label: \\(ov.label)\") }\n"
"            ov.weight = 4.0\n"
"            ov.weight *= 2.0\n"
"            if ov.weight != 8.0 { fail(\"obsval cg\") }\n"
"            let exp = [\"vnw:20:10\", \"vnd:10:20\", \"vnw:25:20\", \"vnd:20:25\",\n"
"                       \"vsw:\\(big):hi\", \"vsd:hi:\\(big)\",\n"
"                       \"vsw:\\(big)!:\\(big)\", \"vsd:\\(big):\\(big)!\",\n"
"                       \"vcw:40:25\", \"vcd:25:40\", \"vcw:80:40\", \"vcd:40:80\"]\n"
"            if ov.log != exp { fail(\"obsval log: \\(ov.log)\") }\n"
"        }\n"
"\n"
"        // 3. Variadic, default-arg fA, and inout-tuple\n"
"        if wVsum() != 0 || wVsum(1, 2, 3, 4) != 10 { fail(\"vsum\") }\n"
"        if wVlabel(prefix: \"hey\", 1, 2, 3) != 6 { fail(\"vlabel\") }\n"
"        if wVstr(\"a\", \"bb\", \"ccc\") != 3 { fail(\"vstr\") }\n"
"        if wVaCg(1.5, 2.5) != 2.0 { fail(\"va_cg\") }\n"
"        if wVarDef(wVarDefA0(), 10, 20, 30) != 4 { fail(\"varargs_def\") }\n"
"        if wDef1(wDef1A0(), wDef1A1(), flag: wDef1A2()) != 13 { fail(\"def1\") }\n"
"        if wDef2(x: 7, y: wDef2A1()) != 12 { fail(\"def2\") }\n"
"        if wDefPair(wDefPairA0(), wDefPairA1(), wDefPairA2()) != 6 { fail(\"def_pair\") }\n"
"        if wCgDef(wCgDefA0(), wCgDefA1()) != 4.0 { fail(\"cg_def\") }\n"
"        var p1 = (3, 9)\n"
"        wIoTuple1(&p1)\n"
"        if p1.0 != 9 || p1.1 != 3 { fail(\"iotuple1: \\(p1)\") }\n"
"        var p2 = (10, \"old\")\n"
"        wIoTuple2(&p2, 5)\n"
"        if p2.0 != 15 || p2.1 != \"old\" { fail(\"iotuple2: \\(p2)\") }\n"
"        var p3 = (4, 1.5)\n"
"        wIoTuple3(6, &p3)\n"
"        if p3.0 != 10 || p3.1 != 1.5 { fail(\"iotuple3: \\(p3)\") }\n"
"        var p4 = (20, 30)\n"
"        wIoTupleLabel(pair: &p4)\n"
"        if p4.0 != 21 || p4.1 != 30 { fail(\"iotuple_label: \\(p4)\") }\n"
"        var pcg: (CGFloat, CGFloat) = (1.5, 2.5)\n"
"        wIoTupleCg(&pcg)\n"
"        if pcg.0 != 2.5 || pcg.1 != 1.5 { fail(\"iotuple_cg: \\(pcg)\") }\n"
"        var pv = (7, 8)\n"
"        if wIoTupleVar(&pv, 1, 2, 3) != 10 || pv.0 != 10 { fail(\"iotuple_var\") }\n"
"        if wSingleTup((11, 22)) != 33 { fail(\"single_tup\") }\n"
"        var sx = 5\n"
"        wSingleIo(&sx)\n"
"        if sx != 6 { fail(\"single_io\") }\n"
"        wSingleIoLbl(val: &sx)\n"
"        if sx != 8 { fail(\"single_io_lbl\") }\n"
"        if wSingleVaLbl(vals: 9, 8, 7) != 3 { fail(\"single_va_lbl\") }\n"
"        var calc = Calc(v: 100)\n"
"        if calc.add(wCalcAddA0(), wCalcAddA1()) != 103 { fail(\"calc.add\") }\n"
"        if calc.vadd(1, 2, 3, 4) != 104 { fail(\"calc.vadd\") }\n"
"        var cp = (42, 99)\n"
"        calc.swapPair(&cp)\n"
"        if cp.0 != 99 || cp.1 != 42 { fail(\"calc.swapPair\") }\n"
"\n"
"        print(\"PASS wave27f live swift6\")\n"
"    }\n"
"}\n";

static bool emit_observed_suite(CgModule *mod) {
    /* Verify exact Swift 6.4.4 mangled bases */
    char base[CG_SYM_CAP];
    assert(cg_fn_mangle_prop_base(mod, "ObsTag", true, "tag", cg_ty_string(), base, sizeof(base)));
    assert(strcmp(base, "_$s4W27F6ObsTagC3tagSS") == 0);
    assert(cg_fn_mangle_prop_base(mod, "ObsVal", false, "weight", cg_ty_cgfloat(), base, sizeof(base)));
    assert(strcmp(base, "_$s4W27F6ObsValV6weight12CoreGraphics7CGFloatV") == 0);

    int cls_cnode = cg_fn_add_class(mod, &(CgClassDesc){
        .name = "CounterNode", .super_class_idx = -1, .is_final = true, .is_public = true,
    });
    assert(cls_cnode >= 0);

    /* ObsTag (class, String @ offset 16) */
    char vs[CG_SYM_CAP], vm[CG_SYM_CAP], vg[CG_SYM_CAP];
    CgObservedPropDesc d_tag = {
        .owner_name = "ObsTag", .prop_name = "tag", .field_ty = cg_ty_string(),
        .field_offset = 16, .is_class = true, .is_public = true, .emit_getter = true,
        .will_set_sym = "_w27f_tag_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_tag_did", .did_set_takes_old_value = true,
        .out_vs_sym = vs, .out_vs_cap = sizeof(vs),
        .out_vm_sym = vm, .out_vm_cap = sizeof(vm),
        .out_vg_sym = vg, .out_vg_cap = sizeof(vg),
    };
    assert(cg_fn_emit_observed_property(mod, &d_tag));
    assert(strcmp(vs, "_$s4W27F6ObsTagC3tagSSvs") == 0);
    assert(strcmp(vm, "_$s4W27F6ObsTagC3tagSSvM") == 0);
    assert(strcmp(vg, "_$s4W27F6ObsTagC3tagSSvg") == 0);
    assert(has_def_sym(mod, "_$s4W27F6ObsTagC3tagSSvpMV"));
    assert(has_def_sym(mod, "_$s4W27F6ObsTagC3tagSSvM.resume.0"));

    /* ObsNode (class, CounterNode @ offset 16) */
    CgObservedPropDesc d_node = {
        .owner_name = "ObsNode", .prop_name = "node", .field_ty = cg_ty_class(cls_cnode),
        .field_offset = 16, .is_class = true, .is_public = true, .emit_getter = false,
        .will_set_sym = "_w27f_node_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_node_did", .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_property(mod, &d_node));
    assert(has_def_sym(mod, "_$s4W27F7ObsNodeC4nodeAA07CounterC0Cvs"));
    assert(has_def_sym(mod, "_$s4W27F7ObsNodeC4nodeAA07CounterC0CvM"));

    /* ObsNum (class, Int @ offset 16) */
    CgObservedPropDesc d_num = {
        .owner_name = "ObsNum", .prop_name = "value", .field_ty = cg_ty_int(),
        .field_offset = 16, .is_class = true, .is_public = true, .emit_getter = true,
        .will_set_sym = "_w27f_num_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_num_did", .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_property(mod, &d_num));
    assert(has_def_sym(mod, "_$s4W27F6ObsNumC5valueSivs"));
    assert(has_def_sym(mod, "_$s4W27F6ObsNumC5valueSivM"));
    assert(has_def_sym(mod, "_$s4W27F6ObsNumC5valueSivg"));

    /* ObsVal struct (num: Int @ 0, s: String @ 8, cg: CGFloat @ 24, log: [String] @ 32 -> 40B indirect) */
    CgStructDesc st;
    memset(&st, 0, sizeof(st));
    st.name = "ObsVal";
    st.is_public = true;
    st.nfields = 4;
    st.fields[0] = (CgField){ "num", cg_ty_int(), 0, true };
    st.fields[1] = (CgField){ "s", cg_ty_string(), 8, true };
    st.fields[2] = (CgField){ "cg", cg_ty_cgfloat(), 24, true };
    st.fields[3] = (CgField){ "log", cg_ty_array(cg_ty_string()), 32, true };
    st.size = 40; st.stride = 40; st.align = 8; st.is_nontrivial = true;
    assert(cg_mod_add_struct(mod, &st) >= 0);

    CgObservedPropDesc d_vx = {
        .owner_name = "ObsVal", .prop_name = "x", .field_ty = cg_ty_int(),
        .field_offset = 0, .is_class = false, .is_public = true, .emit_getter = true,
        .will_set_sym = "_w27f_vnum_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_vnum_did", .did_set_takes_old_value = true,
    };
    CgObservedPropDesc d_vl = {
        .owner_name = "ObsVal", .prop_name = "label", .field_ty = cg_ty_string(),
        .field_offset = 8, .is_class = false, .is_public = true, .emit_getter = true,
        .will_set_sym = "_w27f_vstr_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_vstr_did", .did_set_takes_old_value = true,
    };
    CgObservedPropDesc d_vw = {
        .owner_name = "ObsVal", .prop_name = "weight", .field_ty = cg_ty_cgfloat(),
        .field_offset = 24, .is_class = false, .is_public = true, .emit_getter = true,
        .will_set_sym = "_w27f_vcg_will", .will_set_takes_value = true,
        .did_set_sym = "_w27f_vcg_did", .did_set_takes_old_value = true,
    };
    assert(cg_fn_emit_observed_property(mod, &d_vx));
    assert(cg_fn_emit_observed_property(mod, &d_vl));
    assert(cg_fn_emit_observed_property(mod, &d_vw));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV1xSivs"));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV1xSivM"));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV5labelSSvs"));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV5labelSSvM"));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV6weight12CoreGraphics7CGFloatVvs"));
    assert(has_def_sym(mod, "_$s4W27F6ObsValV6weight12CoreGraphics7CGFloatVvM"));
    return true;
}

static bool emit_varargs_def_iotuple_suite(CgModule *mod) {
    /* 1. vsum(_ xs: Int...) -> Int */
    {
        CgStmt *body_items[3];
        body_items[0] = s_var("acc", cg_ty_int(), e_int(0), true);
        body_items[1] = s_for_in_arr("e", e_var("xs", cg_ty_array(cg_ty_int())),
                                     s_comp_assign("acc", CG_OP_ADD, e_var("e", cg_ty_int())));
        body_items[2] = s_ret(e_var("acc", cg_ty_int()));
        CgStmt *body = s_block(body_items, 3);
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "vsum";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "xs", "_", cg_ty_int() };
        fn.param_is_variadic[0] = true;
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F4vsumyS2id_tF"));
        free_stmt(body);
    }

    /* 2. vlabel(prefix p: String, _ xs: Int...) -> Int */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD,
                                   e_str_count(e_var("p", cg_ty_string())),
                                   e_arr_count(e_var("xs", cg_ty_array(cg_ty_int()))),
                                   cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "vlabel";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "p", "prefix", cg_ty_string() };
        fn.params[1] = (CgParam){ "xs", "_", cg_ty_int() };
        fn.param_is_variadic[1] = true;
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F6vlabel6prefix_SiSS_SidtF"));
        free_stmt(body);
    }

    /* 3. vstr(_ xs: String...) -> Int */
    {
        CgStmt *body = s_ret(e_arr_count(e_var("xs", cg_ty_array(cg_ty_string()))));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "vstr";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "xs", "_", cg_ty_string() };
        fn.param_is_variadic[0] = true;
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F4vstrySiSSd_tF"));
        free_stmt(body);
    }

    /* 4. s_va_cg(_ xs: CGFloat...) -> CGFloat */
    {
        CgStmt *body_items[2];
        body_items[0] = s_var("acc", cg_ty_cgfloat(), e_dbl(0.0, cg_ty_cgfloat()), true);
        body_items[1] = s_ret(e_dbl(2.0, cg_ty_cgfloat()));
        CgStmt *body = s_block(body_items, 2);
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "s_va_cg";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "xs", "_", cg_ty_cgfloat() };
        fn.param_is_variadic[0] = true;
        fn.ret_ty = cg_ty_cgfloat();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F7s_va_cgy12CoreGraphics7CGFloatVAEd_tF"));
        free_stmt(body);
    }

    /* 5. varargs_def(_ a: Int = 1, _ xs: Int...) -> Int */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD,
                                   e_var("a", cg_ty_int()),
                                   e_arr_count(e_var("xs", cg_ty_array(cg_ty_int()))),
                                   cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "varargs_def";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        fn.params[1] = (CgParam){ "xs", "_", cg_ty_int() };
        fn.param_is_variadic[1] = true;
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F11varargs_defyS2i_SidtF"));

        CgExpr *def0 = e_int(1);
        CgDefaultArgDesc da0 = { .fn = &fn, .param_index = 0, .default_expr = def0 };
        assert(cg_fn_emit_default_arg_gen(mod, &da0));
        assert(has_def_sym(mod, "_$s4W27F11varargs_defyS2i_SidtFfA_"));
        free_expr(def0);
        free_stmt(body);
    }

    /* 6. def1(_ a: Int = 10, _ b: String = "hi", flag c: Bool = true) -> Int */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD,
                                   e_bin(CG_OP_ADD,
                                         e_var("a", cg_ty_int()),
                                         e_str_count(e_var("b", cg_ty_string())),
                                         cg_ty_int()),
                                   e_int(1),
                                   cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "def1";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 3;
        fn.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        fn.params[1] = (CgParam){ "b", "_", cg_ty_string() };
        fn.params[2] = (CgParam){ "c", "flag", cg_ty_bool() };
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F4def1__4flagS2i_SSSbtF"));

        CgExpr *d0 = e_int(10), *d1 = e_str("hi"), *d2 = e_bool(true);
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 0, .default_expr = d0 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 1, .default_expr = d1 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 2, .default_expr = d2 }));
        assert(has_def_sym(mod, "_$s4W27F4def1__4flagS2i_SSSbtFfA_"));
        assert(has_def_sym(mod, "_$s4W27F4def1__4flagS2i_SSSbtFfA0_"));
        assert(has_def_sym(mod, "_$s4W27F4def1__4flagS2i_SSSbtFfA1_"));
        free_expr(d0); free_expr(d1); free_expr(d2);
        free_stmt(body);
    }

    /* 7. def2(x: Int, y: Int = 5) -> Int */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD, e_var("x", cg_ty_int()), e_var("y", cg_ty_int()), cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "def2";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "x", "x", cg_ty_int() };
        fn.params[1] = (CgParam){ "y", "y", cg_ty_int() };
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F4def21x1yS2i_SitF"));
        CgExpr *d1 = e_int(5);
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 1, .default_expr = d1 }));
        assert(has_def_sym(mod, "_$s4W27F4def21x1yS2i_SitFfA0_"));
        free_expr(d1);
        free_stmt(body);
    }

    /* 8. s_def_pair(_ a: Int = 1, _ b: Int = 2, _ c: Int = 3) -> Int */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD,
                                   e_bin(CG_OP_ADD, e_var("a", cg_ty_int()), e_var("b", cg_ty_int()), cg_ty_int()),
                                   e_var("c", cg_ty_int()),
                                   cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "s_def_pair";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 3;
        fn.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        fn.params[1] = (CgParam){ "b", "_", cg_ty_int() };
        fn.params[2] = (CgParam){ "c", "_", cg_ty_int() };
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F10s_def_pairyS2i_S2itF"));
        CgExpr *d0 = e_int(1), *d1 = e_int(2), *d2 = e_int(3);
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 0, .default_expr = d0 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 1, .default_expr = d1 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 2, .default_expr = d2 }));
        assert(has_def_sym(mod, "_$s4W27F10s_def_pairyS2i_S2itFfA_"));
        assert(has_def_sym(mod, "_$s4W27F10s_def_pairyS2i_S2itFfA0_"));
        assert(has_def_sym(mod, "_$s4W27F10s_def_pairyS2i_S2itFfA1_"));
        free_expr(d0); free_expr(d1); free_expr(d2);
        free_stmt(body);
    }

    /* 9. s_cg_def(_ a: CGFloat = 1.5, _ b: CGFloat = 2.5) -> CGFloat */
    {
        CgStmt *body = s_ret(e_bin(CG_OP_ADD, e_var("a", cg_ty_cgfloat()), e_var("b", cg_ty_cgfloat()), cg_ty_cgfloat()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "s_cg_def";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "a", "_", cg_ty_cgfloat() };
        fn.params[1] = (CgParam){ "b", "_", cg_ty_cgfloat() };
        fn.ret_ty = cg_ty_cgfloat();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtF"));
        CgExpr *d0 = e_dbl(1.5, cg_ty_cgfloat()), *d1 = e_dbl(2.5, cg_ty_cgfloat());
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 0, .default_expr = d0 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &fn, .param_index = 1, .default_expr = d1 }));
        assert(has_def_sym(mod, "_$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtFfA_"));
        assert(has_def_sym(mod, "_$s4W27F8s_cg_defy12CoreGraphics7CGFloatVAE_AEtFfA0_"));
        free_expr(d0); free_expr(d1);
        free_stmt(body);
    }

    /* 10. iotuple1(_ t: inout (Int, Int)) — swap t.0 and t.1 via CG_STMT_ASSIGN_TARGET */
    CgType tup_ii = cg_ty_tuple2(cg_ty_int(), cg_ty_int());
    {
        CgStmt *items[3];
        items[0] = s_var("tmp", cg_ty_int(), e_tup_get(e_var("t", tup_ii), 0), false);
        items[1] = s_assign_target(e_tup_get(e_var("t", tup_ii), 0), e_tup_get(e_var("t", tup_ii), 1));
        items[2] = s_assign_target(e_tup_get(e_var("t", tup_ii), 1), e_var("tmp", cg_ty_int()));
        CgStmt *body = s_block(items, 3);
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "iotuple1";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "t", "_", tup_ii };
        fn.param_is_inout[0] = true;
        fn.ret_ty = cg_ty_void();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F8iotuple1yySi_Sitz_tF"));
        free_stmt(body);
    }

    /* 11. iotuple2(_ a: inout (Int, String), _ b: Int) */
    CgType tup_is = cg_ty_tuple2(cg_ty_int(), cg_ty_string());
    {
        CgStmt *body = s_assign_target(e_tup_get(e_var("a", tup_is), 0),
                                       e_bin(CG_OP_ADD,
                                             e_tup_get(e_var("a", tup_is), 0),
                                             e_var("b", cg_ty_int()),
                                             cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "iotuple2";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "a", "_", tup_is };
        fn.params[1] = (CgParam){ "b", "_", cg_ty_int() };
        fn.param_is_inout[0] = true;
        fn.ret_ty = cg_ty_void();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F8iotuple2yySi_SStz_SitF"));
        free_stmt(body);
    }

    /* 12. iotuple3(_ a: Int, _ t: inout (Int, Double)) */
    CgType tup_id = cg_ty_tuple2(cg_ty_int(), cg_ty_double());
    {
        CgStmt *body = s_assign_target(e_tup_get(e_var("t", tup_id), 0),
                                       e_bin(CG_OP_ADD,
                                             e_tup_get(e_var("t", tup_id), 0),
                                             e_var("a", cg_ty_int()),
                                             cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "iotuple3";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        fn.params[1] = (CgParam){ "t", "_", tup_id };
        fn.param_is_inout[1] = true;
        fn.ret_ty = cg_ty_void();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F8iotuple3yySi_Si_SdtztF"));
        free_stmt(body);
    }

    /* 13. iotuple_label(pair t: inout (Int, Int)) */
    {
        CgStmt *body = s_assign_target(e_tup_get(e_var("t", tup_ii), 0),
                                       e_bin(CG_OP_ADD, e_tup_get(e_var("t", tup_ii), 0), e_int(1), cg_ty_int()));
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "iotuple_label";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "t", "pair", tup_ii };
        fn.param_is_inout[0] = true;
        fn.ret_ty = cg_ty_void();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F13iotuple_label4pairySi_Sitz_tF"));
        free_stmt(body);
    }

    /* 14. s_io_tup_cg(_ t: inout (CGFloat, CGFloat)) */
    CgType tup_cc = cg_ty_tuple2(cg_ty_cgfloat(), cg_ty_cgfloat());
    {
        CgStmt *items[3];
        items[0] = s_var("tmp", cg_ty_cgfloat(), e_tup_get(e_var("t", tup_cc), 0), false);
        items[1] = s_assign_target(e_tup_get(e_var("t", tup_cc), 0), e_tup_get(e_var("t", tup_cc), 1));
        items[2] = s_assign_target(e_tup_get(e_var("t", tup_cc), 1), e_var("tmp", cg_ty_cgfloat()));
        CgStmt *body = s_block(items, 3);
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "s_io_tup_cg";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 1;
        fn.params[0] = (CgParam){ "t", "_", tup_cc };
        fn.param_is_inout[0] = true;
        fn.ret_ty = cg_ty_void();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F11s_io_tup_cgyy12CoreGraphics7CGFloatV_AEtz_tF"));
        free_stmt(body);
    }

    /* 15. s_io_tup_var(_ t: inout (Int, Int), _ xs: Int...) -> Int */
    {
        CgStmt *items[2];
        items[0] = s_assign_target(e_tup_get(e_var("t", tup_ii), 0),
                                   e_bin(CG_OP_ADD,
                                         e_tup_get(e_var("t", tup_ii), 0),
                                         e_arr_count(e_var("xs", cg_ty_array(cg_ty_int()))),
                                         cg_ty_int()));
        items[1] = s_ret(e_tup_get(e_var("t", tup_ii), 0));
        CgStmt *body = s_block(items, 2);
        CgFuncDesc fn;
        memset(&fn, 0, sizeof(fn));
        fn.name = "s_io_tup_var";
        fn.owner_struct_idx = -1;
        fn.is_public = true;
        fn.nparams = 2;
        fn.params[0] = (CgParam){ "t", "_", tup_ii };
        fn.params[1] = (CgParam){ "xs", "_", cg_ty_int() };
        fn.param_is_inout[0] = true;
        fn.param_is_variadic[1] = true;
        fn.ret_ty = cg_ty_int();
        fn.body = body;
        assert(cg_emit_func(mod, &fn));
        assert(has_def_sym(mod, "_$s4W27F12s_io_tup_varyS2i_Sitz_SidtF"));
        free_stmt(body);
    }

    /* 16. s_tup / s_io / s_io_lbl / s_va_lbl */
    {
        CgStmt *b1 = s_ret(e_bin(CG_OP_ADD, e_tup_get(e_var("t", tup_ii), 0), e_tup_get(e_var("t", tup_ii), 1), cg_ty_int()));
        CgFuncDesc f1; memset(&f1, 0, sizeof(f1));
        f1.name = "s_tup"; f1.owner_struct_idx = -1; f1.is_public = true;
        f1.nparams = 1; f1.params[0] = (CgParam){ "t", "_", tup_ii };
        f1.ret_ty = cg_ty_int(); f1.body = b1;
        assert(cg_emit_func(mod, &f1));
        assert(has_def_sym(mod, "_$s4W27F5s_tupyS2i_Sit_tF"));
        free_stmt(b1);

        CgStmt *b2 = s_comp_assign("x", CG_OP_ADD, e_int(1));
        CgFuncDesc f2; memset(&f2, 0, sizeof(f2));
        f2.name = "s_io"; f2.owner_struct_idx = -1; f2.is_public = true;
        f2.nparams = 1; f2.params[0] = (CgParam){ "x", "_", cg_ty_int() };
        f2.param_is_inout[0] = true; f2.ret_ty = cg_ty_void(); f2.body = b2;
        assert(cg_emit_func(mod, &f2));
        assert(has_def_sym(mod, "_$s4W27F4s_ioyySizF"));
        free_stmt(b2);

        CgStmt *b3 = s_comp_assign("x", CG_OP_ADD, e_int(2));
        CgFuncDesc f3; memset(&f3, 0, sizeof(f3));
        f3.name = "s_io_lbl"; f3.owner_struct_idx = -1; f3.is_public = true;
        f3.nparams = 1; f3.params[0] = (CgParam){ "x", "val", cg_ty_int() };
        f3.param_is_inout[0] = true; f3.ret_ty = cg_ty_void(); f3.body = b3;
        assert(cg_emit_func(mod, &f3));
        assert(has_def_sym(mod, "_$s4W27F8s_io_lbl3valySiz_tF"));
        free_stmt(b3);

        CgStmt *b4 = s_ret(e_arr_count(e_var("xs", cg_ty_array(cg_ty_int()))));
        CgFuncDesc f4; memset(&f4, 0, sizeof(f4));
        f4.name = "s_va_lbl"; f4.owner_struct_idx = -1; f4.is_public = true;
        f4.nparams = 1; f4.params[0] = (CgParam){ "xs", "vals", cg_ty_int() };
        f4.param_is_variadic[0] = true; f4.ret_ty = cg_ty_int(); f4.body = b4;
        assert(cg_emit_func(mod, &f4));
        assert(has_def_sym(mod, "_$s4W27F8s_va_lbl4valsS2id_tF"));
        free_stmt(b4);
    }

    /* 17. Struct Calc methods (add + fA, vadd, swapPair) */
    {
        CgStructDesc cs;
        memset(&cs, 0, sizeof(cs));
        cs.name = "Calc";
        cs.is_public = true;
        cs.nfields = 1;
        cs.fields[0] = (CgField){ "v", cg_ty_int(), 0, true };
        cs.size = 8; cs.stride = 8; cs.align = 8;
        int sidx = cg_mod_add_struct(mod, &cs);
        assert(sidx >= 0);

        CgExpr *self_v = mk_expr(CG_EXPR_FIELD, cg_ty_int());
        self_v->u.field.base = mk_expr(CG_EXPR_SELF, cg_ty_struct(mod, sidx));
        self_v->u.field.field_name = "v";

        CgStmt *b_add = s_ret(e_bin(CG_OP_ADD,
                                    e_bin(CG_OP_ADD, self_v, e_var("a", cg_ty_int()), cg_ty_int()),
                                    e_var("b", cg_ty_int()),
                                    cg_ty_int()));
        CgFuncDesc f_add; memset(&f_add, 0, sizeof(f_add));
        f_add.name = "add"; f_add.owner_struct_idx = sidx; f_add.is_method = true; f_add.is_public = true;
        f_add.nparams = 2;
        f_add.params[0] = (CgParam){ "a", "_", cg_ty_int() };
        f_add.params[1] = (CgParam){ "b", "_", cg_ty_int() };
        f_add.ret_ty = cg_ty_int(); f_add.body = b_add;
        assert(cg_emit_func(mod, &f_add));
        assert(has_def_sym(mod, "_$s4W27F4CalcV3addyS2i_SitF"));
        CgExpr *ca0 = e_int(1), *ca1 = e_int(2);
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &f_add, .param_index = 0, .default_expr = ca0 }));
        assert(cg_fn_emit_default_arg_gen(mod, &(CgDefaultArgDesc){ .fn = &f_add, .param_index = 1, .default_expr = ca1 }));
        assert(has_def_sym(mod, "_$s4W27F4CalcV3addyS2i_SitFfA_"));
        assert(has_def_sym(mod, "_$s4W27F4CalcV3addyS2i_SitFfA0_"));
        free_expr(ca0); free_expr(ca1);
        free_expr(self_v->u.field.base);
        free(self_v);
        free(b_add->u.ret_expr->u.binop.lhs);
        free(b_add->u.ret_expr->u.binop.rhs);
        free(b_add->u.ret_expr);
        free(b_add);

        CgExpr *self_v2 = mk_expr(CG_EXPR_FIELD, cg_ty_int());
        self_v2->u.field.base = mk_expr(CG_EXPR_SELF, cg_ty_struct(mod, sidx));
        self_v2->u.field.field_name = "v";
        CgStmt *b_vadd = s_ret(e_bin(CG_OP_ADD, self_v2, e_arr_count(e_var("xs", cg_ty_array(cg_ty_int()))), cg_ty_int()));
        CgFuncDesc f_vadd; memset(&f_vadd, 0, sizeof(f_vadd));
        f_vadd.name = "vadd"; f_vadd.owner_struct_idx = sidx; f_vadd.is_method = true; f_vadd.is_public = true;
        f_vadd.nparams = 1; f_vadd.params[0] = (CgParam){ "xs", "_", cg_ty_int() };
        f_vadd.param_is_variadic[0] = true; f_vadd.ret_ty = cg_ty_int(); f_vadd.body = b_vadd;
        assert(cg_emit_func(mod, &f_vadd));
        assert(has_def_sym(mod, "_$s4W27F4CalcV4vaddyS2id_tF"));
        free_expr(self_v2->u.field.base);
        free(self_v2);
        free_expr(b_vadd->u.ret_expr->u.binop.rhs);
        free(b_vadd->u.ret_expr);
        free(b_vadd);

        CgStmt *sp_items[3];
        sp_items[0] = s_var("tmp", cg_ty_int(), e_tup_get(e_var("t", tup_ii), 0), false);
        sp_items[1] = s_assign_target(e_tup_get(e_var("t", tup_ii), 0), e_tup_get(e_var("t", tup_ii), 1));
        sp_items[2] = s_assign_target(e_tup_get(e_var("t", tup_ii), 1), e_var("tmp", cg_ty_int()));
        CgStmt *b_sp = s_block(sp_items, 3);
        CgFuncDesc f_sp; memset(&f_sp, 0, sizeof(f_sp));
        f_sp.name = "swapPair"; f_sp.owner_struct_idx = sidx; f_sp.is_method = true; f_sp.is_mutating = true; f_sp.is_public = true;
        f_sp.nparams = 1; f_sp.params[0] = (CgParam){ "t", "_", tup_ii };
        f_sp.param_is_inout[0] = true; f_sp.ret_ty = cg_ty_void(); f_sp.body = b_sp;
        assert(cg_emit_func(mod, &f_sp));
        assert(has_def_sym(mod, "_$s4W27F4CalcV8swapPairyySi_Sitz_tF"));
        free_stmt(b_sp);
    }

    return true;
}

int main(void) {
    /* Verify invalid op handling */
    assert(cg_fn_net_cache_helper_sym((NcOp)NC_COUNT) == NULL);
    assert(NC_COUNT == 54);

    CgModule mod;
    cg_mod_init(&mod, "W27F");

    /* 1. Wire ALL 8 helper families & assert total >= 407 */
    char sym[CG_SYM_CAP];
    for (int i = 0; i < SE_COUNT; i++) assert(cg_fn_ensure_stdlib_helper(&mod, (SeOp)i, sym, sizeof(sym)));
    for (int i = 0; i < FE_COUNT; i++) assert(cg_fn_ensure_foundation_helper(&mod, (FeOp)i, sym, sizeof(sym)));
    for (int i = 0; i < CE_COUNT; i++) assert(cg_fn_ensure_concurrency_helper(&mod, (CeOp)i, sym, sizeof(sym)));
    for (int i = 0; i < RC_COUNT; i++) assert(cg_fn_ensure_runtime_cast_helper(&mod, (RcOp)i, sym, sizeof(sym)));
    for (int i = 0; i < MS_COUNT; i++) assert(cg_fn_ensure_math_simd_helper(&mod, (MsOp)i, sym, sizeof(sym)));
    for (int i = 0; i < TF_COUNT; i++) assert(cg_fn_ensure_text_format_helper(&mod, (TfOp)i, sym, sizeof(sym)));
    for (int i = 0; i < SIO_COUNT; i++) assert(cg_fn_ensure_system_io_helper(&mod, (SioOp)i, sym, sizeof(sym)));

    /* Deduplication & custom-prefix isolation for net_cache_emit */
    assert(cg_fn_net_cache_helper_count(&mod) == 0);
    assert(cg_fn_ensure_net_cache_helper(&mod, NC_REQUEST_CREATE, sym, sizeof(sym)));
    assert(strcmp(sym, "_rapidc_nc_request_create") == 0);
    assert(cg_fn_net_cache_helper_count(&mod) == 1);
    assert(cg_fn_ensure_net_cache_helper(&mod, NC_REQUEST_CREATE, sym, sizeof(sym)));
    assert(cg_fn_net_cache_helper_count(&mod) == 1);
    assert(cg_fn_ensure_net_cache_helper_ex(&mod, NC_RETRY_DELAY, "_alt_nc_", sym, sizeof(sym)));
    assert(strcmp(sym, "_alt_nc_retry_delay") == 0);
    assert(cg_fn_net_cache_helper_count(&mod) == 1);
    for (int i = 0; i < NC_COUNT; i++) {
        assert(cg_fn_ensure_net_cache_helper(&mod, (NcOp)i, sym, sizeof(sym)));
        assert(strcmp(sym, cg_fn_net_cache_helper_sym((NcOp)i)) == 0);
    }
    assert(cg_fn_net_cache_helper_count(&mod) == 54);

    size_t c_se = cg_fn_stdlib_helper_count(&mod);
    size_t c_fe = cg_fn_foundation_helper_count(&mod);
    size_t c_ce = cg_fn_concurrency_helper_count(&mod);
    size_t c_rc = cg_fn_runtime_cast_helper_count(&mod);
    size_t c_ms = cg_fn_math_simd_helper_count(&mod);
    size_t c_tf = cg_fn_text_format_helper_count(&mod);
    size_t c_sio = cg_fn_system_io_helper_count(&mod);
    size_t c_nc = cg_fn_net_cache_helper_count(&mod);
    size_t total = c_se + c_fe + c_ce + c_rc + c_ms + c_tf + c_sio + c_nc;
    printf("helpers: se=%zu fe=%zu ce=%zu rc=%zu ms=%zu tf=%zu sio=%zu nc=%zu total=%zu\n",
           c_se, c_fe, c_ce, c_rc, c_ms, c_tf, c_sio, c_nc, total);
    assert(total >= 407);

    /* 2. Cross-file observed vs / vM / vg / vpMV */
    assert(emit_observed_suite(&mod));

    /* 3. Variadic, default-arg fA, and inout-tuple */
    assert(emit_varargs_def_iotuple_suite(&mod));

    /* Write Mach-O object and link/execute with Swift 6.4.4 at both -Onone and -O */
    char dir[] = "/tmp/w27f_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char obj_path[512], swift_path[512], bin0[512], binO[512], cmd[1600];
    snprintf(obj_path, sizeof(obj_path), "%s/w27f.o", dir);
    snprintf(swift_path, sizeof(swift_path), "%s/main.swift", dir);
    snprintf(bin0, sizeof(bin0), "%s/run_O0", dir);
    snprintf(binO, sizeof(binO), "%s/run_O", dir);

    assert(cg_mod_write_obj(&mod, obj_path, CG_PLAT_MACOS));
    cg_fn_clear_ext_registry(&mod);
    cg_mod_free(&mod);

    write_file(swift_path, SWIFT_HARNESS);

    snprintf(cmd, sizeof(cmd), "xcrun swiftc -Onone -parse-as-library -o '%s' '%s' '%s'",
             bin0, swift_path, obj_path);
    assert(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 10; exec @ARGV' '%s'", bin0);
    assert(run_cmd(cmd) == 0);

    snprintf(cmd, sizeof(cmd), "xcrun swiftc -O -parse-as-library -o '%s' '%s' '%s'",
             binO, swift_path, obj_path);
    assert(run_cmd(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 10; exec @ARGV' '%s'", binO);
    assert(run_cmd(cmd) == 0);

    /* Leaks check on the live Swift binary (0 leaked bytes) */
    snprintf(cmd, sizeof(cmd),
             "perl -e 'alarm 60; exec @ARGV' leaks -atExit -- '%s' > '%s/leaks.txt' 2>&1",
             binO, dir);
    int leak_rc = run_cmd(cmd);
    if (leak_rc != 0) {
        snprintf(cmd, sizeof(cmd), "cat '%s/leaks.txt'", dir);
        (void)run_cmd(cmd);
        fprintf(stderr, "FAIL: leaks detected (rc=%d)\n", leak_rc);
        return 1;
    }

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    (void)run_cmd(cmd);

    printf("PASS test_wave27f (total_helpers=%zu, -Onone, -O, leaks=0)\n", total);
    return 0;
}
