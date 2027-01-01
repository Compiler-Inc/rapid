/*
 * test_wave18b.c — Verification for Wave-18B:
 *   1. codegen_objc soundness guards (Swift protocol conformance, custom init, unsupported ivar)
 *   2. Protocol conformance completeness guards (CaseIterable, class Equatable, custom proto, Codable)
 *   3. Explicit init completeness guards (library mode custom struct init, class init)
 *   4. End-to-end Swift -> rapidc_v6 -> rapid-ld -> run vs Apple swiftc:
 *        - non-empty class deinit (single + inheritance chaining)
 *        - Dictionary<String, Any>
 *        - Array .first / .last / .removeAll() / .removeAll(keepingCapacity:) / .contains(x)
 *        - String .isEmpty / .lowercased() / .uppercased() / .hasPrefix / .hasSuffix / .contains / Int(str)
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
    snprintf(sw_path, sizeof(sw_path), "/tmp/w18b_lib_%s_%d.swift", mod_name, (int)getpid());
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
    snprintf(obj, sizeof(obj), "/tmp/w18b_fb_%s_%d.o", name, (int)getpid());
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

static void check_e2e(const char *name, const char *src) {
    char sw[256], obj[256], rbin[256], sbin[256];
    snprintf(sw,   sizeof(sw),   "/tmp/w18b_e2e_%s_%d.swift", name, (int)getpid());
    snprintf(obj,  sizeof(obj),  "/tmp/w18b_e2e_%s_%d.o",     name, (int)getpid());
    snprintf(rbin, sizeof(rbin), "/tmp/w18b_e2e_%s_%d.rbin",  name, (int)getpid());
    snprintf(sbin, sizeof(sbin), "/tmp/w18b_e2e_%s_%d.sbin",  name, (int)getpid());
    write_text(sw, src);

    char reason[256] = {0}, cmd[1024], rout[4096], sout[4096], err[4096];
    const char *rapid_ld = NULL;
    char ld_path[512], map_path[512];
    const char *home = getenv("HOME");
    if (getenv("RAPID_LD") && getenv("RAPID_MACOS_SYMMAP")) {
        snprintf(ld_path, sizeof(ld_path), "%s", getenv("RAPID_LD"));
        snprintf(map_path, sizeof(map_path), "%s", getenv("RAPID_MACOS_SYMMAP"));
        if (access(ld_path, X_OK) == 0 && access(map_path, R_OK) == 0) rapid_ld = ld_path;
    } else if (home) {
        snprintf(ld_path, sizeof(ld_path), "%s/.cache/rapid/rapid-ld/rapid-ld", home);
        snprintf(map_path, sizeof(map_path), "%s/.cache/rapid/legacy_macos_symmap.bin", home);
        if (access(ld_path, X_OK) == 0 && access(map_path, R_OK) == 0) rapid_ld = ld_path;
    }

    /* 1. Compile with rapidc_v6 (script mode) */
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "Main";
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = true;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
    sema_free(&ctx);
    if (!ok) {
        printf("[FAIL] %s: rapidc_v6 failed: %s\n", name, reason);
        unlink(sw); unlink(obj);
        g_fail++;
        return;
    }

    /* 2. Link with rapid-ld */
    if (!rapid_ld) {
        printf("[FAIL] %s: rapid-ld not found\n", name);
        unlink(sw); unlink(obj);
        g_fail++;
        return;
    }
    snprintf(cmd, sizeof(cmd), "%s --platform macos --symmap %s -o %s %s 2>&1", rapid_ld, map_path, rbin, obj);
    if (run_cmd_capture(cmd, err, sizeof(err)) != 0) {
        printf("[FAIL] %s: rapid-ld failed: %s\n", name, err);
        unlink(sw); unlink(obj); unlink(rbin);
        g_fail++;
        return;
    }

    /* 3. Compile oracle with Apple swiftc */
    snprintf(cmd, sizeof(cmd), "swiftc -o %s %s 2>&1", sbin, sw);
    if (run_cmd_capture(cmd, err, sizeof(err)) != 0) {
        printf("[FAIL] %s: swiftc oracle failed: %s\n", name, err);
        unlink(sw); unlink(obj); unlink(rbin); unlink(sbin);
        g_fail++;
        return;
    }

    /* 4. Run both under 5s timeout and compare stdout */
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", rbin);
    int rrc = run_cmd_capture(cmd, rout, sizeof(rout));
    snprintf(cmd, sizeof(cmd), "perl -e 'alarm 5; exec @ARGV' %s 2>&1", sbin);
    int src_rc = run_cmd_capture(cmd, sout, sizeof(sout));

    unlink(sw); unlink(obj); unlink(rbin); unlink(sbin);
    if (rrc != src_rc || strcmp(rout, sout) != 0) {
        printf("[FAIL] %s: mismatch (rc rapid=%d swiftc=%d)\n  rapidc: [%s]\n  swiftc: [%s]\n",
               name, rrc, src_rc, rout, sout);
        g_fail++;
        return;
    }
    printf("[PASS] %s (matched swiftc byte-for-byte via rapid-ld)\n", name);
    g_pass++;
}

