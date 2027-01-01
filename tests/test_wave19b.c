/*
 * test_wave19b.c — Verification for Wave-19B:
 *   1. Soundness guards closing the final 3 silent-drop patterns:
 *        - empty retroactive protocol conformance extensions (`extension T: Proto {}`)
 *        - `protocol` declarations without emitted `Mp` descriptor
 *        - `extension Proto { static func ... }` default methods (`PAAE`)
 *        - Swift classes missing `__allocating_init()` (`ACycfC`) + positive default init emission
 *   2. Explicit `public init(...)` mangling byte-for-byte vs real `swiftc` (`S1`, `S3`, `S5`, `SStr1`, `SStr5`)
 *   3. `Codable`, `Equatable`, `Hashable`, `RawRepresentable`, `CaseIterable` synthesis
 *      with live `swiftc` caller linking against `rapidc_v6`-emitted `.o` files
 */
#include "../src/sema.h"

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
    size_t n = strlen(txt);
    assert(fwrite(txt, 1, n, f) == n);
    fclose(f);
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t pos = 0;
    if (out && cap > 1) {
        size_t n;
        while (pos + 1 < cap && (n = fread(out + pos, 1, cap - 1 - pos, p)) > 0) {
            pos += n;
        }
        out[pos] = '\0';
    } else {
        char buf[256];
        while (fread(buf, 1, sizeof(buf), p) > 0) {}
    }
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool compile_lib_emit(const char *mod_name, const char *src, const char *obj_path,
                             bool use_ios_sdk, char *reason, size_t rcap) {
    char sw_path[256];
    snprintf(sw_path, sizeof(sw_path), "/tmp/w19b_lib_%s_%d.swift", mod_name, (int)getpid());
    write_text(sw_path, src);
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = use_ios_sdk ? SEMA_TARGET_IOS_SIM : SEMA_TARGET_MACOS;
    opts.script_mode = false;
    if (use_ios_sdk) opts.sdk_table_path = "sdk/ios_sim_swift_sdk_full.bin";
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj_path, reason, rcap);
    sema_free(&ctx);
    unlink(sw_path);
    return ok;
}

static void check_must_fallback(const char *name, const char *mod_name, const char *src, bool use_ios_sdk) {
    char obj[256], reason[256] = {0};
    snprintf(obj, sizeof(obj), "/tmp/w19b_fb_%s_%d.o", name, (int)getpid());
    unlink(obj);
    bool ok = compile_lib_emit(mod_name, src, obj, use_ios_sdk, reason, sizeof(reason));
    unlink(obj);
    if (ok) {
        printf("[FAIL] %s: expected fallback, but sema_emit_file returned OK!\n", name);
        g_fail++;
    } else {
        printf("[PASS] %s (rejected: %s)\n", name, reason[0] ? reason : "fallback");
        g_pass++;
    }
}

static void check_nm_contains(const char *name, const char *obj_path, const char *needle) {
    char cmd[512], out[16384];
    snprintf(cmd, sizeof(cmd), "nm -g '%s' 2>&1", obj_path);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strstr(out, needle) != NULL) {
        printf("[PASS] %s (found %s)\n", name, needle);
        g_pass++;
    } else {
        printf("[FAIL] %s: missing %s (rc=%d)\n", name, needle, rc);
        g_fail++;
    }
}

static int cmp_cstr_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int extract_cfc_syms(const char *obj_path, char syms[][256], int max_syms) {
    char cmd[512], out[16384];
    snprintf(cmd, sizeof(cmd), "nm -g '%s' 2>/dev/null | awk '{print $3}' | grep 'cfC$'", obj_path);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc != 0) return 0;
    const char *ptrs[64];
    int n = 0;
    char *line = strtok(out, "\n");
    while (line && n < max_syms && n < 64) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = '\0';
        if (len > 0) {
            ptrs[n++] = line;
        }
        line = strtok(NULL, "\n");
    }
    qsort(ptrs, (size_t)n, sizeof(ptrs[0]), cmp_cstr_ptr);
    for (int i = 0; i < n; i++) {
        snprintf(syms[i], 256, "%s", ptrs[i]);
    }
    return n;
}

