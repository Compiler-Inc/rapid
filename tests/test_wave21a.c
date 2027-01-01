/*
 * test_wave21a.c — Verification for Wave-21A:
 *   1. Protocol descriptor & class __allocating_init completeness + module-external
 *      visibility (N_EXT | N_PEXT for internal decls) + #if compiler(>=6.4) soundness.
 *   2. Wave-20B wired through sema_emit_file: Codable + Hashable structs with
 *      Optional<[Int]>, Optional<[String]>, Optional<Date>, Optional<UUID>, Optional<URL>,
 *      Optional<NestedStruct>, Optional<RawEnum>, [NestedStruct], [RawEnum], plus direct
 *      memberwise init / property accessors verified live with swiftc 6.4.4.
 *   3. Wave-20C wired through sema_emit_file: fieldless CaseIterable + Equatable +
 *      Hashable enums and payload / tuple-payload Equatable + Hashable enums verified
 *      live with swiftc 6.4.4.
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
    snprintf(sw_path, sizeof(sw_path), "/tmp/w21a_lib_%s_%d.swift", mod_name, (int)getpid());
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

static void check_nm_m_contains(const char *name, const char *obj_path, const char *needle) {
    char cmd[512], out[32768];
    snprintf(cmd, sizeof(cmd), "nm -m %s 2>&1", obj_path);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strstr(out, needle) != NULL) {
        printf("[PASS] %s (found %s)\n", name, needle);
        g_pass++;
    } else {
        printf("[FAIL] %s: missing '%s' (rc=%d)\nout:\n%s\n", name, needle, rc, out);
        g_fail++;
    }
}

static void check_must_fallback(const char *name, const char *mod_name, const char *src, bool use_ios_sdk) {
    char obj[256], reason[256] = {0};
    snprintf(obj, sizeof(obj), "/tmp/w21a_fb_%s_%d.o", name, (int)getpid());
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

static void check_live_swiftc_link(const char *name, const char *mod_name,
                                   const char *lib_src, const char *caller_src,
                                   const char *expected_stdout) {
    int pid = (int)getpid();
    char dir[256], lib_sw[320], call_sw[320], lib_o[320], bin[320], cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w21a_live_%s_%d", name, pid);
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
        printf("[FAIL] %s: swiftc emit-module failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -O -I %s %s %s -o %s 2>&1",
             dir, call_sw, lib_o, bin);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: link failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", bin);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strcmp(out, expected_stdout) == 0) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: rc=%d expected=[%s] got=[%s]\n", name, rc, expected_stdout, out);
        g_fail++;
    }

cleanup:
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void check_hybrid_two_file_link(const char *name, const char *mod_name,
                                       const char *rapid_src, const char *swiftc_src,
                                       const char *expected_stdout) {
    int pid = (int)getpid();
    char dir[256], r_sw[320], s_sw[320], r_o[320], s_o[320], bin[320], cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w21a_hyb_%s_%d", name, pid);
    snprintf(r_sw, sizeof(r_sw), "%s/PartA.swift", dir);
    snprintf(s_sw, sizeof(s_sw), "%s/PartB.swift", dir);
    snprintf(r_o, sizeof(r_o), "%s/PartA.o", dir);
    snprintf(s_o, sizeof(s_o), "%s/PartB.o", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    write_text(r_sw, rapid_src);
    write_text(s_sw, swiftc_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { r_sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, r_o, reason, sizeof(reason));
    sema_free(&ctx);
    if (!ok) {
        printf("[FAIL] %s: rapidc_v6 PartA failed: %s\n", name, reason);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -frontend -O -c -parse-as-library -sdk \"$(xcrun --show-sdk-path)\" -module-name %s -primary-file %s %s -o %s 2>&1",
             mod_name, s_sw, r_sw, s_o);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc PartB failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd),
             "xcrun swiftc -O %s %s -o %s 2>&1",
             r_o, s_o, bin);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: hybrid link failed:\n%s\n", name, out);
        g_fail++;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", bin);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc == 0 && strcmp(out, expected_stdout) == 0) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: rc=%d expected=[%s] got=[%s]\n", name, rc, expected_stdout, out);
        g_fail++;
    }

cleanup:
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

int main(void) {
    printf("=== test_wave21a ===\n");

    /* 1a. Internal protocol descriptor visibility (Mp + TL must be private external, not local) */
    {
        char obj[256], reason[256] = {0};
        snprintf(obj, sizeof(obj), "/tmp/w21a_proto_%d.o", (int)getpid());
        unlink(obj);
        const char *psrc =
            "internal protocol MyProto {\n"
            "    var prettyLabel: String { get }\n"
            "}\n";
        bool ok = compile_lib_emit("ProtoMod", psrc, obj, false, reason, sizeof(reason));
        if (!ok) {
            printf("[FAIL] internal_proto_emit: %s\n", reason);
            g_fail++;
        } else {
            printf("[PASS] internal_proto_emit\n");
            g_pass++;
            check_nm_m_contains("internal_proto_Mp_priv_ext", obj, "private external _$s8ProtoMod02MyA0Mp");
            check_nm_m_contains("internal_proto_TL_priv_ext", obj, "private external [alt entry] _$s8ProtoMod02MyA0TL");
        }
        unlink(obj);
    }

    /* 1b. Hybrid 2-file link: rapidc_v6 internal protocol + swiftc conforming struct */
    check_hybrid_two_file_link(
        "hybrid_internal_proto_link",
        "HybProto",
        "internal protocol MyPlugin {\n"
        "    var title: String { get }\n"
        "}\n",
        "struct ConcretePlugin: MyPlugin {\n"
        "    let title: String\n"
        "}\n"
        "@main enum AppEntry {\n"
        "    static func main() {\n"
        "        let p: any MyPlugin = ConcretePlugin(title: \"ok\")\n"
        "        print(p.title)\n"
        "    }\n"
        "}\n",
        "ok\n");

    /* 1c. Internal class default __allocating_init visibility + hybrid link */
    {
        char obj[256], reason[256] = {0};
        snprintf(obj, sizeof(obj), "/tmp/w21a_cls_%d.o", (int)getpid());
        unlink(obj);
        const char *csrc =
            "class MyStatus {\n"
            "    var sent: Bool = false\n"
            "    var count: Int = 7\n"
            "    var tag: String?\n"
            "}\n";
        bool ok = compile_lib_emit("ClsMod", csrc, obj, false, reason, sizeof(reason));
        if (!ok) {
            printf("[FAIL] internal_class_emit: %s\n", reason);
            g_fail++;
        } else {
            printf("[PASS] internal_class_emit\n");
            g_pass++;
            check_nm_m_contains("internal_class_alloc_init_priv_ext", obj, "private external _$s6ClsMod8MyStatusCACycfC");
        }
        unlink(obj);
    }

    check_hybrid_two_file_link(
        "hybrid_internal_class_init_link",
        "HybCls",
        "final class MyState {\n"
        "    var ready: Bool = false\n"
        "    var level: Int = 42\n"
        "    var note: String?\n"
        "}\n",
        "@main enum AppEntry {\n"
        "    static func main() {\n"
        "        let s = MyState()\n"
        "        print(s.ready, s.level, s.note == nil)\n"
        "    }\n"
        "}\n",
        "false 42 true\n");

    /* 1d. #if compiler(>=6.4) must NOT be silently stripped to an empty object */
    check_must_fallback(
        "compiler_6_4_not_silently_dropped",
        "RepMod",
        "#if os(iOS) && !targetEnvironment(macCatalyst) && compiler(>=6.4)\n"
        "final class MyReporter {\n"
        "    let missing: UnknownExternalType\n"
        "    init(missing: UnknownExternalType) { self.missing = missing }\n"
        "}\n"
        "#endif\n",
        true);

    /* 1e. @objc protocol must still be rejected */
    check_must_fallback(
        "objc_protocol_still_rejected",
        "ObjcProtoMod",
        "@objc protocol MyObjcProto { func ping() }\n",
        true);

    /* 2a. Wave-20B: Codable + Hashable + CaseIterable raw enum + nested + Optional/Array fields */
    check_live_swiftc_link(
        "w20b_codable_hashable_generalized",
        "W20bLib",
        "import Foundation\n"
        "public enum ItemStatus: String, Codable, Hashable, CaseIterable {\n"
        "    case alpha = \"alpha\"\n"
        "    case beta = \"beta\"\n"
        "}\n"
        "public struct NestedMeta: Codable, Hashable {\n"
        "    public var tag: String\n"
        "    public var rank: Int\n"
        "}\n"
        "public struct RichRecord: Codable, Hashable {\n"
        "    public var optNums: [Int]?\n"
        "    public var optTags: [String]?\n"
        "    public var optDate: Date?\n"
        "    public var optUID: UUID?\n"
        "    public var optURL: URL?\n"
        "    public var optMeta: NestedMeta?\n"
        "    public var optStatus: ItemStatus?\n"
        "    public var metas: [NestedMeta]\n"
        "    public var statuses: [ItemStatus]\n"
        "}\n",
        "import Foundation\n"
        "import W20bLib\n"
        "let raw1 = \"\"\"\n"
        "{\"optNums\":[1,2],\"optTags\":[\"x\"],\"optDate\":100.0,\"optUID\":\"00000000-0000-0000-0000-000000000001\",\"optURL\":\"https://example.com\",\"optMeta\":{\"tag\":\"m\",\"rank\":3},\"optStatus\":\"beta\",\"metas\":[{\"tag\":\"a\",\"rank\":1}],\"statuses\":[\"alpha\",\"beta\"]}\n"
        "\"\"\".data(using: .utf8)!\n"
        "let raw2 = \"\"\"\n"
        "{\"metas\":[],\"statuses\":[]}\n"
        "\"\"\".data(using: .utf8)!\n"
        "let r1 = try! JSONDecoder().decode(RichRecord.self, from: raw1)\n"
        "let r1b = try! JSONDecoder().decode(RichRecord.self, from: try! JSONEncoder().encode(r1))\n"
        "let r2 = try! JSONDecoder().decode(RichRecord.self, from: raw2)\n"
        "let s: Set<RichRecord> = [r1, r1b, r2]\n"
        "let d: [RichRecord: String] = [r1: \"one\", r2: \"two\"]\n"
        "print(r1 == r1b, r1 == r2, s.count, d[r1b]!, d[r2]!, r1.optNums!.count, r1.optMeta!.tag, r1.optStatus!.rawValue, r1.metas.count, r1.statuses.count, r2.optNums == nil, r2.optUID == nil, ItemStatus.allCases.count)\n",
        "true false 2 one two 2 m beta 1 2 true true 2\n");

    /* 2b. Wave-20B: Direct Codable + Hashable struct memberwise init & public accessors */
    check_hybrid_two_file_link(
        "w20b_direct_codable_hashable_accessors",
        "W20bDir",
        "import Foundation\n"
        "public struct SmallKey: Codable, Hashable {\n"
        "    public var id: Int\n"
        "    public var ok: Bool\n"
        "    public var score: Double\n"
        "}\n",
        "import Foundation\n"
        "@main enum AppEntry {\n"
        "    static func main() {\n"
        "        let a = SmallKey(id: 9, ok: true, score: 1.5)\n"
        "        let b = SmallKey(id: 9, ok: true, score: 1.5)\n"
        "        let c = SmallKey(id: 2, ok: false, score: 2.0)\n"
        "        let set: Set<SmallKey> = [a, b, c]\n"
        "        let data = try! JSONEncoder().encode(a)\n"
        "        let dec = try! JSONDecoder().decode(SmallKey.self, from: data)\n"
        "        print(a.id, a.ok, a.score, set.count, dec == a, dec == c)\n"
        "    }\n"
        "}\n",
        "9 true 1.5 2 true false\n");

    /* 3a. Wave-20C: Fieldless enum Equatable + Hashable + CaseIterable */
    check_live_swiftc_link(
        "w20c_fieldless_enum_eq_hash_case_iterable",
        "W20cFL",
        "public enum Compass: Equatable, Hashable, CaseIterable {\n"
        "    case north\n"
        "    case east\n"
        "    case south\n"
        "    case west\n"
        "}\n",
        "import W20cFL\n"
        "let set: Set<Compass> = [.north, .east, .north, .west]\n"
        "let names = Compass.allCases.map { \"\\($0)\" }.joined(separator: \",\")\n"
        "print(Compass.north == .north, Compass.north == .south, set.count, Compass.allCases.count, names)\n",
        "true false 3 4 north,east,south,west\n");

    /* 3b. Wave-20C: Payload enum (scalar + String + Optional + tuple) Equatable + Hashable */
    check_live_swiftc_link(
        "w20c_payload_enum_eq_hash",
        "W20cPL",
        "public enum Signal: Equatable, Hashable {\n"
        "    case idle\n"
        "    case code(Int)\n"
        "    case note(String?)\n"
        "    case pair(Int, String)\n"
        "}\n",
        "import W20cPL\n"
        "let a = Signal.pair(7, \"hi\")\n"
        "let b = Signal.pair(7, \"hi\")\n"
        "let c = Signal.pair(7, \"bye\")\n"
        "let n1 = Signal.note(nil)\n"
        "let n2 = Signal.note(\"ok\")\n"
        "let s: Set<Signal> = [.idle, .code(1), .code(1), n1, n2, a, b, c]\n"
        "let dict: [Signal: Int] = [a: 99, n1: 10]\n"
        "print(a == b, a == c, n1 == n2, s.count, dict[b]!, dict[.note(nil)]!, a.hashValue == b.hashValue)\n",
        "true false false 6 99 10 true\n");

    printf("\n=== test_wave21a summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
