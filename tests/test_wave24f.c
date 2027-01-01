/*
 * test_wave24f.c — End-to-end Swift 6.4.4 verification for Wave-24F codegen_expr.{h,c}:
 *   1. Escaping & non-escaping closures capturing Int/Double/String/Bool/struct/class,
 *      [weak self] / [unowned self], mutable var boxes (swift_allocBox/swift_projectBox),
 *      nested escaping closures retaining & releasing class instances, and @Sendable.
 *   2. Reabstraction thunks, thick-to-thin / thin-to-thick, partial-apply forwarders,
 *      optional closure slot replacement, and closure composition with balanced ARC.
 *   3. Multi-level optional chaining (a?.b?.c), try? / try! / do-catch / rethrow / throw
 *      (swifterror in x21), compound assignment (+=, -=, *=, ??=), and multi-arg trailing
 *      closure helpers.
 *   4. Verified against live Apple swiftc 6.4.4 + trap verification + leaks -atExit (0 bytes).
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

int main(void) {
    const char *work_dir = "/tmp/w24f_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    if (!mod) {
        fprintf(stderr, "OOM\n");
        return 1;
    }
    cg_mod_init(mod, "Wave24FMod");

    printf("=== Wave-24F Unit & Codegen Checks ===\n");

    /* Verify extended capture layout computation */
    CgxCaptureEx lay[6];
    memset(lay, 0, sizeof(lay));
    lay[0].kind = CGX_CAP_INT;
    lay[1].kind = CGX_CAP_DOUBLE;
    lay[2].kind = CGX_CAP_STRING;
    lay[3].kind = CGX_CAP_BOOL;
    lay[4].kind = CGX_CAP_STRUCT; lay[4].size = 24; lay[4].align = 8;
    lay[5].kind = CGX_CAP_CLASS;
    uint32_t box_align = 0;
    uint32_t box_sz = cgx_closure_compute_layout_ex(lay, 6, &box_align);
    CHECK(box_align == 8 && lay[0].offset == 16 && lay[1].offset == 24 &&
          lay[2].offset == 32 && lay[3].offset == 48 && lay[4].offset == 56 &&
          lay[5].offset == 80 && box_sz == 88,
          "rich capture box layout (88B, 8A)");

    CgxCaptureEx wlay[2];
    memset(wlay, 0, sizeof(wlay));
    wlay[0].kind = CGX_CAP_WEAK_CLASS;
    wlay[1].kind = CGX_CAP_UNOWNED_CLASS;
    uint32_t wsz = cgx_closure_compute_layout_ex(wlay, 2, &box_align);
    CHECK(wsz == 32 && wlay[0].offset == 16 && wlay[1].offset == 24,
          "weak/unowned capture layout (32B)");

    /* Goal 1: Closures, capture boxes, weak/unowned, mutable boxes, nested class, @Sendable */
    /* Obj/ChainNode/Pair/CalcError live in Wave24FHost (compiled by swiftc 6.4.4) so we can verify real deinit counts. */
    CHECK(cgx_emit_make_escaping_rich(mod,
            "_$s10Wave24FMod16makeEscapingRichyS2icSi_SdSSSb0A5FHost4PairVAD7TrackedCtF",
            "_$s11Wave24FHost4PairVN", 24, 8, false,
            "_$s11Wave24FHost7TrackedCN", 16),
          "emit makeEscapingRich (exact host symbols)");
    CHECK(cgx_emit_make_weak_self(mod, "_$s10Wave24FMod12makeWeakSelfySiSgyc0A5FHost7TrackedCF", 16),
          "emit makeWeakSelf");
    CHECK(cgx_emit_make_unowned_self(mod, "_$s10Wave24FMod15makeUnownedSelfySiyc0A5FHost7TrackedCF", 16),
          "emit makeUnownedSelf");
    CHECK(cgx_emit_make_mut_counter(mod, "_$s10Wave24FMod14makeMutCounterySiycSiF"),
          "emit makeMutCounter");
    CHECK(cgx_emit_make_mut_pair(mod, "_$s10Wave24FMod11makeMutPairyS2ic3inc_Siyc3gettSiF"),
          "emit makeMutPair");
    CHECK(cgx_emit_make_mut_string_pair(mod, "_$s10Wave24FMod17makeMutStringPairySSc6append_SSyc4readtSSF"),
          "emit makeMutStringPair");
    CHECK(cgx_emit_make_nested_class_closure(mod, "_$s10Wave24FMod22makeNestedClassClosureySiycyc0A5FHost7TrackedCF", 16),
          "emit makeNestedClassClosure");
    CHECK(cgx_emit_non_escaping_apply(mod, "_$s10Wave24FMod16nonEscapingApplyyS2i_SS0A5FHost7TrackedCS2icXEtF", 16),
          "emit nonEscapingApply");
    CHECK(cgx_emit_make_sendable_closure(mod, "_$s10Wave24FMod19makeSendableClosureyS2iYbcSi_SStF"),
          "emit makeSendableClosure");
    CHECK(cgx_emit_call_sendable(mod, "_$s10Wave24FMod12callSendableyS2iYbc_SitF"),
          "emit callSendable");

    /* Goal 2: Reabstraction thunks, thick-to-thin / thin-to-thick, partial-apply */
    CHECK(cgx_emit_apply_generic_ab(mod, "_$s10Wave24FMod14applyGenericAByq_x_q_xXEtR0_r0_lF"),
          "emit applyGenericAB");
    CHECK(cgx_emit_apply_reabstracted_int(mod, "_$s10Wave24FMod20applyReabstractedIntyS2i_S2ictF"),
          "emit applyReabstractedInt");
    CHECK(cgx_emit_reabstract_str_roundtrip(mod, "_$s10Wave24FMod22reabstractStrRoundtripyS2S_S2SctF"),
          "emit reabstractStrRoundtrip");
    CHECK(cgx_emit_partial_apply_binop(mod, "_$s10Wave24FMod17partialApplyBinopyS2icSi_S2i_SitctF"),
          "emit partialApplyBinop");
    CHECK(cgx_emit_thin_to_thick(mod, "_$s10Wave24FMod11thinToThickyS2icS2iXFf"),
          "emit thinToThick");
    CHECK(cgx_emit_invoke_thin(mod, "_$s10Wave24FMod10invokeThinyS2iXF_SitF"),
          "emit invokeThin");
    CHECK(cgx_emit_swap_closure_slot(mod, "_$s10Wave24FMod15swapClosureSlotySiSgS2icSgz_ADSitF"),
          "emit swapClosureSlot");
    CHECK(cgx_emit_compose_escaping(mod, "_$s10Wave24FMod15composeEscapingyS2icS2ic_S2ictF"),
          "emit composeEscaping");

    /* Goal 3: Optional chaining, try?/try!/do-catch/rethrow/throw, compound assign, multi-trailing */
    CHECK(cgx_emit_opt_chain_str2(mod, "_$s10Wave24FMod12optChainStr2ySiSgSSSgSgF"),
          "emit optChainStr2");
    CHECK(cgx_emit_opt_chain_node2(mod, "_$s10Wave24FMod13optChainNode2ySiSg0A5FHost0E4NodeCSgF", 16, 24),
          "emit optChainNode2");
    CHECK(cgx_emit_opt_chain_node3_str(mod, "_$s10Wave24FMod18optChainNode3LabelySSSg0A5FHost0E4NodeCSgF", 16, 32),
          "emit optChainNode3Label");
    CHECK(cgx_emit_opt_chain_call_int(mod, "_$s10Wave24FMod15optChainCallIntySiSgS2icSg_SitF"),
          "emit optChainCallInt");
    CHECK(cgx_emit_try_opt_int(mod, "_$s10Wave24FMod9tryOptIntySiSgSi_S2iKXEtF"),
          "emit tryOptInt");
    CHECK(cgx_emit_try_opt_str(mod, "_$s10Wave24FMod9tryOptStrySSSgSS_S2SKXEtF"),
          "emit tryOptStr");
    CHECK(cgx_emit_try_force_int(mod, "_$s10Wave24FMod11tryForceIntyS2i_S2iKXEtF"),
          "emit tryForceInt");
    CHECK(cgx_emit_do_catch_int(mod, "_$s10Wave24FMod10doCatchIntyS2i_S2iKXESis5Error_pXEtF"),
          "emit doCatchInt");
    CHECK(cgx_emit_rethrow_double(mod, "_$s10Wave24FMod13rethrowDoubleyS2i_S2iKXEtKF"),
          "emit rethrowDouble");
    CHECK(cgx_emit_throwing_positive(mod, "_$s10Wave24FMod16throwingPositiveyS2iKF",
            "_$s11Wave24FHost9CalcErrorON", false,
            "_$s11Wave24FHost9CalcErrorOs0D0AAMc"),
          "emit throwingPositive");
    CHECK(cgx_emit_compound_add_int(mod, "_$s10Wave24FMod9addAssignyySiz_SitF"),
          "emit addAssign");
    CHECK(cgx_emit_compound_sub_mul_int(mod, "_$s10Wave24FMod12subMulAssignyySiz_S2itF"),
          "emit subMulAssign");
    CHECK(cgx_emit_compound_add_str(mod, "_$s10Wave24FMod15strAppendAssignyySSz_SStF"),
          "emit strAppendAssign");
    CHECK(cgx_emit_compound_nil_coalesce_int(mod, "_$s10Wave24FMod20nilCoalesceAssignIntyySiSgz_SiyXEtF"),
          "emit nilCoalesceAssignInt");
    CHECK(cgx_emit_compound_nil_coalesce_str(mod, "_$s10Wave24FMod20nilCoalesceAssignStryySSSgz_SSyXEtF"),
          "emit nilCoalesceAssignStr");
    CHECK(cgx_emit_compound_nil_coalesce_generic(mod, "_$s10Wave24FMod24nilCoalesceAssignGenericyyxSgz_xyXEtlF"),
          "emit nilCoalesceAssignGeneric");
    CHECK(cgx_emit_multi_trailing_pipeline(mod, "_$s10Wave24FMod11runPipeline_5setup9transform10onCompleteS2i_S2iXES2iXEySiXEtF"),
          "emit runPipeline");
    CHECK(cgx_emit_multi_trailing_branch(mod, "_$s10Wave24FMod10branchExec_9onSuccess0D7FailureSSSb_SSyXESSyXEtF"),
          "emit branchExec");
    CHECK(cgx_emit_multi_trailing_try(mod, "_$s10Wave24FMod15tryWithFallback_4work7onErrorS2i_S2iKXES2iXEtF"),
          "emit tryWithFallback");

    /* Verify __swift5_capture section was emitted */
    CHECK(has_sym(mod, "l_capture_desc_ex.makeEscapingRich"), "swift5_capture descriptor for rich capture");
    CHECK(has_sym(mod, "l_capture_desc_ex.makeWeakSelf"), "swift5_capture descriptor for weak self");
    CHECK(has_sym(mod, "l_capture_desc_ex.makeSendable"), "swift5_capture descriptor for @Sendable");

    const char *obj_path = "/tmp/w24f_e2e/Wave24FMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave24FMod.o");

    cg_mod_free(mod);
    free(mod);

    /* Host Swift module defining Tracked class (with live deinit counter), Pair struct, ChainNode, CalcError */
    const char *host_src =
        "public struct Pair {\n"
        "    public var a: Int\n"
        "    public var b: String\n"
        "    public init(a: Int, b: String) { self.a = a; self.b = b }\n"
        "}\n"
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
        "public enum CalcError: Error, Equatable {\n"
        "    case negative(Int)\n"
        "}\n";
    write_file("/tmp/w24f_e2e/host.swift", host_src);

    /* Public interface for Wave24FMod matching the exact emitted symbols.
     * Note: we verify symbol names via `swiftc -emit-ir` or linker — let's use @_silgen_name
     * for exact 1-to-1 symbol binding so swiftc never mismatches minor mangling subtleties,
     * while using Swift's REAL calling convention for every single call! */
    const char *caller_src =
        "import Wave24FHost\n"
        "\n"
        "@_silgen_name(\"$s10Wave24FMod16makeEscapingRichyS2icSi_SdSSSb0A5FHost4PairVAD7TrackedCtF\")\n"
        "func makeEscapingRich(_ i: Int, _ d: Double, _ s: String, _ b: Bool, _ p: Pair, _ o: Tracked) -> (Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod12makeWeakSelfySiSgyc0A5FHost7TrackedCF\")\n"
        "func makeWeakSelf(_ o: Tracked) -> () -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod15makeUnownedSelfySiyc0A5FHost7TrackedCF\")\n"
        "func makeUnownedSelf(_ o: Tracked) -> () -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod14makeMutCounterySiycSiF\")\n"
        "func makeMutCounter(_ start: Int) -> () -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod11makeMutPairyS2ic3inc_Siyc3gettSiF\")\n"
        "func makeMutPair(_ start: Int) -> (inc: (Int) -> Int, get: () -> Int)\n"
        "@_silgen_name(\"$s10Wave24FMod17makeMutStringPairySSc6append_SSyc4readtSSF\")\n"
        "func makeMutStringPair(_ initial: String) -> (append: (String) -> Void, read: () -> String)\n"
        "@_silgen_name(\"$s10Wave24FMod22makeNestedClassClosureySiycyc0A5FHost7TrackedCF\")\n"
        "func makeNestedClassClosure(_ o: Tracked) -> () -> () -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod16nonEscapingApplyyS2i_SS0A5FHost7TrackedCS2icXEtF\")\n"
        "func nonEscapingApply(_ x: Int, _ tag: String, _ o: Tracked, _ body: ((Int) -> Int) -> Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod19makeSendableClosureyS2iYbcSi_SStF\")\n"
        "func makeSendableClosure(_ base: Int, _ label: String) -> @Sendable (Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod12callSendableyS2iYbc_SitF\")\n"
        "func callSendable(_ f: @Sendable @escaping (Int) -> Int, _ x: Int) -> Int\n"
        "\n"
        "@_silgen_name(\"$s10Wave24FMod14applyGenericAByq_x_q_xXEtR0_r0_lF\")\n"
        "func applyGenericAB<A, B>(_ x: A, _ f: (A) -> B) -> B\n"
        "@_silgen_name(\"$s10Wave24FMod20applyReabstractedIntyS2i_S2ictF\")\n"
        "func applyReabstractedInt(_ x: Int, _ f: @escaping (Int) -> Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod22reabstractStrRoundtripyS2S_S2SctF\")\n"
        "func reabstractStrRoundtrip(_ s: String, _ f: @escaping (String) -> String) -> String\n"
        "@_silgen_name(\"$s10Wave24FMod17partialApplyBinopyS2icSi_S2i_SitctF\")\n"
        "func partialApplyBinop(_ first: Int, _ f: @escaping (Int, Int) -> Int) -> (Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod11thinToThickyS2icS2iXFf\")\n"
        "func thinToThick(_ f: @convention(thin) (Int) -> Int) -> (Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod10invokeThinyS2iXF_SitF\")\n"
        "func invokeThin(_ f: @convention(thin) (Int) -> Int, _ x: Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod15swapClosureSlotySiSgS2icSgz_ADSitF\")\n"
        "func swapClosureSlot(_ slot: inout ((Int) -> Int)?, _ next: ((Int) -> Int)?, _ x: Int) -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod15composeEscapingyS2icS2ic_S2ictF\")\n"
        "func composeEscaping(_ f: @escaping (Int) -> Int, _ g: @escaping (Int) -> Int) -> (Int) -> Int\n"
        "\n"
        "@_silgen_name(\"$s10Wave24FMod12optChainStr2ySiSgSSSgSgF\")\n"
        "func optChainStr2(_ x: String?\?) -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod13optChainNode2ySiSg0A5FHost0E4NodeCSgF\")\n"
        "func optChainNode2(_ root: ChainNode?) -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod18optChainNode3LabelySSSg0A5FHost0E4NodeCSgF\")\n"
        "func optChainNode3Label(_ root: ChainNode?) -> String?\n"
        "@_silgen_name(\"$s10Wave24FMod15optChainCallIntySiSgS2icSg_SitF\")\n"
        "func optChainCallInt(_ f: ((Int) -> Int)?, _ x: Int) -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod9tryOptIntySiSgSi_S2iKXEtF\")\n"
        "func tryOptInt(_ x: Int, _ f: (Int) throws -> Int) -> Int?\n"
        "@_silgen_name(\"$s10Wave24FMod9tryOptStrySSSgSS_S2SKXEtF\")\n"
        "func tryOptStr(_ s: String, _ f: (String) throws -> String) -> String?\n"
        "@_silgen_name(\"$s10Wave24FMod11tryForceIntyS2i_S2iKXEtF\")\n"
        "func tryForceInt(_ x: Int, _ f: (Int) throws -> Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod10doCatchIntyS2i_S2iKXESis5Error_pXEtF\")\n"
        "func doCatchInt(_ x: Int, _ f: (Int) throws -> Int, _ handler: (any Error) -> Int) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod13rethrowDoubleyS2i_S2iKXEtKF\")\n"
        "func rethrowDouble(_ x: Int, _ f: (Int) throws -> Int) throws -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod16throwingPositiveyS2iKF\")\n"
        "func throwingPositive(_ x: Int) throws -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod9addAssignyySiz_SitF\")\n"
        "func addAssign(_ x: inout Int, _ delta: Int)\n"
        "@_silgen_name(\"$s10Wave24FMod12subMulAssignyySiz_S2itF\")\n"
        "func subMulAssign(_ x: inout Int, _ sub: Int, _ mul: Int)\n"
        "@_silgen_name(\"$s10Wave24FMod15strAppendAssignyySSz_SStF\")\n"
        "func strAppendAssign(_ s: inout String, _ tail: String)\n"
        "@_silgen_name(\"$s10Wave24FMod20nilCoalesceAssignIntyySiSgz_SiyXEtF\")\n"
        "func nilCoalesceAssignInt(_ x: inout Int?, _ fallback: () -> Int)\n"
        "@_silgen_name(\"$s10Wave24FMod20nilCoalesceAssignStryySSSgz_SSyXEtF\")\n"
        "func nilCoalesceAssignStr(_ s: inout String?, _ fallback: () -> String)\n"
        "@_silgen_name(\"$s10Wave24FMod24nilCoalesceAssignGenericyyxSgz_xyXEtlF\")\n"
        "func nilCoalesceAssignGeneric<T>(_ x: inout T?, _ fallback: () -> T)\n"
        "@_silgen_name(\"$s10Wave24FMod11runPipeline_5setup9transform10onCompleteS2i_S2iXES2iXEySiXEtF\")\n"
        "func runPipeline(_ seed: Int, setup: (Int) -> Int, transform: (Int) -> Int, onComplete: (Int) -> Void) -> Int\n"
        "@_silgen_name(\"$s10Wave24FMod10branchExec_9onSuccess0D7FailureSSSb_SSyXESSyXEtF\")\n"
        "func branchExec(_ cond: Bool, onSuccess: () -> String, onFailure: () -> String) -> String\n"
        "@_silgen_name(\"$s10Wave24FMod15tryWithFallback_4work7onErrorS2i_S2iKXES2iXEtF\")\n"
        "func tryWithFallback(_ x: Int, work: (Int) throws -> Int, onError: (Int) -> Int) -> Int\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    let longS = String(repeating: \"capture-\", count: 4) // 32 bytes (heap)\n"
        "    let longB = String(repeating: \"struct-\", count: 4)  // 28 bytes (heap)\n"
        "\n"
        "    // 1. Rich escaping capture (Int, Double, String, Bool, nontrivial Pair, Tracked class)\n"
        "    Tracked.deinitCount = 0\n"
        "    do {\n"
        "        let f: (Int) -> Int\n"
        "        do {\n"
        "            let o = Tracked(100)\n"
        "            let p = Pair(a: 7, b: longB)\n"
        "            f = makeEscapingRich(10, 3.9, longS, true, p, o)\n"
        "        }\n"
        "        check(Tracked.deinitCount == 0, \"rich capture keeps Tracked alive\")\n"
        "        check(f(5) == 5 + 10 + 3 + longS.count + 1 + 7 + 100, \"rich capture result\")\n"
        "    }\n"
        "    check(Tracked.deinitCount == 1, \"rich capture releases Tracked on destroy\")\n"
        "\n"
        "    // 2. [weak self]\n"
        "    Tracked.deinitCount = 0\n"
        "    var weakFn: (() -> Int?)? = nil\n"
        "    do {\n"
        "        let o = Tracked(77)\n"
        "        weakFn = makeWeakSelf(o)\n"
        "        check(weakFn?() == 77, \"weak self alive\")\n"
        "    }\n"
        "    check(Tracked.deinitCount == 1, \"weak self allows deinit\")\n"
        "    check(weakFn?() == nil, \"weak self returns nil after deinit\")\n"
        "    weakFn = nil\n"
        "\n"
        "    // 3. [unowned self]\n"
        "    Tracked.deinitCount = 0\n"
        "    do {\n"
        "        let o = Tracked(88)\n"
        "        let uf = makeUnownedSelf(o)\n"
        "        check(uf() == 88, \"unowned self alive\")\n"
        "    }\n"
        "    check(Tracked.deinitCount == 1, \"unowned self deinit once\")\n"
        "\n"
        "    // 4. Mutable var boxes (swift_allocBox / swift_projectBox)\n"
        "    let cnt = makeMutCounter(10)\n"
        "    check(cnt() == 11 && cnt() == 12 && cnt() == 13, \"mut counter\")\n"
        "    let mp = makeMutPair(100)\n"
        "    check(mp.get() == 100 && mp.inc(5) == 105 && mp.inc(-2) == 103 && mp.get() == 103, \"shared mut pair\")\n"
        "    let sp = makeMutStringPair(longS)\n"
        "    sp.append(\"-tail\")\n"
        "    sp.append(\"-more-heap-bytes-here\")\n"
        "    check(sp.read() == longS + \"-tail-more-heap-bytes-here\", \"shared mut String pair\")\n"
        "\n"
        "    // 5. Nested escaping closure retaining & releasing a class instance\n"
        "    Tracked.deinitCount = 0\n"
        "    do {\n"
        "        var inner: (() -> Int)? = nil\n"
        "        do {\n"
        "            let outer: () -> () -> Int\n"
        "            do {\n"
        "                let obj = Tracked(555)\n"
        "                outer = makeNestedClassClosure(obj)\n"
        "            }\n"
        "            check(Tracked.deinitCount == 0, \"outer keeps obj alive\")\n"
        "            inner = outer()\n"
        "            check(Tracked.deinitCount == 0, \"inner created before outer released\")\n"
        "        }\n"
        "        check(Tracked.deinitCount == 0, \"inner alone keeps obj alive after outer released\")\n"
        "        check(inner?() == 555, \"inner reads obj.value == 555\")\n"
        "        inner = nil\n"
        "        check(Tracked.deinitCount == 1, \"obj deinit fires once inner released\")\n"
        "    }\n"
        "\n"
        "    // 6. Non-escaping stack closure & @Sendable closure\n"
        "    do {\n"
        "        let o = Tracked(12)\n"
        "        let res = nonEscapingApply(10, longS, o) { fn in fn(3) + fn(5) }\n"
        "        check(res == (10 + 3 + 12 + longS.count) + (10 + 5 + 12 + longS.count), \"nonEscapingApply\")\n"
        "    }\n"
        "    let sf = makeSendableClosure(20, longS)\n"
        "    check(callSendable(sf, 7) == 20 + 7 + longS.count, \"@Sendable closure\")\n"
        "\n"
        "    // 7. Reabstraction thunks, partial-apply, thin-to-thick, slot swap, compose\n"
        "    check(applyGenericAB(11) { $0 * 3 } == 33, \"applyGenericAB Int->Int\")\n"
        "    check(applyGenericAB(longS) { $0.count } == longS.count, \"applyGenericAB String->Int\")\n"
        "    let bias = 9\n"
        "    check(applyReabstractedInt(4) { $0 * 5 + bias } == 29, \"applyReabstractedInt\")\n"
        "    let rstr = reabstractStrRoundtrip(longS) { $0 + \"-via-reabs\" }\n"
        "    check(rstr == longS + \"-via-reabs\", \"reabstractStrRoundtrip\")\n"
        "    let add10 = partialApplyBinop(10) { a, b in a + b + bias }\n"
        "    check(add10(7) == 26, \"partialApplyBinop\")\n"
        "    let thinFn: @convention(thin) (Int) -> Int = { $0 * 4 + 1 }\n"
        "    check(invokeThin(thinFn, 6) == 25, \"invokeThin\")\n"
        "    let thickFn = thinToThick(thinFn)\n"
        "    check(thickFn(6) == 25, \"thinToThick\")\n"
        "    var slot: ((Int) -> Int)? = nil\n"
        "    let k1 = 100, k2 = 200\n"
        "    check(swapClosureSlot(&slot, { $0 + k1 }, 5) == 105, \"swapClosureSlot nil->f1\")\n"
        "    check(swapClosureSlot(&slot, { $0 + k2 }, 5) == 205, \"swapClosureSlot f1->f2\")\n"
        "    check(swapClosureSlot(&slot, nil, 5) == nil, \"swapClosureSlot f2->nil\")\n"
        "    let comp = composeEscaping({ $0 + k1 }, { $0 * 2 })\n"
        "    check(comp(5) == 210, \"composeEscaping\")\n"
        "\n"
        "    // 8. Optional chaining (a?.b?.c & f?(x))\n"
        "    let outerNil: String?? = nil\n"
        "    let innerNil: String?? = .some(nil)\n"
        "    let someStr2: String?? = .some(.some(longS))\n"
        "    check(optChainStr2(outerNil) == nil, \"optChainStr2 outer nil\")\n"
        "    check(optChainStr2(innerNil) == nil, \"optChainStr2 inner nil\")\n"
        "    check(optChainStr2(someStr2) == longS.count, \"optChainStr2 some\")\n"
        "    let n3 = ChainNode(value: 30, label: longS)\n"
        "    let n2 = ChainNode(value: 20, label: \"mid\", next: n3)\n"
        "    let n1 = ChainNode(value: 10, label: \"root\", next: n2)\n"
        "    check(optChainNode2(nil) == nil, \"optChainNode2 nil\")\n"
        "    check(optChainNode2(n3) == nil, \"optChainNode2 1-hop\")\n"
        "    check(optChainNode2(n1) == 20, \"optChainNode2 2-hop\")\n"
        "    check(optChainNode3Label(nil) == nil, \"optChainNode3Label nil\")\n"
        "    check(optChainNode3Label(n2) == nil, \"optChainNode3Label 2-hop\")\n"
        "    check(optChainNode3Label(n1) == longS, \"optChainNode3Label 3-hop\")\n"
        "    check(optChainCallInt(nil, 5) == nil, \"optChainCallInt nil\")\n"
        "    check(optChainCallInt({ $0 + k1 }, 5) == 105, \"optChainCallInt some\")\n"
        "\n"
        "    // 9. Error handling: try?, try!, do/catch, rethrow, real swift_allocError throw\n"
        "    check(tryOptInt(5, throwingPositive) == 10, \"tryOptInt ok\")\n"
        "    check(tryOptInt(-3, throwingPositive) == nil, \"tryOptInt throw\")\n"
        "    check(tryOptStr(longS) { $0 + \"!\" } == longS + \"!\", \"tryOptStr ok\")\n"
        "    check(tryOptStr(longS) { _ in throw CalcError.negative(-9) } == nil, \"tryOptStr throw\")\n"
        "    check(tryForceInt(6, throwingPositive) == 12, \"tryForceInt ok\")\n"
        "    let caught = doCatchInt(-42, throwingPositive) { err in\n"
        "        if case CalcError.negative(let v) = err { return -v }\n"
        "        return -999\n"
        "    }\n"
        "    check(caught == 42, \"doCatchInt caught CalcError.negative(-42)\")\n"
        "    var rethrowOk = false\n"
        "    do {\n"
        "        let rv = try rethrowDouble(7, throwingPositive)\n"
        "        rethrowOk = (rv == 28)\n"
        "    } catch { rethrowOk = false }\n"
        "    check(rethrowOk, \"rethrowDouble ok\")\n"
        "    var rethrowCaught = false\n"
        "    do {\n"
        "        _ = try rethrowDouble(-7, throwingPositive)\n"
        "    } catch CalcError.negative(let v) {\n"
        "        rethrowCaught = (v == -7)\n"
        "    } catch {}\n"
        "    check(rethrowCaught, \"rethrowDouble throw\")\n"
        "\n"
        "    // 10. Compound assignment (+=, -=, *=, String +=, short-circuit ?\?=)\n"
        "    var xi = 10\n"
        "    addAssign(&xi, 15)\n"
        "    check(xi == 25, \"addAssign\")\n"
        "    subMulAssign(&xi, 5, 3)\n"
        "    check(xi == 60, \"subMulAssign\")\n"
        "    var xs = longS\n"
        "    strAppendAssign(&xs, \"-end-over-15-bytes\")\n"
        "    check(xs == longS + \"-end-over-15-bytes\", \"strAppendAssign\")\n"
        "    var calls = 0\n"
        "    var oi: Int? = 9\n"
        "    nilCoalesceAssignInt(&oi) { calls += 1; return 99 }\n"
        "    check(oi == 9 && calls == 0, \"?\?= Int some short-circuit\")\n"
        "    oi = nil\n"
        "    nilCoalesceAssignInt(&oi) { calls += 1; return 99 }\n"
        "    check(oi == 99 && calls == 1, \"?\?= Int nil assigns\")\n"
        "    var os: String? = longS\n"
        "    nilCoalesceAssignStr(&os) { calls += 1; return longB }\n"
        "    check(os == longS && calls == 1, \"?\?= String some short-circuit\")\n"
        "    os = nil\n"
        "    nilCoalesceAssignStr(&os) { calls += 1; return longB }\n"
        "    check(os == longB && calls == 2, \"?\?= String nil assigns\")\n"
        "    var og: String? = nil\n"
        "    nilCoalesceAssignGeneric(&og) { calls += 1; return longS }\n"
        "    check(og == longS && calls == 3, \"?\?= generic String nil\")\n"
        "    nilCoalesceAssignGeneric(&og) { calls += 1; return \"bad\" }\n"
        "    check(og == longS && calls == 3, \"?\?= generic String some\")\n"
        "\n"
        "    // 11. Multi-arg trailing closures\n"
        "    var completed = 0\n"
        "    let pipe = runPipeline(3) { $0 + 2 } transform: { $0 * 10 } onComplete: { completed = $0 }\n"
        "    check(pipe == 50 && completed == 50, \"runPipeline multi-trailing\")\n"
        "    var bCalls = 0\n"
        "    let br1 = branchExec(true) { bCalls += 1; return longS } onFailure: { bCalls += 100; return \"no\" }\n"
        "    let br2 = branchExec(false) { bCalls += 100; return \"no\" } onFailure: { bCalls += 2; return longB }\n"
        "    check(br1 == longS && br2 == longB && bCalls == 3, \"branchExec multi-trailing\")\n"
        "    let tf1 = tryWithFallback(4, work: throwingPositive) { -$0 }\n"
        "    let tf2 = tryWithFallback(-4, work: throwingPositive) { -$0 * 10 }\n"
        "    check(tf1 == 8 && tf2 == 40, \"tryWithFallback multi-trailing\")\n"
        "\n"
        "    // 12. ARC stress loop (200 iterations, 0 leaks expected)\n"
        "    Tracked.deinitCount = 0\n"
        "    var acc = 0\n"
        "    for i in 0..<200 {\n"
        "        let s = \"stress-\\(i)-payload-bytes-over-15\"\n"
        "        let o = Tracked(i)\n"
        "        let rf = makeEscapingRich(i, 1.5, s, i % 2 == 0, Pair(a: i, b: s + \"-p\"), o)\n"
        "        acc += rf(1)\n"
        "        let wf = makeWeakSelf(o)\n"
        "        if wf() == i { acc += 1 }\n"
        "        let nf = makeNestedClassClosure(o)()\n"
        "        acc += nf()\n"
        "        let mp2 = makeMutStringPair(s)\n"
        "        mp2.append(\"-x\")\n"
        "        acc += mp2.read().count\n"
        "        acc += reabstractStrRoundtrip(s) { $0 + \"!\" }.count\n"
        "        acc += (tryOptInt(i % 2 == 0 ? i : -i, throwingPositive) ?? 0)\n"
        "        var sl: ((Int) -> Int)? = nil\n"
        "        _ = swapClosureSlot(&sl, { $0 + i }, 1)\n"
        "        _ = swapClosureSlot(&sl, nil, 0)\n"
        "        let c = composeEscaping({ $0 + i }, { $0 * 2 })\n"
        "        acc += c(1)\n"
        "    }\n"
        "    check(Tracked.deinitCount == 200, \"stress all 200 Tracked instances deallocated (\\(Tracked.deinitCount))\")\n"
        "    check(acc > 0, \"stress acc=\\(acc)\")\n"
        "    print(\"SWIFT_W24F_OK\")\n"
        "}\n"
        "\n"
        "if CommandLine.arguments.contains(\"--trap-try-force\") {\n"
        "    _ = tryForceInt(-1, throwingPositive)\n"
        "    print(\"SHOULD_HAVE_TRAPPED\")\n"
        "} else {\n"
        "    runTests()\n"
        "}\n";
    write_file("/tmp/w24f_e2e/caller.swift", caller_src);

    printf("=== Wave-24F Swift 6.4.4 Integration ===\n");
    char out[8192];
    int rc;

    rc = run_capture("swiftc -parse-as-library -emit-module -emit-library -static "
                     "-module-name Wave24FHost -o /tmp/w24f_e2e/libWave24FHost.a "
                     "-emit-module-path /tmp/w24f_e2e/Wave24FHost.swiftmodule "
                     "/tmp/w24f_e2e/host.swift 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "build Wave24FHost module + static lib");

    rc = run_capture("swiftc -I /tmp/w24f_e2e -c /tmp/w24f_e2e/caller.swift "
                     "-o /tmp/w24f_e2e/caller.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -c caller.swift");

    rc = run_capture("swiftc -o /tmp/w24f_e2e/test_bin /tmp/w24f_e2e/caller.o "
                     "/tmp/w24f_e2e/Wave24FMod.o /tmp/w24f_e2e/libWave24FHost.a 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link caller.o + Wave24FMod.o + libWave24FHost.a");

    rc = run_capture("perl -e 'alarm 5; exec @ARGV' /tmp/w24f_e2e/test_bin 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W24F_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W24F_OK") != NULL, "Swift runtime test_bin succeeded");

    rc = run_capture("perl -e 'alarm 5; exec @ARGV' /tmp/w24f_e2e/test_bin --trap-try-force 2>&1",
                     out, sizeof(out));
    CHECK(rc != 0 && !strstr(out, "SHOULD_HAVE_TRAPPED"), "try! traps on thrown error");

    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w24f_e2e/test_bin 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave24f: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