static void test_init_mangling_vs_swiftc(void) {
    static const char *k_src =
        "public struct S1 {\n"
        "    public var a: Int\n"
        "    public init(a: Int) { self.a = a }\n"
        "}\n"
        "public struct S3 {\n"
        "    public var a: Int\n"
        "    public var b: Int\n"
        "    public var c: Int\n"
        "    public init(a: Int, b: Int, c: Int) { self.a = a; self.b = b; self.c = c }\n"
        "}\n"
        "public struct S5 {\n"
        "    public var a: Int\n"
        "    public var b: Int\n"
        "    public var c: Int\n"
        "    public var d: Int\n"
        "    public var e: Int\n"
        "    public init(a: Int, b: Int, c: Int, d: Int, e: Int) {\n"
        "        self.a = a; self.b = b; self.c = c; self.d = d; self.e = e\n"
        "    }\n"
        "}\n"
        "public struct SStr1 {\n"
        "    public var s: String\n"
        "    public init(s: String) { self.s = s }\n"
        "}\n"
        "public struct SStr5 {\n"
        "    public var a: Int\n"
        "    public var b: Int\n"
        "    public var c: Int\n"
        "    public var s: String\n"
        "    public init(a: Int, b: Int, c: Int, s: String) {\n"
        "        self.a = a; self.b = b; self.c = c; self.s = s\n"
        "    }\n"
        "}\n";

    char sw[256], rc_o[256], sc_o[256], reason[256] = {0}, cmd[1024];
    snprintf(sw, sizeof(sw), "/tmp/w19b_mangle_%d.swift", (int)getpid());
    snprintf(rc_o, sizeof(rc_o), "/tmp/w19b_mangle_rc_%d.o", (int)getpid());
    snprintf(sc_o, sizeof(sc_o), "/tmp/w19b_mangle_sc_%d.o", (int)getpid());
    write_text(sw, k_src);

    bool ok = compile_lib_emit("W19BMangle", k_src, rc_o, false, reason, sizeof(reason));
    if (!ok) {
        printf("[FAIL] init_mangling_vs_swiftc: rapidc_v6 failed: %s\n", reason);
        g_fail++;
        unlink(sw); unlink(rc_o);
        return;
    }

    snprintf(cmd, sizeof(cmd),
             "swiftc -parse-as-library -module-name W19BMangle -emit-object '%s' -o '%s' 2>&1",
             sw, sc_o);
    char out[2048];
    int s_rc = run_cmd_capture(cmd, out, sizeof(out));
    if (s_rc != 0) {
        printf("[FAIL] init_mangling_vs_swiftc: swiftc failed (%d): %s\n", s_rc, out);
        g_fail++;
        unlink(sw); unlink(rc_o); unlink(sc_o);
        return;
    }

    char rc_syms[16][256], sc_syms[16][256];
    int nr = extract_cfc_syms(rc_o, rc_syms, 16);
    int ns = extract_cfc_syms(sc_o, sc_syms, 16);
    bool match = (nr == 5 && ns == 5);
    for (int i = 0; match && i < nr; i++) {
        if (strcmp(rc_syms[i], sc_syms[i]) != 0) match = false;
    }
    if (match) {
        printf("[PASS] init_mangling_vs_swiftc (5/5 byte-for-byte match vs swiftc)\n");
        g_pass++;
    } else {
        printf("[FAIL] init_mangling_vs_swiftc (nr=%d ns=%d):\n", nr, ns);
        for (int i = 0; i < nr; i++) printf("  rc[%d]=%s\n", i, rc_syms[i]);
        for (int i = 0; i < ns; i++) printf("  sc[%d]=%s\n", i, sc_syms[i]);
        g_fail++;
    }

    /* Also unit-test sema_mangle_func directly for unlabeled single/multi & mixed-label inits */
    SemaType t_int = { .kind = SEMA_TY_INT, .name = "Int" };
    SemaType t_str = { .kind = SEMA_TY_STRING, .name = "String" };
    SemaParam p_s1[1] = { { .label = "a", .name = "a", .type = t_int } };
    SemaParam p_s3[3] = {
        { .label = "a", .name = "a", .type = t_int },
        { .label = "b", .name = "b", .type = t_int },
        { .label = "c", .name = "c", .type = t_int },
    };
    SemaParam p_s5[5] = {
        { .label = "a", .name = "a", .type = t_int },
        { .label = "b", .name = "b", .type = t_int },
        { .label = "c", .name = "c", .type = t_int },
        { .label = "d", .name = "d", .type = t_int },
        { .label = "e", .name = "e", .type = t_int },
    };
    SemaParam p_sstr1[1] = { { .label = "s", .name = "s", .type = t_str } };
    SemaParam p_s3str[4] = {
        { .label = "a", .name = "a", .type = t_int },
        { .label = "b", .name = "b", .type = t_int },
        { .label = "c", .name = "c", .type = t_int },
        { .label = "s", .name = "s", .type = t_str },
    };
    SemaParam p_u1[1] = { { .label = "_", .name = "a", .type = t_int } };
    SemaParam p_u3[3] = {
        { .label = "_", .name = "a", .type = t_int },
        { .label = "_", .name = "b", .type = t_int },
        { .label = "_", .name = "c", .type = t_int },
    };
    SemaParam p_m1[2] = {
        { .label = "a", .name = "a", .type = t_int },
        { .label = "_", .name = "s", .type = t_str },
    };
    struct { const char *owner; SemaParam *ps; size_t np; const char *want; } cases[] = {
        { "S1",    p_s1,    1, "_$s4ModA2S1V1aACSi_tcfC" },
        { "S3",    p_s3,    3, "_$s4ModA2S3V1a1b1cACSi_S2itcfC" },
        { "S5",    p_s5,    5, "_$s4ModA2S5V1a1b1c1d1eACSi_S4itcfC" },
        { "SStr1", p_sstr1, 1, "_$s4ModA5SStr1V1sACSS_tcfC" },
        { "S3Str", p_s3str, 4, "_$s4ModA5S3StrV1a1b1c1sACSi_S2iSStcfC" },
        { "U1",    p_u1,    1, "_$s4ModA2U1VyACSicfC" },
        { "U3",    p_u3,    3, "_$s4ModA2U3VyACSi_S2itcfC" },
        { "M1",    p_m1,    2, "_$s4ModA2M1V1a_ACSi_SStcfC" },
    };
    bool sm_ok = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        SemaFuncSig fs;
        memset(&fs, 0, sizeof(fs));
        fs.name = "init";
        fs.owner = cases[i].owner;
        fs.owner_kind_ch = 'V';
        fs.is_init = true;
        fs.params = cases[i].ps;
        fs.param_count = cases[i].np;
        char got[256] = {0};
        if (!sema_mangle_func("ModA", &fs, got, sizeof(got)) || strcmp(got, cases[i].want) != 0) {
            printf("[FAIL] sema_mangle_func(%s): got '%s' want '%s'\n",
                   cases[i].owner, got, cases[i].want);
            sm_ok = false;
        }
    }
    if (sm_ok) {
        printf("[PASS] sema_mangle_func_init_forms (8/8 exact)\n");
        g_pass++;
    } else {
        g_fail++;
    }

    unlink(sw); unlink(rc_o); unlink(sc_o);
}

