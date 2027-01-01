/*
 * test_wave27e.c — End-to-end Swift 6.4.4 verification for Wave-27E codegen_expr.{h,c}:
 *   1. General for-in lowering: Array<T>, Array<String> (continue/break), Dictionary<K,V>,
 *      generic Dictionary<K: Hashable, V>, String Characters, String Unicode scalars,
 *      Set<String> (continue/break), and arbitrary Sequence<S: Sequence>.
 *   2. General print(...) argument formatting: multi-arg scalars (Int*, UInt, Bool, Float,
 *      Double, String), custom separator/terminator, structs, enums, tuples, Optional<T>,
 *      Array<T>, and String(describing:) formatting parity.
 *   3. Dynamic casts (as?, as!, is) & conditional downcasts wired to runtime_cast_emit +
 *      direct swift_dynamicCastClass / swift_dynamicCastObjCClass wrappers.
 *   4. [weak x] / [unowned x] closure capture lists (incl. mixed [weak a, unowned b, c])
 *      and general tuple arity (4, 5, 6, 8 elements + labeled + generic runtime tuple metadata).
 *   5. Verified live vs xcrun swiftc 6.4.4 (-Onone AND -O) + leaks -atExit (0 bytes).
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

static void test_unit_layouts(void) {
    printf("=== Wave-27E Unit Layout Checks ===\n");

    CgxForInLoop loop;
    cgx_forin_init(&loop, CGX_FORIN_DICT, -112, "_$sSD8IteratorVMn", false, -144, NULL, true);
    CHECK(cgx_forin_push_elem_cleanup(&loop, CGX_CAP_STRING, -144, NULL, false),
          "forin push elem cleanup");
    CHECK(loop.iter_cleanup.count == 1 && loop.elem_cleanup.count == 1,
          "forin tracks both iter and elem cleanup slots");

    CHECK(strcmp(cgx_print_kind_meta_sym(CGX_PRINT_INT), "_$sSiN") == 0 &&
          strcmp(cgx_print_kind_meta_sym(CGX_PRINT_UINT64), "_$ss6UInt64VN") == 0 &&
          strcmp(cgx_print_kind_meta_sym(CGX_PRINT_FLOAT), "_$sSfN") == 0 &&
          strcmp(cgx_print_kind_meta_sym(CGX_PRINT_STRING), "_$sSSN") == 0 &&
          cgx_print_kind_meta_sym(CGX_PRINT_GENERIC) == NULL,
          "print kind metadata symbols exact");

    CgxTupleElem t8[8];
    memset(t8, 0, sizeof(t8));
    t8[0].kind = CGX_CAP_INT;    t8[0].label = "a";
    t8[1].kind = CGX_CAP_DOUBLE; t8[1].label = "b";
    t8[2].kind = CGX_CAP_BOOL;   t8[2].label = "c";
    t8[3].kind = CGX_CAP_STRING; t8[3].label = "d";
    t8[4].kind = CGX_CAP_INT;    t8[4].label = "e";
    t8[5].kind = CGX_CAP_DOUBLE; t8[5].label = "f";
    t8[6].kind = CGX_CAP_BOOL;   t8[6].label = "g";
    t8[7].kind = CGX_CAP_STRING; t8[7].label = "h";
    uint32_t talign = 0;
    uint32_t tsz = cgx_tuple_compute_layout(t8, 8, &talign);
    CHECK(talign == 8 && tsz == 80 &&
          t8[0].offset == 0 && t8[1].offset == 8 && t8[2].offset == 16 &&
          t8[3].offset == 24 && t8[4].offset == 40 && t8[5].offset == 48 &&
          t8[6].offset == 56 && t8[7].offset == 64,
          "8-element labeled tuple layout (80B, 8A)");

    char labels[64];
    size_t llen = cgx_tuple_format_labels(t8, 8, labels, sizeof(labels));
    CHECK(llen == 16 && strcmp(labels, "a b c d e f g h ") == 0,
          "tuple label formatter produces exact Swift runtime format");
}

int main(void) {
    test_unit_layouts();

    const char *work_dir = "/tmp/w27e_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    if (!mod) {
        fprintf(stderr, "OOM\n");
        return 1;
    }
    cg_mod_init(mod, "Wave27EMod");

    printf("=== Wave-27E Emitter Checks ===\n");

    /* 1. General for-in lowering */
    CHECK(cgx_emit_forin_array_generic(mod, "_w27e_forin_array_generic"),
          "emit forin_array_generic");
    CHECK(cgx_emit_forin_array_str_ctrl(mod, "_w27e_forin_array_str_ctrl"),
          "emit forin_array_str_ctrl");
    CHECK(cgx_emit_forin_dict_str_int(mod, "_w27e_forin_dict_str_int"),
          "emit forin_dict_str_int");
    CHECK(cgx_emit_forin_dict_generic(mod, "_w27e_forin_dict_generic"),
          "emit forin_dict_generic");
    CHECK(cgx_emit_forin_string_chars(mod, "_w27e_forin_string_chars"),
          "emit forin_string_chars");
    CHECK(cgx_emit_forin_string_scalars(mod, "_w27e_forin_string_scalars"),
          "emit forin_string_scalars");
    CHECK(cgx_emit_forin_set_str(mod, "_w27e_forin_set_str"),
          "emit forin_set_str");
    CHECK(cgx_emit_forin_sequence_generic(mod, "_w27e_forin_sequence_generic"),
          "emit forin_sequence_generic");

    /* 2. General print(...) formatting */
    CHECK(cgx_emit_print_scalars(mod, "_w27e_print_scalars"),
          "emit print_scalars");
    CHECK(cgx_emit_print_single_generic(mod, "_w27e_print_single_generic"),
          "emit print_single_generic");
    CHECK(cgx_emit_print_tri_generic(mod, "_w27e_print_tri_generic"),
          "emit print_tri_generic");
    CHECK(cgx_emit_print_format_tri_generic(mod, "_w27e_print_format_tri_generic"),
          "emit print_format_tri_generic");

    /* 3. Dynamic casts wired to runtime_cast_emit + direct class/ObjC wrappers */
    CHECK(cgx_emit_dynamic_cast_suite(mod, "_w27e_rc_"),
          "emit dynamic_cast_suite via runtime_cast_emit");
    CHECK(has_sym(mod, "_w27e_rc_cast_conditional") &&
          has_sym(mod, "_w27e_rc_cast_force") &&
          has_sym(mod, "_w27e_rc_cast_is") &&
          has_sym(mod, "_w27e_rc_cast_class"),
          "runtime_cast_emit symbols defined in module");
    CHECK(cgx_emit_dyn_cast_class(mod, "_w27e_dyn_cast_class"),
          "emit dyn_cast_class");
    CHECK(cgx_emit_dyn_cast_class_uncond(mod, "_w27e_dyn_cast_class_uncond"),
          "emit dyn_cast_class_uncond");
    CHECK(cgx_emit_dyn_cast_objc_class(mod, "_w27e_dyn_cast_objc_class"),
          "emit dyn_cast_objc_class");
    CHECK(cgx_emit_dyn_cast_objc_class_uncond(mod, "_w27e_dyn_cast_objc_class_uncond"),
          "emit dyn_cast_objc_class_uncond");
    CHECK(cgx_emit_cond_downcast_branch(mod, "_w27e_cond_downcast_branch"),
          "emit cond_downcast_branch");
    CHECK(cgx_emit_cond_downcast_class_branch(mod, "_w27e_cond_downcast_class_branch", 16),
          "emit cond_downcast_class_branch");

    /* 4. [weak]/[unowned] capture lists + general tuple arity (4..8 + labeled) */
    CHECK(cgx_emit_caplist_unowned_factory(mod, "_w27e_cap_unowned_mk", 16),
          "emit caplist_unowned_factory");
    CHECK(cgx_emit_caplist_weak_guard_let(mod, "_w27e_cap_weak_guard_mk", 16),
          "emit caplist_weak_guard_let");
    CHECK(cgx_emit_caplist_weak_unowned_mixed(mod, "_w27e_cap_mixed_mk", 16),
          "emit caplist_weak_unowned_mixed");
    CHECK(cgx_emit_caplist_unowned_call(mod, "_w27e_cap_unowned_call", 16),
          "emit caplist_unowned_call");

    CHECK(cgx_emit_tuple_make_4(mod, "_w27e_tuple_make_4"), "emit tuple_make_4");
    CHECK(cgx_emit_tuple_make_5(mod, "_w27e_tuple_make_5"), "emit tuple_make_5");
    CHECK(cgx_emit_tuple_make_6(mod, "_w27e_tuple_make_6"), "emit tuple_make_6");
    CHECK(cgx_emit_tuple_clone_8(mod, "_w27e_tuple_clone_8"), "emit tuple_clone_8");
    CHECK(cgx_emit_tuple_summarize_8(mod, "_w27e_tuple_summarize_8"), "emit tuple_summarize_8");
    CHECK(cgx_emit_tuple_generic_make_4(mod, "_w27e_tuple_generic_make_4"), "emit tuple_generic_make_4");
    CHECK(cgx_emit_tuple_generic_reverse_4(mod, "_w27e_tuple_generic_reverse_4"), "emit tuple_generic_reverse_4");

    const char *obj_path = "/tmp/w27e_e2e/Wave27EMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave27EMod.o");

    cg_mod_free(mod);
    free(mod);

    const char *caller_src =
        "import Foundation\n"
        "\n"
        "class BaseItem {\n"
        "    var value: Int\n"
        "    static var deinits: Int = 0\n"
        "    init(_ v: Int) { self.value = v }\n"
        "    deinit { BaseItem.deinits += 1 }\n"
        "}\n"
        "final class SubItem: BaseItem {\n"
        "    let label: String\n"
        "    init(_ v: Int, _ label: String) { self.label = label; super.init(v) }\n"
        "}\n"
        "struct PairRec: CustomStringConvertible {\n"
        "    let x: Int\n"
        "    let tag: String\n"
        "    var description: String { \"Pair(\\(x),\\(tag))\" }\n"
        "}\n"
        "enum Mode: CustomStringConvertible {\n"
        "    case idle\n"
        "    case active(Int, String)\n"
        "    var description: String {\n"
        "        switch self {\n"
        "        case .idle: return \"idle\"\n"
        "        case .active(let n, let s): return \"active:\\(n):\\(s)\"\n"
        "        }\n"
        "    }\n"
        "}\n"
        "struct CountdownSeq: Sequence {\n"
        "    let start: Int\n"
        "    let prefix: String\n"
        "    struct Iterator: IteratorProtocol {\n"
        "        var cur: Int\n"
        "        let prefix: String\n"
        "        mutating func next() -> String? {\n"
        "            guard cur > 0 else { return nil }\n"
        "            let out = \"\\(prefix)-\\(cur)\"\n"
        "            cur -= 1\n"
        "            return out\n"
        "        }\n"
        "    }\n"
        "    func makeIterator() -> Iterator { Iterator(cur: start, prefix: prefix) }\n"
        "}\n"
        "\n"
        "@_silgen_name(\"w27e_forin_array_generic\")\n"
        "func forInArrayGen<T>(_ arr: [T], _ visit: (T) -> Int) -> Int\n"
        "@_silgen_name(\"w27e_forin_array_str_ctrl\")\n"
        "func forInArrayStrCtrl(_ arr: [String], _ skip: String, _ stop: String) -> Int\n"
        "@_silgen_name(\"w27e_forin_dict_str_int\")\n"
        "func forInDictStrInt(_ dict: [String: Int], _ stopKey: String) -> (Int, Int)\n"
        "@_silgen_name(\"w27e_forin_dict_generic\")\n"
        "func forInDictGen<K: Hashable, V>(_ dict: [K: V], _ visit: (K, V) -> Bool) -> Int\n"
        "@_silgen_name(\"w27e_forin_string_chars\")\n"
        "func forInStrChars(_ s: String, _ stopChar: Character) -> Int\n"
        "@_silgen_name(\"w27e_forin_string_scalars\")\n"
        "func forInStrScalars(_ s: String, _ stopScalar: UInt32) -> (Int, UInt64)\n"
        "@_silgen_name(\"w27e_forin_set_str\")\n"
        "func forInSetStr(_ set: Set<String>, _ skip: String, _ stop: String) -> (Int, Int)\n"
        "@_silgen_name(\"w27e_forin_sequence_generic\")\n"
        "func forInSeqGen<S: Sequence>(_ seq: S, _ visit: (S.Element) -> Int) -> Int\n"
        "\n"
        "@_silgen_name(\"w27e_print_scalars\")\n"
        "func printScalars(_ i: Int, _ i8: Int8, _ i16: Int16, _ i32: Int32, _ i64: Int64,\n"
        "                  _ u: UInt, _ b: Bool, _ f: Float, _ d: Double, _ s: String,\n"
        "                  _ sep: String, _ term: String)\n"
        "@_silgen_name(\"w27e_print_single_generic\")\n"
        "func printSingleGen<T>(_ v: T, _ sep: String, _ term: String)\n"
        "@_silgen_name(\"w27e_print_tri_generic\")\n"
        "func printTriGen<A, B, C>(_ a: A, _ b: B, _ c: C, _ sep: String, _ term: String)\n"
        "@_silgen_name(\"w27e_print_format_tri_generic\")\n"
        "func printFmtTriGen<A, B, C>(_ a: A, _ b: B, _ c: C, _ sep: String, _ term: String) -> String\n"
        "\n"
        "@_silgen_name(\"w27e_rc_cast_conditional\") func rcMaybe<S, D>(_ s: S, _ t: D.Type) -> D?\n"
        "@_silgen_name(\"w27e_rc_cast_force\") func rcForce<S, D>(_ s: S, _ t: D.Type) -> D\n"
        "@_silgen_name(\"w27e_rc_cast_is\") func rcIs<S, D>(_ s: S, _ t: D.Type) -> Bool\n"
        "@_silgen_name(\"w27e_rc_cast_any\") func rcAny<D>(_ s: Any, _ t: D.Type) -> D?\n"
        "@_silgen_name(\"w27e_rc_is_any\") func rcIsAny<D>(_ s: Any, _ t: D.Type) -> Bool\n"
        "@_silgen_name(\"w27e_rc_cast_class\") func rcClass<D: AnyObject>(_ o: AnyObject, _ t: D.Type) -> D?\n"
        "@_silgen_name(\"w27e_dyn_cast_class\") func dynCastClass<D: AnyObject>(_ o: AnyObject, _ t: D.Type) -> D?\n"
        "@_silgen_name(\"w27e_dyn_cast_class_uncond\") func dynCastClassForce<D: AnyObject>(_ o: AnyObject, _ t: D.Type) -> D\n"
        "@_silgen_name(\"w27e_dyn_cast_objc_class\") func dynCastObjC(_ o: AnyObject, _ c: AnyClass) -> AnyObject?\n"
        "@_silgen_name(\"w27e_dyn_cast_objc_class_uncond\") func dynCastObjCForce(_ o: AnyObject, _ c: AnyClass) -> AnyObject\n"
        "@_silgen_name(\"w27e_cond_downcast_branch\") func condDowncast<S, D>(_ s: S, _ t: D.Type, _ ok: (D) -> Int, _ fail: () -> Int) -> Int\n"
        "@_silgen_name(\"w27e_cond_downcast_class_branch\") func condDowncastCls<D: AnyObject>(_ o: AnyObject, _ t: D.Type, _ fb: Int) -> Int\n"
        "\n"
        "@_silgen_name(\"w27e_cap_unowned_mk\") func capUnownedMk(_ obj: BaseItem) -> () -> Int\n"
        "@_silgen_name(\"w27e_cap_weak_guard_mk\") func capWeakGuardMk(_ obj: BaseItem) -> () -> Int\n"
        "@_silgen_name(\"w27e_cap_mixed_mk\") func capMixedMk(_ a: BaseItem, _ b: BaseItem, _ c: BaseItem) -> () -> (Int?, Int, Int)\n"
        "@_silgen_name(\"w27e_cap_unowned_call\") func capUnownedCall(_ obj: BaseItem) -> Int\n"
        "\n"
        "typealias Tup8 = (a: Int, b: Double, c: Bool, d: String, e: Int, f: Double, g: Bool, h: String)\n"
        "@_silgen_name(\"w27e_tuple_make_4\") func tupMake4(_ a: Int, _ b: Double, _ c: Bool, _ d: String) -> (a: Int, b: Double, c: Bool, d: String)\n"
        "@_silgen_name(\"w27e_tuple_make_5\") func tupMake5(_ a: Int, _ b: String, _ c: Double, _ d: Bool, _ e: Int) -> (Int, String, Double, Bool, Int)\n"
        "@_silgen_name(\"w27e_tuple_make_6\") func tupMake6(_ a: Int, _ b: Int, _ c: Double, _ d: Bool, _ e: String, _ f: String) -> (f0: Int, f1: Int, f2: Double, f3: Bool, f4: String, f5: String)\n"
        "@_silgen_name(\"w27e_tuple_clone_8\") func tupClone8(_ t: Tup8) -> Tup8\n"
        "@_silgen_name(\"w27e_tuple_summarize_8\") func tupSum8(_ t: Tup8) -> (Int, String)\n"
        "@_silgen_name(\"w27e_tuple_generic_make_4\") func tupGenMake4<A, B, C, D>(_ a: A, _ b: B, _ c: C, _ d: D) -> (a: A, b: B, c: C, d: D)\n"
        "@_silgen_name(\"w27e_tuple_generic_reverse_4\") func tupGenRev4<A, B, C, D>(_ t: (A, B, C, D)) -> (D, C, B, A)\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    let long1 = String(repeating: \"alpha-\", count: 4)\n"
        "    let long2 = String(repeating: \"bravo-\", count: 5)\n"
        "    let long3 = String(repeating: \"charlie-\", count: 3)\n"
        "\n"
        "    // 1. General for-in lowering\n"
        "    let sarr = [long1, \"skip-me-long-buffer-here\", long2, \"stop-me-long-buffer-here\", long3]\n"
        "    let gotArrCtrl = forInArrayStrCtrl(sarr, \"skip-me-long-buffer-here\", \"stop-me-long-buffer-here\")\n"
        "    check(gotArrCtrl == long1.count + long2.count, \"forInArrayStrCtrl skip/break\")\n"
        "    let gotArrGen = forInArrayGen(sarr) { s in\n"
        "        if s.hasPrefix(\"skip\") { return 0 }\n"
        "        if s.hasPrefix(\"stop\") { return -1 }\n"
        "        return s.count\n"
        "    }\n"
        "    check(gotArrGen == long1.count + long2.count, \"forInArrayGen continue/break\")\n"
        "    check(forInArrayGen([10, 20, 0, -5, 100]) { $0 } == 30, \"forInArrayGen Int\")\n"
        "\n"
        "    let dict: [String: Int] = [long1: 11, long2: 22, long3: 33]\n"
        "    var refKeySum = 0, refValSum = 0\n"
        "    for (k, v) in dict { refKeySum += k.count; refValSum += v }\n"
        "    let gd = forInDictStrInt(dict, \"never-matches-key-value\")\n"
        "    check(gd == (refKeySum, refValSum), \"forInDictStrInt full\")\n"
        "    let gdBreak = forInDictStrInt(dict, long2)\n"
        "    check(gdBreak.0 <= refKeySum && gdBreak.1 < refValSum, \"forInDictStrInt break\")\n"
        "    var gvSum = 0\n"
        "    let gvCnt = forInDictGen(dict) { k, v in gvSum += k.count + v; return true }\n"
        "    check(gvCnt == 3 && gvSum == refKeySum + refValSum, \"forInDictGen full\")\n"
        "    var gvStop = 0\n"
        "    let gvCnt2 = forInDictGen(dict) { _, v in gvStop += v; return false }\n"
        "    check(gvCnt2 == 1 && gvStop > 0, \"forInDictGen break after 1\")\n"
        "\n"
        "    let unicode = \"A\" + \"e\\u{0301}\" + \"\\u{1F600}\" + \"Z\" + long1\n"
        "    check(forInStrChars(unicode, \"\\0\") == unicode.count, \"forInStrChars full\")\n"
        "    check(forInStrChars(unicode, \"Z\") == 3, \"forInStrChars break at Z\")\n"
        "    var refScCnt = 0; var refScSum: UInt64 = 0\n"
        "    for sc in unicode.unicodeScalars { refScCnt += 1; refScSum &+= UInt64(sc.value) }\n"
        "    let gsc = forInStrScalars(unicode, 0)\n"
        "    check(gsc == (refScCnt, refScSum), \"forInStrScalars full\")\n"
        "    let gscBreak = forInStrScalars(unicode, 0x5A)\n"
        "    check(gscBreak.0 == 4, \"forInStrScalars break at 'Z' (A,e,combining,emoji)\")\n"
        "\n"
        "    let sset: Set<String> = [long1, \"skip-set-item-long-value\", long2]\n"
        "    let gst = forInSetStr(sset, \"skip-set-item-long-value\", \"never\")\n"
        "    check(gst == (2, long1.count + long2.count), \"forInSetStr skip\")\n"
        "    let gstBreak = forInSetStr(sset, \"nope\", long1)\n"
        "    check(gstBreak.0 < 3, \"forInSetStr break\")\n"
        "\n"
        "    let seq = CountdownSeq(start: 5, prefix: long1)\n"
        "    var seqRef = 0\n"
        "    for item in seq { seqRef += item.count }\n"
        "    let seqGot = forInSeqGen(seq) { $0.count }\n"
        "    check(seqGot == seqRef, \"forInSeqGen full\")\n"
        "    var seqSeen = 0\n"
        "    let seqBrk = forInSeqGen(seq) { item in seqSeen += 1; return seqSeen == 3 ? -1 : item.count }\n"
        "    check(seqSeen == 3 && seqBrk > 0 && seqBrk < seqRef, \"forInSeqGen break\")\n"
        "\n"
        "    // 2. General print(...) formatting\n"
        "    let rec = PairRec(x: 42, tag: long1)\n"
        "    let mode = Mode.active(7, \"go\")\n"
        "    let optNil: Int? = nil\n"
        "    let optSome: String? = long2\n"
        "    let arrInt = [1, 2, 3]\n"
        "    let tup3 = (10, true, \"hi\")\n"
        "    let fmt1 = printFmtTriGen(rec, mode, tup3, \" | \", \"!\\n\")\n"
        "    check(fmt1 == \"\\(rec) | \\(mode) | \\(tup3)!\\n\", \"printFmtTriGen struct/enum/tuple\")\n"
        "    let fmt2 = printFmtTriGen(optNil, optSome, arrInt, \",\", \"\")\n"
        "    check(fmt2 == \"\\(String(describing: optNil)),\\(String(describing: optSome)),\\(arrInt)\", \"printFmtTriGen opt/array\")\n"
        "    printScalars(-9, -2, -300, -40000, -5000000000, 99, true, 1.5, 2.25, \"ok\", \"|\", \"\\n\")\n"
        "    printSingleGen(mode, \" \", \"\\n\")\n"
        "    printTriGen(rec, optNil, arrInt, \" ; \", \"\\n\")\n"
        "\n"
        "    // 3. Dynamic casts & conditional downcasts\n"
        "    let sub = SubItem(77, long1)\n"
        "    let base = BaseItem(12)\n"
        "    check(rcIs(sub as BaseItem, SubItem.self), \"rcIs Base->Sub true\")\n"
        "    check(!rcIs(base, SubItem.self), \"rcIs Base->Sub false\")\n"
        "    check(rcMaybe(sub as BaseItem, SubItem.self)?.value == 77, \"rcMaybe ok\")\n"
        "    check(rcMaybe(base, SubItem.self) == nil, \"rcMaybe nil\")\n"
        "    check(rcForce(sub as BaseItem, SubItem.self) === sub, \"rcForce ok\")\n"
        "    check(rcIsAny(long1 as Any, String.self) && !rcIsAny(42 as Any, String.self), \"rcIsAny\")\n"
        "    check(rcAny(long1 as Any, String.self) == long1, \"rcAny String\")\n"
        "    check(rcClass(sub, SubItem.self) === sub && rcClass(base, SubItem.self) == nil, \"rcClass\")\n"
        "    check(dynCastClass(sub, SubItem.self) === sub, \"dynCastClass ok\")\n"
        "    check(dynCastClass(base, SubItem.self) == nil, \"dynCastClass nil\")\n"
        "    check(dynCastClassForce(sub, SubItem.self) === sub, \"dynCastClassForce ok\")\n"
        "    let nsStr: AnyObject = \"hello-objc\" as NSString\n"
        "    let nsNum: AnyObject = NSNumber(value: 7)\n"
        "    check((dynCastObjC(nsStr, NSString.self) as? String) == \"hello-objc\", \"dynCastObjC ok\")\n"
        "    check(dynCastObjC(nsNum, NSString.self) == nil, \"dynCastObjC nil\")\n"
        "    check((dynCastObjCForce(nsStr, NSString.self) as? String) == \"hello-objc\", \"dynCastObjCForce ok\")\n"
        "    check(condDowncast(long1 as Any, String.self, { $0.count }, { -1 }) == long1.count, \"condDowncast ok\")\n"
        "    check(condDowncast(42 as Any, String.self, { $0.count }, { -1 }) == -1, \"condDowncast fail\")\n"
        "    check(condDowncastCls(sub, SubItem.self, -9) == 77, \"condDowncastCls ok\")\n"
        "    check(condDowncastCls(base, SubItem.self, -9) == -9, \"condDowncastCls fail\")\n"
        "\n"
        "    // 4. [weak]/[unowned] capture lists\n"
        "    BaseItem.deinits = 0\n"
        "    do {\n"
        "        let obj = BaseItem(55)\n"
        "        check(capUnownedCall(obj) == 55, \"capUnownedCall parity\")\n"
        "        let fn = capUnownedMk(obj)\n"
        "        check(fn() == 55, \"capUnownedMk live\")\n"
        "        obj.value = 88\n"
        "        check(fn() == 88, \"capUnownedMk sees mutation\")\n"
        "    }\n"
        "    check(BaseItem.deinits == 1, \"capUnowned releases cleanly\")\n"
        "\n"
        "    BaseItem.deinits = 0\n"
        "    var wkFn: (() -> Int)?\n"
        "    do {\n"
        "        let obj = BaseItem(31)\n"
        "        wkFn = capWeakGuardMk(obj)\n"
        "        check(wkFn!() == 31, \"capWeakGuardMk live\")\n"
        "    }\n"
        "    check(BaseItem.deinits == 1, \"weak does not retain\")\n"
        "    check(wkFn!() == -1, \"capWeakGuardMk returns -1 after deinit\")\n"
        "    wkFn = nil\n"
        "\n"
        "    BaseItem.deinits = 0\n"
        "    do {\n"
        "        let b = BaseItem(20)\n"
        "        var mixedFn: (() -> (Int?, Int, Int))?\n"
        "        do {\n"
        "            let a = BaseItem(10)\n"
        "            let c = BaseItem(30)\n"
        "            mixedFn = capMixedMk(a, b, c)\n"
        "            let r1 = mixedFn!()\n"
        "            check(r1.0 == 10 && r1.1 == 20 && r1.2 == 30, \"mixed [weak a, unowned b, c] all live\")\n"
        "        }\n"
        "        let r2 = mixedFn!()\n"
        "        check(r2.0 == nil && r2.1 == 20 && r2.2 == 30, \"mixed weak nil, unowned live, strong kept alive\")\n"
        "        check(BaseItem.deinits == 1, \"only a deallocated while mixedFn alive\")\n"
        "        mixedFn = nil\n"
        "        check(BaseItem.deinits == 2, \"c deallocated when mixedFn released\")\n"
        "    }\n"
        "    check(BaseItem.deinits == 3, \"b deallocated on scope exit\")\n"
        "\n"
        "    // 5. General tuple arity (4, 5, 6, 8 + labeled + generic)\n"
        "    let t4 = tupMake4(11, 2.5, true, long1)\n"
        "    check(t4.a == 11 && t4.b == 2.5 && t4.c && t4.d == long1, \"tupMake4 labeled\")\n"
        "    let t5 = tupMake5(1, long2, 3.5, false, 99)\n"
        "    check(t5.0 == 1 && t5.1 == long2 && t5.2 == 3.5 && !t5.3 && t5.4 == 99, \"tupMake5\")\n"
        "    let t6 = tupMake6(10, 20, 4.25, true, long1, long2)\n"
        "    check(t6.f0 == 10 && t6.f1 == 20 && t6.f2 == 4.25 && t6.f3 && t6.f4 == long1 && t6.f5 == long2, \"tupMake6\")\n"
        "    let src8: Tup8 = (a: 3, b: 1.9, c: true, d: long1, e: 7, f: 4.1, g: true, h: long2)\n"
        "    let dst8 = tupClone8(src8)\n"
        "    check(dst8.a == 3 && dst8.b == 1.9 && dst8.c && dst8.d == long1 && dst8.e == 7 && dst8.f == 4.1 && dst8.g && dst8.h == long2, \"tupClone8\")\n"
        "    let sum8 = tupSum8(src8)\n"
        "    check(sum8.0 == (3 + 7 + 1 + 4 + 1 + 2) && sum8.1 == \"\\(long1):\\(long2)\", \"tupSum8\")\n"
        "    let gt4 = tupGenMake4(9, long1, true, rec)\n"
        "    check(gt4.a == 9 && gt4.b == long1 && gt4.c && gt4.d.x == 42, \"tupGenMake4 runtime metadata\")\n"
        "    let gr4 = tupGenRev4((100, long1, mode, long2))\n"
        "    check(gr4.0 == long2 && gr4.3 == 100 && gr4.2 == long1 && \"\\(gr4.1)\" == \"\\(mode)\", \"tupGenRev4 runtime metadata\")\n"
        "\n"
        "    // 6. ARC stress loop (150 iterations, 0 leaks expected)\n"
        "    BaseItem.deinits = 0\n"
        "    var acc = 0\n"
        "    for i in 0..<150 {\n"
        "        let s1 = \"stress-a-\\(i)-heap-string-payload\"\n"
        "        let s2 = \"stress-b-\\(i)-heap-string-payload\"\n"
        "        acc += forInArrayStrCtrl([s1, s2], \"x\", \"y\")\n"
        "        acc += forInDictStrInt([s1: i, s2: i + 1], \"none\").1\n"
        "        acc += forInStrChars(s1, \"\\0\")\n"
        "        acc += forInStrScalars(s2, 0).0\n"
        "        acc += forInSetStr([s1, s2], \"x\", \"y\").1\n"
        "        acc += forInSeqGen(CountdownSeq(start: 3, prefix: s1)) { $0.count }\n"
        "        acc += printFmtTriGen(PairRec(x: i, tag: s1), Mode.active(i, s2), [i, i+1], \",\", \"\").count\n"
        "        let o1 = BaseItem(i)\n"
        "        acc += capUnownedCall(o1)\n"
        "        acc += tupSum8((a: i, b: 1.0, c: i % 2 == 0, d: s1, e: 2, f: 2.0, g: false, h: s2)).0\n"
        "    }\n"
        "    check(BaseItem.deinits == 150 && acc > 0, \"stress all 150 BaseItem freed\")\n"
        "    print(\"SWIFT_W27E_OK\")\n"
        "}\n"
        "\n"
        "runTests()\n";
    write_file("/tmp/w27e_e2e/caller.swift", caller_src);

    printf("=== Wave-27E Swift 6.4.4 Integration (-Onone & -O) ===\n");
    char out[16384];
    int rc;

    const char *exp_scalars = "-9|-2|-300|-40000|-5000000000|99|true|1.5|2.25|ok\n";
    const char *exp_single = "active:7:go\n";
    const char *exp_tri = "Pair(42,alpha-alpha-alpha-alpha-) ; nil ; [1, 2, 3]\n";

    /* -Onone */
    rc = run_capture("xcrun swiftc -Onone -c /tmp/w27e_e2e/caller.swift "
                     "-o /tmp/w27e_e2e/caller_onone.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -Onone -c caller.swift");

    rc = run_capture("xcrun swiftc -Onone -o /tmp/w27e_e2e/test_bin_onone /tmp/w27e_e2e/caller_onone.o "
                     "/tmp/w27e_e2e/Wave27EMod.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link test_bin_onone");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w27e_e2e/test_bin_onone 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W27E_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W27E_OK") != NULL, "Swift -Onone test_bin_onone succeeded");
    CHECK(strstr(out, exp_scalars) != NULL, "-Onone printScalars exact output");
    CHECK(strstr(out, exp_single) != NULL, "-Onone printSingleGen enum output");
    CHECK(strstr(out, exp_tri) != NULL, "-Onone printTriGen struct/opt/array output");

    /* -O */
    rc = run_capture("xcrun swiftc -O -c /tmp/w27e_e2e/caller.swift "
                     "-o /tmp/w27e_e2e/caller_o.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -O -c caller.swift");

    rc = run_capture("xcrun swiftc -O -o /tmp/w27e_e2e/test_bin_o /tmp/w27e_e2e/caller_o.o "
                     "/tmp/w27e_e2e/Wave27EMod.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link test_bin_o");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w27e_e2e/test_bin_o 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W27E_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W27E_OK") != NULL, "Swift -O test_bin_o succeeded");
    CHECK(strstr(out, exp_scalars) != NULL, "-O printScalars exact output");
    CHECK(strstr(out, exp_single) != NULL, "-O printSingleGen enum output");
    CHECK(strstr(out, exp_tri) != NULL, "-O printTriGen struct/opt/array output");

    /* leaks -atExit on -O binary */
    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w27e_e2e/test_bin_o 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave27e: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