int main(void) {
    /* ---- 1. codegen_objc soundness guards ---- */
    check_must_fallback("objc_swift_proto", "ObjMod",
        "import UIKit\n"
        "public protocol MyUpdatable {\n"
        "    func refresh() -> Int\n"
        "}\n"
        "public final class FooView: UIView, MyUpdatable {\n"
        "    public var count: Int = 0\n"
        "    public func refresh() -> Int { return count + 1 }\n"
        "}\n",
        true);

    check_must_fallback("objc_custom_init", "ObjMod",
        "import UIKit\n"
        "public final class BarView: UIView {\n"
        "    public var tagId: Int = 0\n"
        "    public init(tagId: Int) {\n"
        "        self.tagId = tagId\n"
        "    }\n"
        "}\n",
        true);

    check_must_fallback("objc_unsupported_ivar", "ObjMod",
        "import UIKit\n"
        "public final class BazView: UIView {\n"
        "    public var items: [Int] = []\n"
        "}\n",
        true);

    /* ---- 2. Protocol conformance completeness guards ---- */
    check_must_fallback("enum_case_iterable", "ConfMod",
        "public enum Dir: CaseIterable {\n"
        "    case north\n"
        "    case south\n"
        "}\n",
        false);

    check_must_fallback("class_equatable", "ConfMod",
        "public final class Node: Equatable {\n"
        "    public var val: Int\n"
        "    public init(val: Int) { self.val = val }\n"
        "}\n",
        false);

    check_must_fallback("class_unemitted_proto", "ConfMod",
        "public protocol Scorable {\n"
        "    func score() -> Int\n"
        "}\n"
        "public final class Player: Scorable {\n"
        "    public var pts: Int\n"
        "    public init(pts: Int) { self.pts = pts }\n"
        "    public func score() -> Int { return pts }\n"
        "}\n",
        false);

    check_must_fallback("struct_codable_unlowerable_field", "ConfMod",
        "public struct Bag: Codable {\n"
        "    public var items: [Int]\n"
        "}\n",
        false);

    /* ---- 3. Explicit init completeness guards (library mode) ---- */
    check_must_fallback("lib_struct_custom_init", "InitMod",
        "public struct Pair {\n"
        "    public var a: Int\n"
        "    public var b: Int\n"
        "    public init(both: Int) {\n"
        "        self.a = both\n"
        "        self.b = both\n"
        "    }\n"
        "}\n",
        false);

    check_must_fallback("lib_class_explicit_init", "InitMod",
        "public final class Counter {\n"
        "    public var n: Int\n"
        "    public init(n: Int) {\n"
        "        self.n = n * 2 + 1\n"
        "    }\n"
        "}\n",
        false);

    /* ---- 4. End-to-end Wave-17C wiring vs Apple swiftc ---- */
    check_e2e("class_deinit_nonempty",
        "class Res {\n"
        "    var id: Int\n"
        "    init(id: Int) { self.id = id }\n"
        "    deinit {\n"
        "        print(\"bye\", self.id)\n"
        "    }\n"
        "}\n"
        "func run() {\n"
        "    let r = Res(id: 7)\n"
        "    print(r.id)\n"
        "}\n"
        "run()\n"
        "print(\"done\")\n");

    check_e2e("class_deinit_chain",
        "class Base {\n"
        "    var a: Int\n"
        "    init(a: Int) { self.a = a }\n"
        "    deinit { print(\"base\", self.a) }\n"
        "}\n"
        "class Sub: Base {\n"
        "    var b: Int\n"
        "    init(a: Int, b: Int) { self.b = b; super.init(a: a) }\n"
        "    deinit { print(\"sub\", self.b) }\n"
        "}\n"
        "func run() {\n"
        "    let s = Sub(a: 1, b: 2)\n"
        "    print(s.a + s.b)\n"
        "}\n"
        "run()\n");

    check_e2e("dict_string_any",
        "var d: [String: Any] = [\"a\": 1, \"b\": \"hi\"]\n"
        "print(d.count)\n"
        "print(d.isEmpty)\n"
        "d[\"c\"] = 3\n"
        "d[\"a\"] = \"x\"\n"
        "print(d.count)\n"
        "d[\"b\"] = nil\n"
        "print(d.count)\n");

    check_e2e("array_w17c_ops",
        "var arr: [Int] = [10, 20, 30]\n"
        "print(arr.first ?? -1)\n"
        "print(arr.last ?? -1)\n"
        "print(arr.contains(20))\n"
        "print(arr.contains(99))\n"
        "arr.removeAll(keepingCapacity: true)\n"
        "print(arr.count)\n"
        "print(arr.first ?? -1)\n"
        "print(arr.last ?? -1)\n"
        "arr.append(5)\n"
        "arr.removeAll()\n"
        "print(arr.isEmpty)\n");

    check_e2e("string_w17c_ops",
        "let s: String = \"Hello World\"\n"
        "print(s.isEmpty)\n"
        "print(\"\".isEmpty)\n"
        "print(s.lowercased())\n"
        "print(s.uppercased())\n"
        "print(s.hasPrefix(\"Hello\"))\n"
        "print(s.hasPrefix(\"World\"))\n"
        "print(s.hasSuffix(\"World\"))\n"
        "print(s.hasSuffix(\"Hello\"))\n"
        "print(s.contains(\"lo Wo\"))\n"
        "print(s.contains(\"xyz\"))\n"
        "print(Int(\"42\") ?? -1)\n"
        "print(Int(\"nope\") ?? -9)\n");

    printf("\nWave-18B: %d/%d passed (%d failed)\n", g_pass, g_pass + g_fail, g_fail);
    return g_fail == 0 ? 0 : 1;
}
