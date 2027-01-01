/*
 * test_wave17b.c — Verification for Wave-17B:
 *   1. File-completeness soundness invariant (no silently dropped decls/extensions/methods/inits/consts)
 *   2. Native lowering & exact Swift 6.4.4 mangling for external-type static let extensions
 *      (CGFloat, CoreGraphics.CGFloat, Int, Double, Bool, String, long UTF-8 String, word-sub)
 *   3. Real swiftc caller linking against rapidc_v6-emitted extension static let objects
 *   4. Static constants (CGSize, CGPoint, CGRect, Int?, String?, sibling/implicit-member refs)
 *   5. General struct methods, computed properties, and cross-file struct extensions
 */
#include "../src/sema.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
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

static bool compile_single_lib(const char *mod_name, const char *sw_path, const char *obj_path,
                               char *reason, size_t rcap) {
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    if (access("sdk/ios_sim_swift_sdk_full.bin", R_OK) == 0) {
        opts.sdk_table_path = "sdk/ios_sim_swift_sdk_full.bin";
    }

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *in[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, in, 1) && sema_resolve(&ctx);
    if (ok) ok = sema_emit_file(&ctx, 0, obj_path, reason, rcap);
    else snprintf(reason, rcap, "resolve failed");
    sema_free(&ctx);
    return ok;
}

static bool compile_multi_lib_emit_idx(const char *mod_name, const char *const *paths, size_t count,
                                       size_t emit_idx, const char *obj_path,
                                       char *reason, size_t rcap) {
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    if (access("sdk/ios_sim_swift_sdk_full.bin", R_OK) == 0) {
        opts.sdk_table_path = "sdk/ios_sim_swift_sdk_full.bin";
    }

    SemaContext ctx;
    sema_init(&ctx, &opts);
    bool ok = sema_load_inputs(&ctx, paths, count) && sema_resolve(&ctx);
    if (ok) ok = sema_emit_file(&ctx, emit_idx, obj_path, reason, rcap);
    else snprintf(reason, rcap, "resolve failed");
    sema_free(&ctx);
    return ok;
}

static void check_must_fallback(const char *name, const char *mod_name, const char *src) {
    char sw[128], obj[128], reason[256] = {0};
    snprintf(sw, sizeof(sw), "/tmp/w17b_%s.swift", name);
    snprintf(obj, sizeof(obj), "/tmp/w17b_%s.o", name);
    unlink(obj);
    write_text(sw, src);

    bool ok = compile_single_lib(mod_name, sw, obj, reason, sizeof(reason));
    if (ok) {
        printf("[FAIL] %s: expected FALLBACK, got OK!\n", name);
        g_fail++;
    } else if (file_exists(obj)) {
        printf("[FAIL] %s: FALLBACK left output .o behind!\n", name);
        g_fail++;
    } else {
        printf("[PASS] %s (rejected: %s)\n", name, reason);
        g_pass++;
    }
    unlink(sw);
    unlink(obj);
}

static void check_multi_must_fallback(const char *name, const char *mod_name,
                                      const char *src0, const char *src1, size_t emit_idx) {
    char sw0[128], sw1[128], obj[128], reason[256] = {0};
    snprintf(sw0, sizeof(sw0), "/tmp/w17b_%s_0.swift", name);
    snprintf(sw1, sizeof(sw1), "/tmp/w17b_%s_1.swift", name);
    snprintf(obj, sizeof(obj), "/tmp/w17b_%s.o", name);
    unlink(obj);
    write_text(sw0, src0);
    write_text(sw1, src1);

    const char *paths[2] = { sw0, sw1 };
    bool ok = compile_multi_lib_emit_idx(mod_name, paths, 2, emit_idx, obj, reason, sizeof(reason));
    if (ok) {
        printf("[FAIL] %s: expected FALLBACK, got OK!\n", name);
        g_fail++;
    } else if (file_exists(obj)) {
        printf("[FAIL] %s: FALLBACK left output .o behind!\n", name);
        g_fail++;
    } else {
        printf("[PASS] %s (rejected: %s)\n", name, reason);
        g_pass++;
    }
    unlink(sw0);
    unlink(sw1);
    unlink(obj);
}

