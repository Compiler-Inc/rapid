/*
 * test_wave26d.c — End-to-end Swift 6.4.4 verification for Wave-26D codegen_expr.{h,c}:
 *   1. True closure capture-list snapshot vs mutable box reference lowering
 *      (Int, String, Tracked class, live closure tuple, exact capture_list_snapshot_versus_reference
 *      parity, and mixed snapshot + by-ref factory).
 *   2. ~Copyable ownership tracker & Swift 6.4.4 ABI emitters (borrowing, consuming,
 *      consume x operator forwarding, conditional drop-flag deinit, passthrough, local
 *      lifecycle, implicit copy rejection, double-consume rejection, exact-once deinit).
 *   3. Multi-statement escaping closures (accum loop + local Strings with early guard return)
 *      and chained optional assignment (obj?.field = val, lazy short-circuit RHS, 2-hop/3-hop,
 *      compound +=).
 *   4. Verified live vs xcrun swiftc 6.4.4 (-Onone AND -O) + leaks -atExit (0 bytes).
 */
#include "../src/codegen_abi.h"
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
    return WIFEXITED(st) ? WEXITSTATUS(st) : (128 + WTERMSIG(st));
}

static bool has_sym(const CgModule *mod, const char *name) {
    int idx = me_find_sym(&mod->me, name);
    return idx >= 0 && mod->me.syms[idx].sec_idx >= 0;
}

static void test_nc_ownership_tracker(void) {
    printf("=== Wave-26D ~Copyable Ownership Tracker ===\n");
    CgxNcScope sc;
    char err[128] = {0};

    cgx_nc_scope_init(&sc);
    CHECK(cgx_nc_declare(&sc, "tok", -32, 24, false, "_dummy_deinit", err, sizeof(err)),
          "declare ~Copyable local 'tok'");
    CHECK(!cgx_nc_declare(&sc, "tok", -64, 24, false, "_dummy_deinit", err, sizeof(err)),
          "reject duplicate binding 'tok'");

    /* Implicit copy must ALWAYS be rejected */
    err[0] = 0;
    CHECK(!cgx_nc_try_copy(&sc, "tok", err, sizeof(err)) && strstr(err, "copy") != NULL,
          "reject implicit copy of ~Copyable value");
    CHECK(sc.vars[0].copy_attempts == 1, "record copy_attempts == 1");

    /* Borrowing prevents consume until end_borrow */
    CHECK(cgx_nc_borrow(&sc, "tok", err, sizeof(err)), "borrow 'tok'");
    err[0] = 0;
    CHECK(!cgx_nc_consume(&sc, "tok", err, sizeof(err)) && strstr(err, "borrowed") != NULL,
          "reject consume while actively borrowed");
    CHECK(cgx_nc_end_borrow(&sc, "tok", err, sizeof(err)), "end_borrow 'tok'");

    /* Consume succeeds once, second consume rejected */
    CHECK(cgx_nc_consume(&sc, "tok", err, sizeof(err)), "consume 'tok' succeeds");
    err[0] = 0;
    CHECK(!cgx_nc_consume(&sc, "tok", err, sizeof(err)) && strstr(err, "more than once") != NULL,
          "reject double-consume of 'tok'");
    err[0] = 0;
    CHECK(!cgx_nc_borrow(&sc, "tok", err, sizeof(err)) && strstr(err, "consume") != NULL,
          "reject borrow after consume");

    /* Exit emits 0 deinits for consumed 'tok' */
    CHECK(cgx_nc_scope_emit_exit(&sc, NULL, 0) == 0, "scope exit skips consumed 'tok' (0 deinits)");
    CHECK(sc.vars[0].deinit_emit_count == 0, "consumed 'tok' deinit_emit_count == 0");

    /* Live var gets deinit once on exit */
    CHECK(cgx_nc_declare(&sc, "live_tok", -64, 24, false, "_dummy_deinit", err, sizeof(err)),
          "declare 'live_tok'");
    CHECK(cgx_nc_scope_emit_exit(&sc, NULL, 0) == 1, "scope exit emits deinit for 'live_tok'");
    CHECK(sc.vars[1].deinit_emit_count == 1, "'live_tok' deinit_emit_count == 1");
    CHECK(cgx_nc_scope_emit_exit(&sc, NULL, 0) == 0, "second exit emits 0 deinits");

    /* Reassign after consume transitions back to LIVE without double deinit */
    CHECK(cgx_nc_reassign(&sc, "tok", NULL, 0, err, sizeof(err)), "reassign consumed 'tok'");
    CHECK(sc.vars[0].state == CGX_OWN_LIVE, "reassigned 'tok' is LIVE");
    CHECK(cgx_nc_scope_emit_exit(&sc, NULL, 0) == 1, "exit destroys reassigned 'tok' once");
}

