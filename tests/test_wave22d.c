/*
 * test_wave22d.c — End-to-end verification for Wave-22D production model support:
 *   1. Custom CodingKeys string raw-value remapping (short, long >15B, hyphenated,
 *      NULL default to field name, optional remapped field omission/null)
 *   2. Fixed-width integer & float Codable + Hashable + Equatable fields:
 *      Int32, Int64, UInt, UInt64, Float, CGFloat and all 6 Optional forms
 *      (including INT32_MIN/MAX, INT64_MIN/MAX, UINT64_MAX, -0.0/+0.0 hashing,
 *      direct and indirect memberwise init + vg/vs/vM/vpMV/vpfi ABI)
 *   3. Dictionary Codable + Hashable + Equatable fields:
 *      [String: String], [String: Int], [String: String]?, [String: Int]?
 *      (empty vs nil distinctness, long heap strings, ARC-safe retain/release)
 *   4. Optional arrays of nested types:
 *      [NestedStruct]? and [RawEnum]? (direct & indirect structs, String & Int enums,
 *      nil omission, explicit null, [] vs nil, Hashable Set/Dict)
 *   5. Combined ProductionModel exercising all 4 feature groups together with
 *      byte-for-byte sorted JSON parity vs Apple swiftc, decode-error ARC unwind,
 *      and leaks -atExit (0 leaks, 0 bytes).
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

static bool emit_test_object(const char *obj_path, bool *out_abi_ok) {
    CgModule *mod = (CgModule *)calloc(1, sizeof(CgModule));
    if (!mod) return false;
    cg_mod_init(mod, "W22D");
    cg_mod_ensure_header(mod);

    /* Nested raw-value enums */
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
    st_enum.cases[1].str_val = "pending_review_long_raw_value_12345";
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
    pr_enum.cases[0].name = "low";    pr_enum.cases[0].int_val = -3;
    pr_enum.cases[1].name = "normal"; pr_enum.cases[1].int_val = 0;
    pr_enum.cases[2].name = "high";   pr_enum.cases[2].int_val = 42;
    if (!cgp_emit_codable_raw_enum(mod, &pr_enum)) { free(mod); return false; }

    /* Direct nested struct (Tag) */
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
    tag_st.fields[0].name = "id";    tag_st.fields[0].kind = CGP_TY_INT32;  tag_st.fields[0].is_var = true;
    tag_st.fields[1].name = "label"; tag_st.fields[1].kind = CGP_TY_STRING; tag_st.fields[1].is_var = true;
    if (!cgp_emit_codable_struct(mod, &tag_st)) { free(mod); return false; }

    /* Indirect nontrivial nested struct with custom CodingKeys (Address) */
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
    addr_st.fields[0].name = "postalCode"; addr_st.fields[0].coding_key = "postal_code"; addr_st.fields[0].kind = CGP_TY_INT32;      addr_st.fields[0].is_var = true;
    addr_st.fields[1].name = "city";       addr_st.fields[1].coding_key = NULL;          addr_st.fields[1].kind = CGP_TY_STRING;     addr_st.fields[1].is_var = true;
    addr_st.fields[2].name = "unitLabel";  addr_st.fields[2].coding_key = "unit_label";  addr_st.fields[2].kind = CGP_TY_OPT_STRING; addr_st.fields[2].is_var = true;
    if (!cgp_emit_codable_struct(mod, &addr_st)) { free(mod); return false; }

    /* 1. Custom CodingKeys remapping struct */
    CgpStructDesc ck_st;
    memset(&ck_st, 0, sizeof(ck_st));
    ck_st.name = "RemappedKeys";
    ck_st.is_public = true;
    ck_st.emit_codable = true;
    ck_st.emit_equatable = true;
    ck_st.emit_hashable = true;
    ck_st.emit_memberwise_init = true;
    ck_st.emit_prop_accessors = true;
    int fi = 0;
    ck_st.fields[fi].name = "userId";      ck_st.fields[fi].coding_key = "user_id";                                     ck_st.fields[fi].kind = CGP_TY_INT64;      ck_st.fields[fi].is_var = false; fi++;
    ck_st.fields[fi].name = "displayName"; ck_st.fields[fi].coding_key = "display_name_very_long_json_key_1234567890";  ck_st.fields[fi].kind = CGP_TY_STRING;     ck_st.fields[fi].is_var = true;  fi++;
    ck_st.fields[fi].name = "reqId";       ck_st.fields[fi].coding_key = "x-req-id";                                    ck_st.fields[fi].kind = CGP_TY_STRING;     ck_st.fields[fi].is_var = true;  fi++;
    ck_st.fields[fi].name = "normal";      ck_st.fields[fi].coding_key = NULL;                                          ck_st.fields[fi].kind = CGP_TY_INT32;      ck_st.fields[fi].is_var = true;  fi++;
    ck_st.fields[fi].name = "optNote";     ck_st.fields[fi].coding_key = "opt_note";                                    ck_st.fields[fi].kind = CGP_TY_OPT_STRING; ck_st.fields[fi].is_var = true;  fi++;
    ck_st.nfields = fi;
    if (!cgp_emit_codable_struct(mod, &ck_st)) { free(mod); return false; }

    /* 2A. Direct scalar struct (Int32, Float, CGFloat, Int32? => 2 GP + 2 FP = 4 regs) */
    CgpStructDesc sd_st;
    memset(&sd_st, 0, sizeof(sd_st));
    sd_st.name = "DirectScalars";
    sd_st.is_public = true;
    sd_st.emit_codable = true;
    sd_st.emit_equatable = true;
    sd_st.emit_hashable = true;
    sd_st.emit_memberwise_init = true;
    sd_st.emit_prop_accessors = true;
    sd_st.nfields = 4;
    sd_st.fields[0].name = "i32";  sd_st.fields[0].kind = CGP_TY_INT32;     sd_st.fields[0].is_var = true;
    sd_st.fields[1].name = "f32";  sd_st.fields[1].kind = CGP_TY_FLOAT;     sd_st.fields[1].is_var = true;
    sd_st.fields[2].name = "cg";   sd_st.fields[2].kind = CGP_TY_CGFLOAT;   sd_st.fields[2].is_var = true;
    sd_st.fields[3].name = "oi32"; sd_st.fields[3].kind = CGP_TY_OPT_INT32; sd_st.fields[3].is_var = true;
    if (!cgp_emit_codable_struct(mod, &sd_st)) { free(mod); return false; }

    /* 2B. Indirect struct covering all 12 fixed-width integer/float/optional kinds */
    CgpStructDesc sc_st;
    memset(&sc_st, 0, sizeof(sc_st));
    sc_st.name = "AllScalars";
    sc_st.is_public = true;
    sc_st.emit_codable = true;
    sc_st.emit_equatable = true;
    sc_st.emit_hashable = true;
    sc_st.emit_memberwise_init = true;
    sc_st.emit_prop_accessors = true;
    fi = 0;
    sc_st.fields[fi].name = "i32";  sc_st.fields[fi].kind = CGP_TY_INT32;       sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "i64";  sc_st.fields[fi].kind = CGP_TY_INT64;       sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "u";    sc_st.fields[fi].kind = CGP_TY_UINT;        sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "u64";  sc_st.fields[fi].kind = CGP_TY_UINT64;      sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "f";    sc_st.fields[fi].kind = CGP_TY_FLOAT;       sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "cg";   sc_st.fields[fi].kind = CGP_TY_CGFLOAT;     sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "oi32"; sc_st.fields[fi].kind = CGP_TY_OPT_INT32;   sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "oi64"; sc_st.fields[fi].kind = CGP_TY_OPT_INT64;   sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "ou";   sc_st.fields[fi].kind = CGP_TY_OPT_UINT;    sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "ou64"; sc_st.fields[fi].kind = CGP_TY_OPT_UINT64;  sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "of";   sc_st.fields[fi].kind = CGP_TY_OPT_FLOAT;   sc_st.fields[fi].is_var = true; fi++;
    sc_st.fields[fi].name = "ocg";  sc_st.fields[fi].kind = CGP_TY_OPT_CGFLOAT; sc_st.fields[fi].is_var = true; fi++;
    sc_st.nfields = fi;
    if (!cgp_emit_codable_struct(mod, &sc_st)) { free(mod); return false; }

    /* 3. Dictionary model ([String: String], [String: Int], and Optionals) */
    CgpStructDesc dm_st;
    memset(&dm_st, 0, sizeof(dm_st));
    dm_st.name = "DictModel";
    dm_st.is_public = true;
    dm_st.emit_codable = true;
    dm_st.emit_equatable = true;
    dm_st.emit_hashable = true;
    dm_st.emit_memberwise_init = true;
    dm_st.emit_prop_accessors = true;
    dm_st.nfields = 4;
    dm_st.fields[0].name = "meta";     dm_st.fields[0].kind = CGP_TY_DICT_STR_STR;     dm_st.fields[0].is_var = true;
    dm_st.fields[1].name = "counts";   dm_st.fields[1].kind = CGP_TY_DICT_STR_INT;     dm_st.fields[1].is_var = true;
    dm_st.fields[2].name = "optMeta";  dm_st.fields[2].kind = CGP_TY_OPT_DICT_STR_STR; dm_st.fields[2].is_var = true;
    dm_st.fields[3].name = "optCount"; dm_st.fields[3].kind = CGP_TY_OPT_DICT_STR_INT; dm_st.fields[3].is_var = true;
    if (!cgp_emit_codable_struct(mod, &dm_st)) { free(mod); return false; }

    /* 4. Optional arrays of nested types */
    CgpStructDesc oa_st;
    memset(&oa_st, 0, sizeof(oa_st));
    oa_st.name = "OptArraysModel";
    oa_st.is_public = true;
    oa_st.emit_codable = true;
    oa_st.emit_equatable = true;
    oa_st.emit_hashable = true;
    oa_st.emit_memberwise_init = true;
    oa_st.emit_prop_accessors = true;
    oa_st.nfields = 4;
    oa_st.fields[0].name = "tags";       oa_st.fields[0].kind = CGP_TY_OPT_ARRAY_STRUCT;   oa_st.fields[0].is_var = true; oa_st.fields[0].nested_struct = &tag_st;
    oa_st.fields[1].name = "addresses";  oa_st.fields[1].kind = CGP_TY_OPT_ARRAY_STRUCT;   oa_st.fields[1].is_var = true; oa_st.fields[1].nested_struct = &addr_st;
    oa_st.fields[2].name = "statuses";   oa_st.fields[2].kind = CGP_TY_OPT_ARRAY_RAW_ENUM; oa_st.fields[2].is_var = true; oa_st.fields[2].nested_enum = &st_enum;
    oa_st.fields[3].name = "priorities"; oa_st.fields[3].kind = CGP_TY_OPT_ARRAY_RAW_ENUM; oa_st.fields[3].is_var = true; oa_st.fields[3].nested_enum = &pr_enum;
    if (!cgp_emit_codable_struct(mod, &oa_st)) { free(mod); return false; }

    /* 5. Full combined ProdModel exercising ALL Wave-22D features together */
    CgpStructDesc pm_st;
    memset(&pm_st, 0, sizeof(pm_st));
    pm_st.name = "ProdModel";
    pm_st.is_public = true;
    pm_st.emit_codable = true;
    pm_st.emit_hashable = true; /* auto-enables Equatable */
    pm_st.emit_memberwise_init = true;
    pm_st.emit_prop_accessors = true;
    fi = 0;
    pm_st.fields[fi].name = "userId";    pm_st.fields[fi].coding_key = "user_id";     pm_st.fields[fi].kind = CGP_TY_INT64;              pm_st.fields[fi].is_var = false; fi++;
    pm_st.fields[fi].name = "version";   pm_st.fields[fi].coding_key = "api_version"; pm_st.fields[fi].kind = CGP_TY_INT32;              pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "flags";     pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_UINT;               pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "bigToken";  pm_st.fields[fi].coding_key = "big_token";   pm_st.fields[fi].kind = CGP_TY_UINT64;             pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "ratio";     pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_FLOAT;              pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "width";     pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_CGFLOAT;            pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optCode";   pm_st.fields[fi].coding_key = "opt_code";    pm_st.fields[fi].kind = CGP_TY_OPT_INT32;          pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optSpan";   pm_st.fields[fi].coding_key = "opt_span";    pm_st.fields[fi].kind = CGP_TY_OPT_INT64;          pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optMask";   pm_st.fields[fi].coding_key = "opt_mask";    pm_st.fields[fi].kind = CGP_TY_OPT_UINT;           pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optHash";   pm_st.fields[fi].coding_key = "opt_hash";    pm_st.fields[fi].kind = CGP_TY_OPT_UINT64;         pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optScale";  pm_st.fields[fi].coding_key = "opt_scale";   pm_st.fields[fi].kind = CGP_TY_OPT_FLOAT;          pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "optHeight"; pm_st.fields[fi].coding_key = "opt_height";  pm_st.fields[fi].kind = CGP_TY_OPT_CGFLOAT;        pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "headers";   pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_DICT_STR_STR;       pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "metrics";   pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_DICT_STR_INT;       pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "extra";     pm_st.fields[fi].coding_key = "extra_map";   pm_st.fields[fi].kind = CGP_TY_OPT_DICT_STR_STR;   pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "buckets";   pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_OPT_DICT_STR_INT;   pm_st.fields[fi].is_var = true;  fi++;
    pm_st.fields[fi].name = "items";     pm_st.fields[fi].coding_key = "line_items";  pm_st.fields[fi].kind = CGP_TY_OPT_ARRAY_STRUCT;   pm_st.fields[fi].is_var = true; pm_st.fields[fi].nested_struct = &addr_st; fi++;
    pm_st.fields[fi].name = "states";    pm_st.fields[fi].coding_key = NULL;          pm_st.fields[fi].kind = CGP_TY_OPT_ARRAY_RAW_ENUM; pm_st.fields[fi].is_var = true; pm_st.fields[fi].nested_enum = &st_enum; fi++;
    pm_st.nfields = fi;
    if (!cgp_emit_codable_struct(mod, &pm_st)) { free(mod); return false; }

    /* Verify exact arm64 layouts against Swift 6.4.4 */
    bool layout_ok = (sc_st.fields[0].size == 4 && sc_st.fields[0].align == 4) && /* Int32 */
                     (sc_st.fields[1].size == 8 && sc_st.fields[1].align == 8) && /* Int64 */
                     (sc_st.fields[2].size == 8 && sc_st.fields[2].align == 8) && /* UInt */
                     (sc_st.fields[3].size == 8 && sc_st.fields[3].align == 8) && /* UInt64 */
                     (sc_st.fields[4].size == 4 && sc_st.fields[4].align == 4) && /* Float */
                     (sc_st.fields[5].size == 8 && sc_st.fields[5].align == 8) && /* CGFloat */
                     (sc_st.fields[6].size == 5 && sc_st.fields[6].align == 4) && /* Int32? */
                     (sc_st.fields[7].size == 9 && sc_st.fields[7].align == 8) && /* Int64? */
                     (sc_st.fields[8].size == 9 && sc_st.fields[8].align == 8) && /* UInt? */
                     (sc_st.fields[9].size == 9 && sc_st.fields[9].align == 8) && /* UInt64? */
                     (sc_st.fields[10].size == 5 && sc_st.fields[10].align == 4) && /* Float? */
                     (sc_st.fields[11].size == 9 && sc_st.fields[11].align == 8) && /* CGFloat? */
                     (dm_st.fields[0].size == 8 && dm_st.fields[1].size == 8 &&
                      dm_st.fields[2].size == 8 && dm_st.fields[3].size == 8) &&
                     (oa_st.fields[0].size == 8 && oa_st.fields[1].size == 8 &&
                      oa_st.fields[2].size == 8 && oa_st.fields[3].size == 8);

    *out_abi_ok = layout_ok &&
                  cgp_struct_is_direct(&tag_st) &&
                  cgp_struct_is_direct(&sd_st) &&
                  !cgp_struct_is_direct(&addr_st) &&
                  !cgp_struct_is_direct(&sc_st) &&
                  cgp_struct_is_direct(&dm_st) &&
                  cgp_struct_is_direct(&oa_st) &&
                  !cgp_struct_is_direct(&pm_st);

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
    "func checkEqAny(_ a: any Equatable, _ b: Any) -> Bool { return checkEq(a, b) }\n"
    "\n"
    "func toAnyHashable(_ v: Any) -> AnyHashable {\n"
    "    guard let h = v as? any Hashable else { fatalError(\"missing Hashable on \\(type(of: v))\") }\n"
    "    return AnyHashable(h)\n"
    "}\n"
    "\n"
    "func hashPropVal<T: Hashable>(_ v: T) -> Int { return v.hashValue }\n"
    "func rawHash<T: Hashable>(_ v: T, seed: Int) -> Int { return v._rawHashValue(seed: seed) }\n"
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
    "    if AnyHashable(h1) != AnyHashable(h2) || hashPropVal(h1) != hashPropVal(h2) || rawHash(h1, seed: 77) != rawHash(h2, seed: 77) {\n"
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
    "        let s: Set<AnyHashable> = [toAnyHashable(valA), toAnyHashable(valB)]\n"
    "        assert(s.count == 2, \"expected 2 distinct entries in Set for \\(label)\")\n"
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
    "enum RefStatus: String, Codable, Hashable { case active; case pending = \"pending_review_long_raw_value_12345\"; case done = \"completed\" }\n"
    "enum RefPriority: Int, Codable, Hashable { case low = -3; case normal = 0; case high = 42 }\n"
    "struct RefTag: Codable, Hashable { var id: Int32; var label: String }\n"
    "struct RefAddress: Codable, Hashable {\n"
    "    var postalCode: Int32\n"
    "    var city: String\n"
    "    var unitLabel: String?\n"
    "    enum CodingKeys: String, CodingKey { case postalCode = \"postal_code\"; case city; case unitLabel = \"unit_label\" }\n"
    "}\n"
    "struct RefRemappedKeys: Codable, Hashable {\n"
    "    let userId: Int64\n"
    "    var displayName: String\n"
    "    var reqId: String\n"
    "    var normal: Int32\n"
    "    var optNote: String?\n"
    "    enum CodingKeys: String, CodingKey {\n"
    "        case userId = \"user_id\"\n"
    "        case displayName = \"display_name_very_long_json_key_1234567890\"\n"
    "        case reqId = \"x-req-id\"\n"
    "        case normal\n"
    "        case optNote = \"opt_note\"\n"
    "    }\n"
    "}\n"
    "struct RefDirectScalars: Codable, Hashable {\n"
    "    var i32: Int32; var f32: Float; var cg: CGFloat; var oi32: Int32?\n"
    "}\n"
    "struct RefAllScalars: Codable, Hashable {\n"
    "    var i32: Int32; var i64: Int64; var u: UInt; var u64: UInt64; var f: Float; var cg: CGFloat\n"
    "    var oi32: Int32?; var oi64: Int64?; var ou: UInt?; var ou64: UInt64?; var of: Float?; var ocg: CGFloat?\n"
    "}\n"
    "struct RefDictModel: Codable, Hashable {\n"
    "    var meta: [String: String]; var counts: [String: Int]\n"
    "    var optMeta: [String: String]?; var optCount: [String: Int]?\n"
    "}\n"
    "struct RefOptArraysModel: Codable, Hashable {\n"
    "    var tags: [RefTag]?; var addresses: [RefAddress]?\n"
    "    var statuses: [RefStatus]?; var priorities: [RefPriority]?\n"
    "}\n"
    "struct RefProdModel: Codable, Hashable {\n"
    "    let userId: Int64; var version: Int32; var flags: UInt; var bigToken: UInt64; var ratio: Float; var width: CGFloat\n"
    "    var optCode: Int32?; var optSpan: Int64?; var optMask: UInt?; var optHash: UInt64?; var optScale: Float?; var optHeight: CGFloat?\n"
    "    var headers: [String: String]; var metrics: [String: Int]; var extra: [String: String]?; var buckets: [String: Int]?\n"
    "    var items: [RefAddress]?; var states: [RefStatus]?\n"
    "    enum CodingKeys: String, CodingKey {\n"
    "        case userId = \"user_id\"; case version = \"api_version\"; case flags; case bigToken = \"big_token\"\n"
    "        case ratio; case width; case optCode = \"opt_code\"; case optSpan = \"opt_span\"; case optMask = \"opt_mask\"\n"
    "        case optHash = \"opt_hash\"; case optScale = \"opt_scale\"; case optHeight = \"opt_height\"\n"
    "        case headers; case metrics; case extra = \"extra_map\"; case buckets; case items = \"line_items\"; case states\n"
    "    }\n"
    "}\n"
    "\n"
    "let P = \"$s4W22D\"\n"
    "\n"
    "// 1. Custom CodingKeys remapping\n"
    "let ckSome = \"{\\\"user_id\\\":9007199254740993,\\\"display_name_very_long_json_key_1234567890\\\":\\\"Long_value_over_fifteen_bytes\\\",\\\"x-req-id\\\":\\\"req-abc-123\\\",\\\"normal\\\":-42,\\\"opt_note\\\":\\\"note_payload_123456\\\"}\"\n"
    "let ckDiff = ckSome.replacingOccurrences(of: \"-42\", with: \"42\")\n"
    "try checkParity(\"codingkeys_all_some\", P + \"12RemappedKeysV\", RefRemappedKeys.self, ckSome, ckDiff)\n"
    "let ckNil = \"{\\\"user_id\\\":7,\\\"display_name_very_long_json_key_1234567890\\\":\\\"A\\\",\\\"x-req-id\\\":\\\"r1\\\",\\\"normal\\\":0}\"\n"
    "let (_, ckNilOut) = try decodeDynamic(P + \"12RemappedKeysV\", ckNil)\n"
    "let ckRefNil = try encodeAny(try JSONDecoder().decode(RefRemappedKeys.self, from: ckNil.data(using: .utf8)!))\n"
    "assert(ckNilOut == ckRefNil && !ckNilOut.contains(\"opt_note\") && !ckNilOut.contains(\"userId\"), \"unexpected ckNilOut: \\(ckNilOut)\")\n"
    "let ckNull = \"{\\\"user_id\\\":7,\\\"display_name_very_long_json_key_1234567890\\\":\\\"A\\\",\\\"x-req-id\\\":\\\"r1\\\",\\\"normal\\\":0,\\\"opt_note\\\":null}\"\n"
    "let (_, ckNullOut) = try decodeDynamic(P + \"12RemappedKeysV\", ckNull)\n"
    "assert(ckNullOut == ckRefNil)\n"
    "print(\"OK codingkeys_nil_omission_and_null\")\n"
    "\n"
    "// 2. Fixed-width integer & float + Optional parity\n"
    "let dsJson = \"{\\\"i32\\\":-2147483648,\\\"f32\\\":3.25,\\\"cg\\\":1234.5,\\\"oi32\\\":2147483647}\"\n"
    "try checkParity(\"direct_scalars_some\", P + \"13DirectScalarsV\", RefDirectScalars.self, dsJson,\n"
    "    \"{\\\"i32\\\":-2147483648,\\\"f32\\\":3.25,\\\"cg\\\":1234.5}\")\n"
    "// -0.0 == +0.0 Hashable parity for Float and CGFloat\n"
    "let (dsPos, _) = try decodeDynamic(P + \"13DirectScalarsV\", \"{\\\"i32\\\":1,\\\"f32\\\":0.0,\\\"cg\\\":0.0}\")\n"
    "let (dsNeg, _) = try decodeDynamic(P + \"13DirectScalarsV\", \"{\\\"i32\\\":1,\\\"f32\\\":-0.0,\\\"cg\\\":-0.0}\")\n"
    "assert(toAnyHashable(dsPos) == toAnyHashable(dsNeg) && toAnyHashable(dsPos).hashValue == toAnyHashable(dsNeg).hashValue)\n"
    "print(\"OK direct_scalars_neg_zero_hashable\")\n"
    "\n"
    "let scFull = \"\"\"\n"
    "{\n"
    "  \"i32\": -2147483648,\n"
    "  \"i64\": -9223372036854775808,\n"
    "  \"u\": 18446744073709551615,\n"
    "  \"u64\": 18446744073709551614,\n"
    "  \"f\": 1.5,\n"
    "  \"cg\": -42.25,\n"
    "  \"oi32\": 2147483647,\n"
    "  \"oi64\": 9223372036854775807,\n"
    "  \"ou\": 9876543210123,\n"
    "  \"ou64\": 18446744073709551615,\n"
    "  \"of\": -2.5,\n"
    "  \"ocg\": 777.125\n"
    "}\n"
    "\"\"\"\n"
    "let scDiff = scFull.replacingOccurrences(of: \"18446744073709551614\", with: \"18446744073709551613\")\n"
    "try checkParity(\"all_scalars_bounds\", P + \"10AllScalarsV\", RefAllScalars.self, scFull, scDiff)\n"
    "let scMin = \"{\\\"i32\\\":0,\\\"i64\\\":0,\\\"u\\\":0,\\\"u64\\\":0,\\\"f\\\":0,\\\"cg\\\":0}\"\n"
    "try checkParity(\"all_scalars_opts_missing\", P + \"10AllScalarsV\", RefAllScalars.self, scMin)\n"
    "let scNull = \"{\\\"i32\\\":0,\\\"i64\\\":0,\\\"u\\\":0,\\\"u64\\\":0,\\\"f\\\":0,\\\"cg\\\":0,\\\"oi32\\\":null,\\\"oi64\\\":null,\\\"ou\\\":null,\\\"ou64\\\":null,\\\"of\\\":null,\\\"ocg\\\":null}\"\n"
    "let (scMinV, scMinOut) = try decodeDynamic(P + \"10AllScalarsV\", scMin)\n"
    "let (scNullV, scNullOut) = try decodeDynamic(P + \"10AllScalarsV\", scNull)\n"
    "assert(scMinOut == scNullOut && toAnyHashable(scMinV) == toAnyHashable(scNullV))\n"
    "print(\"OK all_scalars_null_vs_missing\")\n"
    "\n"
    "// 3. Dictionaries ([String: String], [String: Int], and Optionals)\n"
    "let dmFull = \"\"\"\n"
    "{\n"
    "  \"meta\": {\"k1\": \"v1\", \"long_key_over_15_bytes\": \"long_value_over_fifteen_bytes_\\u{1F680}\"},\n"
    "  \"counts\": {\"neg\": -9, \"zero\": 0, \"big\": 123456789},\n"
    "  \"optMeta\": {\"env\": \"prod\", \"region\": \"us-west-2-extended-name\"},\n"
    "  \"optCount\": {\"hits\": 42, \"misses\": 3}\n"
    "}\n"
    "\"\"\"\n"
    "try checkParity(\"dict_all_some\", P + \"9DictModelV\", RefDictModel.self, dmFull,\n"
    "    dmFull.replacingOccurrences(of: \"\\\"misses\\\": 3\", with: \"\\\"misses\\\": 4\"))\n"
    "let dmNil = \"{\\\"meta\\\":{},\\\"counts\\\":{}}\"\n"
    "let dmEmpty = \"{\\\"meta\\\":{},\\\"counts\\\":{},\\\"optMeta\\\":{},\\\"optCount\\\":{}}\"\n"
    "let (dmNilV, dmNilOut) = try decodeDynamic(P + \"9DictModelV\", dmNil)\n"
    "let (dmEmptyV, _) = try decodeDynamic(P + \"9DictModelV\", dmEmpty)\n"
    "assert(dmNilOut == \"{\\\"counts\\\":{},\\\"meta\\\":{}}\", \"unexpected dmNilOut: \\(dmNilOut)\")\n"
    "assert(toAnyHashable(dmNilV) != toAnyHashable(dmEmptyV), \"empty dict must differ from nil\")\n"
    "print(\"OK dict_empty_vs_nil_and_omission\")\n"
    "let dmNull = \"{\\\"meta\\\":{},\\\"counts\\\":{},\\\"optMeta\\\":null,\\\"optCount\\\":null}\"\n"
    "let (dmNullV, dmNullOut) = try decodeDynamic(P + \"9DictModelV\", dmNull)\n"
    "assert(dmNullOut == dmNilOut && toAnyHashable(dmNullV) == toAnyHashable(dmNilV))\n"
    "print(\"OK dict_explicit_null\")\n"
    "\n"
    "// 4. Optional arrays of nested types\n"
    "let oaFull = \"\"\"\n"
    "{\n"
    "  \"tags\": [{\"id\": 1, \"label\": \"alpha\"}, {\"id\": 2, \"label\": \"very_long_tag_label_123456\"}],\n"
    "  \"addresses\": [{\"postal_code\": 94107, \"city\": \"San Francisco Long\", \"unit_label\": \"Suite 99 long\"}, {\"postal_code\": 10001, \"city\": \"NYC\"}],\n"
    "  \"statuses\": [\"active\", \"pending_review_long_raw_value_12345\", \"completed\"],\n"
    "  \"priorities\": [-3, 0, 42]\n"
    "}\n"
    "\"\"\"\n"
    "try checkParity(\"opt_arrays_all_some\", P + \"14OptArraysModelV\", RefOptArraysModel.self, oaFull,\n"
    "    oaFull.replacingOccurrences(of: \"[-3, 0, 42]\", with: \"[-3, 0, 0]\"))\n"
    "let (oaNilV, oaNilOut) = try decodeDynamic(P + \"14OptArraysModelV\", \"{}\")\n"
    "let (oaNullV, oaNullOut) = try decodeDynamic(P + \"14OptArraysModelV\", \"{\\\"tags\\\":null,\\\"addresses\\\":null,\\\"statuses\\\":null,\\\"priorities\\\":null}\")\n"
    "let (oaEmptyV, oaEmptyOut) = try decodeDynamic(P + \"14OptArraysModelV\", \"{\\\"tags\\\":[],\\\"addresses\\\":[],\\\"statuses\\\":[],\\\"priorities\\\":[]}\")\n"
    "assert(oaNilOut == \"{}\" && oaNullOut == \"{}\")\n"
    "assert(toAnyHashable(oaNilV) == toAnyHashable(oaNullV))\n"
    "assert(toAnyHashable(oaNilV) != toAnyHashable(oaEmptyV))\n"
    "assert(oaEmptyOut == \"{\\\"addresses\\\":[],\\\"priorities\\\":[],\\\"statuses\\\":[],\\\"tags\\\":[]}\")\n"
    "print(\"OK opt_arrays_nil_null_empty_distinct\")\n"
    "\n"
    "// 5. Combined ProdModel exercising ALL 4 Wave-22D feature groups\n"
    "let prodFull = \"\"\"\n"
    "{\n"
    "  \"user_id\": 999999999999,\n"
    "  \"api_version\": 3,\n"
    "  \"flags\": 255,\n"
    "  \"big_token\": 18446744073709551615,\n"
    "  \"ratio\": 0.5,\n"
    "  \"width\": 390.5,\n"
    "  \"opt_code\": -7,\n"
    "  \"opt_span\": 86400,\n"
    "  \"opt_mask\": 1024,\n"
    "  \"opt_hash\": 1234567890123456789,\n"
    "  \"opt_scale\": 2.25,\n"
    "  \"opt_height\": 844.0,\n"
    "  \"headers\": {\"content-type\": \"application/json\", \"x-trace\": \"trace-long-id-1234567890\"},\n"
    "  \"metrics\": {\"latency_ms\": 18, \"retries\": 0},\n"
    "  \"extra_map\": {\"mode\": \"strict_validation_enabled\"},\n"
    "  \"buckets\": {\"p50\": 10, \"p99\": 95},\n"
    "  \"line_items\": [{\"postal_code\": 98101, \"city\": \"Seattle_WA_Long_City\", \"unit_label\": \"Floor 12 West\"}],\n"
    "  \"states\": [\"active\", \"pending_review_long_raw_value_12345\"]\n"
    "}\n"
    "\"\"\"\n"
    "try checkParity(\"prod_model_full\", P + \"9ProdModelV\", RefProdModel.self, prodFull,\n"
    "    prodFull.replacingOccurrences(of: \"\\\"retries\\\": 0\", with: \"\\\"retries\\\": 1\"))\n"
    "let prodMin = \"{\\\"user_id\\\":1,\\\"api_version\\\":1,\\\"flags\\\":0,\\\"big_token\\\":0,\\\"ratio\\\":0,\\\"width\\\":0,\\\"headers\\\":{},\\\"metrics\\\":{}}\"\n"
    "try checkParity(\"prod_model_minimal\", P + \"9ProdModelV\", RefProdModel.self, prodMin)\n"
    "\n"
    "// 6. Native Set<T> and [T: String] with ProdModel variants\n"
    "func testNativeSet<T: Hashable>(_ first: T, _ dupAny: Any, _ diffAny: Any) {\n"
    "    let dup = dupAny as! T; let diff = diffAny as! T\n"
    "    var s: Set<T> = [first, dup, diff]; assert(s.count == 2 && s.contains(dup))\n"
    "    s.remove(first); assert(s.count == 1)\n"
    "    var d: [T: Int] = [first: 10, diff: 20]; assert(d[dup] == 10 && d[diff] == 20)\n"
    "    d[dup] = 11; assert(d[first] == 11)\n"
    "}\n"
    "func dispatchNativeSet(_ a: any Hashable, _ b: Any, _ c: Any) { testNativeSet(a, b, c) }\n"
    "let (pm1, _) = try decodeDynamic(P + \"9ProdModelV\", prodFull)\n"
    "let (pm2, _) = try decodeDynamic(P + \"9ProdModelV\", prodFull)\n"
    "let (pm3, _) = try decodeDynamic(P + \"9ProdModelV\", prodMin)\n"
    "dispatchNativeSet(pm1 as! any Hashable, pm2, pm3)\n"
    "print(\"OK prod_model_native_set_dict\")\n"
    "\n"
    "// 7. Decode-error ARC unwind after dictionaries & optional arrays decoded\n"
    "checkDecodeThrows(\"err_bad_prod_late_enum\", P + \"9ProdModelV\",\n"
    "    prodFull.replacingOccurrences(of: \"pending_review_long_raw_value_12345\", with: \"unknown_long_enum_val_to_release_99999\"))\n"
    "checkDecodeThrows(\"err_bad_prod_late_addr\", P + \"9ProdModelV\",\n"
    "    prodFull.replacingOccurrences(of: \"98101\", with: \"\\\"oops\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_dict_val\", P + \"9DictModelV\",\n"
    "    dmFull.replacingOccurrences(of: \"\\\"misses\\\": 3\", with: \"\\\"misses\\\": \\\"bad\\\"\"))\n"
    "checkDecodeThrows(\"err_bad_ck_remapped\", P + \"12RemappedKeysV\",\n"
    "    ckSome.replacingOccurrences(of: \"\\\"user_id\\\":\", with: \"\\\"userId\\\":\"))\n"
    "\n"
    "// 8. Direct Swift calls to memberwise init + vg + vs + vpfi (exact ABI + mangling!)\n"
    "struct RawDirectScalars { var i32: Int32; var f32: Float; var cg: CGFloat; var oi32: Int32? }\n"
    "@_silgen_name(\"$s4W22D13DirectScalarsV3i323f322cg4oi32ACs5Int32V_Sf12CoreGraphics7CGFloatVAISgtcfC\")\n"
    "func initDirectScalars(_ i32: Int32, _ f32: Float, _ cg: CGFloat, _ oi32: Int32?) -> RawDirectScalars\n"
    "extension RawDirectScalars {\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV3i32s5Int32Vvg\") func getI32() -> Int32\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV3f32Sfvg\") func getF32() -> Float\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV2cg12CoreGraphics7CGFloatVvg\") func getCG() -> CGFloat\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV4oi32s5Int32VSgvg\") func getOI32() -> Int32?\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV4oi32s5Int32VSgvs\") mutating func setOI32(_ v: Int32?)\n"
    "    @_silgen_name(\"$s4W22D13DirectScalarsV4oi32s5Int32VSgvpfi\") static func defOI32() -> Int32?\n"
    "}\n"
    "var ds = initDirectScalars(-123, 3.5, 99.25, 456)\n"
    "assert(ds.getI32() == -123 && ds.getF32() == 3.5 && ds.getCG() == 99.25 && ds.getOI32() == 456)\n"
    "ds.setOI32(nil)\n"
    "assert(ds.getOI32() == nil && RawDirectScalars.defOI32() == nil)\n"
    "ds.setOI32(-999)\n"
    "assert(ds.getOI32() == -999)\n"
    "print(\"OK direct_scalars_init_vg_vs_vpfi\")\n"
    "\n"
    "struct RawDictModel {\n"
    "    var meta: [String: String]; var counts: [String: Int]\n"
    "    var optMeta: [String: String]?; var optCount: [String: Int]?\n"
    "}\n"
    "@_silgen_name(\"$s4W22D9DictModelV4meta6counts7optMeta0F5CountACSDyS2SG_SDySSSiGAHSgAISgtcfC\")\n"
    "func initDictModel(_ a: consuming [String: String], _ b: consuming [String: Int], _ c: consuming [String: String]?, _ d: consuming [String: Int]?) -> RawDictModel\n"
    "extension RawDictModel {\n"
    "    @_silgen_name(\"$s4W22D9DictModelV4metaSDyS2SGvg\") func getMeta() -> [String: String]\n"
    "    @_silgen_name(\"$s4W22D9DictModelV7optMetaSDyS2SGSgvg\") func getOptMeta() -> [String: String]?\n"
    "    @_silgen_name(\"$s4W22D9DictModelV7optMetaSDyS2SGSgvs\") mutating func setOptMeta(_ v: consuming [String: String]?)\n"
    "    @_silgen_name(\"$s4W22D9DictModelV8optCountSDySSSiGSgvs\") mutating func setOptCount(_ v: consuming [String: Int]?)\n"
    "    @_silgen_name(\"$s4W22D9DictModelV8optCountSDySSSiGSgvg\") func getOptCount() -> [String: Int]?\n"
    "}\n"
    "var dm = initDictModel([\"k\": \"long_value_string_over_15_bytes\"], [\"n\": 7], [\"opt\": \"yes_long_payload_123\"], nil)\n"
    "assert(dm.getMeta() == [\"k\": \"long_value_string_over_15_bytes\"])\n"
    "assert(dm.getOptMeta() == [\"opt\": \"yes_long_payload_123\"])\n"
    "assert(dm.getOptCount() == nil)\n"
    "dm.setOptMeta(nil)\n"
    "assert(dm.getOptMeta() == nil)\n"
    "dm.setOptCount([\"a\": 1, \"b\": 2])\n"
    "assert(dm.getOptCount() == [\"a\": 1, \"b\": 2])\n"
    "dm.setOptCount(nil)\n"
    "assert(dm.getOptCount() == nil)\n"
    "print(\"OK dict_model_init_vg_vs\")\n"
    "\n"
    "// Verify exact swiftc-compatible symbol names exist for AllScalars, OptArraysModel, RemappedKeys\n"
    "let expectedSyms = [\n"
    "    \"$s4W22D12RemappedKeysV6userId11displayName03reqE06normal7optNoteACs5Int64V_S2Ss5Int32VSSSgtcfC\",\n"
    "    \"$s4W22D10AllScalarsV3i323i641u3u641f2cg4oi324oi642ou4ou642of3ocgACs5Int32V_s5Int64VSus6UInt64VSf12CoreGraphics7CGFloatVAQSgASSgSuSgAUSgSfSgAXSgtcfC\",\n"
    "    \"$s4W22D10AllScalarsV2cg12CoreGraphics7CGFloatVvg\",\n"
    "    \"$s4W22D10AllScalarsV3ocg12CoreGraphics7CGFloatVSgvg\",\n"
    "    \"$s4W22D10AllScalarsV4oi32s5Int32VSgvs\",\n"
    "    \"$s4W22D10AllScalarsV2ofSfSgvM\",\n"
    "    \"$s4W22D10AllScalarsV2ofSfSgvpMV\",\n"
    "    \"$s4W22D10AllScalarsV2ofSfSgvpfi\",\n"
    "    \"$s4W22D14OptArraysModelV4tagsSayAA3TagVGSgvg\",\n"
    "    \"$s4W22D14OptArraysModelV9addressesSayAA7AddressVGSgvg\",\n"
    "    \"$s4W22D14OptArraysModelV8statusesSayAA6StatusOGSgvg\",\n"
    "    \"$s4W22D14OptArraysModelV10prioritiesSayAA8PriorityOGSgvg\",\n"
    "    \"$s4W22D9ProdModelV7headersSDyS2SGvg\",\n"
    "    \"$s4W22D9ProdModelV7metricsSDySSSiGvg\",\n"
    "    \"$s4W22D9ProdModelV5extraSDyS2SGSgvg\",\n"
    "    \"$s4W22D9ProdModelV7bucketsSDySSSiGSgvg\",\n"
    "    \"$s4W22D9ProdModelV5itemsSayAA7AddressVGSgvg\",\n"
    "    \"$s4W22D9ProdModelV6statesSayAA6StatusOGSgvg\",\n"
    "]\n"
    "var found = 0\n"
    "for sym in expectedSyms {\n"
    "    if dlsym(dl, sym) != nil { found += 1 }\n"
    "    else { print(\"MISSING_SYM: \\(sym)\") }\n"
    "}\n"
    "print(\"SYMS_FOUND=\\(found)/\\(expectedSyms.count)\")\n"
    "if found != expectedSyms.count { exit(1) }\n"
    "\n"
    "// 9. VWT copy / assign / destroy ARC stress test\n"
    "var bag: [Any] = []\n"
    "for _ in 0..<8 {\n"
    "    let (a, _) = try decodeDynamic(P + \"9ProdModelV\", prodFull)\n"
    "    let (b, _) = try decodeDynamic(P + \"9ProdModelV\", prodMin)\n"
    "    bag.append(a); bag.append(b)\n"
    "}\n"
    "bag.removeAll()\n"
    "print(\"OK w22d_vwt_arc_stress\")\n"
    "print(\"ALL_SWIFT_OK\")\n";