static void extract_global_syms(const char *obj_path, char *out, size_t cap) {
    char cmd[512], raw[8192];
    snprintf(cmd, sizeof(cmd), "nm -g %s | awk '$2 ~ /^[TSD]$/ && $3 ~ /^_\\$s/ {print $3}' | sort", obj_path);
    run_cmd_capture(cmd, raw, sizeof(raw));
    snprintf(out, cap, "%s", raw);
}

static void check_ext_mangling_exact_and_link(const char *name, const char *mod_name,
                                              const char *lib_src, const char *caller_src,
                                              const char *expected_stdout) {
    char sw[128], rc_obj[128], sc_obj[128], caller_sw[128], exe[128], mod_dir[128];
    char reason[256] = {0}, cmd[1024], out[4096];
    char rc_syms[4096], sc_syms[4096];

    snprintf(sw, sizeof(sw), "/tmp/w17b_%s.swift", name);
    snprintf(rc_obj, sizeof(rc_obj), "/tmp/w17b_%s_rc.o", name);
    snprintf(sc_obj, sizeof(sc_obj), "/tmp/w17b_%s_sc.o", name);
    snprintf(caller_sw, sizeof(caller_sw), "/tmp/w17b_%s_caller.swift", name);
    snprintf(exe, sizeof(exe), "/tmp/w17b_%s_exe", name);
    snprintf(mod_dir, sizeof(mod_dir), "/tmp/w17b_%s_mod", name);
    unlink(rc_obj); unlink(sc_obj); unlink(exe);
    write_text(sw, lib_src);

    if (!compile_single_lib(mod_name, sw, rc_obj, reason, sizeof(reason))) {
        printf("[FAIL] %s: rapidc failed: %s\n", name, reason);
        g_fail++;
        unlink(sw);
        return;
    }

    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s && swiftc -O -emit-object -emit-module -parse-as-library -module-name %s %s -o %s -emit-module-path %s/%s.swiftmodule 2>&1",
             mod_dir, mod_dir, mod_name, sw, sc_obj, mod_dir, mod_name);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] %s: swiftc compile failed: %s\n", name, out);
        g_fail++;
        return;
    }

    extract_global_syms(rc_obj, rc_syms, sizeof(rc_syms));
    extract_global_syms(sc_obj, sc_syms, sizeof(sc_syms));
    if (strcmp(rc_syms, sc_syms) != 0) {
        printf("[FAIL] %s: symbol mismatch!\n  swiftc:\n%s\n  rapidc:\n%s\n", name, sc_syms, rc_syms);
        g_fail++;
        return;
    }

    if (caller_src && expected_stdout) {
        write_text(caller_sw, caller_src);
        snprintf(cmd, sizeof(cmd), "swiftc -I %s %s %s -o %s 2>&1", mod_dir, caller_sw, rc_obj, exe);
        if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
            printf("[FAIL] %s: swiftc caller link failed: %s\n", name, out);
            g_fail++;
            return;
        }
        snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        if (rc != 0 || strcmp(out, expected_stdout) != 0) {
            printf("[FAIL] %s: runtime mismatch (rc=%d)\n  expected: %s\n  got:      %s\n",
                   name, rc, expected_stdout, out);
            g_fail++;
            return;
        }
    }

    printf("[PASS] %s (symbols match swiftc byte-for-byte + linked)\n", name);
    g_pass++;

    unlink(sw); unlink(rc_obj); unlink(sc_obj); unlink(caller_sw); unlink(exe);
    snprintf(cmd, sizeof(cmd), "rm -rf %s", mod_dir);
    (void)run_cmd_capture(cmd, out, sizeof(out));
}