static void check_live_swiftc_link(const char *name, const char *mod_name,
                                   const char *lib_src, const char *caller_src,
                                   const char *expected_stdout) {
    int pid = (int)getpid();
    char mod_dir[256], lib_sw[256], lib_rc_o[256], lib_sc_o[256];
    char caller_sw[256], bin_path[256], cmd[2048], out[8192], reason[256] = {0};

    snprintf(mod_dir, sizeof(mod_dir), "/tmp/w19b_mod_%s_%d", name, pid);
    snprintf(lib_sw, sizeof(lib_sw), "%s/%s.swift", mod_dir, mod_name);
    snprintf(lib_rc_o, sizeof(lib_rc_o), "%s/%s_rc.o", mod_dir, mod_name);
    snprintf(lib_sc_o, sizeof(lib_sc_o), "%s/%s_sc.o", mod_dir, mod_name);
    snprintf(caller_sw, sizeof(caller_sw), "%s/main.swift", mod_dir);
    snprintf(bin_path, sizeof(bin_path), "%s/run_bin", mod_dir);

    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", mod_dir, mod_dir);
    assert(system(cmd) == 0);
    write_text(lib_sw, lib_src);
    write_text(caller_sw, caller_src);

    /* 1. Compile library implementation with rapidc_v6 (THIS .o is what we link!) */
    if (!compile_lib_emit(mod_name, lib_src, lib_rc_o, false, reason, sizeof(reason))) {
        printf("[FAIL] %s: rapidc_v6 failed: %s\n", name, reason);
        g_fail++;
        goto cleanup;
    }

    /* 2. Generate .swiftmodule with swiftc ONLY for caller typechecking (discard swiftc's .o!) */
    snprintf(cmd, sizeof(cmd),
             "swiftc -parse-as-library -module-name '%s' -emit-module -emit-module-path '%s/%s.swiftmodule' "
             "-emit-object '%s' -o '%s' 2>&1",
             mod_name, mod_dir, mod_name, lib_sw, lib_sc_o);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc emit-module failed: %s\n", name, out);
        g_fail++;
        goto cleanup;
    }
    unlink(lib_sc_o); /* Guarantee caller links strictly against rapidc_v6's .o! */

    /* 3. Compile caller with swiftc and link strictly against rapidc_v6's lib_rc_o */
    snprintf(cmd, sizeof(cmd),
             "swiftc -I '%s' '%s' '%s' -o '%s' 2>&1",
             mod_dir, caller_sw, lib_rc_o, bin_path);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc caller link against rapidc_v6 .o failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    /* 4. Execute linked binary with 5s timeout */
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' '%s' 2>&1", bin_path);
    int r_rc = run_cmd_capture(cmd, out, sizeof(out));
    if (r_rc == 0 && strcmp(out, expected_stdout) == 0) {
        printf("[PASS] %s (live swiftc link + run matched)\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: rc=%d\n  got:  [%s]\n  want: [%s]\n", name, r_rc, out, expected_stdout);
        g_fail++;
    }

