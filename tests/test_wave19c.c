/*
 * test_wave19c.c — End-to-end verification for Wave-19C generalized Codable synthesis.
 *
 * Emits a real arm64 Mach-O object via codegen_pareto covering:
 *   1. Optional<Int>, Optional<Double>, Optional<Bool>, Optional<String>
 *      (some, nil key omission, missing key decode, explicit JSON null decode)
 *   2. [Int] and [String] array fields (empty, multi, negative, long >15B, unicode)
 *   3. Foundation Date, UUID, URL fields (using Swift 6.4.4 witness tables)
 *   4. Nested Codable structs (nontrivial) & String/Int raw-value Codable enums
 *      (short/long raw strings, default case-name raw value, negative/sparse ints,
 *      single-case raw enum)
 *   5. Full combined struct with Equatable + round-trip + decode-error ARC unwind
 *   6. Byte-for-byte sorted JSON parity vs Apple swiftc + leaks -atExit (0 bytes)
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

static bool emit_test_object(const char *obj_path) {
    CgModule *mod = (CgModule *)calloc(1, sizeof(CgModule));
    if (!mod) return false;
    cg_mod_init(mod, "W19C");
    cg_mod_ensure_header(mod);

    /* 1. String raw-value enum (mix of short, long >15B, and NULL->case-name) */
    CgpRawEnumDesc st_enum;
    memset(&st_enum, 0, sizeof(st_enum));
    st_enum.name = "Status";
    st_enum.raw_kind = CGP_RAW_STRING;
    st_enum.is_public = true;
    st_enum.emit_codable = true;
    st_enum.emit_equatable = true;
    st_enum.ncases = 3;
    st_enum.cases[0].name = "active";
    st_enum.cases[0].str_val = NULL; /* defaults to "active" */
    st_enum.cases[1].name = "pending";
    st_enum.cases[1].str_val = "pending_verification_long_raw_value_12345";
    st_enum.cases[2].name = "done";
    st_enum.cases[2].str_val = "completed";
    if (!cgp_emit_codable_raw_enum(mod, &st_enum)) { free(mod); return false; }

    /* 2. Int raw-value enum (negative, zero, sparse large) */
    CgpRawEnumDesc pr_enum;
    memset(&pr_enum, 0, sizeof(pr_enum));
    pr_enum.name = "Priority";
    pr_enum.raw_kind = CGP_RAW_INT;
    pr_enum.is_public = true;
    pr_enum.emit_codable = true;
    pr_enum.emit_equatable = true;
    pr_enum.ncases = 4;
    pr_enum.cases[0].name = "low";      pr_enum.cases[0].int_val = -5;
    pr_enum.cases[1].name = "none";     pr_enum.cases[1].int_val = 0;
    pr_enum.cases[2].name = "high";     pr_enum.cases[2].int_val = 10;
    pr_enum.cases[3].name = "critical"; pr_enum.cases[3].int_val = 1000000;
    if (!cgp_emit_codable_raw_enum(mod, &pr_enum)) { free(mod); return false; }

    /* 3. Single-case String raw-value enum */
    CgpRawEnumDesc one_enum;
    memset(&one_enum, 0, sizeof(one_enum));
    one_enum.name = "OnlyOne";
    one_enum.raw_kind = CGP_RAW_STRING;
    one_enum.is_public = true;
    one_enum.emit_codable = true;
    one_enum.emit_equatable = true;
    one_enum.ncases = 1;
    one_enum.cases[0].name = "solo";
    one_enum.cases[0].str_val = "solo_val";
    if (!cgp_emit_codable_raw_enum(mod, &one_enum)) { free(mod); return false; }

    /* 4. Nested Codable struct (nontrivial) */
    CgpStructDesc addr_st;
    memset(&addr_st, 0, sizeof(addr_st));
    addr_st.name = "Address";
    addr_st.is_public = true;
    addr_st.emit_codable = true;
    addr_st.emit_equatable = true;
    addr_st.emit_memberwise_init = true;
    addr_st.emit_prop_accessors = true;
    addr_st.nfields = 3;
    addr_st.fields[0].name = "zip";  addr_st.fields[0].kind = CGP_TY_INT;        addr_st.fields[0].is_var = true;
    addr_st.fields[1].name = "city"; addr_st.fields[1].kind = CGP_TY_STRING;     addr_st.fields[1].is_var = true;
    addr_st.fields[2].name = "apt";  addr_st.fields[2].kind = CGP_TY_OPT_STRING; addr_st.fields[2].is_var = true;
    if (!cgp_emit_codable_struct(mod, &addr_st)) { free(mod); return false; }

    /* 5. Optionals struct (all four Optional primitive types) */
    CgpStructDesc opt_st;
    memset(&opt_st, 0, sizeof(opt_st));
    opt_st.name = "OptFields";
    opt_st.is_public = true;
    opt_st.emit_codable = true;
    opt_st.emit_equatable = true;
    opt_st.emit_memberwise_init = true;
    opt_st.emit_prop_accessors = true;
    opt_st.nfields = 4;
    opt_st.fields[0].name = "oi"; opt_st.fields[0].kind = CGP_TY_OPT_INT;    opt_st.fields[0].is_var = true;
    opt_st.fields[1].name = "od"; opt_st.fields[1].kind = CGP_TY_OPT_DOUBLE; opt_st.fields[1].is_var = true;
    opt_st.fields[2].name = "ob"; opt_st.fields[2].kind = CGP_TY_OPT_BOOL;   opt_st.fields[2].is_var = true;
    opt_st.fields[3].name = "os"; opt_st.fields[3].kind = CGP_TY_OPT_STRING; opt_st.fields[3].is_var = true;
    if (!cgp_emit_codable_struct(mod, &opt_st)) { free(mod); return false; }

    /* 6. Arrays struct ([Int] and [String]) */
    CgpStructDesc arr_st;
    memset(&arr_st, 0, sizeof(arr_st));
    arr_st.name = "ArraysModel";
    arr_st.is_public = true;
    arr_st.emit_codable = true;
    arr_st.emit_equatable = true;
    arr_st.nfields = 2;
    arr_st.fields[0].name = "nums";  arr_st.fields[0].kind = CGP_TY_ARRAY_INT;    arr_st.fields[0].is_var = true;
    arr_st.fields[1].name = "names"; arr_st.fields[1].kind = CGP_TY_ARRAY_STRING; arr_st.fields[1].is_var = true;
    if (!cgp_emit_codable_struct(mod, &arr_st)) { free(mod); return false; }

    /* 7. Foundation struct (Date, UUID, URL) */
    CgpStructDesc fnd_st;
    memset(&fnd_st, 0, sizeof(fnd_st));
    fnd_st.name = "FoundationModel";
    fnd_st.is_public = true;
    fnd_st.emit_codable = true;
    fnd_st.emit_equatable = true;
    fnd_st.nfields = 3;
    fnd_st.fields[0].name = "createdAt"; fnd_st.fields[0].kind = CGP_TY_DATE; fnd_st.fields[0].is_var = true;
    fnd_st.fields[1].name = "uid";       fnd_st.fields[1].kind = CGP_TY_UUID; fnd_st.fields[1].is_var = true;
    fnd_st.fields[2].name = "homepage";  fnd_st.fields[2].kind = CGP_TY_URL;  fnd_st.fields[2].is_var = true;
    if (!cgp_emit_codable_struct(mod, &fnd_st)) { free(mod); return false; }

    /* 8. Full combined struct exercising every Wave-19C field kind together */
    CgpStructDesc full_st;
    memset(&full_st, 0, sizeof(full_st));
    full_st.name = "FullModel";
    full_st.is_public = true;
    full_st.emit_codable = true;
    full_st.emit_equatable = true;
    full_st.nfields = 17;
    int fi = 0;
    full_st.fields[fi].name = "id";        full_st.fields[fi].kind = CGP_TY_INT;          full_st.fields[fi].is_var = false; fi++;
    full_st.fields[fi].name = "score";     full_st.fields[fi].kind = CGP_TY_DOUBLE;       full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "flag";      full_st.fields[fi].kind = CGP_TY_BOOL;         full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "title";     full_st.fields[fi].kind = CGP_TY_STRING;       full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "oi";        full_st.fields[fi].kind = CGP_TY_OPT_INT;      full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "od";        full_st.fields[fi].kind = CGP_TY_OPT_DOUBLE;   full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "ob";        full_st.fields[fi].kind = CGP_TY_OPT_BOOL;     full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "os";        full_st.fields[fi].kind = CGP_TY_OPT_STRING;   full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "nums";      full_st.fields[fi].kind = CGP_TY_ARRAY_INT;    full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "tags";      full_st.fields[fi].kind = CGP_TY_ARRAY_STRING; full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "createdAt"; full_st.fields[fi].kind = CGP_TY_DATE;         full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "uid";       full_st.fields[fi].kind = CGP_TY_UUID;         full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "homepage";  full_st.fields[fi].kind = CGP_TY_URL;          full_st.fields[fi].is_var = true;  fi++;
    full_st.fields[fi].name = "address";   full_st.fields[fi].kind = CGP_TY_STRUCT;       full_st.fields[fi].is_var = true;  full_st.fields[fi].nested_struct = &addr_st; fi++;
    full_st.fields[fi].name = "status";    full_st.fields[fi].kind = CGP_TY_RAW_ENUM;     full_st.fields[fi].is_var = true;  full_st.fields[fi].nested_enum = &st_enum; fi++;
    full_st.fields[fi].name = "priority";  full_st.fields[fi].kind = CGP_TY_RAW_ENUM;     full_st.fields[fi].is_var = true;  full_st.fields[fi].nested_enum = &pr_enum; fi++;
    full_st.fields[fi].name = "onlyOne";   full_st.fields[fi].kind = CGP_TY_RAW_ENUM;     full_st.fields[fi].is_var = true;  full_st.fields[fi].nested_enum = &one_enum; fi++;
    if (!cgp_emit_codable_struct(mod, &full_st)) { free(mod); return false; }

    bool ok = me_write_obj(&mod->me, obj_path, 0x000F0000u, 0x001B0300u);
    free(mod);
    return ok;
}

