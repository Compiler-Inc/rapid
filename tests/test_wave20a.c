/*
 * test_wave20a.c — Verification for Wave-20A:
 *   1. Fieldless enum __derived_enum_equals byte-for-byte vs swiftc 6.4.4 +
 *      live swiftc caller (==, !=, Set, generic Equatable), including 1-case enums.
 *   2. Soundness rejections:
 *        - uncalled generic method
 *        - non-private default-arg thunks (func and init)
 *        - unemitted generic nominal type
 *        - @objc protocol without ObjC protocol metadata
 *        - struct-payload Equatable enum without emitted SQAAMc
 *        - generalized Codable struct with public stored property lacking accessors
 *   3. Generalized Codable struct ([Int], [String], Date, UUID, URL, nested struct,
 *      raw String enum) live JSONEncoder/JSONDecoder round-trip.
 *   4. Wave-19D cg_objc_emit_class_ex wired through sema_emit_file
 *      (UIView subclass with ivars, .cxx_destruct, init(frame:), init?(coder:),
 *      custom init with super.init, and layoutSubviews).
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
    snprintf(sw_path, sizeof(sw_path), "/tmp/w20a_lib_%s_%d.swift", mod_name, (int)getpid());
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
    snprintf(obj, sizeof(obj), "/tmp/w20a_fb_%s_%d.o", name, (int)getpid());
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
    char cmd[512], out[32768];
    snprintf(cmd, sizeof(cmd), "nm %s 2>&1", obj_path);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strstr(out, needle) != NULL) {
        printf("[PASS] %s (found %s)\n", name, needle);
        g_pass++;
    } else {
        printf("[FAIL] %s: missing %s (rc=%d)\n", name, needle, rc);
        g_fail++;
    }
}

static void check_live_swiftc_link(const char *name, const char *mod_name,
                                   const char *lib_src, const char *caller_src,
                                   const char *expected_stdout) {
    int pid = (int)getpid();
    char dir[256], lib_sw[320], call_sw[320], lib_o[320], bin[320], cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w20a_live_%s_%d", name, pid);
    snprintf(lib_sw, sizeof(lib_sw), "%s/%s.swift", dir, mod_name);
    snprintf(call_sw, sizeof(call_sw), "%s/main.swift", dir);
    snprintf(lib_o, sizeof(lib_o), "%s/%s.o", dir, mod_name);
    snprintf(bin, sizeof(bin), "%s/runner", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    write_text(lib_sw, lib_src);
    write_text(call_sw, caller_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { lib_sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, lib_o, reason, sizeof(reason));
    sema_free(&ctx);
    if (!ok) {
        printf("[FAIL] %s: rapidc_v6 failed: %s\n", name, reason);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -O -emit-module -emit-module-path %s/%s.swiftmodule -module-name %s -parse-as-library %s 2>&1",
             dir, mod_name, mod_name, lib_sw);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc emit-module failed: %s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -O -I %s %s %s -o %s 2>&1",
             dir, call_sw, lib_o, bin);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc caller link failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", bin);
    int r_rc = run_cmd_capture(cmd, out, sizeof(out));
    if (r_rc == 0 && strcmp(out, expected_stdout) == 0) {
        printf("[PASS] %s (live swiftc link + run matched)\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: rc=%d\n  got:  [%s]\n  want: [%s]\n", name, r_rc, out, expected_stdout);
        g_fail++;
    }

cleanup:
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void check_derived_eq_bytes_vs_swiftc(void) {
    int pid = (int)getpid();
    char dir[256], sw[320], ro[320], so[320], cmd[2048], out[4096], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w20a_eqbytes_%d", pid);
    snprintf(sw, sizeof(sw), "%s/ModA.swift", dir);
    snprintf(ro, sizeof(ro), "%s/rapid.o", dir);
    snprintf(so, sizeof(so), "%s/swiftc.o", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);

    const char *src =
        "public enum RefreshState {\n"
        "    case idle\n"
        "    case loading\n"
        "    case ready\n"
        "    case failed\n"
        "}\n"
        "public enum Singleton {\n"
        "    case only\n"
        "}\n";
    write_text(sw, src);

    if (!compile_lib_emit("ModA", src, ro, false, reason, sizeof(reason))) {
        printf("[FAIL] derived_eq_bytes_vs_swiftc: rapidc_v6 failed: %s\n", reason);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -O -emit-object -parse-as-library -module-name ModA %s -o %s 2>&1",
             sw, so);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] derived_eq_bytes_vs_swiftc: swiftc failed: %s\n", out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "python3 -c \""
             "import subprocess, re\n"
             "def fn_insns(obj, sym):\n"
             "    txt = subprocess.check_output(['otool', '-tV', obj], text=True)\n"
             "    grab = False; lines = []\n"
             "    for l in txt.splitlines():\n"
             "        if l.startswith(sym + ':'):\n"
             "            grab = True; continue\n"
             "        if grab:\n"
             "            if l and not l[0].isspace() and not l[0].isdigit(): break\n"
             "            parts = l.split(None, 1)\n"
             "            if len(parts) == 2:\n"
             "                lines.append(re.sub(r'\\s+', ' ', parts[1].strip()))\n"
             "    return lines\n"
             "for sym in ['_'+chr(36)+'s4ModA12RefreshStateO21__derived_enum_equalsySbAC_ACtFZ', '_'+chr(36)+'s4ModA9SingletonO21__derived_enum_equalsySbAC_ACtFZ']:\n"
             "    a = fn_insns('%s', sym)\n"
             "    b = fn_insns('%s', sym)\n"
             "    if not a or a != b:\n"
             "        print('MISMATCH', sym, a, b)\n"
             "        raise SystemExit(1)\n"
             "print('BYTES_EXACT_OK')\n"
             "\"", ro, so);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strstr(out, "BYTES_EXACT_OK") != NULL) {
        printf("[PASS] derived_eq_bytes_vs_swiftc (RefreshState + Singleton exact vs swiftc 6.4.4)\n");
        g_pass++;
    } else {
        printf("[FAIL] derived_eq_bytes_vs_swiftc: rc=%d out=[%s]\n", rc, out);
        g_fail++;
    }

cleanup:
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void test_objc_class_ex_wiring(void) {
    char obj[256], reason[256] = {0};
    snprintf(obj, sizeof(obj), "/tmp/w20a_objc_%d.o", (int)getpid());
    unlink(obj);
    const char *src =
        "import UIKit\n"
        "public final class CardView: UIView {\n"
        "    public var count: Int = 3\n"
        "    public var opacity: Double = 0.5\n"
        "    public var cornerRadius: CGFloat = 12.0\n"
        "    public var highlighted: Bool = false\n"
        "    public var title: String = \"card\"\n"
        "    public var badge: Int? = nil\n"
        "    public var subtitle: String? = nil\n"
        "    public var icon: UILabel? = nil\n"
        "    public override init(frame: CGRect) {\n"
        "        super.init(frame: frame)\n"
        "    }\n"
        "    public required init?(coder: NSCoder) {\n"
        "        super.init(coder: coder)\n"
        "    }\n"
        "    public override func layoutSubviews() {\n"
        "        super.layoutSubviews()\n"
        "    }\n"
        "}\n";
    bool ok = compile_lib_emit("CardMod", src, obj, true, reason, sizeof(reason));
    if (!ok) {
        printf("[FAIL] objc_class_ex_card_view: sema_emit_file failed: %s\n", reason);
        g_fail++;
        unlink(obj);
        return;
    }
    check_nm_contains("objc_ex_cmn", obj, "_$s7CardMod0A4ViewCMn");
    check_nm_contains("objc_ex_cma", obj, "_$s7CardMod0A4ViewCMa");
    check_nm_contains("objc_ex_cn", obj, "_$s7CardMod0A4ViewCN");
    check_nm_contains("objc_ex_cxx_destruct", obj, "fETo");
    check_nm_contains("objc_ex_layout_subviews", obj, "layoutSubviews");
    unlink(obj);

    /* Custom designated init with explicit super.init(frame:) */
    snprintf(obj, sizeof(obj), "/tmp/w20a_objc_ci_%d.o", (int)getpid());
    unlink(obj);
    const char *src2 =
        "import UIKit\n"
        "public final class TagView: UIView {\n"
        "    public var tagId: Int = 0\n"
        "    public init(tagId: Int) {\n"
        "        self.tagId = tagId\n"
        "        super.init(frame: .zero)\n"
        "    }\n"
        "}\n";
    ok = compile_lib_emit("TagMod", src2, obj, true, reason, sizeof(reason));
    if (!ok) {
        printf("[FAIL] objc_class_ex_custom_init: sema_emit_file failed: %s\n", reason);
        g_fail++;
    } else {
        check_nm_contains("objc_ex_custom_init_cmn", obj, "_$s6TagMod0A4ViewCMn");
    }
    unlink(obj);
}

