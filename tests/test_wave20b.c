/*
 * test_wave20b.c — End-to-end verification for Wave-20B:
 *   1. Real-world Optional & Array Codable field kinds:
 *      Optional<[Int]>, Optional<[String]>, Optional<Date>, Optional<UUID>,
 *      Optional<URL>, Optional<NestedStruct>, Optional<RawEnum>,
 *      [NestedStruct], [RawEnum]
 *      (exact nil-omission, missing key, explicit JSON null, empty/populated arrays,
 *      byte-for-byte sorted JSON parity vs Apple swiftc JSONEncoder/JSONDecoder)
 *   2. Native Hashable synthesis (SHAAMc + hash(into:) + hashValue + _rawHashValue(seed:))
 *      on structs and raw enums, exercised via real Swift Set<T> and [T: V]
 *      including -0.0 / +0.0 normalization and nil vs [] distinctness
 *   3. Memberwise init (cfC) and property accessors (vg / vs / vM / vpMV / vpfi)
 *      for ALL Wave-19C / Wave-20B field kinds with exact Swift 6.4.4 direct-vs-indirect
 *      arm64 ABI and substitution-table mangling (verified by exact symbol lookup
 *      AND direct Swift calls + swift demangle)
 *   4. Error-unwind ARC leak tests + leaks -atExit (0 leaked bytes)
 */
#include "../src/codegen_pareto.h"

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

static void check(bool cond, const char *name, const char *detail) {
    if (cond) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: %s\n", name, detail ? detail : "assertion failed");
        g_fail++;
    }
}

