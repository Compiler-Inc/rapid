/*
 * test_wave22a.c — End-to-end verification for Wave-22A:
 *   1. Nominal Mn/N & protocol Mp completeness and Swift 6.4.4 word-substituted
 *      mangling + private_external linkage for internal declarations (plus
 *      private decls staying non-external and live hybrid link with swiftc 6.4.4).
 *   2. Wave-21C wired through sema_emit_file: ObjC subclass with @objc protocol,
 *      marker protocol, NSObject-inherited stdlib protocols, weak/array/dict/set/
 *      closure/optional-closure/geometry ivars (with swift_type_mangle).
 *   3. Wave-21D wired through sema_emit_file + live swiftc 6.4.4: fixed-width
 *      integers (UInt8/UInt64 literal coercion), [UInt8] enum payload,
 *      @MainActor @Sendable optional closure struct layout, and RMOD2
 *      typealias/layout/func-type-str lookup.
 */
#include "../src/sema.h"
#include "../sdk/rapidmod.h"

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
                             bool use_ios_sdk, const char *const *rmods, size_t nrmods,
                             const char *emit_rmod, char *reason, size_t rcap) {
    char sw_path[256];
    snprintf(sw_path, sizeof(sw_path), "/tmp/w22a_lib_%s_%d.swift", mod_name, (int)getpid());
    write_text(sw_path, src);
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = use_ios_sdk ? SEMA_TARGET_IOS_SIM : SEMA_TARGET_MACOS;
    opts.script_mode = false;
    if (use_ios_sdk) opts.sdk_table_path = "sdk/ios_sim_swift_sdk_full.bin";
    opts.import_rapidmods = (const char **)rmods;
    opts.import_count = nrmods;
    opts.emit_rapidmod_path = emit_rmod;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj_path, reason, rcap);
    if (ok && emit_rmod) (void)sema_write_rapidmod(&ctx, emit_rmod);
    sema_free(&ctx);
    unlink(sw_path);
    return ok;
}

static void check_nm_m_contains(const char *name, const char *obj_path, const char *needle) {
    char cmd[512], out[65536];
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

static void check_true(const char *name, bool cond, const char *detail) {
    if (cond) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: %s\n", name, detail ? detail : "condition false");
        g_fail++;
    }
}