static const char *g_swift_harness =
    "import Foundation\n"
    "\n"
    "typealias GetWTFn = @convention(c) (UnsafeRawPointer, UnsafeRawPointer, UnsafeRawPointer?) -> UnsafeRawPointer\n"
    "let c_getWitnessTable: GetWTFn = unsafeBitCast(dlsym(dlopen(nil, RTLD_NOW), \"swift_getWitnessTable\")!, to: GetWTFn.self)\n"
    "\n"
    "struct MetaPair { let meta: UnsafeRawPointer; let wt: UnsafeRawPointer }\n"
    "\n"
    "func loadType(_ base: String) -> (meta: UnsafeRawPointer, encMC: UnsafeRawPointer, decMC: UnsafeRawPointer, eqMC: UnsafeRawPointer) {\n"
    "    let dl = dlopen(nil, RTLD_NOW)\n"
    "    let nSym = dlsym(dl, base + \"N\")!\n"
    "    let encSym = dlsym(dl, base + \"SEAAMc\")!\n"
    "    let decSym = dlsym(dl, base + \"SeAAMc\")!\n"
    "    let eqSym = dlsym(dl, base + \"SQAAMc\")!\n"
    "    return (UnsafeRawPointer(nSym), UnsafeRawPointer(encSym), UnsafeRawPointer(decSym), UnsafeRawPointer(eqSym))\n"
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
    "func decodeDynamic(_ base: String, _ json: String) throws -> (Any, String) {\n"
    "    let t = loadType(base)\n"
    "    let decWT = c_getWitnessTable(t.decMC, t.meta, nil)\n"
    "    let decType = unsafeBitCast(MetaPair(meta: t.meta, wt: decWT), to: (any Decodable.Type).self)\n"
    "    let data = json.data(using: .utf8)!\n"
    "    let val = try JSONDecoder().decode(decType, from: data)\n"
    "    guard let encVal = val as? any Encodable else {\n"
    "        fatalError(\"missing Encodable conformance on \\(base)\")\n"
    "    }\n"
    "    let out = try encodeAny(encVal)\n"
    "    let val2 = try JSONDecoder().decode(decType, from: out.data(using: .utf8)!)\n"
    "    guard let eq1 = val as? any Equatable else {\n"
    "        fatalError(\"missing Equatable conformance on \\(base)\")\n"
    "    }\n"
    "    if !checkEq(eq1, val2) {\n"
    "        fatalError(\"round-trip equality failed for \\(base): \\(out)\")\n"
    "    }\n"
    "    return (val, out)\n"
    "}\n"
    "\n"
    "func checkParity<Ref: Codable & Equatable>(_ label: String, _ base: String, _ refType: Ref.Type, _ json: String, _ jsonDiff: String? = nil) throws {\n"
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
    "            print(\"FAIL \\(label): expected inequality for diff input\")\n"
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
    "enum RefStatus: String, Codable, Equatable {\n"
    "    case active\n"
    "    case pending = \"pending_verification_long_raw_value_12345\"\n"
    "    case done = \"completed\"\n"
    "}\n"
    "enum RefPriority: Int, Codable, Equatable {\n"
    "    case low = -5\n"
    "    case none = 0\n"
    "    case high = 10\n"
    "    case critical = 1000000\n"
    "}\n"
    "enum RefOnlyOne: String, Codable, Equatable {\n"
    "    case solo = \"solo_val\"\n"
    "}\n"
    "struct RefAddress: Codable, Equatable {\n"
    "    var zip: Int\n"
    "    var city: String\n"
    "    var apt: String?\n"
    "}\n"
    "struct RefOptFields: Codable, Equatable {\n"
    "    var oi: Int?\n"
    "    var od: Double?\n"
    "    var ob: Bool?\n"
    "    var os: String?\n"
    "}\n"
    "struct RefArraysModel: Codable, Equatable {\n"
    "    var nums: [Int]\n"
    "    var names: [String]\n"
    "}\n"
    "struct RefFoundationModel: Codable, Equatable {\n"
    "    var createdAt: Date\n"
    "    var uid: UUID\n"
    "    var homepage: URL\n"
    "}\n"
    "struct RefFullModel: Codable, Equatable {\n"
    "    let id: Int\n"
    "    var score: Double\n"
    "    var flag: Bool\n"
    "    var title: String\n"
    "    var oi: Int?\n"
    "    var od: Double?\n"
    "    var ob: Bool?\n"
    "    var os: String?\n"
    "    var nums: [Int]\n"
    "    var tags: [String]\n"
    "    var createdAt: Date\n"
    "    var uid: UUID\n"
    "    var homepage: URL\n"
    "    var address: RefAddress\n"
    "    var status: RefStatus\n"
    "    var priority: RefPriority\n"
    "    var onlyOne: RefOnlyOne\n"
    "}\n"
    "\n"
    "let P = \"$s4W19C\"\n"
    "\n"
    "// 1. Optionals: all some, all absent, all null, false vs nil\n"
    "try checkParity(\"opt_all_some\", P + \"9OptFieldsV\", RefOptFields.self,\n"
    "    \"{\\\"oi\\\":42,\\\"od\\\":3.25,\\\"ob\\\":true,\\\"os\\\":\\\"hello_world_long_string_payload_9999\\\"}\",\n"
    "    \"{\\\"oi\\\":43,\\\"od\\\":3.25,\\\"ob\\\":true,\\\"os\\\":\\\"hello_world_long_string_payload_9999\\\"}\")\n"
    "try checkParity(\"opt_all_missing\", P + \"9OptFieldsV\", RefOptFields.self, \"{}\",\n"
    "    \"{\\\"ob\\\":false}\")\n"
    "try checkParity(\"opt_all_null\", P + \"9OptFieldsV\", RefOptFields.self,\n"
    "    \"{\\\"oi\\\":null,\\\"od\\\":null,\\\"ob\\\":null,\\\"os\\\":null}\")\n"
    "try checkParity(\"opt_bool_false\", P + \"9OptFieldsV\", RefOptFields.self,\n"
    "    \"{\\\"ob\\\":false}\", \"{}\")\n"
    "try checkParity(\"opt_mixed_nil\", P + \"9OptFieldsV\", RefOptFields.self,\n"
    "    \"{\\\"oi\\\":-7,\\\"od\\\":null,\\\"os\\\":\\\"ok\\\"}\")\n"
    "\n"
    "// Verify exact nil omission (no null keys emitted by encodeIfPresent)\n"
    "let (_, nilOut) = try decodeDynamic(P + \"9OptFieldsV\", \"{\\\"oi\\\":null,\\\"od\\\":null,\\\"ob\\\":null,\\\"os\\\":null}\")\n"
    "assert(nilOut == \"{}\", \"expected exact empty object for nil optionals, got: \\(nilOut)\")\n"
    "print(\"OK opt_nil_omission_exact\")\n"
    "\n"
    "// 2. Arrays [Int] and [String]\n"
    "try checkParity(\"arrays_empty\", P + \"11ArraysModelV\", RefArraysModel.self,\n"
    "    \"{\\\"nums\\\":[],\\\"names\\\":[]}\",\n"
    "    \"{\\\"nums\\\":[0],\\\"names\\\":[]}\")\n"
    "try checkParity(\"arrays_populated\", P + \"11ArraysModelV\", RefArraysModel.self,\n"
    "    \"{\\\"nums\\\":[-10,0,7,999999],\\\"names\\\":[\\\"a\\\",\\\"a_much_longer_heap_string_over_15_bytes\\\",\\\"\\u{1F680}ok\\\"]}\",\n"
    "    \"{\\\"nums\\\":[-10,0,8,999999],\\\"names\\\":[\\\"a\\\",\\\"a_much_longer_heap_string_over_15_bytes\\\",\\\"\\u{1F680}ok\\\"]}\")\n"
    "\n"
    "// 3. Foundation Date, UUID, URL\n"
    "try checkParity(\"foundation_fields\", P + \"15FoundationModelV\", RefFoundationModel.self,\n"
    "    \"{\\\"createdAt\\\":123456.5,\\\"uid\\\":\\\"12345678-1234-5678-9ABC-DEF012345678\\\",\\\"homepage\\\":\\\"https://example.com/path/to/item?a=1&b=two\\\"}\",\n"
    "    \"{\\\"createdAt\\\":123456.5,\\\"uid\\\":\\\"12345678-1234-5678-9ABC-DEF012345678\\\",\\\"homepage\\\":\\\"https://example.com/other\\\"}\")\n"
    "try checkParity(\"foundation_uuid_lowercase\", P + \"15FoundationModelV\", RefFoundationModel.self,\n"
    "    \"{\\\"createdAt\\\":-42.25,\\\"uid\\\":\\\"aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee\\\",\\\"homepage\\\":\\\"https://example.org/\\\"}\",\n"
    "    \"{\\\"createdAt\\\":-43.25,\\\"uid\\\":\\\"aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee\\\",\\\"homepage\\\":\\\"https://example.org/\\\"}\")\n"
    "\n"
    "// 4. Raw-value enums standalone\n"
    "try checkParity(\"enum_str_short\", P + \"6StatusO\", RefStatus.self, \"\\\"active\\\"\", \"\\\"completed\\\"\")\n"
    "try checkParity(\"enum_str_long\", P + \"6StatusO\", RefStatus.self, \"\\\"pending_verification_long_raw_value_12345\\\"\", \"\\\"active\\\"\")\n"
    "try checkParity(\"enum_int_neg\", P + \"8PriorityO\", RefPriority.self, \"-5\", \"10\")\n"
    "try checkParity(\"enum_int_zero\", P + \"8PriorityO\", RefPriority.self, \"0\", \"1000000\")\n"
    "try checkParity(\"enum_int_large\", P + \"8PriorityO\", RefPriority.self, \"1000000\", \"-5\")\n"
    "try checkParity(\"enum_single_case\", P + \"7OnlyOneO\", RefOnlyOne.self, \"\\\"solo_val\\\"\")\n"
    "\n"
    "// 5. Nested struct standalone\n"
    "try checkParity(\"nested_addr_some\", P + \"7AddressV\", RefAddress.self,\n"
    "    \"{\\\"zip\\\":98101,\\\"city\\\":\\\"Seattle_Washington_Long_Name\\\",\\\"apt\\\":\\\"42B_penthouse_suite_east\\\"}\",\n"
    "    \"{\\\"zip\\\":98101,\\\"city\\\":\\\"Seattle_Washington_Long_Name\\\"}\")\n"
    "try checkParity(\"nested_addr_nil\", P + \"7AddressV\", RefAddress.self,\n"
    "    \"{\\\"zip\\\":10001,\\\"city\\\":\\\"NYC\\\"}\")\n"
    "\n"
    "// 6. Full combined model (all fields populated)\n"
    "let fullJson = \"\"\"\n"
    "{\n"
    "  \"id\": 9001,\n"
    "  \"score\": 98.75,\n"
    "  \"flag\": true,\n"
    "  \"title\": \"combined_wave19c_payload_over_sixteen_bytes\",\n"
    "  \"oi\": 77,\n"
    "  \"od\": 2.5,\n"
    "  \"ob\": false,\n"
    "  \"os\": \"optional_heap_string_over_sixteen_bytes\",\n"
    "  \"nums\": [1, 2, -3, 400],\n"
    "  \"tags\": [\"x\", \"very_long_array_element_string_123456\"],\n"
    "  \"createdAt\": 700000.125,\n"
    "  \"uid\": \"00112233-4455-6677-8899-AABBCCDDEEFF\",\n"
    "  \"homepage\": \"https://example.com/resource?k=v&n=100\",\n"
    "  \"address\": {\"zip\": 94107, \"city\": \"San Francisco Bay Area\", \"apt\": \"Suite 500 long text\"},\n"
    "  \"status\": \"pending_verification_long_raw_value_12345\",\n"
    "  \"priority\": 1000000,\n"
    "  \"onlyOne\": \"solo_val\"\n"
    "}\n"
    "\"\"\"\n"
    "let fullDiffJson = fullJson.replacingOccurrences(of: \"1000000\", with: \"-5\")\n"
    "try checkParity(\"full_model_all_some\", P + \"9FullModelV\", RefFullModel.self, fullJson, fullDiffJson)\n"
    "\n"
    "// 7. Full combined model with optionals omitted\n"
    "let fullNilJson = \"\"\"\n"
    "{\n"
    "  \"id\": 12,\n"
    "  \"score\": -0.5,\n"
    "  \"flag\": false,\n"
    "  \"title\": \"minimal\",\n"
    "  \"nums\": [],\n"
    "  \"tags\": [],\n"
    "  \"createdAt\": 0,\n"
    "  \"uid\": \"FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF\",\n"
    "  \"homepage\": \"https://example.net\",\n"
    "  \"address\": {\"zip\": 0, \"city\": \"A\"},\n"
    "  \"status\": \"active\",\n"
    "  \"priority\": 0,\n"
    "  \"onlyOne\": \"solo_val\"\n"
    "}\n"
    "\"\"\"\n"
    "try checkParity(\"full_model_opts_nil\", P + \"9FullModelV\", RefFullModel.self, fullNilJson)\n"
    "\n"
    "// 8. Error-unwind ARC leak tests (invalid late fields after heap fields already decoded)\n"
    "checkDecodeThrows(\"err_bad_enum_str_long\", P + \"6StatusO\", \"\\\"invalid_very_long_raw_value_string_that_must_be_released_12345\\\"\")\n"
    "checkDecodeThrows(\"err_bad_enum_int\", P + \"8PriorityO\", \"999\")\n"
    "checkDecodeThrows(\"err_bad_single_enum\", P + \"7OnlyOneO\", \"\\\"wrong\\\"\")\n"
    "checkDecodeThrows(\"err_full_bad_status\", P + \"9FullModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"pending_verification_long_raw_value_12345\", with: \"unknown_very_long_invalid_status_value_99999\"))\n"
    "checkDecodeThrows(\"err_full_bad_url\", P + \"9FullModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"https://example.com/resource?k=v&n=100\", with: \"\"))\n"
    "checkDecodeThrows(\"err_full_bad_uuid\", P + \"9FullModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"00112233-4455-6677-8899-AABBCCDDEEFF\", with: \"not-a-uuid\"))\n"
    "checkDecodeThrows(\"err_full_missing_addr\", P + \"9FullModelV\",\n"
    "    fullJson.replacingOccurrences(of: \"\\\"zip\\\": 94107, \", with: \"\"))\n"
    "\n"
    "// 9. VWT copy / assign / destroy / Optional<FullModel> stress test\n"
    "var items: [Any] = []\n"
    "for _ in 0..<8 {\n"
    "    let (v, _) = try decodeDynamic(P + \"9FullModelV\", fullJson)\n"
    "    let opt: Any? = v\n"
    "    if let unwrapped = opt { items.append(unwrapped) }\n"
    "}\n"
    "items.removeAll()\n"
    "print(\"OK vwt_arc_stress\")\n"
    "print(\"ALL_SWIFT_OK\")\n";