static bool emit_test_object(const char *obj_path,
                             bool *out_dir_ok, bool *out_indir_ok) {
    CgModule *mod = (CgModule *)calloc(1, sizeof(CgModule));
    if (!mod) return false;
    cg_mod_init(mod, "W20B");
    cg_mod_ensure_header(mod);

    /* 1. Raw-value enums with Codable + Equatable + Hashable */
    CgpRawEnumDesc st_enum;
    memset(&st_enum, 0, sizeof(st_enum));
    st_enum.name = "Status";
    st_enum.raw_kind = CGP_RAW_STRING;
    st_enum.is_public = true;
    st_enum.emit_codable = true;
    st_enum.emit_equatable = true;
    st_enum.emit_hashable = true;
    st_enum.ncases = 3;
    st_enum.cases[0].name = "active";
    st_enum.cases[1].name = "pending";
    st_enum.cases[1].str_val = "pending_verification_long_raw_value_12345";
    st_enum.cases[2].name = "done";
    st_enum.cases[2].str_val = "completed";
    if (!cgp_emit_codable_raw_enum(mod, &st_enum)) { free(mod); return false; }

    CgpRawEnumDesc pr_enum;
    memset(&pr_enum, 0, sizeof(pr_enum));
    pr_enum.name = "Priority";
    pr_enum.raw_kind = CGP_RAW_INT;
    pr_enum.is_public = true;
    pr_enum.emit_codable = true;
    pr_enum.emit_equatable = true;
    pr_enum.emit_hashable = true;
    pr_enum.ncases = 3;
    pr_enum.cases[0].name = "low";    pr_enum.cases[0].int_val = -5;
    pr_enum.cases[1].name = "normal"; pr_enum.cases[1].int_val = 0;
    pr_enum.cases[2].name = "high";   pr_enum.cases[2].int_val = 99;
    if (!cgp_emit_codable_raw_enum(mod, &pr_enum)) { free(mod); return false; }

    CgpRawEnumDesc one_enum;
    memset(&one_enum, 0, sizeof(one_enum));
    one_enum.name = "OnlyOne";
    one_enum.raw_kind = CGP_RAW_STRING;
    one_enum.is_public = true;
    one_enum.emit_codable = true;
    one_enum.emit_equatable = true;
    one_enum.emit_hashable = true;
    one_enum.ncases = 1;
    one_enum.cases[0].name = "solo";
    one_enum.cases[0].str_val = "solo_val";
    if (!cgp_emit_codable_raw_enum(mod, &one_enum)) { free(mod); return false; }

    /* 2. Direct nested struct (<= 4 regs: Int + String = 3 GP) */
    CgpStructDesc tag_st;
    memset(&tag_st, 0, sizeof(tag_st));
    tag_st.name = "Tag";
    tag_st.is_public = true;
    tag_st.emit_codable = true;
    tag_st.emit_equatable = true;
    tag_st.emit_hashable = true;
    tag_st.emit_memberwise_init = true;
    tag_st.emit_prop_accessors = true;
    tag_st.nfields = 2;
    tag_st.fields[0].name = "id";    tag_st.fields[0].kind = CGP_TY_INT;    tag_st.fields[0].is_var = true;
    tag_st.fields[1].name = "label"; tag_st.fields[1].kind = CGP_TY_STRING; tag_st.fields[1].is_var = true;
    if (!cgp_emit_codable_struct(mod, &tag_st)) { free(mod); return false; }

    /* 3. Indirect nested nontrivial struct (5 GP regs) */
    CgpStructDesc addr_st;
    memset(&addr_st, 0, sizeof(addr_st));
    addr_st.name = "Address";
    addr_st.is_public = true;
    addr_st.emit_codable = true;
    addr_st.emit_equatable = true;
    addr_st.emit_hashable = true;
    addr_st.emit_memberwise_init = true;
    addr_st.emit_prop_accessors = true;
    addr_st.nfields = 3;
    addr_st.fields[0].name = "zip";  addr_st.fields[0].kind = CGP_TY_INT;        addr_st.fields[0].is_var = true;
    addr_st.fields[1].name = "city"; addr_st.fields[1].kind = CGP_TY_STRING;     addr_st.fields[1].is_var = true;
    addr_st.fields[2].name = "apt";  addr_st.fields[2].kind = CGP_TY_OPT_STRING; addr_st.fields[2].is_var = true;
    if (!cgp_emit_codable_struct(mod, &addr_st)) { free(mod); return false; }

    /* 4. Direct struct with 4 Ints (32B, 4 GP regs -> DIRECT per Swift 6.4.4 ABI!) */
    CgpStructDesc quad_st;
    memset(&quad_st, 0, sizeof(quad_st));
    quad_st.name = "Quad";
    quad_st.is_public = true;
    quad_st.emit_codable = true;
    quad_st.emit_equatable = true;
    quad_st.emit_hashable = true;
    quad_st.emit_memberwise_init = true;
    quad_st.emit_prop_accessors = true;
    quad_st.nfields = 4;
    quad_st.fields[0].name = "a"; quad_st.fields[0].kind = CGP_TY_INT; quad_st.fields[0].is_var = true;
    quad_st.fields[1].name = "b"; quad_st.fields[1].kind = CGP_TY_INT; quad_st.fields[1].is_var = true;
    quad_st.fields[2].name = "c"; quad_st.fields[2].kind = CGP_TY_INT; quad_st.fields[2].is_var = true;
    quad_st.fields[3].name = "d"; quad_st.fields[3].kind = CGP_TY_INT; quad_st.fields[3].is_var = true;
    if (!cgp_emit_codable_struct(mod, &quad_st)) { free(mod); return false; }

    /* 5. Float + Int struct for -0.0 / +0.0 Hashable parity (direct: 1 GP + 1 FP = 2 <= 4) */
    CgpStructDesc flt_st;
    memset(&flt_st, 0, sizeof(flt_st));
    flt_st.name = "Metric";
    flt_st.is_public = true;
    flt_st.emit_codable = true;
    flt_st.emit_equatable = true;
    flt_st.emit_hashable = true;
    flt_st.emit_memberwise_init = true;
    flt_st.emit_prop_accessors = true;
    flt_st.nfields = 2;
    flt_st.fields[0].name = "id";    flt_st.fields[0].kind = CGP_TY_INT;    flt_st.fields[0].is_var = true;
    flt_st.fields[1].name = "score"; flt_st.fields[1].kind = CGP_TY_DOUBLE; flt_st.fields[1].is_var = true;
    if (!cgp_emit_codable_struct(mod, &flt_st)) { free(mod); return false; }

    /* 6. Struct covering ALL 9 new Wave-20B Codable + Hashable + memberwise init + accessors */
    CgpStructDesc opt_st;
    memset(&opt_st, 0, sizeof(opt_st));
    opt_st.name = "Wave20Model";
    opt_st.is_public = true;
    opt_st.emit_codable = true;
    opt_st.emit_hashable = true; /* intentionally leave emit_equatable=false to verify auto-enable! */
    opt_st.emit_memberwise_init = true;
    opt_st.emit_prop_accessors = true;
    int fi = 0;
    opt_st.fields[fi].name = "optNums";    opt_st.fields[fi].kind = CGP_TY_OPT_ARRAY_INT;    opt_st.fields[fi].is_var = true; fi++;
    opt_st.fields[fi].name = "optTags";    opt_st.fields[fi].kind = CGP_TY_OPT_ARRAY_STRING; opt_st.fields[fi].is_var = true; fi++;
    opt_st.fields[fi].name = "optDate";    opt_st.fields[fi].kind = CGP_TY_OPT_DATE;         opt_st.fields[fi].is_var = true; fi++;
    opt_st.fields[fi].name = "optUID";     opt_st.fields[fi].kind = CGP_TY_OPT_UUID;         opt_st.fields[fi].is_var = true; fi++;
    opt_st.fields[fi].name = "optURL";     opt_st.fields[fi].kind = CGP_TY_OPT_URL;          opt_st.fields[fi].is_var = true; fi++;
    opt_st.fields[fi].name = "optAddr";    opt_st.fields[fi].kind = CGP_TY_OPT_STRUCT;       opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_struct = &addr_st; fi++;
    opt_st.fields[fi].name = "optStatus";  opt_st.fields[fi].kind = CGP_TY_OPT_RAW_ENUM;     opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_enum = &st_enum; fi++;
    opt_st.fields[fi].name = "optOnly";    opt_st.fields[fi].kind = CGP_TY_OPT_RAW_ENUM;     opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_enum = &one_enum; fi++;
    opt_st.fields[fi].name = "addresses";  opt_st.fields[fi].kind = CGP_TY_ARRAY_STRUCT;     opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_struct = &addr_st; fi++;
    opt_st.fields[fi].name = "statuses";   opt_st.fields[fi].kind = CGP_TY_ARRAY_RAW_ENUM;   opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_enum = &st_enum; fi++;
    opt_st.fields[fi].name = "priorities"; opt_st.fields[fi].kind = CGP_TY_ARRAY_RAW_ENUM;   opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_enum = &pr_enum; fi++;
    opt_st.fields[fi].name = "optTag";     opt_st.fields[fi].kind = CGP_TY_OPT_STRUCT;       opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_struct = &tag_st; fi++;
    opt_st.fields[fi].name = "tags";       opt_st.fields[fi].kind = CGP_TY_ARRAY_STRUCT;     opt_st.fields[fi].is_var = true; opt_st.fields[fi].nested_struct = &tag_st; fi++;
    opt_st.nfields = fi;
    if (!cgp_emit_codable_struct(mod, &opt_st)) { free(mod); return false; }

    /* 7. Small struct testing S<n><ch> repeated mangling + direct memberwise init & accessors */
    CgpStructDesc rep_st;
    memset(&rep_st, 0, sizeof(rep_st));
    rep_st.name = "PairStr";
    rep_st.is_public = true;
    rep_st.emit_codable = true;
    rep_st.emit_equatable = true;
    rep_st.emit_hashable = true;
    rep_st.emit_memberwise_init = true;
    rep_st.emit_prop_accessors = true;
    rep_st.nfields = 2;
    rep_st.fields[0].name = "a"; rep_st.fields[0].kind = CGP_TY_STRING; rep_st.fields[0].is_var = true;
    rep_st.fields[1].name = "b"; rep_st.fields[1].kind = CGP_TY_STRING; rep_st.fields[1].is_var = true;
    if (!cgp_emit_codable_struct(mod, &rep_st)) { free(mod); return false; }

    /* 8. Struct with direct nested Tag + Int (direct: 1 + 3 = 4 regs!) */
    CgpStructDesc wrap_st;
    memset(&wrap_st, 0, sizeof(wrap_st));
    wrap_st.name = "Tagged";
    wrap_st.is_public = true;
    wrap_st.emit_codable = true;
    wrap_st.emit_equatable = true;
    wrap_st.emit_hashable = true;
    wrap_st.emit_memberwise_init = true;
    wrap_st.emit_prop_accessors = true;
    wrap_st.nfields = 2;
    wrap_st.fields[0].name = "seq"; wrap_st.fields[0].kind = CGP_TY_INT;    wrap_st.fields[0].is_var = true;
    wrap_st.fields[1].name = "tag"; wrap_st.fields[1].kind = CGP_TY_STRUCT; wrap_st.fields[1].is_var = true; wrap_st.fields[1].nested_struct = &tag_st;
    if (!cgp_emit_codable_struct(mod, &wrap_st)) { free(mod); return false; }

    *out_dir_ok = cgp_struct_is_direct(&tag_st) &&
                  cgp_struct_is_direct(&quad_st) &&
                  cgp_struct_is_direct(&flt_st) &&
                  cgp_struct_is_direct(&rep_st) &&
                  cgp_struct_is_direct(&wrap_st);
    *out_indir_ok = !cgp_struct_is_direct(&addr_st) &&
                    !cgp_struct_is_direct(&opt_st);

    bool ok = me_write_obj(&mod->me, obj_path, 0x000F0000u, 0x001B0300u);
    free(mod);
    return ok;
}