int main(void) {
    test_nc_ownership_tracker();

    const char *work_dir = "/tmp/w26d_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    if (!mod) {
        fprintf(stderr, "OOM\n");
        return 1;
    }
    cg_mod_init(mod, "Wave26DMod");

    printf("=== Wave-26D Unit & Codegen Checks ===\n");

    /* Capture-list layout mixing snapshot copies and mutable box references */
    CgxCapListItem items[4];
    memset(items, 0, sizeof(items));
    items[0].kind = CGX_CAP_INT;    items[0].mode = CGX_CAP_MODE_SNAPSHOT_COPY;
    items[1].kind = CGX_CAP_STRING; items[1].mode = CGX_CAP_MODE_SNAPSHOT_COPY;
    items[2].kind = CGX_CAP_INT;    items[2].mode = CGX_CAP_MODE_BY_REF_BOX;
    items[3].kind = CGX_CAP_CLASS;  items[3].mode = CGX_CAP_MODE_SNAPSHOT_WEAK;
    uint32_t align = 0;
    uint32_t sz = cgx_caplist_compute_layout(items, 4, &align);
    CHECK(align == 8 && items[0].offset == 16 && items[1].offset == 24 &&
          items[2].offset == 40 && items[3].offset == 48 && sz == 56,
          "mixed capture-list layout (56B, 8A)");

    CgxCaptureEx ex[4];
    int nex = cgx_caplist_to_capture_ex(items, 4, ex, 4);
    CHECK(nex == 4 && ex[0].kind == CGX_CAP_INT && ex[1].kind == CGX_CAP_STRING &&
          ex[2].kind == CGX_CAP_MUTABLE_BOX && ex[2].is_mutable &&
          ex[3].kind == CGX_CAP_WEAK_CLASS,
          "caplist_to_capture_ex maps snapshot/ref/weak accurately");

    /* Goal 1: Capture-list snapshot vs reference */
    CHECK(cgx_emit_capture_snapshot_vs_ref_int(mod,
            "_$s10Wave26DMod14capSnapRefIntySi_SitSi_SitF"),
          "emit capSnapRefInt");
    CHECK(cgx_emit_capture_snapshot_vs_ref_str(mod,
            "_$s10Wave26DMod14capSnapRefStrySS_SStSS_SStF"),
          "emit capSnapRefStr");
    CHECK(cgx_emit_capture_snapshot_vs_ref_class(mod,
            "_$s10Wave26DMod16capSnapRefClassySi_Sit0A5DHost7TrackedC_ADtF",
            "_$s11Wave26DHost7TrackedCN", 16),
          "emit capSnapRefClass");
    CHECK(cgx_emit_capture_snapshot_vs_ref_pair_closures(mod,
            "_$s10Wave26DMod18capSnapRefClosuresySiyc7byValue_Siyc0D3RefySic3settSiF"),
          "emit capSnapRefClosures");
    CHECK(cgx_emit_capture_snapshot_vs_ref_demo_str(mod,
            "_$s10Wave26DMod18capSnapRefDemoStrySS_SStSi_SitF"),
          "emit capSnapRefDemoStr (capture_list_snapshot_versus_reference)");
    CHECK(cgx_emit_capture_list_mixed_factory(mod,
            "_$s10Wave26DMod12capListMixedyS2ic4eval_ySic4setCtSi_SSSitF"),
          "emit capListMixed");

    /* Goal 2: ~Copyable expressions */
    CHECK(cgx_emit_nc_borrow_id(mod,
            "_$s10Wave26DMod10ncBorrowIdySi0A5DHost7NcTokenVF"),
          "emit ncBorrowId");
    CHECK(cgx_emit_nc_borrow_tag_count(mod,
            "_$s10Wave26DMod16ncBorrowTagCountySi0A5DHost7NcTokenVF"),
          "emit ncBorrowTagCount");
    CHECK(cgx_emit_nc_consume_and_deinit(mod,
            "_$s10Wave26DMod17ncConsumeAndDeintySi0A5DHost7NcTokenVnF",
            "_$s11Wave26DHost7NcTokenVfD"),
          "emit ncConsumeAndDeinit");
    CHECK(cgx_emit_nc_consume_op_forward(mod,
            "_$s10Wave26DMod18ncConsumeOpForwardySi0A5DHost7NcTokenVnF",
            "_$s11Wave26DHost13hostTakeTokenySiAA02NcE0VnF"),
          "emit ncConsumeOpForward");
    CHECK(cgx_emit_nc_branch_consume(mod,
            "_$s10Wave26DMod15ncBranchConsumeySi0A5DHost7NcTokenVn_SbtF",
            "_$s11Wave26DHost13hostTakeTokenySiAA02NcE0VnF",
            "_$s11Wave26DHost7NcTokenVfD"),
          "emit ncBranchConsume (drop-flag)");
    CHECK(cgx_emit_nc_passthrough(mod,
            "_$s10Wave26DMod13ncPassthroughy0A5DHost7NcTokenVADnF"),
          "emit ncPassthrough");
    CHECK(cgx_emit_nc_local_lifecycle(mod,
            "_$s10Wave26DMod16ncLocalLifecycleyS2i_SStF",
            "_$s11Wave26DHost7NcTokenV2id3tagACSi_SStcfC",
            "_$s11Wave26DHost7NcTokenVfD"),
          "emit ncLocalLifecycle");

    /* Goal 3: Multi-statement closures & chained optional assignment */
    CHECK(cgx_emit_multi_stmt_closure_accum(mod,
            "_$s10Wave26DMod14multiStmtAccumyS2icSi_S2itF"),
          "emit multiStmtAccum");
    CHECK(cgx_emit_multi_stmt_closure_locals(mod,
            "_$s10Wave26DMod15multiStmtLocalsySiScSS_SitF"),
          "emit multiStmtLocals");
    CHECK(cgx_emit_opt_assign_field_int(mod,
            "_$s10Wave26DMod12optAssignIntySb0A5DHost9ChainNodeCSg_SitF", 24),
          "emit optAssignInt");
    CHECK(cgx_emit_opt_assign_field_int_lazy(mod,
            "_$s10Wave26DMod16optAssignIntLazyySb0A5DHost9ChainNodeCSg_SiyXEtF", 24),
          "emit optAssignIntLazy");
    CHECK(cgx_emit_opt_assign_field_str_lazy(mod,
            "_$s10Wave26DMod16optAssignStrLazyySb0A5DHost9ChainNodeCSg_SSyXEtF", 32),
          "emit optAssignStrLazy");
    CHECK(cgx_emit_opt_assign_chain2_int_lazy(mod,
            "_$s10Wave26DMod18optAssignNode2LazyySb0A5DHost9ChainNodeCSg_SiyXEtF", 16, 24),
          "emit optAssignNode2Lazy");
    CHECK(cgx_emit_opt_assign_chain3_str_lazy(mod,
            "_$s10Wave26DMod18optAssignNode3LazyySb0A5DHost9ChainNodeCSg_SSyXEtF", 16, 32),
          "emit optAssignNode3Lazy");
    CHECK(cgx_emit_opt_assign_chain2_add(mod,
            "_$s10Wave26DMod17optAssignNode2AddySb0A5DHost9ChainNodeCSg_SitF", 16, 24),
          "emit optAssignNode2Add");

    /* Verify __swift5_capture descriptors were emitted */
    CHECK(has_sym(mod, "l_capture_desc_ex.caplist_demo_str_snap"),
          "swift5_capture descriptor for capture_list_snapshot_versus_reference");
    CHECK(has_sym(mod, "l_capture_desc_ex.caplist_mixed"),
          "swift5_capture descriptor for mixed snapshot/ref closure");

    const char *obj_path = "/tmp/w26d_e2e/Wave26DMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave26DMod.o");

    cg_mod_free(mod);
    free(mod);

    /* Host Swift module defining Tracked, ChainNode, and ~Copyable NcToken */
    const char *host_src =
        "public final class Tracked {\n"
        "    public var value: Int\n"
        "    public static var deinitCount: Int = 0\n"
        "    public init(_ value: Int) { self.value = value }\n"
        "    deinit { Tracked.deinitCount += 1 }\n"
        "}\n"
        "public final class ChainNode {\n"
        "    public var next: ChainNode?\n"
        "    public var value: Int\n"
        "    public var label: String\n"
        "    public init(value: Int, label: String, next: ChainNode? = nil) {\n"
        "        self.next = next; self.value = value; self.label = label\n"
        "    }\n"
        "}\n"
        "public struct NcToken: ~Copyable {\n"
        "    public var id: Int\n"
        "    public var tag: String\n"
        "    public static var deinitCount: Int = 0\n"
        "    public static var lastId: Int = -1\n"
        "    public init(id: Int, tag: String) { self.id = id; self.tag = tag }\n"
        "    deinit {\n"
        "        NcToken.deinitCount += 1\n"
        "        NcToken.lastId = id\n"
        "    }\n"
        "}\n"
        "public func hostTakeToken(_ t: consuming NcToken) -> Int { t.id * 3 + t.tag.count }\n";
    write_file("/tmp/w26d_e2e/host.swift", host_src);

    const char *caller_src =
        "import Wave26DHost\n"
        "\n"
        "@_silgen_name(\"$s10Wave26DMod14capSnapRefIntySi_SitSi_SitF\")\n"
        "func capSnapRefInt(_ initial: Int, _ updated: Int) -> (Int, Int)\n"
        "@_silgen_name(\"$s10Wave26DMod14capSnapRefStrySS_SStSS_SStF\")\n"
        "func capSnapRefStr(_ initial: String, _ updated: String) -> (String, String)\n"
        "@_silgen_name(\"$s10Wave26DMod16capSnapRefClassySi_Sit0A5DHost7TrackedC_ADtF\")\n"
        "func capSnapRefClass(_ first: Tracked, _ second: Tracked) -> (Int, Int)\n"
        "@_silgen_name(\"$s10Wave26DMod18capSnapRefClosuresySiyc7byValue_Siyc0D3RefySic3settSiF\")\n"
        "func capSnapRefClosures(_ initial: Int) -> (byValue: () -> Int, byRef: () -> Int, set: (Int) -> Void)\n"
        "@_silgen_name(\"$s10Wave26DMod18capSnapRefDemoStrySS_SStSi_SitF\")\n"
        "func capSnapRefDemoStr(_ initial: Int, _ updated: Int) -> (String, String)\n"
        "@_silgen_name(\"$s10Wave26DMod12capListMixedyS2ic4eval_ySic4setCtSi_SSSitF\")\n"
        "func capListMixed(_ a: Int, _ b: String, _ c: Int) -> (eval: (Int) -> Int, setC: (Int) -> Void)\n"
        "\n"
        "@_silgen_name(\"$s10Wave26DMod10ncBorrowIdySi0A5DHost7NcTokenVF\")\n"
        "func ncBorrowId(_ tok: borrowing NcToken) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod16ncBorrowTagCountySi0A5DHost7NcTokenVF\")\n"
        "func ncBorrowTagCount(_ tok: borrowing NcToken) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod17ncConsumeAndDeintySi0A5DHost7NcTokenVnF\")\n"
        "func ncConsumeAndDeinit(_ tok: consuming NcToken) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod18ncConsumeOpForwardySi0A5DHost7NcTokenVnF\")\n"
        "func ncConsumeOpForward(_ tok: consuming NcToken) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod15ncBranchConsumeySi0A5DHost7NcTokenVn_SbtF\")\n"
        "func ncBranchConsume(_ tok: consuming NcToken, _ doConsume: Bool) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod13ncPassthroughy0A5DHost7NcTokenVADnF\")\n"
        "func ncPassthrough(_ tok: consuming NcToken) -> NcToken\n"
        "@_silgen_name(\"$s10Wave26DMod16ncLocalLifecycleyS2i_SStF\")\n"
        "func ncLocalLifecycle(_ id: Int, _ tag: String) -> Int\n"
        "\n"
        "@_silgen_name(\"$s10Wave26DMod14multiStmtAccumyS2icSi_S2itF\")\n"
        "func multiStmtAccum(_ base: Int, _ step: Int, _ limit: Int) -> (Int) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod15multiStmtLocalsySiScSS_SitF\")\n"
        "func multiStmtLocals(_ prefix: String, _ threshold: Int) -> (String) -> Int\n"
        "@_silgen_name(\"$s10Wave26DMod12optAssignIntySb0A5DHost9ChainNodeCSg_SitF\")\n"
        "func optAssignInt(_ obj: ChainNode?, _ val: Int) -> Bool\n"
        "@_silgen_name(\"$s10Wave26DMod16optAssignIntLazyySb0A5DHost9ChainNodeCSg_SiyXEtF\")\n"
        "func optAssignIntLazy(_ obj: ChainNode?, _ rhs: () -> Int) -> Bool\n"
        "@_silgen_name(\"$s10Wave26DMod16optAssignStrLazyySb0A5DHost9ChainNodeCSg_SSyXEtF\")\n"
        "func optAssignStrLazy(_ obj: ChainNode?, _ rhs: () -> String) -> Bool\n"
        "@_silgen_name(\"$s10Wave26DMod18optAssignNode2LazyySb0A5DHost9ChainNodeCSg_SiyXEtF\")\n"
        "func optAssignNode2Lazy(_ root: ChainNode?, _ rhs: () -> Int) -> Bool\n"
        "@_silgen_name(\"$s10Wave26DMod18optAssignNode3LazyySb0A5DHost9ChainNodeCSg_SSyXEtF\")\n"
        "func optAssignNode3Lazy(_ root: ChainNode?, _ rhs: () -> String) -> Bool\n"
        "@_silgen_name(\"$s10Wave26DMod17optAssignNode2AddySb0A5DHost9ChainNodeCSg_SitF\")\n"
        "func optAssignNode2Add(_ root: ChainNode?, _ delta: Int) -> Bool\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "\n"
        "// Reference Swift 6.4.4 implementation of capture_list_snapshot_versus_reference\n"
        "func swiftRefDemo(_ initial: Int, _ updated: Int) -> (String, String) {\n"
        "    var number = initial\n"
        "    let byValue = { [number] in \"\\(number)\" }\n"
        "    let byRef = { \"\\(number)\" }\n"
        "    number = updated\n"
        "    return (byValue(), byRef())\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    let longA = String(repeating: \"alpha-\", count: 4) // 24B heap\n"
        "    let longB = String(repeating: \"bravo-\", count: 5) // 30B heap\n"
        "\n"
        "    // 1. Capture-list snapshot vs reference parity\n"
        "    let ri1 = capSnapRefInt(1, 2)\n"
        "    check(ri1.0 == 1 && ri1.1 == 2, \"capSnapRefInt(1,2)\")\n"
        "    let ri2 = capSnapRefInt(100, -50)\n"
        "    check(ri2.0 == 100 && ri2.1 == -50, \"capSnapRefInt(100,-50)\")\n"
        "\n"
        "    let rs = capSnapRefStr(longA, longB)\n"
        "    check(rs.0 == longA && rs.1 == longB, \"capSnapRefStr heap strings\")\n"
        "\n"
        "    Tracked.deinitCount = 0\n"
        "    do {\n"
        "        let a = Tracked(10)\n"
        "        let b = Tracked(99)\n"
        "        let rc = capSnapRefClass(a, b)\n"
        "        check(rc.0 == 10 && rc.1 == 99, \"capSnapRefClass keeps snapshot a, reads updated b\")\n"
        "    }\n"
        "    check(Tracked.deinitCount == 2, \"capSnapRefClass releases both Tracked once (\\(Tracked.deinitCount))\")\n"
        "\n"
        "    let pair = capSnapRefClosures(10)\n"
        "    check(pair.byValue() == 10 && pair.byRef() == 10, \"pair initial\")\n"
        "    pair.set(42)\n"
        "    check(pair.byValue() == 10 && pair.byRef() == 42, \"pair after set(42)\")\n"
        "    pair.set(-7)\n"
        "    check(pair.byValue() == 10 && pair.byRef() == -7, \"pair after set(-7)\")\n"
        "\n"
        "    let gotDemo = capSnapRefDemoStr(1, 2)\n"
        "    let refDemo = swiftRefDemo(1, 2)\n"
        "    check(gotDemo == refDemo && gotDemo == (\"1\", \"2\"), \"capture_list_snapshot_versus_reference exact parity\")\n"
        "    let gotDemo2 = capSnapRefDemoStr(-12345, 98765)\n"
        "    let refDemo2 = swiftRefDemo(-12345, 98765)\n"
        "    check(gotDemo2 == refDemo2, \"demo parity negative/large\")\n"
        "\n"
        "    let mixed = capListMixed(10, longA, 100)\n"
        "    check(mixed.eval(5) == 5 + 10 + longA.count + 100, \"mixed initial\")\n"
        "    mixed.setC(200)\n"
        "    check(mixed.eval(5) == 5 + 10 + longA.count + 200, \"mixed after setC(200)\")\n"
        "\n"
        "    // 2. ~Copyable expressions (borrowing, consuming, consume op, drop-flag, passthrough, local)\n"
        "    NcToken.deinitCount = 0\n"
        "    do {\n"
        "        let t = NcToken(id: 17, tag: longA)\n"
        "        check(ncBorrowId(t) == 17, \"ncBorrowId\")\n"
        "        check(ncBorrowTagCount(t) == longA.count, \"ncBorrowTagCount\")\n"
        "        check(NcToken.deinitCount == 0, \"borrowing does not deinit\")\n"
        "    }\n"
        "    check(NcToken.deinitCount == 1 && NcToken.lastId == 17, \"borrowed token deinits once on scope exit\")\n"
        "\n"
        "    NcToken.deinitCount = 0\n"
        "    do {\n"
        "        let t = NcToken(id: 23, tag: longA)\n"
        "        check(ncConsumeAndDeinit(consume t) == 23, \"ncConsumeAndDeinit\")\n"
        "        check(NcToken.deinitCount == 1 && NcToken.lastId == 23, \"consumed token deinits immediately once\")\n"
        "    }\n"
        "    check(NcToken.deinitCount == 1, \"no double deinit after ncConsumeAndDeinit\")\n"
        "\n"
        "    NcToken.deinitCount = 0\n"
        "    do {\n"
        "        let t = NcToken(id: 5, tag: longA)\n"
        "        let got = ncConsumeOpForward(consume t)\n"
        "        check(got == 5 * 3 + longA.count, \"ncConsumeOpForward\")\n"
        "        check(NcToken.deinitCount == 1 && NcToken.lastId == 5, \"forwarded consume deinits once\")\n"
        "    }\n"
        "\n"
        "    NcToken.deinitCount = 0\n"
        "    do {\n"
        "        let t1 = NcToken(id: 4, tag: longA)\n"
        "        let r1 = ncBranchConsume(consume t1, true)\n"
        "        check(r1 == 4 * 3 + longA.count && NcToken.deinitCount == 1, \"branch consume=true deinits once\")\n"
        "        let t2 = NcToken(id: 6, tag: longB)\n"
        "        let r2 = ncBranchConsume(consume t2, false)\n"
        "        check(r2 == 60 && NcToken.deinitCount == 2, \"branch consume=false drop-flag deinits once\")\n"
        "    }\n"
        "\n"
        "    NcToken.deinitCount = 0\n"
        "    do {\n"
        "        let t = NcToken(id: 77, tag: longA)\n"
        "        let moved = ncPassthrough(consume t)\n"
        "        check(NcToken.deinitCount == 0, \"passthrough keeps alive\")\n"
        "        check(ncBorrowId(moved) == 77, \"passthrough preserves id\")\n"
        "    }\n"
        "    check(NcToken.deinitCount == 1 && NcToken.lastId == 77, \"passthrough deinits once\")\n"
        "\n"
        "    NcToken.deinitCount = 0\n"
        "    check(ncLocalLifecycle(9, longB) == 9 + longB.count, \"ncLocalLifecycle\")\n"
        "    check(NcToken.deinitCount == 1 && NcToken.lastId == 9, \"ncLocalLifecycle deinits once\")\n"
        "\n"
        "    // 3. Multi-statement escaping closures\n"
        "    let accFn = multiStmtAccum(5, 3, 10)\n"
        "    var refAcc = 5\n"
        "    for _ in 0..<6 { refAcc = refAcc >= 10 ? refAcc - 3 : refAcc + 3 }\n"
        "    check(accFn(6) == refAcc, \"multiStmtAccum parity (\\(accFn(6)) vs \\(refAcc))\")\n"
        "    let locFn = multiStmtLocals(longA, 30)\n"
        "    check(locFn(\"hi\") == -1, \"multiStmtLocals early guard return\")\n"
        "    check(locFn(\"123456\") == longA.count + 6 + \"-done-suffix\".count, \"multiStmtLocals normal return\")\n"
        "\n"
        "    // 4. Chained optional assignment (obj?.field = val) with short-circuit RHS\n"
        "    let n3 = ChainNode(value: 30, label: longA)\n"
        "    let n2 = ChainNode(value: 20, label: \"mid\", next: n3)\n"
        "    let n1 = ChainNode(value: 10, label: \"root\", next: n2)\n"
        "    check(!optAssignInt(nil, 42), \"optAssignInt nil\")\n"
        "    check(optAssignInt(n1, 42) && n1.value == 42, \"optAssignInt some\")\n"
        "    var rhsCalls = 0\n"
        "    check(!optAssignIntLazy(nil) { rhsCalls += 1; return 99 } && rhsCalls == 0, \"optAssignIntLazy short-circuits nil\")\n"
        "    check(optAssignIntLazy(n1) { rhsCalls += 1; return 99 } && rhsCalls == 1 && n1.value == 99, \"optAssignIntLazy assigns\")\n"
        "    check(!optAssignStrLazy(nil) { rhsCalls += 1; return longB } && rhsCalls == 1, \"optAssignStrLazy short-circuits nil\")\n"
        "    check(optAssignStrLazy(n2) { rhsCalls += 1; return longB } && rhsCalls == 2 && n2.label == longB, \"optAssignStrLazy assigns\")\n"
        "    check(!optAssignNode2Lazy(nil) { rhsCalls += 1; return 7 } && rhsCalls == 2, \"optAssignNode2Lazy nil root\")\n"
        "    check(!optAssignNode2Lazy(n3) { rhsCalls += 1; return 7 } && rhsCalls == 2, \"optAssignNode2Lazy nil next\")\n"
        "    check(optAssignNode2Lazy(n1) { rhsCalls += 1; return 777 } && rhsCalls == 3 && n2.value == 777, \"optAssignNode2Lazy assigns\")\n"
        "    check(!optAssignNode3Lazy(nil) { rhsCalls += 1; return longB } && rhsCalls == 3, \"optAssignNode3Lazy nil root\")\n"
        "    check(!optAssignNode3Lazy(n2) { rhsCalls += 1; return longB } && rhsCalls == 3, \"optAssignNode3Lazy 2-hop only\")\n"
        "    check(optAssignNode3Lazy(n1) { rhsCalls += 1; return longB } && rhsCalls == 4 && n3.label == longB, \"optAssignNode3Lazy assigns\")\n"
        "    check(!optAssignNode2Add(nil, 15) && !optAssignNode2Add(n3, 15), \"optAssignNode2Add nil hops\")\n"
        "    check(optAssignNode2Add(n1, 15) && n2.value == 792, \"optAssignNode2Add assigns\")\n"
        "\n"
        "    // 5. ARC stress loop (200 iterations, 0 leaks expected)\n"
        "    Tracked.deinitCount = 0\n"
        "    NcToken.deinitCount = 0\n"
        "    var total = 0\n"
        "    for i in 0..<200 {\n"
        "        let s1 = \"snap-\\(i)-payload-bytes-over-15\"\n"
        "        let s2 = \"ref-\\(i)-updated-bytes-over-15\"\n"
        "        total += capSnapRefInt(i, i + 100).0\n"
        "        total += capSnapRefStr(s1, s2).1.count\n"
        "        total += capSnapRefClass(Tracked(i), Tracked(i + 1)).0\n"
        "        total += capSnapRefDemoStr(i, i + 5).1.count\n"
        "        let p = capSnapRefClosures(i); p.set(i + 9); total += p.byValue() + p.byRef()\n"
        "        let mx = capListMixed(i, s1, i); mx.setC(i + 2); total += mx.eval(1)\n"
        "        let tk1 = NcToken(id: i, tag: s1); total += ncConsumeAndDeinit(consume tk1)\n"
        "        let tk2 = NcToken(id: i, tag: s2); total += ncBranchConsume(consume tk2, i % 2 == 0)\n"
        "        total += ncLocalLifecycle(i, s1)\n"
        "        let lf = multiStmtLocals(s1, 30); total += lf(i % 2 == 0 ? \"x\" : s2)\n"
        "        _ = optAssignNode3Lazy(n1) { s2 }\n"
        "    }\n"
        "    check(Tracked.deinitCount == 400, \"stress all 400 Tracked deallocated (\\(Tracked.deinitCount))\")\n"
        "    check(NcToken.deinitCount == 600, \"stress all 600 NcToken deallocated (\\(NcToken.deinitCount))\")\n"
        "    check(total != 0, \"stress total=\\(total)\")\n"
        "    print(\"SWIFT_W26D_OK\")\n"
        "}\n"
        "\n"
        "runTests()\n";
    write_file("/tmp/w26d_e2e/caller.swift", caller_src);

    printf("=== Wave-26D Swift 6.4.4 Integration (-Onone & -O) ===\n");
    char out[8192];
    int rc;

    rc = run_capture("xcrun swiftc -parse-as-library -emit-module -emit-library -static "
                     "-module-name Wave26DHost -o /tmp/w26d_e2e/libWave26DHost.a "
                     "-emit-module-path /tmp/w26d_e2e/Wave26DHost.swiftmodule "
                     "/tmp/w26d_e2e/host.swift 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "build Wave26DHost module + static lib");

    /* -Onone */
    rc = run_capture("xcrun swiftc -Onone -I /tmp/w26d_e2e -c /tmp/w26d_e2e/caller.swift "
                     "-o /tmp/w26d_e2e/caller_onone.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -Onone -c caller.swift");

    rc = run_capture("xcrun swiftc -Onone -o /tmp/w26d_e2e/test_bin_onone /tmp/w26d_e2e/caller_onone.o "
                     "/tmp/w26d_e2e/Wave26DMod.o /tmp/w26d_e2e/libWave26DHost.a 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link test_bin_onone");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w26d_e2e/test_bin_onone 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W26D_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W26D_OK") != NULL, "Swift -Onone test_bin_onone succeeded");

    /* -O */
    rc = run_capture("xcrun swiftc -O -I /tmp/w26d_e2e -c /tmp/w26d_e2e/caller.swift "
                     "-o /tmp/w26d_e2e/caller_o.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -O -c caller.swift");

    rc = run_capture("xcrun swiftc -O -o /tmp/w26d_e2e/test_bin_o /tmp/w26d_e2e/caller_o.o "
                     "/tmp/w26d_e2e/Wave26DMod.o /tmp/w26d_e2e/libWave26DHost.a 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link test_bin_o");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w26d_e2e/test_bin_o 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W26D_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W26D_OK") != NULL, "Swift -O test_bin_o succeeded");

    /* leaks -atExit on -O binary */
    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w26d_e2e/test_bin_o 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave26d: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