int main(void) {
    const char *obj_path = "/tmp/w22d_models.o";
    const char *sw_path = "/tmp/w22d_harness.swift";
    const char *exe_path = "/tmp/w22d_harness";
    unlink(obj_path);
    unlink(sw_path);
    unlink(exe_path);

    bool abi_ok = false;
    bool emitted = emit_test_object(obj_path, &abi_ok);
    check(emitted, "emit_test_object", "codegen_pareto emission failed");
    check(abi_ok, "layouts_and_direct_abi", "wrong size/align/direct classification");
    if (!emitted) return 1;

    /* Negative validation checks */
    {
        CgModule *m = (CgModule *)calloc(1, sizeof(CgModule));
        assert(m != NULL);
        cg_mod_init(m, "Val22D");
        CgpStructDesc bad;
        memset(&bad, 0, sizeof(bad));
        bad.name = "BadOptArr";
        bad.emit_codable = true;
        bad.nfields = 1;
        bad.fields[0].name = "xs";
        bad.fields[0].kind = CGP_TY_OPT_ARRAY_STRUCT;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_opt_array_struct", "should return false");

        bad.fields[0].kind = CGP_TY_OPT_ARRAY_RAW_ENUM;
        check(!cgp_emit_codable_struct(m, &bad), "reject_null_opt_array_raw_enum", "should return false");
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

    printf("WAVE22D SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