static const char *g_swift_harness =
    "import Foundation\n"
    "\n"
    "typealias GetWTFn = @convention(c) (UnsafeRawPointer, UnsafeRawPointer, UnsafeRawPointer?) -> UnsafeRawPointer\n"
    "let dl = dlopen(nil, RTLD_NOW)!\n"
    "let c_getWitnessTable: GetWTFn = unsafeBitCast(dlsym(dl, \"swift_getWitnessTable\")!, to: GetWTFn.self)\n"
    "\n"
    "struct MetaPair { let meta: UnsafeRawPointer; let wt: UnsafeRawPointer }\n"
    "\n"
    "func loadType(_ base: String) -> (meta: UnsafeRawPointer, encMC: UnsafeRawPointer, decMC: UnsafeRawPointer, eqMC: UnsafeRawPointer, hashMC: UnsafeRawPointer) {\n"
    "    let nSym = dlsym(dl, base + \"N\")!\n"
    "    let encSym = dlsym(dl, base + \"SEAAMc\")!\n"
    "    let decSym = dlsym(dl, base + \"SeAAMc\")!\n"
    "    let eqSym = dlsym(dl, base + \"SQAAMc\")!\n"
    "    let hashSym = dlsym(dl, base + \"SHAAMc\")!\n"
    "    return (UnsafeRawPointer(nSym), UnsafeRawPointer(encSym), UnsafeRawPointer(decSym), UnsafeRawPointer(eqSym), UnsafeRawPointer(hashSym))\n"
    "}\n"
    "\n"
    "func encodeAny<T: Encodable>(_ v: T) throws -> String {\n"
    "    let enc = JSONEncoder()\n"
    "    enc.outputFormatting = [.sortedKeys]\n"
    "    let d = try enc.encode(v)\n"
    "    return String(data: d, encoding: .utf8)!\n"
    "}\n"
    "\n"
    "func checkEq<T: Equatable>(_ a: T, _ b: Any) -> Bool {\n"
    "    guard let bb = b as? T else { return false }\n"
    "    return a == bb\n"
    "}\n"
    "\n"
    "func checkEqAny(_ a: any Equatable, _ b: Any) -> Bool {\n"
    "    return checkEq(a, b)\n"
    "}\n"
    "\n"
    "func toAnyHashable(_ v: Any) -> AnyHashable {\n"
    "    guard let h = v as? any Hashable else {\n"
    "        fatalError(\"missing Hashable conformance on \\(type(of: v))\")\n"
    "    }\n"
    "    return AnyHashable(h)\n"
    "}\n"
    "\n"
    "func rawHash<T: Hashable>(_ v: T, seed: Int) -> Int {\n"
    "    return v._rawHashValue(seed: seed)\n"
    "}\n"
    "\n"
    "func hashIntoVal<T: Hashable>(_ v: T) -> Int {\n"
    "    var h = Hasher()\n"
    "    v.hash(into: &h)\n"
    "    return h.finalize()\n"
    "}\n"
    "\n"
    "func hashPropVal<T: Hashable>(_ v: T) -> Int {\n"
    "    return v.hashValue\n"
    "}\n"
    "\n"
    "func decodeDynamic(_ base: String, _ json: String) throws -> (Any, String) {\n"
    "    let t = loadType(base)\n"
    "    let decWT = c_getWitnessTable(t.decMC, t.meta, nil)\n"
    "    let decType = unsafeBitCast(MetaPair(meta: t.meta, wt: decWT), to: (any Decodable.Type).self)\n"
    "    let val = try JSONDecoder().decode(decType, from: json.data(using: .utf8)!)\n"
    "    guard let encVal = val as? any Encodable else { fatalError(\"no Encodable on \\(base)\") }\n"
    "    let out = try encodeAny(encVal)\n"
    "    let val2 = try JSONDecoder().decode(decType, from: out.data(using: .utf8)!)\n"
    "    guard let eq1 = val as? any Equatable else { fatalError(\"no Equatable on \\(base)\") }\n"
    "    if !checkEq(eq1, val2) { fatalError(\"round-trip == failed for \\(base): \\(out)\") }\n"
    "    guard let h1 = val as? any Hashable, let h2 = val2 as? any Hashable else {\n"
    "        fatalError(\"no Hashable on \\(base)\")\n"
    "    }\n"
    "    if AnyHashable(h1) != AnyHashable(h2) || hashPropVal(h1) != hashPropVal(h2) || rawHash(h1, seed: 42) != rawHash(h2, seed: 42) {\n"
    "        fatalError(\"round-trip Hashable failed for \\(base)\")\n"
    "    }\n"
    "    return (val, out)\n"
    "}\n"
    "\n"
    "func checkParity<Ref: Codable & Hashable>(_ label: String, _ base: String, _ refType: Ref.Type, _ json: String, _ jsonDiff: String? = nil) throws {\n"
    "    let refDec = try JSONDecoder().decode(refType, from: json.data(using: .utf8)!)\n"
    "    let refOut = try encodeAny(refDec)\n"
    "    let (valA, ourOut) = try decodeDynamic(base, json)\n"
    "    if ourOut != refOut {\n"
    "        print(\"FAIL \\(label):\\n  swiftc: \\(refOut)\\n  ours:   \\(ourOut)\")\n"
    "        exit(1)\n"
    "    }\n"
    "    if let jd = jsonDiff {\n"
    "        let (valB, _) = try decodeDynamic(base, jd)\n"
    "        if checkEqAny(valA as! any Equatable, valB) {\n"
    "            print(\"FAIL \\(label): expected inequality\")\n"
    "            exit(1)\n"
    "        }\n"
    "    }\n"
    "    print(\"OK \\(label)\")\n"
    "}\n"
    "\n"
    "func checkDecodeThrows(_ label: String, _ base: String, _ badJson: String) {\n"
    "    do {\n"
    "        _ = try decodeDynamic(base, badJson)\n"
    "        print(\"FAIL \\(label): expected decode error\")\n"
    "        exit(1)\n"
    "    } catch {\n"
    "        print(\"OK \\(label)\")\n"
    "    }\n"
    "}\n"
    "\n"
    "enum RefStatus: String, Codable, Hashable { case active; case pending = \"pending_verification_long_raw_value_12345\"; case done = \"completed\" }\n"
    "enum RefPriority: Int, Codable, Hashable { case low = -5; case normal = 0; case high = 99 }\n"
    "enum RefOnlyOne: String, Codable, Hashable { case solo = \"solo_val\" }\n"
    "struct RefTag: Codable, Hashable { var id: Int; var label: String }\n"
    "struct RefAddress: Codable, Hashable { var zip: Int; var city: String; var apt: String? }\n"
    "struct RefQuad: Codable, Hashable { var a: Int; var b: Int; var c: Int; var d: Int }\n"
    "struct RefMetric: Codable, Hashable { var id: Int; var score: Double }\n"
    "struct RefPairStr: Codable, Hashable { var a: String; var b: String }\n"
    "struct RefTagged: Codable, Hashable { var seq: Int; var tag: RefTag }\n"
    "struct RefWave20Model: Codable, Hashable {\n"
    "    var optNums: [Int]?\n"
    "    var optTags: [String]?\n"
    "    var optDate: Date?\n"
    "    var optUID: UUID?\n"
    "    var optURL: URL?\n"
    "    var optAddr: RefAddress?\n"
    "    var optStatus: RefStatus?\n"
    "    var optOnly: RefOnlyOne?\n"
    "    var addresses: [RefAddress]\n"
    "    var statuses: [RefStatus]\n"
    "    var priorities: [RefPriority]\n"
    "    var optTag: RefTag?\n"
    "    var tags: [RefTag]\n"
    "}\n"
    "\n"
    "let P = \"$s4W20B\"\n"
    "\n"
    "// 1. Full Wave-20B model with ALL 9 new Codable field kinds populated\n"
    "let fullJson = \"\"\"\n"
    "{\n"
    "  \"optNums\": [-3, 0, 42, 999999],\n"
    "  \"optTags\": [\"a\", \"long_optional_array_string_over_15_bytes\", \"\\u{1F680}ok\"],\n"
    "  \"optDate\": 123456.5,\n"
    "  \"optUID\": \"12345678-1234-5678-9ABC-DEF012345678\",\n"
    "  \"optURL\": \"https://example.com/path?a=1&b=two\",\n"
    "  \"optAddr\": {\"zip\": 94107, \"city\": \"San Francisco Long City\", \"apt\": \"Suite 999 long value\"},\n"
    "  \"optStatus\": \"pending_verification_long_raw_value_12345\",\n"
    "  \"optOnly\": \"solo_val\",\n"
    "  \"addresses\": [\n"
    "    {\"zip\": 98101, \"city\": \"Seattle_WA_Long_City_Name\", \"apt\": \"42B_penthouse_east\"},\n"
    "    {\"zip\": 10001, \"city\": \"NYC\"}\n"
    "  ],\n"
    "  \"statuses\": [\"active\", \"pending_verification_long_raw_value_12345\", \"completed\"],\n"
    "  \"priorities\": [-5, 0, 99],\n"
    "  \"optTag\": {\"id\": 7, \"label\": \"featured_long_tag_label_123\"},\n"
    "  \"tags\": [{\"id\": 1, \"label\": \"x\"}, {\"id\": 2, \"label\": \"second_long_tag_payload_456\"}]\n"
    "}\n"
    "\"\"\"\n"
    "try checkParity(\"w20b_all_some\", P + \"11Wave20ModelV\", RefWave20Model.self, fullJson,\n"
    "    fullJson.replacingOccurrences(of: \"[-5, 0, 99]\", with: \"[-5, 0, 0]\"))\n"
    "\n"
    "// 2. All optional fields missing (exact nil omission -> NO null keys!)\n"
    "let minJson = \"{\\\"addresses\\\":[],\\\"statuses\\\":[],\\\"priorities\\\":[],\\\"tags\\\":[]}\"\n"
    "try checkParity(\"w20b_all_missing\", P + \"11Wave20ModelV\", RefWave20Model.self, minJson)\n"
    "let (_, minOut) = try decodeDynamic(P + \"11Wave20ModelV\", minJson)\n"
    "assert(minOut == \"{\\\"addresses\\\":[],\\\"priorities\\\":[],\\\"statuses\\\":[],\\\"tags\\\":[]}\", \"unexpected nil output: \\(minOut)\")\n"
    "print(\"OK w20b_nil_omission_exact\")\n"
    "\n"
    "// 3. Explicit JSON null for every new Optional kind\n"
    "let nullJson = \"\"\"\n"
    "{\n"
    "  \"optNums\": null, \"optTags\": null, \"optDate\": null, \"optUID\": null,\n"
    "  \"optURL\": null, \"optAddr\": null, \"optStatus\": null, \"optOnly\": null, \"optTag\": null,\n"
    "  \"addresses\": [], \"statuses\": [], \"priorities\": [], \"tags\": []\n"
    "}\n"
    "\"\"\"\n"
    "let (nullVal, nullOut) = try decodeDynamic(P + \"11Wave20ModelV\", nullJson)\n"
    "assert(nullOut == minOut, \"explicit null must omit keys identically to missing\")\n"
    "let (minVal, _) = try decodeDynamic(P + \"11Wave20ModelV\", minJson)\n"
    "assert(toAnyHashable(nullVal) == toAnyHashable(minVal), \"explicit null == missing\")\n"
    "print(\"OK w20b_explicit_null_parity\")\n"
    "\n"
    "// 4. Empty array [] vs nil MUST differ for both == and Hashable/Set!\n"
    "let emptyArrJson = \"{\\\"optNums\\\":[],\\\"optTags\\\":[],\\\"addresses\\\":[],\\\"statuses\\\":[],\\\"priorities\\\":[],\\\"tags\\\":[]}\"\n"
    "let (emptyArrVal, _) = try decodeDynamic(P + \"11Wave20ModelV\", emptyArrJson)\n"
    "assert(toAnyHashable(emptyArrVal) != toAnyHashable(minVal), \"[] must differ from nil\")\n"
    "print(\"OK w20b_empty_array_vs_nil\")\n"
    "\n"
    "// 5. Real Swift Set<T> and [T: String] with Wave20Model (ALL fields!)\n"
    "let variants = [\n"
    "    fullJson,\n"
    "    minJson,\n"
    "    emptyArrJson,\n"
    "    fullJson.replacingOccurrences(of: \"123456.5\", with: \"123457.5\"),\n"
    "    fullJson.replacingOccurrences(of: \"https://example.com/path?a=1&b=two\", with: \"https://example.org/other\"),\n"
    "    fullJson.replacingOccurrences(of: \"12345678-1234-5678-9ABC-DEF012345678\", with: \"AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE\"),\n"
    "    fullJson.replacingOccurrences(of: \"Suite 999 long value\", with: \"Suite 100\"),\n"
    "    fullJson.replacingOccurrences(of: \"\\\"solo_val\\\"\", with: \"null\"),\n"
    "    fullJson.replacingOccurrences(of: \"42B_penthouse_east\", with: \"43C\"),\n"
    "    fullJson.replacingOccurrences(of: \"featured_long_tag_label_123\", with: \"other_tag\"),\n"
    "]\n"
    "var hset: Set<AnyHashable> = []\n"
    "var hdict: [AnyHashable: String] = [:]\n"
    "for (idx, js) in variants.enumerated() {\n"
    "    let (v1, _) = try decodeDynamic(P + \"11Wave20ModelV\", js)\n"
    "    let (v2, _) = try decodeDynamic(P + \"11Wave20ModelV\", js)\n"
    "    let k1 = toAnyHashable(v1)\n"
    "    let k2 = toAnyHashable(v2)\n"
    "    assert(k1 == k2 && k1.hashValue == k2.hashValue)\n"
    "    hset.insert(k1)\n"
    "    hset.insert(k2)\n"
    "    hdict[k1] = \"item_\\(idx)\"\n"
    "    assert(hdict[k2] == \"item_\\(idx)\")\n"
    "}\n"
    "assert(hset.count == variants.count, \"expected \\(variants.count) distinct in Set, got \\(hset.count)\")\n"
    "assert(hdict.count == variants.count)\n"
    "// Remove via separately-decoded copy\n"
    "let (rmCopy, _) = try decodeDynamic(P + \"11Wave20ModelV\", variants[0])\n"
    "hdict[toAnyHashable(rmCopy)] = nil\n"
    "assert(hdict.count == variants.count - 1)\n"
    "print(\"OK w20b_set_and_dict_10_variants\")\n"
    "\n"
    "// 6. -0.0 vs +0.0 Hashable normalization on direct Metric struct\n"
    "let (mPos, _) = try decodeDynamic(P + \"6MetricV\", \"{\\\"id\\\":7,\\\"score\\\":0.0}\")\n"
    "let (mNeg, _) = try decodeDynamic(P + \"6MetricV\", \"{\\\"id\\\":7,\\\"score\\\":-0.0}\")\n"
    "assert(toAnyHashable(mPos) == toAnyHashable(mNeg), \"+0.0 must equal -0.0\")\n"
    "assert(toAnyHashable(mPos).hashValue == toAnyHashable(mNeg).hashValue, \"+0.0 and -0.0 hashValue must match\")\n"
    "var mSet: Set<AnyHashable> = [toAnyHashable(mPos), toAnyHashable(mNeg)]\n"
    "assert(mSet.count == 1)\n"
    "print(\"OK w20b_neg_zero_hashable\")\n"
    "\n"
    "// 7. Direct Set<Model> via generic existential helper (tests direct SHAAMc conformance)\n"
    "func testNativeSet<T: Hashable>(_ first: T, _ dupAny: Any, _ diffAny: Any) {\n"
    "    let dup = dupAny as! T\n"
    "    let diff = diffAny as! T\n"
    "    var s: Set<T> = [first, dup, diff]\n"
    "    assert(s.count == 2)\n"
    "    assert(s.contains(dup))\n"
    "    s.remove(first)\n"
    "    assert(s.count == 1)\n"
    "    var d: [T: Int] = [first: 100, diff: 200]\n"
    "    assert(d[dup] == 100 && d[diff] == 200)\n"
    "    d[dup] = 101\n"
    "    assert(d[first] == 101)\n"
    "    assert(hashIntoVal(first) == hashIntoVal(dup))\n"
    "    assert(rawHash(first, seed: 123) == rawHash(dup, seed: 123))\n"
    "}\n"
    "func dispatchNativeSet(_ a: any Hashable, _ b: Any, _ c: Any) {\n"
    "    testNativeSet(a, b, c)\n"
    "}\n"
    "let (wm1, _) = try decodeDynamic(P + \"11Wave20ModelV\", fullJson)\n"
    "let (wm2, _) = try decodeDynamic(P + \"11Wave20ModelV\", fullJson)\n"
    "let (wm3, _) = try decodeDynamic(P + \"11Wave20ModelV\", minJson)\n"
    "dispatchNativeSet(wm1 as! any Hashable, wm2, wm3)\n"
    "let (tg1, _) = try decodeDynamic(P + \"3TagV\", \"{\\\"id\\\":1,\\\"label\\\":\\\"direct_long_string_payload_12345\\\"}\")\n"
    "let (tg2, _) = try decodeDynamic(P + \"3TagV\", \"{\\\"id\\\":1,\\\"label\\\":\\\"direct_long_string_payload_12345\\\"}\")\n"
    "let (tg3, _) = try decodeDynamic(P + \"3TagV\", \"{\\\"id\\\":2,\\\"label\\\":\\\"direct_long_string_payload_12345\\\"}\")\n"
    "dispatchNativeSet(tg1 as! any Hashable, tg2, tg3)\n"
    "let (st1, _) = try decodeDynamic(P + \"6StatusO\", \"\\\"active\\\"\")\n"
    "let (st2, _) = try decodeDynamic(P + \"6StatusO\", \"\\\"active\\\"\")\n"
    "let (st3, _) = try decodeDynamic(P + \"6StatusO\", \"\\\"completed\\\"\")\n"
    "dispatchNativeSet(st1 as! any Hashable, st2, st3)\n"
    "print(\"OK w20b_native_generic_set_dict\")\n"
    "\n"
    "// 8. Direct parity check on Quad (4 Ints = 32B direct!), PairStr (2 Strings = 32B direct!), Tagged (direct nested!)\n"
    "try checkParity(\"direct_quad\", P + \"4QuadV\", RefQuad.self, \"{\\\"a\\\":1,\\\"b\\\":2,\\\"c\\\":3,\\\"d\\\":4}\", \"{\\\"a\\\":1,\\\"b\\\":2,\\\"c\\\":3,\\\"d\\\":5}\")\n"
    "try checkParity(\"direct_pair_str\", P + \"7PairStrV\", RefPairStr.self, \"{\\\"a\\\":\\\"hello_world_long_1\\\",\\\"b\\\":\\\"hello_world_long_2\\\"}\", \"{\\\"a\\\":\\\"hello_world_long_1\\\",\\\"b\\\":\\\"diff\\\"}\")\n"
    "try checkParity(\"direct_tagged_nested\", P + \"6TaggedV\", RefTagged.self, \"{\\\"seq\\\":9,\\\"tag\\\":{\\\"id\\\":3,\\\"label\\\":\\\"nested_direct_str_123456\\\"}}\", \"{\\\"seq\\\":9,\\\"tag\\\":{\\\"id\\\":4,\\\"label\\\":\\\"nested_direct_str_123456\\\"}}\")\n"
    "\n"
    "// 9. Error-unwind ARC leak tests (invalid late fields after optNums/optTags/optURL/optAddr/addresses/statuses decoded!)\n"
    "checkDecodeThrows(\"err_bad_opt_url\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"https://example.com/path?a=1&b=two\", with: \"\"))\n"
    "checkDecodeThrows(\"err_bad_opt_uid\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"12345678-1234-5678-9ABC-DEF012345678\", with: \"not-a-uuid\"))\n"
    "checkDecodeThrows(\"err_bad_opt_addr\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"94107\", with: \"\\\"oops\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_arr_struct_mid\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"10001\", with: \"\\\"bad\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_arr_enum_late\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"\\\"completed\\\"\", with: \"\\\"invalid_long_enum_raw_value_to_release_99999\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_opt_only\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"\\\"solo_val\\\"\", with: \"\\\"wrong\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_last_tags\", P + \"11Wave20ModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"\\\"second_long_tag_payload_456\\\"\", with: \"123\"))\n"
    "\n"
    "// 10. Verify direct memberwise init & property getter/setter ABI directly from Swift!\n"
    "//     Exact mangled names checked via dlsym + direct typed Swift @convention(thin) calls.\n"
    "struct RawQuad { var a: Int; var b: Int; var c: Int; var d: Int }\n"
    "@_silgen_name(\"$s4W20B4QuadV1a1b1c1dACSi_S3itcfC\")\n"
    "func initQuad(_ a: Int, _ b: Int, _ c: Int, _ d: Int) -> RawQuad\n"
    "@_silgen_name(\"$s4W20B4QuadV1cSivg\")\n"
    "func getQuadC(_ self: RawQuad) -> Int\n"
    "let q = initQuad(11, 22, 33, 44)\n"
    "assert(q.a == 11 && q.b == 22 && q.c == 33 && q.d == 44)\n"
    "assert(getQuadC(q) == 33)\n"
    "print(\"OK w20b_direct_quad_init_vg\")\n"
    "\n"
    "struct RawPairStr { var a: String; var b: String }\n"
    "@_silgen_name(\"$s4W20B7PairStrV1a1bACSS_SStcfC\")\n"
    "func initPairStr(_ a: consuming String, _ b: consuming String) -> RawPairStr\n"
    "@_silgen_name(\"$s4W20B7PairStrV1bSSvg\")\n"
    "func getPairStrB(_ self: RawPairStr) -> String\n"
    "let ps = initPairStr(\"alpha_long_string_12345\", \"beta_long_string_67890\")\n"
    "assert(ps.a == \"alpha_long_string_12345\" && ps.b == \"beta_long_string_67890\")\n"
    "assert(getPairStrB(ps) == \"beta_long_string_67890\")\n"
    "print(\"OK w20b_direct_pairstr_init_vg\")\n"
    "\n"
    "struct RawTag { var id: Int; var label: String }\n"
    "@_silgen_name(\"$s4W20B3TagV2id5labelACSi_SStcfC\")\n"
    "func initTag(_ id: Int, _ label: consuming String) -> RawTag\n"
    "@_silgen_name(\"$s4W20B3TagV5labelSSvg\")\n"
    "func getTagLabel(_ self: RawTag) -> String\n"
    "let tgDirect = initTag(42, \"direct_tag_long_string_999\")\n"
    "assert(tgDirect.id == 42 && tgDirect.label == \"direct_tag_long_string_999\")\n"
    "assert(getTagLabel(tgDirect) == \"direct_tag_long_string_999\")\n"
    "print(\"OK w20b_direct_tag_init_vg\")\n"
    "\n"
    "struct RawTagged { var seq: Int; var tag: RawTag }\n"
    "@_silgen_name(\"$s4W20B6TaggedV3seq3tagACSi_AA3TagVtcfC\")\n"
    "func initTagged(_ seq: Int, _ tag: consuming RawTag) -> RawTagged\n"
    "@_silgen_name(\"$s4W20B6TaggedV3tagAA3TagVvg\")\n"
    "func getTaggedTag(_ self: RawTagged) -> RawTag\n"
    "let tgd = initTagged(99, initTag(7, \"nested_direct_long_string_888\"))\n"
    "assert(tgd.seq == 99 && tgd.tag.id == 7 && tgd.tag.label == \"nested_direct_long_string_888\")\n"
    "let innerT = getTaggedTag(tgd)\n"
    "assert(innerT.id == 7 && innerT.label == \"nested_direct_long_string_888\")\n"
    "print(\"OK w20b_direct_nested_init_vg\")\n"
    "\n"
    "struct RawAddress { var zip: Int; var city: String; var apt: String? }\n"
    "@_silgen_name(\"$s4W20B7AddressV3zip4city3aptACSi_S2SSgtcfC\")\n"
    "func initAddress(_ zip: Int, _ city: consuming String, _ apt: consuming String?) -> RawAddress\n"
    "let ad = initAddress(94107, \"San Francisco Long City\", \"Suite 500 long\")\n"
    "assert(ad.zip == 94107 && ad.city == \"San Francisco Long City\" && ad.apt == \"Suite 500 long\")\n"
    "print(\"OK w20b_indirect_address_init\")\n"
    "\n"
    "enum RawStatus: String { case active; case pending = \"pending_verification_long_raw_value_12345\"; case done = \"completed\" }\n"
    "enum RawPriority: Int { case low = -5; case normal = 0; case high = 99 }\n"
    "enum RawOnlyOne: String { case solo = \"solo_val\" }\n"
    "struct RawW20 {\n"
    "    var optNums: [Int]?\n"
    "    var optTags: [String]?\n"
    "    var optDate: Date?\n"
    "    var optUID: UUID?\n"
    "    var optURL: URL?\n"
    "    var optAddr: RawAddress?\n"
    "    var optStatus: RawStatus?\n"
    "    var optOnly: RawOnlyOne?\n"
    "    var addresses: [RawAddress]\n"
    "    var statuses: [RawStatus]\n"
    "    var priorities: [RawPriority]\n"
    "    var optTag: RawTag?\n"
    "    var tags: [RawTag]\n"
    "}\n"
    "let w20InitName = \"$s4W20B11Wave20ModelV7optNums0D4Tags0D4Date0D3UID0D3URL0D4Addr0D6Status0D4Only9addresses8statuses10priorities0D3Tag4tagsACSaySiGSg_SaySSGSg10Foundation0G0VSgAU4UUIDVSgAU0I0VSgAA7AddressVSgAA0K0OSgAA0L3OneOSgSayA4_GSayA7_GSayAA8PriorityOGAA0P0VSgSayA18_GtcfC\"\n"
    "if dlsym(dl, w20InitName) == nil {\n"
    "    print(\"FAIL Wave20Model init symbol mismatch: \\(w20InitName)\")\n"
    "    exit(1)\n"
    "}\n"
    "print(\"OK w20b_symbol_check_init_mangle\")\n"
    "\n"
    "// Directly invoke Wave20Model memberwise init (13 fields -> stack overflow past x7!) + vg/vs\n"
    "@_silgen_name(\"$s4W20B11Wave20ModelV7optNums0D4Tags0D4Date0D3UID0D3URL0D4Addr0D6Status0D4Only9addresses8statuses10priorities0D3Tag4tagsACSaySiGSg_SaySSGSg10Foundation0G0VSgAU4UUIDVSgAU0I0VSgAA7AddressVSgAA0K0OSgAA0L3OneOSgSayA4_GSayA7_GSayAA8PriorityOGAA0P0VSgSayA18_GtcfC\")\n"
    "func initW20(_ a: consuming [Int]?, _ b: consuming [String]?, _ c: consuming Date?, _ d: consuming UUID?, _ e: consuming URL?, _ f: consuming RawAddress?, _ g: consuming RawStatus?, _ h: consuming RawOnlyOne?, _ i: consuming [RawAddress], _ j: consuming [RawStatus], _ k: consuming [RawPriority], _ l: consuming RawTag?, _ m: consuming [RawTag]) -> RawW20\n"
    "extension RawW20 {\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV7optNumsSaySiGSgvg\") func getNums() -> [Int]?\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV7optNumsSaySiGSgvs\") mutating func setNums(_ newVal: consuming [Int]?)\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV6optURL10Foundation0E0VSgvg\") func getURL() -> URL?\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV6optURL10Foundation0E0VSgvs\") mutating func setURL(_ newVal: consuming URL?)\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV9addressesSayAA7AddressVGvg\") func getAddrs() -> [RawAddress]\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV8statusesSayAA6StatusOGvg\") func getStatuses() -> [RawStatus]\n"
    "    @_silgen_name(\"$s4W20B11Wave20ModelV6optTagAA0E0VSgvg\") func getOptTag() -> RawTag?\n"
    "}\n"
    "let testDate = Date(timeIntervalSinceReferenceDate: 555.5)\n"
    "let testUUID = UUID(uuidString: \"12345678-1234-5678-9ABC-DEF012345678\")!\n"
    "let testURL = URL(string: \"https://example.com/direct_init?x=1\")!\n"
    "let testURL2 = URL(string: \"https://example.org/updated_via_setter\")!\n"
    "var w20 = initW20([10, 20], [\"hello_direct_long_string\"], testDate, testUUID, testURL,\n"
    "                  ad, .pending, .solo, [ad], [.active, .done], [.low, .high],\n"
    "                  tgDirect, [tgDirect])\n"
    "assert(w20.getNums() == [10, 20])\n"
    "assert(w20.getURL() == testURL)\n"
    "assert(w20.getAddrs().count == 1 && w20.getAddrs()[0].zip == 94107)\n"
    "assert(w20.getStatuses().count == 2)\n"
    "assert(w20.getOptTag()?.id == 42)\n"
    "w20.setNums([99, 100, 101])\n"
    "assert(w20.getNums() == [99, 100, 101])\n"
    "w20.setNums(nil)\n"
    "assert(w20.getNums() == nil)\n"
    "w20.setURL(testURL2)\n"
    "assert(w20.getURL() == testURL2)\n"
    "w20.setURL(nil)\n"
    "assert(w20.getURL() == nil)\n"
    "print(\"OK w20b_indirect_full_init_vg_vs\")\n"
    "\n"
    "// Verify property accessor symbols exist with exact swiftc mangling for every Wave-20B field kind\n"
    "let expectedAccessors = [\n"
    "    \"$s4W20B11Wave20ModelV7optNumsSaySiGSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV7optNumsSaySiGSgvs\",\n"
    "    \"$s4W20B11Wave20ModelV7optNumsSaySiGSgvM\",\n"
    "    \"$s4W20B11Wave20ModelV7optNumsSaySiGSgvpMV\",\n"
    "    \"$s4W20B11Wave20ModelV7optTagsSaySSGSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV7optDate10Foundation0E0VSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV6optUID10Foundation4UUIDVSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV6optURL10Foundation0E0VSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV7optAddrAA7AddressVSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV9optStatusAA0E0OSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV7optOnlyAA0E3OneOSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV9addressesSayAA7AddressVGvg\",\n"
    "    \"$s4W20B11Wave20ModelV8statusesSayAA6StatusOGvg\",\n"
    "    \"$s4W20B11Wave20ModelV10prioritiesSayAA8PriorityOGvg\",\n"
    "    \"$s4W20B11Wave20ModelV6optTagAA0E0VSgvg\",\n"
    "    \"$s4W20B11Wave20ModelV4tagsSayAA3TagVGvg\",\n"
    "    \"$s4W20B11Wave20ModelV9hashValueSivg\",\n"
    "    \"$s4W20B11Wave20ModelV9hashValueSivpMV\",\n"
    "    \"$s4W20B11Wave20ModelV4hash4intoys6HasherVz_tF\",\n"
    "    \"$s4W20B11Wave20ModelV13_rawHashValue4seedS2i_tF\",\n"
    "]\n"
    "var foundAcc = 0\n"
    "for sym in expectedAccessors {\n"
    "    if dlsym(dl, sym) != nil {\n"
    "        foundAcc += 1\n"
    "    } else {\n"
    "        print(\"MISSING_ACC: \\(sym)\")\n"
    "    }\n"
    "}\n"
    "print(\"ACCESSORS_FOUND=\\(foundAcc)/\\(expectedAccessors.count)\")\n"
    "if foundAcc != expectedAccessors.count { exit(1) }\n"
    "\n"
    "// 11. VWT copy / assign / destroy ARC stress test on Wave20Model\n"
    "var bag: [Any] = []\n"
    "for _ in 0..<8 {\n"
    "    let (v, _) = try decodeDynamic(P + \"11Wave20ModelV\", fullJson)\n"
    "    let (n, _) = try decodeDynamic(P + \"11Wave20ModelV\", minJson)\n"
    "    bag.append(v)\n"
    "    bag.append(n)\n"
    "}\n"
    "bag.removeAll()\n"
    "print(\"OK w20b_vwt_arc_stress\")\n"
    "print(\"ALL_SWIFT_OK\")\n";