int main(void) {
    const char *obj_path = "/tmp/w19c_models.o";
    const char *sw_path = "/tmp/w19c_harness.swift";
    const char *exe_path = "/tmp/w19c_harness";
    unlink(obj_path);
    unlink(sw_path);
    unlink(exe_path);

    bool emitted = emit_test_object(obj_path);
    check(emitted, "emit_test_object", "codegen_pareto emission failed");
    if (!emitted) return 1;

    /* Negative validation checks for public API error handling */
    {
        CgModule *m = (CgModule *)calloc(1, sizeof(CgModule));
        assert(m != NULL);
        cg_mod_init(m, "Val");
        CgpRawEnumDesc bad_e;
        memset(&bad_e, 0, sizeof(bad_e));
        bad_e.name = "Empty";
        bad_e.ncases = 0;
        check(!cgp_emit_codable_raw_enum(m, &bad_e), "reject_empty_raw_enum", "should return false");

        CgpStructDesc bad_s;
        memset(&bad_s, 0, sizeof(bad_s));
        bad_s.name = "MissingNested";
        bad_s.emit_codable = true;
        bad_s.nfields = 1;
        bad_s.fields[0].name = "child";
        bad_s.fields[0].kind = CGP_TY_STRUCT;
        bad_s.fields[0].nested_struct = NULL;
        check(!cgp_emit_codable_struct(m, &bad_s), "reject_null_nested_struct", "should return false");
        free(m);
    }

    write_text(sw_path, g_swift_harness);

    char cmd[2048], out[8192];
    snprintf(cmd, sizeof(cmd),
             "swiftc -O -Xlinker -export_dynamic -o %s %s %s 2>&1",
             exe_path, sw_path, obj_path);
    int crc = run_cmd_capture(cmd, out, sizeof(out));
    check(crc == 0, "swiftc_link_harness", out);
    if (crc != 0) return 1;

    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe_path);
    int rrc = run_cmd_capture(cmd, out, sizeof(out));
    printf("%s", out);
    check(rrc == 0 && strstr(out, "ALL_SWIFT_OK") != NULL, "swift_parity_and_errors", out);

    /* Count individual OK lines for reporting */
    int ok_lines = 0;
    const char *p = out;
    while ((p = strstr(p, "OK ")) != NULL) { ok_lines++; p += 3; }
    printf("Swift parity sub-checks OK: %d\n", ok_lines);

    /* Leak check with leaks -atExit (wrapped in 5s timeout) */
    snprintf(cmd, sizeof(cmd), "timeout 5 leaks -atExit -- %s 2>&1", exe_path);
    char lout[8192];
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

    printf("WAVE19C SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