static void check_cg_and_opt_consts_link(void) {
    const char *lib_src =
        "import CoreGraphics\n"
        "extension CGFloat {\n"
        "    public static let unit: CGFloat = 1\n"
        "}\n"
        "public enum LayoutVals {\n"
        "    public static let size: CGSize = CGSize(width: 12, height: 24)\n"
        "    public static let origin: CGPoint = .zero\n"
        "    public static let frame: CGRect = CGRect(x: 1, y: 2, width: 3, height: 4)\n"
        "    public static let optSome: Int? = 42\n"
        "    public static let optNone: Int? = nil\n"
        "    public static let optStr: String? = \"ok\"\n"
        "    public static let optStrNil: String? = nil\n"
        "    public static let base: CGFloat = 8\n"
        "    public static let doubled: CGFloat = base * 2\n"
        "    public static let fromExt: CGFloat = .unit\n"
        "}\n";
    const char *caller_src =
        "import CoreGraphics\n"
        "import LayoutMod\n"
        "print(Int(LayoutVals.size.width), Int(LayoutVals.size.height))\n"
        "print(Int(LayoutVals.origin.x), Int(LayoutVals.origin.y))\n"
        "print(Int(LayoutVals.frame.origin.x), Int(LayoutVals.frame.size.height))\n"
        "print(LayoutVals.optSome ?? -1, LayoutVals.optNone ?? -1)\n"
        "print(LayoutVals.optStr ?? \"nil\", LayoutVals.optStrNil ?? \"nil\")\n"
        "print(Int(LayoutVals.base), Int(LayoutVals.doubled), Int(LayoutVals.fromExt))\n";
    const char *expected =
        "12 24\n"
        "0 0\n"
        "1 4\n"
        "42 -1\n"
        "ok nil\n"
        "8 16 1\n";

    const char *sw = "/tmp/w17b_cgopt.swift";
    const char *rc_obj = "/tmp/w17b_cgopt_rc.o";
    const char *sc_obj = "/tmp/w17b_cgopt_sc.o";
    const char *caller_sw = "/tmp/w17b_cgopt_caller.swift";
    const char *exe = "/tmp/w17b_cgopt_exe";
    const char *mod_dir = "/tmp/w17b_cgopt_mod";
    char reason[256] = {0}, cmd[1024], out[4096];

    unlink(rc_obj); unlink(sc_obj); unlink(exe);
    write_text(sw, lib_src);
    if (!compile_single_lib("LayoutMod", sw, rc_obj, reason, sizeof(reason))) {
        printf("[FAIL] cg_and_opt_consts: rapidc failed: %s\n", reason);
        g_fail++;
        return;
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s && swiftc -O -emit-object -emit-module -parse-as-library -module-name LayoutMod %s -o %s -emit-module-path %s/LayoutMod.swiftmodule 2>&1",
             mod_dir, mod_dir, sw, sc_obj, mod_dir);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] cg_and_opt_consts: swiftc module failed: %s\n", out);
        g_fail++;
        return;
    }
    write_text(caller_sw, caller_src);
    snprintf(cmd, sizeof(cmd), "swiftc -I %s %s %s -o %s 2>&1", mod_dir, caller_sw, rc_obj, exe);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] cg_and_opt_consts: swiftc link failed: %s\n", out);
        g_fail++;
        return;
    }
    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc != 0 || strcmp(out, expected) != 0) {
        printf("[FAIL] cg_and_opt_consts: runtime mismatch (rc=%d)\n  expected:\n%s\n  got:\n%s\n",
               rc, expected, out);
        g_fail++;
        return;
    }
    printf("[PASS] cg_and_opt_consts\n");
    g_pass++;
    unlink(sw); unlink(rc_obj); unlink(sc_obj); unlink(caller_sw); unlink(exe);
    snprintf(cmd, sizeof(cmd), "rm -rf %s", mod_dir);
    (void)run_cmd_capture(cmd, out, sizeof(out));
}

