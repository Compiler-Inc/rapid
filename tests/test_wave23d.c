/*
 * test_wave23d.c — End-to-end verification for Wave-23D:
 *   1. Recursive indirect enums (Expr binary tree & IntList linked list) using
 *      swift_allocBox / swift_projectBox / swift_release, spare-bit packing,
 *      exact VWT copy/destroy/assign/take, and Equatable / Hashable conformances.
 *   2. Multi-case enums with [UInt8], [String], [String: String], [String: Int],
 *      Optional<String>, and nested struct payloads with Equatable / Hashable / ARC.
 *   3. Comparable conformance (<, <=, >=, >) on Int and String raw-value enums.
 *   4. Expression emitters: extended string interpolation (Int/Float/Double/Bool/Opt/describing),
 *      ARC-balanced ternary (? : including __owned & lazy closures), short-circuit
 *      lazy nil-coalescing (??), range operators (..<, ..., a..., ...b, ..<b),
 *      and labeled tuple construction/destructuring/swap.
 *   5. Verified against real Apple swiftc 6.4.4 + leaks -atExit (0 leaks, 0 bytes).
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"
#include "../src/codegen_expr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
        printf("  PASS: %s\n", (msg)); \
    } else { \
        g_fail++; \
        printf("  FAIL: %s (line %d)\n", (msg), __LINE__); \
    } \
} while (0)

static void write_file(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static int run_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = 0;
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool has_sym(const CgModule *mod, const char *name) {
    int idx = me_find_sym(&mod->me, name);
    return idx >= 0 && mod->me.syms[idx].sec_idx >= 0;
}

static void add_empty_case(CgTupleEnumDesc *e, const char *name) {
    CgTupleEnumCase *c = &e->cases[e->ncases++];
    memset(c, 0, sizeof(*c));
    c->name = name;
    c->nfields = 0;
}

int main(void) {
    const char *work_dir = "/tmp/w23d_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    CgTupleEnumDesc *ed = (CgTupleEnumDesc *)calloc(1, sizeof(*ed));
    if (!mod || !ed) {
        free(mod);
        free(ed);
        fprintf(stderr, "OOM\n");
        return 1;
    }

    cg_mod_init(mod, "Wave23DMod");

    printf("=== Wave-23D Unit & Codegen Checks ===\n");

    /* 1. Nested value struct PairMeta { var id: Int; var tag: String } for MultiBox payload. */
    CgGenStructDesc sd;
    memset(&sd, 0, sizeof(sd));
    sd.name = "PairMeta";
    sd.is_public = true;
    sd.is_equatable = true;
    sd.is_hashable = true;
    sd.nfields = 2;
    sd.fields[0].name = "id";  sd.fields[0].kind = CG_GFIELD_INT;    sd.fields[0].is_var = true;
    sd.fields[1].name = "tag"; sd.fields[1].kind = CG_GFIELD_STRING; sd.fields[1].is_var = true;
    CHECK(cg_emit_general_struct_metadata(mod, &sd), "emit PairMeta nested struct");
    /* Emit PairMeta.init(id: Int, tag: String) -> PairMeta (takes owned tag, returns x0,x1,x2). */
    cgx_begin_func(mod, "_$s10Wave23DMod8PairMetaV2id3tagACSi_SStcfC", true, false, false);
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u); /* ret */

    /* 2. Recursive indirect enum Expr { case lit(Int); case add(Expr, Expr) } */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Expr";
    ed->is_public = true;
    ed->is_indirect = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    {
        CgTupleEnumCase *c0 = &ed->cases[ed->ncases++];
        memset(c0, 0, sizeof(*c0));
        c0->name = "lit";
        c0->nfields = 1;
        c0->fields[0].kind = CG_GFIELD_INT;

        CgTupleEnumCase *c1 = &ed->cases[ed->ncases++];
        memset(c1, 0, sizeof(*c1));
        c1->name = "add";
        c1->nfields = 2;
        c1->fields[0].kind = CG_GFIELD_VALUE;
        c1->fields[0].ext_kind = CG_GEXT_SELF_ENUM;
        c1->fields[1].kind = CG_GFIELD_VALUE;
        c1->fields[1].ext_kind = CG_GEXT_SELF_ENUM;
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 8 && ed->stride == 8 && ed->align == 8, "Expr layout 8B/8S/8A");
    CHECK(ed->uses_spare_bits && ed->xi_count == 126u, "Expr spare bits match swiftc (xi=126)");
    CHECK(ed->has_indirect_case && ed->cases[0].is_indirect && ed->cases[1].is_indirect, "Expr cases marked indirect");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Expr indirect enum");
    CHECK(cg_emit_indirect_enum_ctor(mod, ed, 0, "_$s10Wave23DMod4ExprO7makeLityACSiFZ"), "emit Expr.makeLit ctor");
    CHECK(cg_emit_indirect_enum_ctor(mod, ed, 1, "_$s10Wave23DMod4ExprO7makeAddyA2C_ACtFZ"), "emit Expr.makeAdd ctor");
    CHECK(!cg_emit_enum_case_iterable(mod, ed), "Expr rejects CaseIterable");

    /* 3. Recursive indirect enum IntList { case empty; case cons(Int, IntList) } */
    memset(ed, 0, sizeof(*ed));
    ed->name = "IntList";
    ed->is_public = true;
    ed->is_indirect = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    {
        CgTupleEnumCase *c0 = &ed->cases[ed->ncases++];
        memset(c0, 0, sizeof(*c0));
        c0->name = "cons";
        c0->nfields = 2;
        c0->fields[0].kind = CG_GFIELD_INT;
        c0->fields[1].kind = CG_GFIELD_VALUE;
        c0->fields[1].ext_kind = CG_GEXT_SELF_ENUM;

        add_empty_case(ed, "empty");
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 8 && ed->stride == 8 && ed->align == 8, "IntList layout 8B/8S/8A");
    CHECK(ed->xi_count == 0x7FFFFFFEu, "IntList xi=0x7FFFFFFE (matches swiftc)");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit IntList indirect enum");
    CHECK(cg_emit_indirect_enum_ctor(mod, ed, 0, "_$s10Wave23DMod7IntListO8makeConsyACSi_ACtFZ"), "emit IntList.makeCons ctor");

    /* 4. Multi-case enum with [UInt8], [String], [String: String], [String: Int], String?, nested struct */
    memset(ed, 0, sizeof(*ed));
    ed->name = "MultiBox";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    {
        CgTupleEnumCase *c;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "bytes"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_VALUE; c->fields[0].ext_kind = CG_GEXT_ARRAY_UINT8;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "words"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_ARRAY_STRING;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "map"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_VALUE; c->fields[0].ext_kind = CG_GEXT_DICT_STR_STR;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "counts"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_VALUE; c->fields[0].ext_kind = CG_GEXT_DICT_STR_INT;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "optText"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_OPT_STRING;

        c = &ed->cases[ed->ncases++]; memset(c, 0, sizeof(*c));
        c->name = "meta"; c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_VALUE;
        c->fields[0].size = 24;
        c->fields[0].align = 8;
        c->fields[0].is_pod = false;
        c->fields[0].meta_sym = "_$s10Wave23DMod8PairMetaVN";
        c->fields[0].mn_sym = "_$s10Wave23DMod8PairMetaVMn";
        c->fields[0].eq_sym = "_$s10Wave23DMod8PairMetaVSQAASQ2eeoiySbx_xtFZTW";
        c->fields[0].hash_mc_sym = "_$s10Wave23DMod8PairMetaVSHAAMc";

        add_empty_case(ed, "empty");
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 25 && ed->stride == 32 && ed->align == 8, "MultiBox layout 25B/32S/8A");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit MultiBox enum");

    /* 5. Int raw-value Comparable enum: Priority */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Priority";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->is_comparable = true;
    ed->raw_kind = 1;
    add_empty_case(ed, "high"); ed->int_raw_values[0] = 100;
    add_empty_case(ed, "low");  ed->int_raw_values[1] = 1;
    add_empty_case(ed, "mid");  ed->int_raw_values[2] = 50;
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Priority Comparable Int raw-value enum");
    CHECK(cg_emit_enum_comparable(mod, ed), "Priority Comparable idempotent");
    CHECK(has_sym(mod, "_$s10Wave23DMod8PriorityOSLAAMc"), "Priority SLAAMc emitted");
    CHECK(has_sym(mod, "_$s10Wave23DMod8PriorityO1loiySbAC_ACtFZ"), "Priority < emitted");

    /* 6. String raw-value Comparable enum: Stage */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Stage";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->raw_kind = 2;
    add_empty_case(ed, "zulu");  ed->str_raw_values[0] = "zulu";
    add_empty_case(ed, "alpha"); ed->str_raw_values[1] = "alpha";
    add_empty_case(ed, "mike");  ed->str_raw_values[2] = "mike";
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Stage metadata");
    CHECK(cg_emit_enum_comparable(mod, ed), "emit Stage Comparable String raw-value enum");
    CHECK(has_sym(mod, "_$s10Wave23DMod5StageOSLAAMc"), "Stage SLAAMc emitted");

    /* 7. Expression upgrades (codegen_expr.c) */
    CHECK(cgx_emit_str_interp_ext(mod, "_$s10Wave23DMod12strInterpExtySSSi_SfSdSbSiSgSSSgtF"), "emit strInterpExt");
    CHECK(cgx_emit_str_describing(mod, "_$s10Wave23DMod13strDescribingySSxlF"), "emit strDescribing");
    CHECK(cgx_emit_ternary_int(mod, "_$s10Wave23DMod10ternaryIntySiSb_S2itF"), "emit ternaryInt");
    CHECK(cgx_emit_ternary_str(mod, "_$s10Wave23DMod10ternaryStrySSSb_S2StF"), "emit ternaryStr");
    CHECK(cgx_emit_ternary_str_owned(mod, "_$s10Wave23DMod15ternaryStrOwnedySSSb_SSnSSntF"), "emit ternaryStrOwned");
    CHECK(cgx_emit_ternary_str_lazy(mod, "_$s10Wave23DMod14ternaryStrLazyySSSb_SSyXESSyXEtF"), "emit ternaryStrLazy");
    CHECK(cgx_emit_opt_coalesce_int_lazy(mod, "_$s10Wave23DMod15coalesceIntLazyyS2iSg_SiyXEtF"), "emit coalesceIntLazy");
    CHECK(cgx_emit_opt_coalesce_str_lazy(mod, "_$s10Wave23DMod15coalesceStrLazyyS2SSg_SSyXEtF"), "emit coalesceStrLazy");
    CHECK(cgx_emit_opt_coalesce_generic_lazy(mod, "_$s10Wave23DMod19coalesceGenericLazyyxxSg_xyXEtlF"), "emit coalesceGenericLazy");
    CHECK(cgx_emit_range_ops(mod, "_$s10Wave23DMod8rangeOpsySb_S4btSi_S2itF"), "emit rangeOps");
    CHECK(cgx_emit_range_bounds(mod, "_$s10Wave23DMod11rangeBoundsySi_S2iSbtSi_SitF"), "emit rangeBounds");
    CHECK(cgx_emit_closed_range_contains(mod, "_$s10Wave23DMod19closedRangeContainsySbSi_S2itF"), "emit closedRangeContains");
    CHECK(cgx_emit_partial_range_from_contains(mod, "_$s10Wave23DMod19partialFromContainsySbSi_SitF"), "emit partialFromContains");
    CHECK(cgx_emit_partial_range_through_contains(mod, "_$s10Wave23DMod22partialThroughContainsySbSi_SitF"), "emit partialThroughContains");
    CHECK(cgx_emit_tuple_make_labeled(mod, "_$s10Wave23DMod10makeRecordySi2id_SS4nameSd5scoreSb6activetSi_SSSdSbtF"), "emit makeRecord");
    CHECK(cgx_emit_tuple_extract_name(mod, "_$s10Wave23DMod11extractNameySSSi2id_SS4nameSd5scoreSb6activet_tF"), "emit extractName");
    CHECK(cgx_emit_tuple_destructure_sum(mod, "_$s10Wave23DMod18destructureSummaryyS2i2id_SS4nameSd5scoreSb6activet_tF"), "emit destructureSummary");
    CHECK(cgx_emit_tuple_swap_strings(mod, "_$s10Wave23DMod12swapStrTupleySS5first_SS6secondtSSAC_SSADt_tF"), "emit swapStrTuple");

    /* Emit a tiny stub for PairMeta hash_wt_sym? No, PairMeta already emits ACSHAAWl via cg_emit_general_struct_metadata! */
    const char *obj_path = "/tmp/w23d_e2e/Wave23DMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave23DMod.o");

    free(ed);
    cg_mod_free(mod);
    free(mod);

    /* Swift interface describing Wave23DMod's exact public API. */
    const char *iface =
        "public struct PairMeta: Equatable, Hashable {\n"
        "    public var id: Int\n"
        "    public var tag: String\n"
        "    public init(id: Int, tag: String) { self.id = id; self.tag = tag }\n"
        "}\n"
        "public indirect enum Expr: Equatable, Hashable {\n"
        "    case lit(Int)\n"
        "    case add(Expr, Expr)\n"
        "    public static func makeLit(_ n: Int) -> Expr { fatalError() }\n"
        "    public static func makeAdd(_ a: Expr, _ b: Expr) -> Expr { fatalError() }\n"
        "}\n"
        "public indirect enum IntList: Equatable, Hashable {\n"
        "    case cons(Int, IntList)\n"
        "    case empty\n"
        "    public static func makeCons(_ h: Int, _ t: IntList) -> IntList { fatalError() }\n"
        "}\n"
        "public enum MultiBox: Equatable, Hashable {\n"
        "    case bytes([UInt8])\n"
        "    case words([String])\n"
        "    case map([String: String])\n"
        "    case counts([String: Int])\n"
        "    case optText(String?)\n"
        "    case meta(PairMeta)\n"
        "    case empty\n"
        "}\n"
        "public enum Priority: Equatable, Hashable, Comparable {\n"
        "    case high\n"
        "    case low\n"
        "    case mid\n"
        "    public static func < (lhs: Priority, rhs: Priority) -> Bool { fatalError() }\n"
        "}\n"
        "public enum Stage: Equatable, Hashable, Comparable {\n"
        "    case zulu\n"
        "    case alpha\n"
        "    case mike\n"
        "    public static func < (lhs: Stage, rhs: Stage) -> Bool { fatalError() }\n"
        "}\n"
        "public func strInterpExt(_ n: Int, _ f: Float, _ d: Double, _ b: Bool, _ oi: Int?, _ os: String?) -> String { fatalError() }\n"
        "public func strDescribing<T>(_ x: T) -> String { fatalError() }\n"
        "public func ternaryInt(_ cond: Bool, _ a: Int, _ b: Int) -> Int { fatalError() }\n"
        "public func ternaryStr(_ cond: Bool, _ a: String, _ b: String) -> String { fatalError() }\n"
        "public func ternaryStrOwned(_ cond: Bool, _ a: __owned String, _ b: __owned String) -> String { fatalError() }\n"
        "public func ternaryStrLazy(_ cond: Bool, _ onTrue: () -> String, _ onFalse: () -> String) -> String { fatalError() }\n"
        "public func coalesceIntLazy(_ opt: Int?, _ rhs: () -> Int) -> Int { fatalError() }\n"
        "public func coalesceStrLazy(_ opt: String?, _ rhs: () -> String) -> String { fatalError() }\n"
        "public func coalesceGenericLazy<T>(_ opt: T?, _ rhs: () -> T) -> T { fatalError() }\n"
        "public func rangeOps(_ a: Int, _ b: Int, _ x: Int) -> (Bool, Bool, Bool, Bool, Bool) { fatalError() }\n"
        "public func rangeBounds(_ a: Int, _ b: Int) -> (Int, Int, Int, Bool) { fatalError() }\n"
        "public func closedRangeContains(_ a: Int, _ b: Int, _ x: Int) -> Bool { fatalError() }\n"
        "public func partialFromContains(_ a: Int, _ x: Int) -> Bool { fatalError() }\n"
        "public func partialThroughContains(_ b: Int, _ x: Int) -> Bool { fatalError() }\n"
        "public func makeRecord(_ id: Int, _ name: String, _ score: Double, _ active: Bool) -> (id: Int, name: String, score: Double, active: Bool) { fatalError() }\n"
        "public func extractName(_ rec: (id: Int, name: String, score: Double, active: Bool)) -> String { fatalError() }\n"
        "public func destructureSummary(_ rec: (id: Int, name: String, score: Double, active: Bool)) -> Int { fatalError() }\n"
        "public func swapStrTuple(_ p: (first: String, second: String)) -> (first: String, second: String) { fatalError() }\n";
    write_file("/tmp/w23d_e2e/iface.swift", iface);

    const char *caller =
        "import Wave23DMod\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "func genEq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "func genLt<T: Comparable>(_ a: T, _ b: T) -> Bool { return a < b }\n"
        "func evalExpr(_ e: Expr) -> Int {\n"
        "    switch e {\n"
        "    case .lit(let n): return n\n"
        "    case .add(let a, let b): return evalExpr(a) + evalExpr(b)\n"
        "    }\n"
        "}\n"
        "func sumList(_ l: IntList) -> Int {\n"
        "    switch l {\n"
        "    case .empty: return 0\n"
        "    case .cons(let h, let t): return h + sumList(t)\n"
        "    }\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    // 1. Recursive indirect enum Expr (binary tree via swift_allocBox/swift_projectBox)\n"
        "    let e1 = Expr.makeAdd(Expr.makeLit(10), Expr.makeAdd(Expr.makeLit(20), Expr.makeLit(12)))\n"
        "    let e2 = Expr.makeAdd(Expr.makeLit(10), Expr.makeAdd(Expr.makeLit(20), Expr.makeLit(12)))\n"
        "    let e3 = Expr.makeAdd(Expr.makeLit(10), Expr.makeLit(32))\n"
        "    check(evalExpr(e1) == 42, \"Expr eval == 42\")\n"
        "    check(e1 == e2 && genEq(e1, e2), \"Expr deep ==\")\n"
        "    check(e1 != e3, \"Expr deep !=\")\n"
        "    check(e1.hashValue == e2.hashValue, \"Expr hashValue\")\n"
        "    let exprSet: Set<Expr> = [e1, e2, e3]\n"
        "    check(exprSet.count == 2 && exprSet.contains(e3), \"Expr Set\")\n"
        "    let exprDict: [Expr: Int] = [e1: 42, e3: 99]\n"
        "    check(exprDict[e2] == 42 && exprDict[e3] == 99, \"Expr Dict\")\n"
        "\n"
        "    // 2. Recursive indirect enum IntList (linked list)\n"
        "    let l1 = IntList.makeCons(1, IntList.makeCons(2, IntList.makeCons(3, .empty)))\n"
        "    let l2 = IntList.makeCons(1, IntList.makeCons(2, IntList.makeCons(3, .empty)))\n"
        "    let l3 = IntList.makeCons(1, IntList.makeCons(9, .empty))\n"
        "    check(sumList(l1) == 6, \"IntList sum == 6\")\n"
        "    check(l1 == l2 && genEq(l1, l2), \"IntList ==\")\n"
        "    check(l1 != l3 && l1 != .empty, \"IntList !=\")\n"
        "    let listSet: Set<IntList> = [l1, l2, l3, .empty]\n"
        "    check(listSet.count == 3, \"IntList Set\")\n"
        "\n"
        "    // 3. MultiBox ([UInt8], [String], [String: String], [String: Int], String?, PairMeta)\n"
        "    let longA = String(repeating: \"route-\", count: 6)\n"
        "    let longB = String(repeating: \"route-\", count: 6)\n"
        "    let mbBytes1: MultiBox = .bytes([1, 2, 3, 255])\n"
        "    let mbBytes2: MultiBox = .bytes([1, 2, 3, 255])\n"
        "    let mbBytes3: MultiBox = .bytes([1, 2, 4])\n"
        "    check(mbBytes1 == mbBytes2 && mbBytes1 != mbBytes3, \"MultiBox [UInt8] ==/!=\")\n"
        "    let mbWords1: MultiBox = .words([longA, \"end\"])\n"
        "    let mbWords2: MultiBox = .words([longB, \"end\"])\n"
        "    check(mbWords1 == mbWords2, \"MultiBox [String] ==\")\n"
        "    let mbMap1: MultiBox = .map([\"k\": longA, \"x\": \"y\"])\n"
        "    let mbMap2: MultiBox = .map([\"x\": \"y\", \"k\": longB])\n"
        "    check(mbMap1 == mbMap2, \"MultiBox [String: String] ==\")\n"
        "    let mbCnt1: MultiBox = .counts([longA: 7, \"b\": 2])\n"
        "    let mbCnt2: MultiBox = .counts([\"b\": 2, longB: 7])\n"
        "    check(mbCnt1 == mbCnt2, \"MultiBox [String: Int] ==\")\n"
        "    let mbOpt1: MultiBox = .optText(longA)\n"
        "    let mbOpt2: MultiBox = .optText(longB)\n"
        "    let mbOptNil: MultiBox = .optText(nil)\n"
        "    check(mbOpt1 == mbOpt2 && mbOpt1 != mbOptNil && mbOptNil != .empty, \"MultiBox String? ==/!=\")\n"
        "    let mbMeta1: MultiBox = .meta(PairMeta(id: 9, tag: longA))\n"
        "    let mbMeta2: MultiBox = .meta(PairMeta(id: 9, tag: longB))\n"
        "    let mbMeta3: MultiBox = .meta(PairMeta(id: 10, tag: longA))\n"
        "    check(mbMeta1 == mbMeta2 && mbMeta1 != mbMeta3, \"MultiBox nested struct ==/!=\")\n"
        "    let mbSet: Set<MultiBox> = [mbBytes1, mbBytes2, mbWords1, mbWords2, mbMap1, mbMap2, mbCnt1, mbCnt2, mbOpt1, mbOpt2, mbOptNil, mbMeta1, mbMeta2, .empty]\n"
        "    check(mbSet.count == 8, \"MultiBox Set count=\\(mbSet.count)\")\n"
        "\n"
        "    // 4. Comparable Int & String raw-value enums\n"
        "    check(Priority.low < Priority.mid && Priority.mid < Priority.high, \"Priority <\")\n"
        "    check(genLt(Priority.low, Priority.high), \"Priority generic <\")\n"
        "    check(Priority.high >= Priority.mid && Priority.low <= Priority.low && Priority.high > Priority.low, \"Priority <= >= >\")\n"
        "    let psorted: [Priority] = [.high, .low, .mid].sorted()\n"
        "    check(psorted == [.low, .mid, .high], \"Priority sorted()\")\n"
        "    check(Stage.alpha < Stage.mike && Stage.mike < Stage.zulu, \"Stage <\")\n"
        "    let ssorted: [Stage] = [.zulu, .mike, .alpha].sorted()\n"
        "    check(ssorted == [.alpha, .mike, .zulu], \"Stage sorted()\")\n"
        "\n"
        "    // 5. Extended string interpolation & String(describing:)\n"
        "    let f: Float = 1.5\n"
        "    let d: Double = 2.25\n"
        "    let got1 = strInterpExt(42, f, d, true, 7, longA)\n"
        "    let exp1 = \"42|\\(f)|\\(d)|true|\\(String(describing: Int?(7)))|\\(String(describing: String?(longA)))\"\n"
        "    check(got1 == exp1, \"strInterpExt some mismatch: \\(got1) vs \\(exp1)\")\n"
        "    let got2 = strInterpExt(-5, f, d, false, nil, nil)\n"
        "    let exp2 = \"-5|\\(f)|\\(d)|false|\\(String(describing: Int?(nil)))|\\(String(describing: String?(nil)))\"\n"
        "    check(got2 == exp2, \"strInterpExt nil mismatch: \\(got2) vs \\(exp2)\")\n"
        "    check(strDescribing(123) == \"123\", \"strDescribing Int\")\n"
        "    check(strDescribing(Int?(nil)) == \"nil\", \"strDescribing Optional nil\")\n"
        "\n"
        "    // 6. Ternary ? : (POD, @guaranteed String, __owned String, short-circuit lazy)\n"
        "    check(ternaryInt(true, 11, 22) == 11 && ternaryInt(false, 11, 22) == 22, \"ternaryInt\")\n"
        "    check(ternaryStr(true, longA, \"other\") == longA, \"ternaryStr true\")\n"
        "    check(ternaryStr(false, longA, longB + \"!\") == longB + \"!\", \"ternaryStr false\")\n"
        "    check(ternaryStrOwned(true, String(longA), String(repeating: \"z\", count: 32)) == longA, \"ternaryStrOwned true\")\n"
        "    check(ternaryStrOwned(false, String(repeating: \"z\", count: 32), String(longA)) == longA, \"ternaryStrOwned false\")\n"
        "    var tCalls = 0\n"
        "    let tl1 = ternaryStrLazy(true, { tCalls += 1; return longA }, { tCalls += 100; return \"bad\" })\n"
        "    check(tl1 == longA && tCalls == 1, \"ternaryStrLazy short-circuit true\")\n"
        "    let tl2 = ternaryStrLazy(false, { tCalls += 100; return \"bad\" }, { tCalls += 2; return longB })\n"
        "    check(tl2 == longB && tCalls == 3, \"ternaryStrLazy short-circuit false\")\n"
        "\n"
        "    // 7. Short-circuit lazy nil-coalescing ??\n"
        "    var cCalls = 0\n"
        "    check(coalesceIntLazy(99) { cCalls += 1; return -1 } == 99 && cCalls == 0, \"coalesceIntLazy some no-eval\")\n"
        "    check(coalesceIntLazy(nil) { cCalls += 1; return 55 } == 55 && cCalls == 1, \"coalesceIntLazy nil eval\")\n"
        "    check(coalesceStrLazy(longA) { cCalls += 1; return \"bad\" } == longA && cCalls == 1, \"coalesceStrLazy some no-eval\")\n"
        "    check(coalesceStrLazy(nil) { cCalls += 1; return longB } == longB && cCalls == 2, \"coalesceStrLazy nil eval\")\n"
        "    check(coalesceGenericLazy(Optional(longA)) { cCalls += 1; return \"bad\" } == longA && cCalls == 2, \"coalesceGenericLazy some\")\n"
        "    check(coalesceGenericLazy(Optional<String>.none) { cCalls += 1; return longB } == longB && cCalls == 3, \"coalesceGenericLazy nil\")\n"
        "\n"
        "    // 8. Ranges (..<, ..., a..., ...b, ..<b)\n"
        "    let rA = rangeOps(2, 5, 2)\n"
        "    check(rA == (true, true, true, true, true), \"rangeOps at lowerBound\")\n"
        "    let rB = rangeOps(2, 5, 5)\n"
        "    check(rB == (false, true, true, true, false), \"rangeOps at upperBound\")\n"
        "    let rC = rangeOps(2, 5, 1)\n"
        "    check(rC == (false, false, false, true, true), \"rangeOps below lowerBound\")\n"
        "    let rD = rangeOps(2, 5, 6)\n"
        "    check(rD == (false, false, true, false, false), \"rangeOps above upperBound\")\n"
        "    check(rangeBounds(3, 8) == (3, 8, 5, false), \"rangeBounds non-empty\")\n"
        "    check(rangeBounds(4, 4) == (4, 4, 0, true), \"rangeBounds empty\")\n"
        "    check(closedRangeContains(2, 5, 5) && !closedRangeContains(2, 5, 6), \"closedRangeContains\")\n"
        "    check(partialFromContains(10, 10) && !partialFromContains(10, 9), \"partialFromContains\")\n"
        "    check(partialThroughContains(10, 10) && !partialThroughContains(10, 11), \"partialThroughContains\")\n"
        "\n"
        "    // 9. Labeled tuples & destructuring\n"
        "    let rec = makeRecord(10, longA, 3.75, true)\n"
        "    check(rec.id == 10 && rec.name == longA && rec.score == 3.75 && rec.active, \"makeRecord labeled\")\n"
        "    check(extractName(rec) == longA, \"extractName\")\n"
        "    check(destructureSummary(rec) == 10 + longA.count + 3 + 1, \"destructureSummary\")\n"
        "    let sw = swapStrTuple((first: longA, second: longB + \"-2\"))\n"
        "    check(sw.first == longB + \"-2\" && sw.second == longA, \"swapStrTuple\")\n"
        "\n"
        "    // 10. ARC stress loop (0 leaks expected)\n"
        "    var acc = 0\n"
        "    for i in 0..<200 {\n"
        "        let s = \"stress-\\(i)-payload-bytes-over-15\"\n"
        "        let tree = Expr.makeAdd(Expr.makeLit(i), Expr.makeLit(i + 1))\n"
        "        let lst = IntList.makeCons(i, IntList.makeCons(i + 1, .empty))\n"
        "        let mb: MultiBox = .meta(PairMeta(id: i, tag: s))\n"
        "        if evalExpr(tree) == 2 * i + 1 && sumList(lst) == 2 * i + 1 && mb == .meta(PairMeta(id: i, tag: String(s))) {\n"
        "            acc += 1\n"
        "        }\n"
        "        let r = makeRecord(i, s, 1.5, i % 2 == 0)\n"
        "        let _ = extractName(r)\n"
        "        let _ = ternaryStrOwned(i % 2 == 0, String(s), s + \"-alt\")\n"
        "        let _ = strInterpExt(i, 1.5, 2.5, i % 2 == 0, i, s)\n"
        "    }\n"
        "    check(acc == 200, \"ARC stress acc=\\(acc)\")\n"
        "    print(\"SWIFT_ALL_OK\")\n"
        "}\n"
        "\n"
        "runTests()\n";
    write_file("/tmp/w23d_e2e/caller.swift", caller);

    printf("=== Wave-23D Swift 6.4.4 Integration ===\n");
    char out[8192];
    int rc;

    rc = run_capture("swiftc -parse-as-library -emit-module -module-name Wave23DMod "
                     "-o /tmp/w23d_e2e/Wave23DMod.swiftmodule /tmp/w23d_e2e/iface.swift 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -emit-module Wave23DMod.swiftmodule");

    rc = run_capture("swiftc -I /tmp/w23d_e2e -c /tmp/w23d_e2e/caller.swift "
                     "-o /tmp/w23d_e2e/caller.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -c caller.swift");

    rc = run_capture("swiftc -o /tmp/w23d_e2e/test_bin /tmp/w23d_e2e/caller.o "
                     "/tmp/w23d_e2e/Wave23DMod.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link caller.o + Wave23DMod.o");

    rc = run_capture("perl -e 'alarm 5; exec @ARGV' /tmp/w23d_e2e/test_bin 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_ALL_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_ALL_OK") != NULL, "Swift runtime test_bin succeeded");

    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w23d_e2e/test_bin 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave23d: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
