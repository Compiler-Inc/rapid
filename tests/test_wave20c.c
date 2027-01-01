/*
 * test_wave20c.c — End-to-end verification for Wave-20C enum conformance helpers:
 *   - cg_emit_enum_derived_equals (fieldless, scalar, String, Optional, tuple payloads)
 *   - cg_emit_enum_hashable (hash(into:), hashValue, _rawHashValue(seed:), Set, Dictionary)
 *   - cg_emit_enum_case_iterable (fieldless immortal array buffer, generic CaseIterable)
 *   - Idempotency, NULL safety, payload-enum rejection for CaseIterable
 *   - Real Apple swiftc 6.4.4 caller execution + leaks -atExit (0 leaked bytes)
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"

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

static void add_case1(CgTupleEnumDesc *e, const char *name, CgGenFieldKind k) {
    CgTupleEnumCase *c = &e->cases[e->ncases++];
    memset(c, 0, sizeof(*c));
    c->name = name;
    c->nfields = 1;
    c->fields[0].kind = k;
}

static void add_case2(CgTupleEnumDesc *e, const char *name, CgGenFieldKind k0, CgGenFieldKind k1) {
    CgTupleEnumCase *c = &e->cases[e->ncases++];
    memset(c, 0, sizeof(*c));
    c->name = name;
    c->nfields = 2;
    c->fields[0].kind = k0;
    c->fields[1].kind = k1;
}

int main(void) {
    const char *work_dir = "/tmp/w20c_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    CgTupleEnumDesc *ed = (CgTupleEnumDesc *)calloc(1, sizeof(*ed));
    if (!mod || !ed) {
        free(mod);
        free(ed);
        fprintf(stderr, "OOM\n");
        return 1;
    }

    cg_mod_init(mod, "Wave20CMod");

    printf("=== Wave-20C Unit & API Checks ===\n");
    CHECK(!cg_emit_enum_derived_equals(NULL, ed), "eq rejects NULL mod");
    CHECK(!cg_emit_enum_derived_equals(mod, NULL), "eq rejects NULL desc");
    CHECK(!cg_emit_enum_hashable(NULL, ed), "hash rejects NULL mod");
    CHECK(!cg_emit_enum_hashable(mod, NULL), "hash rejects NULL desc");
    CHECK(!cg_emit_enum_case_iterable(NULL, ed), "case_iterable rejects NULL mod");
    CHECK(!cg_emit_enum_case_iterable(mod, NULL), "case_iterable rejects NULL desc");

    /* 1. Solo: 1-case fieldless enum (size=0, stride=1) — standalone helpers */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Solo";
    ed->is_public = true;
    add_empty_case(ed, "only");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Solo metadata");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "emit Solo derived equals");
    CHECK(cg_emit_enum_hashable(mod, ed), "emit Solo hashable");
    CHECK(cg_emit_enum_case_iterable(mod, ed), "emit Solo case_iterable");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "Solo derived equals idempotent");
    CHECK(cg_emit_enum_hashable(mod, ed), "Solo hashable idempotent");
    CHECK(cg_emit_enum_case_iterable(mod, ed), "Solo case_iterable idempotent");

    /* 2. Color: 4-case fieldless enum — standalone helpers */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Color";
    ed->is_public = true;
    add_empty_case(ed, "red");
    add_empty_case(ed, "green");
    add_empty_case(ed, "blue");
    add_empty_case(ed, "yellow");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Color metadata");
    /* Call hashable BEFORE derived_equals to verify auto-dependency synthesis. */
    CHECK(cg_emit_enum_hashable(mod, ed), "emit Color hashable (auto-emits Equatable)");
    CHECK(has_sym(mod, "_$s10Wave20CMod5ColorOSQAAMc"), "Color SQAAMc auto-emitted");
    CHECK(has_sym(mod, "_$s10Wave20CMod5ColorOSHAAMc"), "Color SHAAMc emitted");
    CHECK(cg_emit_enum_case_iterable(mod, ed), "emit Color case_iterable");
    CHECK(has_sym(mod, "_$s10Wave20CMod5ColorOs12CaseIterableAAMc"), "Color CaseIterable Mc emitted");
    CHECK(has_sym(mod, "_$s10Wave20CMod5ColorO8allCasesSayACGvgZ"), "Color allCases getter emitted");
    CHECK(has_sym(mod, "_$s10Wave20CMod5ColorO21__derived_enum_equalsySbAC_ACtFZ"), "Color __derived_enum_equals emitted");

    /* 3. ScalarMsg: single-payload Int + 2 empty cases — standalone helpers */
    memset(ed, 0, sizeof(*ed));
    ed->name = "ScalarMsg";
    ed->is_public = true;
    add_case1(ed, "num", CG_GFIELD_INT);
    add_empty_case(ed, "idle");
    add_empty_case(ed, "done");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit ScalarMsg metadata");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "emit ScalarMsg derived equals");
    CHECK(cg_emit_enum_hashable(mod, ed), "emit ScalarMsg hashable");
    CHECK(!cg_emit_enum_case_iterable(mod, ed), "ScalarMsg rejects case_iterable (payload enum)");

    /* 4. StrMsg: single-payload String + 1 empty case — delegated through cg_emit_tuple_enum */
    memset(ed, 0, sizeof(*ed));
    ed->name = "StrMsg";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    add_case1(ed, "text", CG_GFIELD_STRING);
    add_empty_case(ed, "empty");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit StrMsg (delegated eq/hash)");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "StrMsg eq idempotent after tuple_enum");
    CHECK(cg_emit_enum_hashable(mod, ed), "StrMsg hash idempotent after tuple_enum");

    /* 5. OptPayload: multi-payload with Int?, String?, Double, Bool, 2 empty cases */
    memset(ed, 0, sizeof(*ed));
    ed->name = "OptPayload";
    ed->is_public = true;
    add_case1(ed, "optInt", CG_GFIELD_OPT_INT);
    add_case1(ed, "optStr", CG_GFIELD_OPT_STRING);
    add_case1(ed, "dbl", CG_GFIELD_DOUBLE);
    add_case1(ed, "flag", CG_GFIELD_BOOL);
    add_empty_case(ed, "none");
    add_empty_case(ed, "reset");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit OptPayload metadata");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "emit OptPayload derived equals");
    CHECK(cg_emit_enum_hashable(mod, ed), "emit OptPayload hashable");

    /* 6. OptStrOnly: single-payload String? + 1 empty case (xi_base=1) */
    memset(ed, 0, sizeof(*ed));
    ed->name = "OptStrOnly";
    ed->is_public = true;
    add_case1(ed, "maybe", CG_GFIELD_OPT_STRING);
    add_empty_case(ed, "absent");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit OptStrOnly metadata");
    CHECK(cg_emit_enum_derived_equals(mod, ed), "emit OptStrOnly derived equals");
    CHECK(cg_emit_enum_hashable(mod, ed), "emit OptStrOnly hashable");

    /* 7. MixedTuple: multi-payload with (Int, String), String, empty */
    memset(ed, 0, sizeof(*ed));
    ed->name = "MixedTuple";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    add_case2(ed, "pair", CG_GFIELD_INT, CG_GFIELD_STRING);
    add_case1(ed, "single", CG_GFIELD_STRING);
    add_empty_case(ed, "empty");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit MixedTuple (delegated eq/hash)");

    const char *obj_path = "/tmp/w20c_e2e/Wave20CMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave20CMod.o");

    free(ed);
    cg_mod_free(mod);
    free(mod);

    /* Write matching Swift interface (used strictly to produce .swiftmodule for caller typechecking). */
    const char *iface =
        "public enum Solo: Equatable, Hashable, CaseIterable {\n"
        "    case only\n"
        "}\n"
        "public enum Color: Equatable, Hashable, CaseIterable {\n"
        "    case red, green, blue, yellow\n"
        "}\n"
        "public enum ScalarMsg: Equatable, Hashable {\n"
        "    case num(Int)\n"
        "    case idle\n"
        "    case done\n"
        "}\n"
        "public enum StrMsg: Equatable, Hashable {\n"
        "    case text(String)\n"
        "    case empty\n"
        "}\n"
        "public enum OptPayload: Equatable, Hashable {\n"
        "    case optInt(Int?)\n"
        "    case optStr(String?)\n"
        "    case dbl(Double)\n"
        "    case flag(Bool)\n"
        "    case none\n"
        "    case reset\n"
        "}\n"
        "public enum OptStrOnly: Equatable, Hashable {\n"
        "    case maybe(String?)\n"
        "    case absent\n"
        "}\n"
        "public enum MixedTuple: Equatable, Hashable {\n"
        "    case pair(Int, String)\n"
        "    case single(String)\n"
        "    case empty\n"
        "}\n";
    write_file("/tmp/w20c_e2e/iface.swift", iface);

    const char *caller =
        "import Wave20CMod\n"
        "\n"
        "func genEq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "func genNe<T: Equatable>(_ a: T, _ b: T) -> Bool { return a != b }\n"
        "func genHash<T: Hashable>(_ a: T) -> Int { return a.hashValue }\n"
        "func genRawHash<T: Hashable>(_ a: T, _ seed: Int) -> Int { return a._rawHashValue(seed: seed) }\n"
        "func genAllCount<T: CaseIterable>(_ t: T.Type) -> Int { return t.allCases.count }\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    // Solo (1-case fieldless)\n"
        "    check(Solo.only == Solo.only, \"Solo ==\")\n"
        "    check(!(Solo.only != Solo.only), \"Solo !=\")\n"
        "    check(genEq(Solo.only, Solo.only), \"Solo generic ==\")\n"
        "    check(Solo.allCases.count == 1, \"Solo allCases count\")\n"
        "    check(genAllCount(Solo.self) == 1, \"Solo generic allCases count\")\n"
        "    let soloSet: Set<Solo> = [.only, .only]\n"
        "    check(soloSet.count == 1 && soloSet.contains(.only), \"Solo Set\")\n"
        "    var soloDict: [Solo: Int] = [.only: 7]\n"
        "    check(soloDict[.only] == 7, \"Solo Dict\")\n"
        "    soloDict[.only] = 9\n"
        "    check(soloDict[.only] == 9, \"Solo Dict update\")\n"
        "    check(genRawHash(Solo.only, 42) == genRawHash(Solo.only, 42), \"Solo rawHash\")\n"
        "\n"
        "    // Color (4-case fieldless)\n"
        "    check(Color.red == Color.red && Color.red != Color.blue, \"Color ==/!=\")\n"
        "    check(genEq(Color.green, Color.green) && genNe(Color.green, Color.yellow), \"Color generic ==/!=\")\n"
        "    check(Color.allCases == [.red, .green, .blue, .yellow], \"Color allCases order\")\n"
        "    check(genAllCount(Color.self) == 4, \"Color generic allCases count\")\n"
        "    let colorSet: Set<Color> = [.red, .green, .red, .blue, .yellow]\n"
        "    check(colorSet.count == 4 && colorSet.contains(.blue), \"Color Set\")\n"
        "    var colorDict: [Color: Int] = [.red: 1, .green: 2, .blue: 3]\n"
        "    colorDict[.yellow] = 4\n"
        "    check(colorDict.count == 4 && colorDict[.yellow] == 4 && colorDict[.green] == 2, \"Color Dict\")\n"
        "    check(genHash(Color.red) == Color.red.hashValue, \"Color hashValue\")\n"
        "    check(genRawHash(Color.blue, 123) == genRawHash(Color.blue, 123), \"Color rawHash\")\n"
        "\n"
        "    // ScalarMsg (single-payload Int + 2 empty)\n"
        "    check(ScalarMsg.num(42) == ScalarMsg.num(42), \"ScalarMsg num ==\")\n"
        "    check(ScalarMsg.num(42) != ScalarMsg.num(99), \"ScalarMsg num !=\")\n"
        "    check(ScalarMsg.idle == ScalarMsg.idle && ScalarMsg.idle != ScalarMsg.done, \"ScalarMsg empty ==/!=\")\n"
        "    check(ScalarMsg.num(0) != ScalarMsg.idle, \"ScalarMsg num vs idle\")\n"
        "    check(genEq(ScalarMsg.num(-5), ScalarMsg.num(-5)), \"ScalarMsg generic ==\")\n"
        "    let smSet: Set<ScalarMsg> = [.num(1), .num(2), .num(1), .idle, .done, .idle]\n"
        "    check(smSet.count == 4 && smSet.contains(.num(2)) && smSet.contains(.done), \"ScalarMsg Set\")\n"
        "    let smDict: [ScalarMsg: Int] = [.num(10): 100, .idle: 200, .done: 300]\n"
        "    check(smDict[.num(10)] == 100 && smDict[.done] == 300 && smDict[.num(99)] == nil, \"ScalarMsg Dict\")\n"
        "\n"
        "    // StrMsg (single-payload String + empty)\n"
        "    let longA = String(repeating: \"alpha-\", count: 8)\n"
        "    let longB = String(repeating: \"alpha-\", count: 8)\n"
        "    check(StrMsg.text(longA) == StrMsg.text(longB), \"StrMsg heap String ==\")\n"
        "    check(StrMsg.text(\"hi\") != StrMsg.text(\"bye\"), \"StrMsg String !=\")\n"
        "    check(StrMsg.text(\"\") != StrMsg.empty, \"StrMsg emptyString vs empty\")\n"
        "    check(StrMsg.empty == StrMsg.empty, \"StrMsg empty ==\")\n"
        "    let stSet: Set<StrMsg> = [.text(longA), .text(longB), .text(\"\"), .empty]\n"
        "    check(stSet.count == 3 && stSet.contains(.text(\"\")), \"StrMsg Set\")\n"
        "    let stDict: [StrMsg: Int] = [.text(longA): 55, .empty: 66]\n"
        "    check(stDict[.text(longB)] == 55 && stDict[.empty] == 66, \"StrMsg Dict\")\n"
        "\n"
        "    // OptPayload (multi-payload Int?, String?, Double, Bool, 2 empty)\n"
        "    check(OptPayload.optInt(42) == OptPayload.optInt(42), \"OptPayload optInt some ==\")\n"
        "    check(OptPayload.optInt(42) != OptPayload.optInt(nil), \"OptPayload optInt some vs nil\")\n"
        "    check(OptPayload.optInt(nil) == OptPayload.optInt(nil), \"OptPayload optInt nil ==\")\n"
        "    check(OptPayload.optStr(longA) == OptPayload.optStr(longB), \"OptPayload optStr heap ==\")\n"
        "    check(OptPayload.optStr(\"\") != OptPayload.optStr(nil), \"OptPayload optStr empty vs nil\")\n"
        "    check(OptPayload.optStr(nil) == OptPayload.optStr(nil), \"OptPayload optStr nil ==\")\n"
        "    check(OptPayload.dbl(-0.0) == OptPayload.dbl(0.0), \"OptPayload -0.0 == +0.0\")\n"
        "    check(OptPayload.dbl(.nan) != OptPayload.dbl(.nan), \"OptPayload NaN != NaN\")\n"
        "    check(OptPayload.flag(true) != OptPayload.flag(false), \"OptPayload Bool !=\")\n"
        "    check(OptPayload.none != OptPayload.reset && OptPayload.none == OptPayload.none, \"OptPayload empty cases\")\n"
        "    let opSet: Set<OptPayload> = [\n"
        "        .optInt(7), .optInt(nil), .optInt(7),\n"
        "        .optStr(longA), .optStr(longB), .optStr(nil), .optStr(\"\"),\n"
        "        .dbl(-0.0), .dbl(0.0), .flag(true), .flag(false), .none, .reset\n"
        "    ]\n"
        "    check(opSet.count == 10, \"OptPayload Set count=\\(opSet.count)\")\n"
        "    let opDict: [OptPayload: Int] = [\n"
        "        .optInt(nil): 1, .optStr(nil): 2, .optStr(longA): 3, .dbl(0.0): 4, .reset: 5\n"
        "    ]\n"
        "    check(opDict[.optStr(longB)] == 3 && opDict[.dbl(-0.0)] == 4 && opDict[.reset] == 5, \"OptPayload Dict\")\n"
        "\n"
        "    // OptStrOnly (single-payload String? + empty, xi_base=1)\n"
        "    check(OptStrOnly.maybe(nil) == OptStrOnly.maybe(nil), \"OptStrOnly maybe(nil) ==\")\n"
        "    check(OptStrOnly.maybe(nil) != OptStrOnly.absent, \"OptStrOnly maybe(nil) != absent\")\n"
        "    check(OptStrOnly.maybe(longA) == OptStrOnly.maybe(longB), \"OptStrOnly heap ==\")\n"
        "    check(OptStrOnly.absent == OptStrOnly.absent, \"OptStrOnly absent ==\")\n"
        "    let osSet: Set<OptStrOnly> = [.maybe(nil), .maybe(\"\"), .maybe(longA), .maybe(longB), .absent]\n"
        "    check(osSet.count == 4, \"OptStrOnly Set\")\n"
        "\n"
        "    // MixedTuple (multi-payload tuple with ARC String)\n"
        "    check(MixedTuple.pair(1, longA) == MixedTuple.pair(1, longB), \"MixedTuple pair ==\")\n"
        "    check(MixedTuple.pair(1, longA) != MixedTuple.pair(2, longA), \"MixedTuple pair !=\")\n"
        "    check(MixedTuple.single(longA) == MixedTuple.single(longB), \"MixedTuple single ==\")\n"
        "    check(MixedTuple.empty == MixedTuple.empty, \"MixedTuple empty ==\")\n"
        "    let mtSet: Set<MixedTuple> = [.pair(1, longA), .pair(1, longB), .single(longA), .empty]\n"
        "    check(mtSet.count == 3, \"MixedTuple Set\")\n"
        "    let mtDict: [MixedTuple: Int] = [.pair(1, longA): 11, .single(longA): 22, .empty: 33]\n"
        "    check(mtDict[.pair(1, longB)] == 11 && mtDict[.single(longB)] == 22 && mtDict[.empty] == 33, \"MixedTuple Dict\")\n"
        "\n"
        "    // ARC & Set/Dict stress loop\n"
        "    var acc = 0\n"
        "    for i in 0..<200 {\n"
        "        let s = \"item-\\(i)-padding-payload-to-heap-alloc\"\n"
        "        let v: OptPayload = .optStr(s)\n"
        "        let w: OptPayload = .optStr(String(s))\n"
        "        if v == w && v.hashValue == w.hashValue { acc += 1 }\n"
        "        let d: [MixedTuple: Int] = [.pair(i, s): i]\n"
        "        if d[.pair(i, String(s))] == i { acc += 1 }\n"
        "    }\n"
        "    check(acc == 400, \"ARC stress loop acc=\\(acc)\")\n"
        "    print(\"SWIFT_ALL_OK\")\n"
        "}\n"
        "\n"
        "runTests()\n";
    write_file("/tmp/w20c_e2e/caller.swift", caller);

    printf("=== Wave-20C Swift 6.4.4 Integration ===\n");
    char out[8192];
    int rc;

    rc = run_capture("swiftc -parse-as-library -emit-module -module-name Wave20CMod "
                     "-o /tmp/w20c_e2e/Wave20CMod.swiftmodule /tmp/w20c_e2e/iface.swift 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -emit-module Wave20CMod.swiftmodule");

    rc = run_capture("swiftc -I /tmp/w20c_e2e -c /tmp/w20c_e2e/caller.swift "
                     "-o /tmp/w20c_e2e/caller.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -c caller.swift");

    rc = run_capture("swiftc -o /tmp/w20c_e2e/test_bin /tmp/w20c_e2e/caller.o "
                     "/tmp/w20c_e2e/Wave20CMod.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link caller.o + Wave20CMod.o");

    rc = run_capture("perl -e 'alarm 5; exec @ARGV' /tmp/w20c_e2e/test_bin 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_ALL_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_ALL_OK") != NULL, "Swift runtime test_bin succeeded");

    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w20c_e2e/test_bin 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave20c: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