static void test_nominal_exports_and_proto_mangling(void) {
    int pid = (int)getpid();
    char obj_st[256], obj_pr[256], obj_priv[256], reason[256] = {0};
    snprintf(obj_st, sizeof(obj_st), "/tmp/w22a_st_%d.o", pid);
    snprintf(obj_pr, sizeof(obj_pr), "/tmp/w22a_pr_%d.o", pid);
    snprintf(obj_priv, sizeof(obj_priv), "/tmp/w22a_priv_%d.o", pid);

    /* Internal Decodable struct whose name repeats module words (SampleKit -> 0aB) */
    const char *st_src =
        "struct SampleKitSurveyItem: Decodable {\n"
        "    let title: String?\n"
        "    let body: String?\n"
        "    let tags: [String]?\n"
        "}\n";
    bool ok_st = compile_lib_emit("SampleKit", st_src, obj_st, false, NULL, 0, NULL, reason, sizeof(reason));
    check_true("1a_internal_decodable_emit", ok_st, reason);
    if (ok_st) {
        check_nm_m_contains("1a_mn_priv_ext", obj_st, "private external _$s9SampleKit0aB10SurveyItemVMn");
        check_nm_m_contains("1a_n_priv_ext", obj_st, "private external _$s9SampleKit0aB10SurveyItemVN");
        check_nm_m_contains("1a_codingkeys_non_ext", obj_st, "non-external _$s9SampleKit0aB10SurveyItemV10CodingKeys33_");
    }
    unlink(obj_st);

    /* Internal protocol repeating module words (SampleKit -> 0aB) inside #if os(macOS) */
    const char *pr_src =
        "#if os(macOS)\n"
        "protocol SampleKitReplayPlugin {\n"
        "    init()\n"
        "    func stop()\n"
        "}\n"
        "#endif\n"
        "protocol SampleKitBufferDelegate: AnyObject {\n"
        "    var isBuffering: Bool { get }\n"
        "}\n";
    bool ok_pr = compile_lib_emit("SampleKit", pr_src, obj_pr, false, NULL, 0, NULL, reason, sizeof(reason));
    check_true("1b_internal_proto_emit", ok_pr, reason);
    if (ok_pr) {
        check_nm_m_contains("1b_proto1_mp_mangled_priv_ext", obj_pr, "private external _$s9SampleKit0aB12ReplayPluginMp");
        check_nm_m_contains("1b_proto1_tl_mangled_priv_ext", obj_pr, "private external [alt entry] _$s9SampleKit0aB12ReplayPluginTL");
        check_nm_m_contains("1b_proto2_mp_mangled_priv_ext", obj_pr, "private external _$s9SampleKit0aB14BufferDelegateMp");
        check_nm_m_contains("1b_proto2_tl_mangled_priv_ext", obj_pr, "private external [alt entry] _$s9SampleKit0aB14BufferDelegateTL");
    }
    unlink(obj_pr);

    /* Private nominal must stay non-external */
    const char *priv_src =
        "private struct HiddenPair {\n"
        "    let a: Int\n"
        "    let b: Int\n"
        "}\n";
    bool ok_priv = compile_lib_emit("SampleKit", priv_src, obj_priv, false, NULL, 0, NULL, reason, sizeof(reason));
    check_true("1c_private_struct_emit", ok_priv, reason);
    if (ok_priv) {
        check_nm_m_contains("1c_private_struct_non_ext", obj_priv, "non-external _$s9SampleKit10HiddenPair");
    }
    unlink(obj_priv);

    /* 1d: Live hybrid 2-file link: rapidc_v6 internal Decodable struct + internal protocol
     *     linked with swiftc 6.4.4 caller referencing BOTH across translation units. */
    char dir[256], lib_a[320], lib_b[320], main_sw[320], obj_a[320], obj_b[320], bin[320], cmd[1536], out[8192];
    snprintf(dir, sizeof(dir), "/tmp/w22a_hyb_%d", pid);
    snprintf(lib_a, sizeof(lib_a), "%s/Item.swift", dir);
    snprintf(lib_b, sizeof(lib_b), "%s/Proto.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(obj_a, sizeof(obj_a), "%s/Item.o", dir);
    snprintf(obj_b, sizeof(obj_b), "%s/Proto.o", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    write_text(lib_a, st_src);
    write_text(lib_b, pr_src);
    write_text(main_sw,
        "import Foundation\n"
        "final class DemoPlugin: SampleKitReplayPlugin {\n"
        "    init() {}\n"
        "    func stop() {}\n"
        "}\n"
        "final class DemoBuf: SampleKitBufferDelegate {\n"
        "    var isBuffering: Bool { true }\n"
        "}\n"
        "@main enum App {\n"
        "    static func main() throws {\n"
        "        let raw = \"{\\\"title\\\":\\\"ok\\\",\\\"tags\\\":[\\\"a\\\",\\\"b\\\"]}\".data(using: .utf8)!\n"
        "        let item = try JSONDecoder().decode(SampleKitSurveyItem.self, from: raw)\n"
        "        let p: any SampleKitReplayPlugin = DemoPlugin()\n"
        "        p.stop()\n"
        "        let d: any SampleKitBufferDelegate = DemoBuf()\n"
        "        print(\"\\(item.title ?? \"-\"):\\(item.tags?.count ?? 0):\\(d.isBuffering)\")\n"
        "    }\n"
        "}\n");

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "SampleKit";
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[2] = { lib_a, lib_b };
    bool emitted = sema_load_inputs(&ctx, paths, 2) && sema_resolve(&ctx) &&
                   sema_emit_file(&ctx, 0, obj_a, reason, sizeof(reason)) &&
                   sema_emit_file(&ctx, 1, obj_b, reason, sizeof(reason));
    sema_free(&ctx);
    check_true("1d_hybrid_rapidc_emit", emitted, reason);
    if (emitted) {
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc -parse-as-library -module-name SampleKit %s %s %s %s %s -o %s 2>&1",
            lib_a, lib_b, main_sw, obj_a, obj_b, bin);
        /* Link ONLY swiftc-compiled main.swift against rapidc_v6 Item.o + Proto.o:
         * emit-object for main.swift in module SampleKit with Item.swift/Proto.swift as type context. */
        char main_o[320], map_json[320], map_body[1024];
        snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
        snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
        snprintf(map_body, sizeof(map_body),
            "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ignA.o\"},\"%s\":{\"object\":\"%s/ignB.o\"}}\n",
            main_sw, main_o, lib_a, dir, lib_b, dir);
        write_text(map_json, map_body);
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc -parse-as-library -module-name SampleKit -c -output-file-map %s %s %s %s 2>&1 && "
            "xcrun swiftc %s %s %s -o %s 2>&1 && "
            "timeout 5 %s 2>&1",
            map_json, main_sw, lib_a, lib_b,
            obj_a, obj_b, main_o, bin, bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check_true("1d_hybrid_swiftc_link_run", rc == 0 && strstr(out, "ok:2:true") != NULL, out);
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void test_wave21c_objc_wiring(void) {
    int pid = (int)getpid();
    char obj1[256], obj2[256], reason[256] = {0};
    snprintf(obj1, sizeof(obj1), "/tmp/w22a_objc1_%d.o", pid);
    snprintf(obj2, sizeof(obj2), "/tmp/w22a_objc2_%d.o", pid);

    const char *objc_src =
        "import UIKit\n"
        "final class RichWidget: UIView, UITextFieldDelegate, Sendable, Equatable, CustomStringConvertible {\n"
        "    weak var delegate: UIView? = nil\n"
        "    var items: [String] = []\n"
        "    var counts: [String: Int] = [:]\n"
        "    var tags: Set<String> = []\n"
        "    var onTap: (() -> Void)? = nil\n"
        "    var origin: CGPoint = CGPoint()\n"
        "    var boxSize: CGSize = CGSize()\n"
        "    var frameBox: CGRect = CGRect()\n"
        "    var insets: UIEdgeInsets = UIEdgeInsets()\n"
        "    override init(frame: CGRect) {\n"
        "        super.init(frame: frame)\n"
        "    }\n"
        "    required init?(coder: NSCoder) {\n"
        "        super.init(coder: coder)\n"
        "    }\n"
        "}\n";
    bool ok1 = compile_lib_emit("WidgetKit", objc_src, obj1, true, NULL, 0, NULL, reason, sizeof(reason));
    check_true("2a_objc_protocols_and_9_ivars_emit", ok1, reason);
    if (ok1) {
        check_nm_m_contains("2a_array_mangle", obj1, "SaySSGvpWvd");
        check_nm_m_contains("2a_dict_mangle", obj1, "SDySSSiGvpWvd");
        check_nm_m_contains("2a_set_mangle", obj1, "ShySSGvpWvd");
        check_nm_m_contains("2a_opt_closure_mangle", obj1, "yycSgvpWvd");
        check_nm_m_contains("2a_cgpoint_ivar", obj1, "So7CGPointVvpWvd");
        check_nm_m_contains("2a_cgsize_ivar", obj1, "So6CGSizeVvpWvd");
        check_nm_m_contains("2a_cgrect_ivar", obj1, "So6CGRectVvpWvd");
        check_nm_m_contains("2a_uiedgeinsets_ivar", obj1, "So12UIEdgeInsetsVvpWvd");
    }
    unlink(obj1);

    const char *objc2_src =
        "import UIKit\n"
        "protocol LocalTag {}\n"
        "final class ActionHost: UIView, LocalTag {\n"
        "    var action: () -> Void\n"
        "}\n";
    bool ok2 = compile_lib_emit("WidgetKit", objc2_src, obj2, true, NULL, 0, NULL, reason, sizeof(reason));
    check_true("2b_objc_closure_void_and_local_marker_emit", ok2, reason);
    if (ok2) {
        check_nm_m_contains("2b_closure_void_mangle", obj2, "yycvpWvd");
        check_nm_m_contains("2b_local_tag_mp", obj2, "_$s9WidgetKit8LocalTagMp");
    }
    unlink(obj2);
}

static void test_wave21d_wiring(void) {
    int pid = (int)getpid();
    char obj[256], rmod_path[256], reason[256] = {0};
    snprintf(obj, sizeof(obj), "/tmp/w22a_w21d_%d.o", pid);
    snprintf(rmod_path, sizeof(rmod_path), "/tmp/w22a_w21d_%d.rapidmod", pid);

    /* 3a: Fixed-width integer literal coercions + struct layout */
    const char *int_src =
        "public struct FrameHeader {\n"
        "    public let version: UInt8\n"
        "    public let flags: UInt16\n"
        "    public let streamId: UInt32\n"
        "    public let errorCode: UInt64\n"
        "    static var maxError: UInt64 { 0x3fff_ffff_ffff_ffff }\n"
        "    static var maxVersion: UInt8 { 3 }\n"
        "    func localByte() -> UInt8 {\n"
        "        let b: UInt8 = 7\n"
        "        return b\n"
        "    }\n"
        "}\n";
    {
        char sw_path[256];
        snprintf(sw_path, sizeof(sw_path), "/tmp/w22a_ints_%d.swift", pid);
        write_text(sw_path, int_src);
        SemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.module_name = "NetCore";
        opts.target = SEMA_TARGET_MACOS;
        opts.script_mode = false;
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *paths[1] = { sw_path };
        bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx);
        check_true("3a_fixed_int_no_type_errors", ok && !ctx.has_errors, "unexpected type error");
        const SemaDecl *hd = sema_find_decl(&ctx, "FrameHeader");
        bool layout_ok = (hd && hd->field_count >= 4 &&
                          hd->fields[0].type.size == 1 &&
                          hd->fields[1].type.size == 2 &&
                          hd->fields[2].type.size == 4 &&
                          hd->fields[3].type.size == 8);
        check_true("3a_fixed_int_sizes_1_2_4_8", layout_ok, "wrong fixed-width int field sizes");
        sema_free(&ctx);
        unlink(sw_path);
    }

    /* 3b: [UInt8] enum payload */
    const char *enum_src =
        "public enum BytePayload {\n"
        "    case text(String)\n"
        "    case bytes([UInt8])\n"
        "}\n";
    bool ok_e = compile_lib_emit("NetCore", enum_src, obj, false, NULL, 0, rmod_path, reason, sizeof(reason));
    check_true("3b_uint8_array_enum_payload_emit", ok_e, reason);
    if (ok_e) {
        check_nm_m_contains("3b_enum_mn_exported", obj, "external _$s7NetCore11BytePayloadOMn");
    }
    unlink(obj);

    /* 3c: @MainActor @Sendable optional closure struct layout */
    const char *cls_src =
        "public struct CallbackBox {\n"
        "    public let onDone: (@MainActor @Sendable () -> Void)?\n"
        "    public let onStart: @Sendable () -> Void\n"
        "}\n";
    {
        char sw_path[256];
        snprintf(sw_path, sizeof(sw_path), "/tmp/w22a_cls_%d.swift", pid);
        write_text(sw_path, cls_src);
        SemaOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.module_name = "NetCore";
        opts.target = SEMA_TARGET_MACOS;
        opts.script_mode = false;
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *paths[1] = { sw_path };
        bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx);
        const SemaDecl *cd = sema_find_decl(&ctx, "CallbackBox");
        bool attr_ok = (ok && cd && cd->field_count == 2 &&
                        cd->fields[0].type.kind == SEMA_TY_OPTIONAL &&
                        cd->fields[0].type.inner &&
                        cd->fields[0].type.inner->kind == SEMA_TY_CLOSURE &&
                        cd->fields[0].type.inner->fn_is_main_actor &&
                        cd->fields[0].type.inner->fn_is_sendable &&
                        cd->fields[0].type.size == 16 &&
                        cd->fields[1].type.kind == SEMA_TY_CLOSURE &&
                        cd->fields[1].type.fn_is_sendable);
        check_true("3c_attributed_opt_closure_sema", attr_ok, "attributed closure flags/layout wrong");
        bool emit_ok = ok && sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
        check_true("3c_attributed_opt_closure_emit", emit_ok, reason);
        sema_free(&ctx);
        unlink(sw_path);
        unlink(obj);
    }

    /* 3d: RMOD2 typealias / layout / func-type-str lookup */
    {
        RMod *rm = rmod_open(rmod_path);
        check_true("3d_rmod_open", rm != NULL, "failed opening emitted rapidmod");
        if (rm) {
            uint32_t sz = 0, al = 0, st = 0, xi = 0;
            bool nt = false;
            bool l_ok = rmod_resolve_type_layout(rm, "BytePayload", &sz, &al, &st, &xi, &nt);
            check_true("3d_rmod_resolve_type_layout", l_ok && sz > 0, "BytePayload layout unresolved");
            bool esc = false, send = false, main_a = false, is_a = false, is_t = false, is_opt = false;
            bool p_ok = rmod_parse_func_type_str("(@MainActor @Sendable () -> Void)?",
                                                 &esc, &send, &main_a, &is_a, &is_t, &is_opt);
            check_true("3d_rmod_parse_func_type_str",
                       p_ok && send && main_a && is_opt, "func type str parse mismatch");
            rmod_close(rm);
        }
        unlink(rmod_path);
    }

    /* 3e: Live swiftc 6.4.4 link verifying fixed-width int struct layout/metadata */
    {
        char dir[256], lib_sw[320], main_sw[320], lib_o[320], main_o[320], bin[320], cmd[1536], out[8192];
        snprintf(dir, sizeof(dir), "/tmp/w22a_fi_live_%d", pid);
        snprintf(lib_sw, sizeof(lib_sw), "%s/Packet.swift", dir);
        snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
        snprintf(lib_o, sizeof(lib_o), "%s/Packet.o", dir);
        snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
        snprintf(bin, sizeof(bin), "%s/runner", dir);
        snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
        assert(system(cmd) == 0);
        write_text(lib_sw,
            "public struct PacketHeader {\n"
            "    public let version: UInt8\n"
            "    public let flags: UInt16\n"
            "    public let streamId: UInt32\n"
            "    public let errorCode: UInt64\n"
            "}\n");
        write_text(main_sw,
            "@main enum App {\n"
            "    static func main() {\n"
            "        print(\"\\(MemoryLayout<PacketHeader>.size):\\(MemoryLayout<PacketHeader>.alignment)\")\n"
            "    }\n"
            "}\n");
        bool ok = compile_lib_emit("NetCore",
            "public struct PacketHeader {\n"
            "    public let version: UInt8\n"
            "    public let flags: UInt16\n"
            "    public let streamId: UInt32\n"
            "    public let errorCode: UInt64\n"
            "}\n",
            lib_o, false, NULL, 0, NULL, reason, sizeof(reason));
        check_true("3e_fixed_int_struct_emit", ok, reason);
        if (ok) {
            char map_json[320], map_body[1024];
            snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
            snprintf(map_body, sizeof(map_body),
                "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ignL.o\"}}\n",
                main_sw, main_o, lib_sw, dir);
            write_text(map_json, map_body);
            snprintf(cmd, sizeof(cmd),
                "xcrun swiftc -parse-as-library -module-name NetCore -c -output-file-map %s %s %s 2>&1 && "
                "xcrun swiftc %s %s -o %s 2>&1 && timeout 5 %s 2>&1",
                map_json, main_sw, lib_sw, lib_o, main_o, bin, bin);
            int rc = run_cmd_capture(cmd, out, sizeof(out));
            check_true("3e_fixed_int_live_swiftc_link", rc == 0 && strstr(out, "16:8") != NULL, out);
        }
        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        (void)system(cmd);
    }
}

int main(void) {
    test_nominal_exports_and_proto_mangling();
    test_wave21c_objc_wiring();
    test_wave21d_wiring();
    printf("\n=== test_wave22a summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