cleanup:
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", mod_dir);
    (void)system(cmd);
}

int main(void) {
    /* ---- 1. Task 1: Soundness rejections for the final 3 silent-drop patterns ---- */
    check_must_fallback("empty_retroactive_ext_conformance_external", "ExtMod",
        "import Foundation\n"
        "public protocol TokenService {\n"
        "    func token() -> Int\n"
        "}\n"
        "extension NSObject: TokenService {}\n",
        false);

    check_must_fallback("empty_retroactive_ext_conformance_local_unemitted", "ExtMod2",
        "public protocol CustomFlag {\n"
        "    func flag() -> Bool\n"
        "}\n"
        "public struct LocalBox {\n"
        "    public var v: Int\n"
        "}\n"
        "extension LocalBox: CustomFlag {}\n",
        false);

    check_must_fallback("protocol_extension_default_method_paae", "ProtoExtMod",
        "public protocol Locator {\n"
        "    func locate() -> Int\n"
        "}\n"
        "extension Locator {\n"
        "    public static func defaultLocate() -> Int { return 42 }\n"
        "}\n",
        false);

    check_must_fallback("protocol_in_swiftui_file_no_mp", "ViewProtoMod",
        "import SwiftUI\n"
        "public protocol BadgeProvider {\n"
        "    func badgeCount() -> Int\n"
        "}\n"
        "struct BadgeView: View {\n"
        "    var body: some View {\n"
        "        Text(\"Hi\")\n"
        "    }\n"
        "}\n",
        true);

    check_must_fallback("class_missing_allocating_init_nonconst_field", "ClsInitFB",
        "public final class DynamicStyle {\n"
        "    public var label: String = \"default\"\n"
        "}\n",
        false);

    /* Positive: protocol declaration in native file genuinely emits Mp descriptor */
    {
        char obj[256], reason[256] = {0};
        snprintf(obj, sizeof(obj), "/tmp/w19b_proto_ok_%d.o", (int)getpid());
        bool ok = compile_lib_emit("ProtoOK",
            "public protocol EventSink {\n"
            "    func handle() -> Int\n"
            "}\n",
            obj, false, reason, sizeof(reason));
        if (!ok) {
            printf("[FAIL] proto_mp_positive: rapidc_v6 failed: %s\n", reason);
            g_fail++;
        } else {
            check_nm_contains("proto_mp_positive", obj, "_$s7ProtoOK9EventSinkMp");
        }
        unlink(obj);
    }

    /* Positive: class with default scalar fields emits __allocating_init() and runs from swiftc */
    check_live_swiftc_link("class_default_allocating_init_live", "StyleLib",
        "public final class StyleBox {\n"
        "    public var width: Int = 7\n"
        "    public var active: Bool = true\n"
        "    public init() {}\n"
        "}\n",
        "import StyleLib\n"
        "let s = StyleBox()\n"
        "print(s.width, s.active)\n",
        "7 true\n");

    /* ---- 2. Task 2: Explicit public init(...) mangling byte-for-byte vs swiftc ---- */
    test_init_mangling_vs_swiftc();

    /* ---- 3. Task 3: Codable struct & raw-value enums live swiftc caller round-trip ---- */
    check_live_swiftc_link("codable_struct_live_roundtrip", "CodLib",
        "public struct Item: Codable, Equatable {\n"
        "    public var id: Int\n"
        "    public var name: String\n"
        "    public init(id: Int, name: String) { self.id = id; self.name = name }\n"
        "}\n",
        "import Foundation\n"
        "import CodLib\n"
        "func checkEq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "func roundTrip<T: Codable>(_ v: T) throws -> T {\n"
        "    let data = try JSONEncoder().encode(v)\n"
        "    return try JSONDecoder().decode(T.self, from: data)\n"
        "}\n"
        "let a = Item(id: 42, name: \"alpha\")\n"
        "let b = Item(id: 42, name: \"alpha\")\n"
        "let c = Item(id: 9, name: \"beta\")\n"
        "let d = try! roundTrip(a)\n"
        "print(checkEq(a, b), checkEq(a, c), d.id, d.name, checkEq(a, d))\n",
        "true false 42 alpha true\n");

    check_live_swiftc_link("raw_enum_int_all_conformances_live", "EnumIntLib",
        "public enum Code: Int, Equatable, Hashable, CaseIterable, Codable {\n"
        "    case ok = 200\n"
        "    case err = 500\n"
        "}\n",
        "import Foundation\n"
        "import EnumIntLib\n"
        "func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "func countCases<T: CaseIterable>(_: T.Type) -> Int { return T.allCases.count }\n"
        "func rawRT<T: RawRepresentable>(_ r: T.RawValue, _: T.Type) -> T.RawValue? {\n"
        "    return T(rawValue: r)?.rawValue\n"
        "}\n"
        "func jsonRT<T: Codable>(_ v: T) throws -> T {\n"
        "    let data = try JSONEncoder().encode(v)\n"
        "    return try JSONDecoder().decode(T.self, from: data)\n"
        "}\n"
        "let s: Set<Code> = [.ok, .err, .ok]\n"
        "let r1 = rawRT(200, Code.self) ?? -1\n"
        "let r2 = rawRT(404, Code.self) ?? -1\n"
        "let j1 = try! jsonRT(Code.err)\n"
        "print(eq(Code.ok, Code.ok), eq(Code.ok, Code.err), s.count, countCases(Code.self), r1, r2, j1.rawValue)\n",
        "true false 2 2 200 -1 500\n");

    check_live_swiftc_link("raw_enum_string_all_conformances_live", "EnumStrLib",
        "public enum Kind: String, Equatable, Hashable, CaseIterable, Codable {\n"
        "    case alpha = \"a\"\n"
        "    case beta = \"b\"\n"
        "}\n",
        "import Foundation\n"
        "import EnumStrLib\n"
        "func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "func countCases<T: CaseIterable>(_: T.Type) -> Int { return T.allCases.count }\n"
        "func rawRT<T: RawRepresentable>(_ r: T.RawValue, _: T.Type) -> T.RawValue? {\n"
        "    return T(rawValue: r)?.rawValue\n"
        "}\n"
        "func jsonRT<T: Codable>(_ v: T) throws -> T {\n"
        "    let data = try JSONEncoder().encode(v)\n"
        "    return try JSONDecoder().decode(T.self, from: data)\n"
        "}\n"
        "let s: Set<Kind> = [.alpha, .beta, .alpha]\n"
        "let r1 = rawRT(\"a\", Kind.self) ?? \"none\"\n"
        "let r2 = rawRT(\"z\", Kind.self) ?? \"none\"\n"
        "let j1 = try! jsonRT(Kind.beta)\n"
        "print(eq(Kind.alpha, Kind.alpha), eq(Kind.alpha, Kind.beta), s.count, countCases(Kind.self), r1, r2, j1.rawValue)\n",
        "true false 2 2 a none b\n");

    printf("\n=== test_wave19b summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