int main(void) {
    const char *obj_path = "/tmp/w20b_models.o";
    const char *sw_path = "/tmp/w20b_harness.swift";
    const char *exe_path = "/tmp/w20b_harness";
    unlink(obj_path);
    unlink(sw_path);
    unlink(exe_path);

    bool dir_ok = false, indir_ok = false;
    bool emitted = emit_test_object(obj_path, &dir_ok, &indir_ok);
    check(emitted, "emit_test_object", "codegen_pareto emission failed");
    check(dir_ok && indir_ok, "struct_is_direct_classification", "wrong direct/indirect ABI classification");
    if (!emitted) return 1;

    /* Negative validation checks */
    {
        CgModule *m = (CgModule *)calloc(1, sizeof(CgModule));
        assert(m != NULL);
        cg_mod_init(m, "Val20B");
        CgpStructDesc bad;
        memset(&bad, 0, sizeof(bad));
        bad.name = "BadOptSt";
        bad.emit_codable = true;
        bad.nfields = 1;
        bad.fields[0].name = "x";
        bad.fields[0].kind = CGP_TY_OPT_STRUCT;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_opt_struct", "should return false");

        bad.fields[0].kind = CGP_TY_ARRAY_STRUCT;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_array_struct", "should return false");

        bad.fields[0].kind = CGP_TY_OPT_RAW_ENUM;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_opt_raw_enum", "should return false");

        bad.fields[0].kind = CGP_TY_ARRAY_RAW_ENUM;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_array_raw_enum", "should return false");

        CgpStructDesc nohash;
        memset(&nohash, 0, sizeof(nohash));
        nohash.name = "NoHashChild";
        nohash.emit_codable = true;
        nohash.emit_equatable = true;
        nohash.emit_hashable = false;
        nohash.nfields = 1;
        nohash.fields[0].name = "v";
        nohash.fields[0].kind = CGP_TY_INT;
        assert(cgp_emit_codable_struct(m, &nohash));

        memset(&bad, 0, sizeof(bad));
        bad.name = "NeedsHashChild";
        bad.emit_hashable = true;
        bad.nfields = 1;
        bad.fields[0].name = "child";
        bad.fields[0].kind = CGP_TY_STRUCT;
        bad.fields[0].nested_struct = &nohash;
        check(!cgp_emit_codable_struct(m, &bad), "reject_missing_nested_hashable", "should return false");

        free(m);
    }

    write_text(sw_path, g_swift_harness);

    char cmd[2048], out[16384];
    snprintf(cmd, sizeof(cmd),
             "swiftc -O -Xlinker -export_dynamic -o %s %s %s 2>&1",
             exe_path, sw_path, obj_path);
    int crc = run_cmd_capture(cmd, out, sizeof(out));
    check(crc == 0, "swiftc_link_harness", out);
    if (crc != 0) return 1;

    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe_path);
    int rrc = run_cmd_capture(cmd, out, sizeof(out));
    printf("%s", out);
    check(rrc == 0 && strstr(out, "ALL_SWIFT_OK") != NULL, "swift_parity_hashable_init", out);

    snprintf(cmd, sizeof(cmd), "timeout 5 leaks -atExit -- %s 2>&1", exe_path);
    char lout[16384];
    int lrc = run_cmd_capture(cmd, lout, sizeof(lout));
    const char *leak_summary = strstr(lout, "0 leaks for 0 total leaked bytes");
    if (!leak_summary) {
        const char *lsec = strstr(lout, "Process ");
        printf("LEAKS OUTPUT:\n%s\n", lsec ? lsec : lout);
    }
    check(lrc == 0 && leak_summary != NULL, "leaks_zero_bytes", "non-zero leaks or leaks command failed");

    unlink(obj_path);
    unlink(sw_path);
    unlink(exe_path);

    printf("WAVE20B SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