static void check_cross_file_struct_ext(void) {
    const char *src0 =
        "public struct PointBox {\n"
        "    public var x: Int\n"
        "    public var y: Int\n"
        "    public init(x: Int, y: Int) {\n"
        "        self.x = x\n"
        "        self.y = y\n"
        "    }\n"
        "}\n";
    const char *src1 =
        "extension PointBox {\n"
        "    public var total: Int {\n"
        "        return self.x + self.y\n"
        "    }\n"
        "    public func doubledTotal() -> Int {\n"
        "        return (self.x + self.y) * 2\n"
        "    }\n"
        "}\n";
    const char *sw0 = "/tmp/w17b_xst_0.swift";
    const char *sw1 = "/tmp/w17b_xst_1.swift";
    const char *obj0 = "/tmp/w17b_xst_0.o";
    const char *obj1 = "/tmp/w17b_xst_1.o";
    const char *mod_dir = "/tmp/w17b_xst_mod";
    const char *caller_sw = "/tmp/w17b_xst_caller.swift";
    const char *exe = "/tmp/w17b_xst_exe";
    char reason[256] = {0}, cmd[1024], out[4096];

    unlink(obj0); unlink(obj1); unlink(exe);
    write_text(sw0, src0);
    write_text(sw1, src1);
    const char *paths[2] = { sw0, sw1 };
    bool ok0 = compile_multi_lib_emit_idx("BoxMod", paths, 2, 0, obj0, reason, sizeof(reason));
    bool ok1 = compile_multi_lib_emit_idx("BoxMod", paths, 2, 1, obj1, reason, sizeof(reason));
    if (!ok0 || !ok1) {
        printf("[FAIL] cross_file_struct_ext: compile failed (ok0=%d ok1=%d): %s\n", ok0, ok1, reason);
        g_fail++;
        return;
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s && swiftc -emit-module -parse-as-library -module-name BoxMod %s %s -emit-module-path %s/BoxMod.swiftmodule 2>&1",
             mod_dir, mod_dir, sw0, sw1, mod_dir);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] cross_file_struct_ext: swiftc module failed: %s\n", out);
        g_fail++;
        return;
    }
    write_text(caller_sw,
        "import BoxMod\n"
        "let p = PointBox(x: 3, y: 4)\n"
        "print(p.total, p.doubledTotal())\n");
    snprintf(cmd, sizeof(cmd), "swiftc -I %s %s %s %s -o %s 2>&1", mod_dir, caller_sw, obj0, obj1, exe);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) {
        printf("[FAIL] cross_file_struct_ext: swiftc link failed: %s\n", out);
        g_fail++;
        return;
    }
    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe);
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    if (rc != 0 || strcmp(out, "7 14\n") != 0) {
        printf("[FAIL] cross_file_struct_ext: runtime mismatch (rc=%d): %s\n", rc, out);
        g_fail++;
        return;
    }
    printf("[PASS] cross_file_struct_ext\n");
    g_pass++;
    unlink(sw0); unlink(sw1); unlink(obj0); unlink(obj1); unlink(caller_sw); unlink(exe);
    snprintf(cmd, sizeof(cmd), "rm -rf %s", mod_dir);
    (void)run_cmd_capture(cmd, out, sizeof(out));
}