int main(void) {
    /* 1. Fieldless enum __derived_enum_equals byte-for-byte + live swiftc caller */
    check_derived_eq_bytes_vs_swiftc();

    check_live_swiftc_link("fieldless_enum_implicit_eq_hash_live", "StateLib",
        "public enum RefreshState {\n"
        "    case idle\n"
        "    case loading\n"
        "    case ready\n"
        "    case failed\n"
        "}\n"
        "public enum Singleton {\n"
        "    case only\n"
        "}\n",
        "import StateLib\n"
        "func genEq<T: Equatable>(_ a: T, _ b: T) -> Bool { return a == b }\n"
        "let s: Set<RefreshState> = [.idle, .ready, .idle, .failed]\n"
        "let s1: Set<Singleton> = [.only, .only]\n"
        "let d1 = RefreshState.__derived_enum_equals(.loading, .loading)\n"
        "let d2 = RefreshState.__derived_enum_equals(.idle, .failed)\n"
        "print(RefreshState.idle == .idle, RefreshState.idle != .ready, genEq(RefreshState.ready, .ready), genEq(RefreshState.idle, .loading), d1, d2, s.count, s1.count, Singleton.only == .only)\n",
        "true true true false true false 3 1 true\n");

    /* 2. Soundness rejections */
    check_must_fallback("reject_uncalled_generic_method", "GenMod",
        "public struct Calc {\n"
        "    public var base: Int\n"
        "    public func identity<T>(_ x: T) -> T { return x }\n"
        "}\n",
        false);

    check_must_fallback("reject_default_arg_func", "DefMod",
        "public func greet(_ count: Int = 5) -> Int {\n"
        "    return count + 1\n"
        "}\n",
        false);

    check_must_fallback("reject_default_arg_init", "DefInitMod",
        "public struct Config {\n"
        "    public var retries: Int\n"
        "    public init(retries: Int = 3) {\n"
        "        self.retries = retries\n"
        "    }\n"
        "}\n",
        false);

    check_must_fallback("reject_unemitted_generic_struct", "UnGenMod",
        "public struct Pair<T, U> {\n"
        "    public var first: T\n"
        "    public var second: U\n"
        "}\n",
        false);

    check_must_fallback("reject_objc_protocol", "ObjcProtoMod",
        "import Foundation\n"
        "@objc public protocol EventPlugin {\n"
        "    func onEvent()\n"
        "}\n",
        true);

    check_must_fallback("reject_payload_enum_unemitted_eq", "StateErrMod",
        "public struct ErrInfo: Equatable {\n"
        "    public var code: Int\n"
        "}\n"
        "public enum LoadState: Equatable {\n"
        "    case idle\n"
        "    case failed(ErrInfo)\n"
        "}\n",
        false);

    {
        char obj[256], reason[256] = {0};
        snprintf(obj, sizeof(obj), "/tmp/w20a_pubcod_%d.o", (int)getpid());
        bool ok = compile_lib_emit("PubCodMod",
            "public struct PubBag: Codable {\n"
            "    public var items: [Int]\n"
            "}\n",
            obj, false, reason, sizeof(reason));
        if (ok) {
            check_nm_contains("accept_generalized_codable_public_prop", obj, "5itemsSaySiGvg");
        } else {
            printf("[FAIL] accept_generalized_codable_public_prop (unexpected fallback: %s)\n", reason);
            g_fail++;
        }
        unlink(obj);
    }

    /* 3. Generalized Codable struct live JSONEncoder/JSONDecoder round-trip */
    check_live_swiftc_link("generalized_codable_roundtrip_live", "GenCodLib",
        "import Foundation\n"
        "enum ItemKind: String, Codable {\n"
        "    case alpha = \"alpha\"\n"
        "    case beta = \"beta\"\n"
        "}\n"
        "struct Meta: Codable {\n"
        "    var tag: String\n"
        "    var rank: Int\n"
        "}\n"
        "public struct Item: Codable {\n"
        "    var scores: [Int]\n"
        "    var labels: [String]\n"
        "    var when: Date\n"
        "    var uid: UUID\n"
        "    var link: URL\n"
        "    var meta: Meta\n"
        "    var kind: ItemKind\n"
        "}\n",
        "import Foundation\n"
        "import GenCodLib\n"
        "let raw = \"\"\"\n"
        "{\"scores\":[1,2,3],\"labels\":[\"a\",\"b\"],\"when\":100.0,\"uid\":\"00000000-0000-0000-0000-000000000001\",\"link\":\"https://example.com\",\"meta\":{\"tag\":\"ok\",\"rank\":7},\"kind\":\"beta\"}\n"
        "\"\"\".data(using: .utf8)!\n"
        "let dec = try! JSONDecoder().decode(Item.self, from: raw)\n"
        "let enc = try! JSONEncoder().encode(dec)\n"
        "let obj = try! JSONSerialization.jsonObject(with: enc) as! [String: Any]\n"
        "let meta = obj[\"meta\"] as! [String: Any]\n"
        "let scores = obj[\"scores\"] as! [Int]\n"
        "let labels = obj[\"labels\"] as! [String]\n"
        "print(scores.count, scores[2], labels.joined(separator: \"-\"), obj[\"kind\"] as! String, meta[\"tag\"] as! String, meta[\"rank\"] as! Int, obj[\"uid\"] as! String, obj[\"link\"] as! String)\n",
        "3 3 a-b beta ok 7 00000000-0000-0000-0000-000000000001 https://example.com\n");

    /* 4. Wave-19D cg_objc_emit_class_ex wired through sema_emit_file */
    test_objc_class_ex_wiring();

    printf("\n=== test_wave20a summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