int main(void) {
    /* 1. Dropped-symbol regression 1: extension Foundation.URL { init(...) throws } */
    check_must_fallback("url_ext_init_throws", "ModA",
        "import Foundation\n"
        "public struct Holder { public var x: Int }\n"
        "extension Foundation.URL {\n"
        "    public init(strictPath: String) throws {\n"
        "        self.init(fileURLWithPath: strictPath)\n"
        "    }\n"
        "}\n");

    /* 2. Dropped-symbol regression 2: exact Swift 6.4.4 CGFloat / stdlib extension static lets */
    check_ext_mangling_exact_and_link("cgfloat_ext_qual", "ModA",
        "import CoreGraphics\n"
        "extension CoreGraphics.CGFloat {\n"
        "    public static let gap1: CGFloat = 4\n"
        "    public static let half: CGFloat = 2.5\n"
        "}\n",
        "import CoreGraphics\n"
        "import ModA\n"
        "print(CGFloat.gap1, CGFloat.half)\n",
        "4.0 2.5\n");

    check_ext_mangling_exact_and_link("cgfloat_word_sub", "CardKit",
        "import CoreGraphics\n"
        "extension CGFloat {\n"
        "    public static let CardGap: CGFloat = 8\n"
        "    public static let ratio: Double = 1.5\n"
        "}\n",
        "import CoreGraphics\n"
        "import CardKit\n"
        "print(CGFloat.CardGap, CGFloat.ratio)\n",
        "8.0 1.5\n");

    check_ext_mangling_exact_and_link("stdlib_ext_static_lets", "ModB",
        "extension Int { public static let defaultCount: Int = 10 }\n"
        "extension Double { public static let defaultRate: Double = 0.25 }\n"
        "extension Bool { public static let defaultFlag: Bool = true }\n"
        "extension String {\n"
        "    public static let greeting: String = \"hi\"\n"
        "    public static let longLabel: String = \"hello world from swift 6.4.4\"\n"
        "}\n",
        "import ModB\n"
        "print(Int.defaultCount, Double.defaultRate, Bool.defaultFlag)\n"
        "print(String.greeting)\n"
        "print(String.longLabel)\n",
        "10 0.25 true\n"
        "hi\n"
        "hello world from swift 6.4.4\n");

    /* 3. Dropped-symbol regression 3: extension Store { static async; instance async; instance } */
    check_must_fallback("store_ext_same_file_async_static", "ModC",
        "public final class Store {\n"
        "    public var count: Int\n"
        "    public init(count: Int) { self.count = count }\n"
        "}\n"
        "extension Store {\n"
        "    public static func racePrepare() async -> Int { return 1 }\n"
        "    public func loadMore() async -> Int { return self.count + 1 }\n"
        "    public func addPhoto(_ id: Int) -> Int { return self.count + id }\n"
        "}\n");

    check_multi_must_fallback("store_ext_cross_file", "ModC",
        "public final class Store {\n"
        "    public var count: Int\n"
        "    public init(count: Int) { self.count = count }\n"
        "}\n",
        "extension Store {\n"
        "    public static func racePrepare() async -> Int { return 1 }\n"
        "    public func loadMore() async -> Int { return self.count + 1 }\n"
        "    public func addPhoto(_ id: Int) -> Int { return self.count + id }\n"
        "}\n",
        1);

    /* 4. Completeness guards: extension init, subscript, unsupported static let, top-level let */
    check_must_fallback("local_ext_init", "ModD",
        "public struct Pair {\n"
        "    public var a: Int\n"
        "    public var b: Int\n"
        "}\n"
        "extension Pair {\n"
        "    public init(both: Int) { self.a = both; self.b = both }\n"
        "}\n");

    check_must_fallback("struct_subscript", "ModD",
        "public struct Vec {\n"
        "    public var x: Int\n"
        "    public subscript(_ i: Int) -> Int { return self.x + i }\n"
        "}\n");

    check_must_fallback("bad_static_const", "ModD",
        "public struct Config {\n"
        "    public var v: Int\n"
        "    public static let items: [Int] = [1, 2, 3]\n"
        "}\n");

    check_must_fallback("lib_toplevel_let", "ModD",
        "public func answer() -> Int { return 42 }\n"
        "public let globalVal: Int = 7\n");

    /* 5. CGSize/CGPoint/CGRect/Optional/sibling-ref static constants */
    check_cg_and_opt_consts_link();

    /* 6. Cross-file general struct extension (computed property + method) */
    check_cross_file_struct_ext();

    printf("\n=== test_wave17b: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
