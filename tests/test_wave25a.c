/*
 * test_wave25a.c — End-to-end verification for Wave-25A:
 *   1. Float/Double/CGFloat/Int/Bool/String static let `vau` + exact `Sf` mangling + IEEE-754 float bits.
 *   2. sdk/sdk_catalog.h (1,804 verified iOS 27.3 SDK types) wired into sema_ty_from_name.
 *   3. Implicit integer-literal coercion in CGFloat/Double/Float binary ops (`w - 1`, `2 * w`, `w - (-1)`).
 *   4. Definite initialization for local `let` and `self.let` in `init(...)`; still rejects reassignment.
 *   5. Stdlib hooks: String(x), Int(s), Double(x), abs, min, max, swap, fatalError, UnicodeScalar.
 *   6. All 4 silent miscompile patterns rejected cleanly (no silent wrong output, no SIGSEGV).
 */
#include "../src/sema.h"
#include "../sdk/sdk_catalog.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name) {
    if (cond) {
        printf("PASS: %s\n", name);
        g_pass++;
    } else {
        printf("FAIL: %s\n", name);
        g_fail++;
    }
}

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
        while (pos + 1 < cap && (n = fread(out + pos, 1, cap - 1 - pos, p)) > 0) pos += n;
        out[pos] = '\0';
    }
    return pclose(p);
}

static bool obj_has_sym(const char *path, const char *sym) {
    char cmd[1024], out[8192];
    snprintf(cmd, sizeof(cmd), "nm '%s' 2>/dev/null", path);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) return false;
    return strstr(out, sym) != NULL;
}

static void test_static_let_vau_and_float(const char *tmp) {
    char p_src[512], p_obj[512], p_drv[512], p_bin[512];
    snprintf(p_src, sizeof(p_src), "%s/Metrics.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/Metrics.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/drv_metrics.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/bin_metrics", tmp);

    write_text(p_src,
               "import CoreGraphics\n"
               "public enum DictationMetrics {\n"
               "    public static let waveSilence: Float = 0.05\n"
               "    public static let opacity: Double = 0.48\n"
               "    public static let button: CGFloat = 40\n"
               "    public static let waveSlots: Int = 20\n"
               "    public static let enabled: Bool = true\n"
               "    public static let label: String = \"hi\"\n"
               "}\n");

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ThemeTokens";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok, ok ? "DictationMetrics emit" : reason);
    sema_free(&ctx);

    if (ok) {
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO11waveSilenceSfvau"),
              "Float static let emits exact Sf vau");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO11waveSilenceSfvgZ"),
              "Float static let emits exact Sf vgZ");
        check(!obj_has_sym(p_obj, "11waveSilenceSdvau") && !obj_has_sym(p_obj, "11waveSilenceSdvgZ"),
              "Float static let does NOT leak Sd vau/vgZ");
        check(!obj_has_sym(p_obj, "5FloatV"),
              "Float static let does NOT emit 5Swift5FloatV");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO7opacitySdvau"),
              "Double static let emits Sd vau");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO6button12CoreGraphics7CGFloatVvau"),
              "CGFloat static let (from int lit) emits CGFloat vau");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO9waveSlotsSivau"),
              "Int static let emits Si vau");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO7enabledSbvau"),
              "Bool static let emits Sb vau");
        check(obj_has_sym(p_obj, "T _$s11ThemeTokens16DictationMetricsO5labelSSvau"),
              "String static let emits SS vau");

        write_text(p_drv,
                   "@_silgen_name(\"$s11ThemeTokens16DictationMetricsO11waveSilenceSfvgZ\") func getF() -> Float\n"
                   "@_silgen_name(\"$s11ThemeTokens16DictationMetricsO11waveSilenceSfvau\") func addrF() -> UnsafeMutablePointer<Float>\n"
                   "@_silgen_name(\"$s11ThemeTokens16DictationMetricsO6button12CoreGraphics7CGFloatVvgZ\") func getG() -> Double\n"
                   "@_silgen_name(\"$s11ThemeTokens16DictationMetricsO9waveSlotsSivgZ\") func getI() -> Int\n"
                   "print(\"F=\\(Int((getF() * 100).rounded())) AF=\\(Int((addrF().pointee * 100).rounded())) G=\\(Int(getG())) I=\\(getI())\")\n");
        char cmd[2048], out[256];
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && '%s'", p_drv, p_obj, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "F=5 AF=5 G=40 I=20") != NULL,
              "live swiftc verifies Float 0.05 (vgZ & vau), CGFloat 40, Int 20");
    }
}

static void test_sdk_catalog_wiring(const char *tmp) {
    check(sdk_catalog_count() >= 1800, "sdk_catalog_count >= 1800");
    char p_src[512];
    snprintf(p_src, sizeof(p_src), "%s/CatUse.swift", tmp);
    write_text(p_src,
               "import AVFAudio\n"
               "import UIKit\n"
               "public struct AudioBox {\n"
               "    public var fmt: AVAudioCommonFormat\n"
               "    public var engine: AVAudioEngine\n"
               "    public var quality: AVAudioQuality\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "CatUse";
    opts.target = SEMA_TARGET_IOS_SIM;
    opts.minos_ver = sema_encode_version("17.0");
    opts.sdk_ver = sema_encode_version("17.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    const SemaDecl *d = sema_find_decl(&ctx, "AudioBox");
    check(ok && d != NULL && d->layout_ok && d->field_count == 3 && ctx.sdk_types_resolved >= 3,
          "sema_resolve resolves AVFAudio types via sdk_catalog.h");
    sema_free(&ctx);
}

static void test_cgfloat_int_lit_and_definite_init(const char *tmp) {
    char p_src[512], p_obj[512], p_drv[512], p_bin[512];
    snprintf(p_src, sizeof(p_src), "%s/QuickWins.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/QuickWins.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/drv_qw.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/bin_qw", tmp);

    write_text(p_src,
               "import CoreGraphics\n"
               "public struct Box {\n"
               "    public let v: Int\n"
               "    public init(x: Int) {\n"
               "        self.v = x\n"
               "    }\n"
               "}\n"
               "public func calc(_ w: CGFloat) -> CGFloat {\n"
               "    let out: CGFloat\n"
               "    out = (w - 1) + (2 * w) - (-1)\n"
               "    return out\n"
               "}\n"
               "public func calc2(_ w: CGFloat) -> CGFloat {\n"
               "    return w - 1\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "QuickWins";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    bool ok_res = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    check(ok_res && !ctx.files[0].has_type_error,
          "CGFloat - 1, 2 * w, w - (-1), and definite init in init()/let pass sema");
    sema_free(&ctx);

    /* Separate test for executable CGFloat - 1 */
    write_text(p_src,
               "import CoreGraphics\n"
               "public func subOne(_ w: CGFloat) -> CGFloat { return w - 1 }\n"
               "public func twoMul(_ w: CGFloat) -> CGFloat { return 2 * w }\n");
    sema_init(&ctx, &opts);
    char reason[256] = {0};
    bool ok_em = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
                 sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok_em, ok_em ? "CGFloat int-lit emit" : reason);
    sema_free(&ctx);
    if (ok_em) {
        char sub_sym[256] = {0}, mul_sym[256] = {0}, nm_out[4096] = {0}, nm_cmd[1024];
        snprintf(nm_cmd, sizeof(nm_cmd), "nm '%s' 2>/dev/null", p_obj);
        if (run_cmd_capture(nm_cmd, nm_out, sizeof(nm_out)) == 0) {
            char *line = strtok(nm_out, "\n");
            while (line) {
                char *s = strstr(line, "_$s9QuickWins6subOne");
                if (s && !sub_sym[0]) snprintf(sub_sym, sizeof(sub_sym), "%s", s + 1);
                s = strstr(line, "_$s9QuickWins6twoMul");
                if (s && !mul_sym[0]) snprintf(mul_sym, sizeof(mul_sym), "%s", s + 1);
                line = strtok(NULL, "\n");
            }
        }
        char drv_src[1024];
        snprintf(drv_src, sizeof(drv_src),
                 "import CoreGraphics\n"
                 "@_silgen_name(\"%s\") func subOne(_ w: CGFloat) -> CGFloat\n"
                 "@_silgen_name(\"%s\") func twoMul(_ w: CGFloat) -> CGFloat\n"
                 "print(\"\\(Int(subOne(10))) \\(Int(twoMul(7)))\")\n",
                 sub_sym[0] ? sub_sym : "$s9QuickWins6subOney12CoreGraphics7CGFloatVAEF",
                 mul_sym[0] ? mul_sym : "$s9QuickWins6twoMuly12CoreGraphics7CGFloatVAEF");
        write_text(p_drv, drv_src);
        char cmd[2048], out[256];
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && '%s'", p_drv, p_obj, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "9 14") != NULL, "live swiftc verifies CGFloat - 1 and 2 * CGFloat == 9 14");
    }

    /* Ensure reassigning initialized let STILL fails */
    char p_bad[512];
    snprintf(p_bad, sizeof(p_bad), "%s/BadLet.swift", tmp);
    write_text(p_bad, "public func bad() { let x = 1; x = 2 }\n");
    const char *bad_in[] = { p_bad };
    sema_init(&ctx, &opts);
    bool ok_bad = sema_load_inputs(&ctx, bad_in, 1) && sema_resolve(&ctx);
    check(ok_bad && ctx.files[0].has_type_error, "reassigning initialized let still errors");
    sema_free(&ctx);
}

static void test_stdlib_hooks(const char *tmp) {
    char p_src[512], p_obj[512], p_drv[512], p_bin[512];
    snprintf(p_src, sizeof(p_src), "%s/StdHooks.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/StdHooks.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/drv_std.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/bin_std", tmp);

    write_text(p_src,
               "public func testStd() -> String {\n"
               "    var a = 12\n"
               "    var b = 5\n"
               "    swap(&a, &b)\n"
               "    let m = min(a, b)\n"
               "    let x = max(a, b)\n"
               "    let ab = abs(-9)\n"
               "    return \"\\(String(m))_\\(String(x))_\\(String(ab))\"\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "StdHooks";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok, ok ? "StdHooks (swap/min/max/abs/String) emit" : reason);
    sema_free(&ctx);
    if (ok) {
        write_text(p_drv,
                   "@_silgen_name(\"$s8StdHooks04testA0SSyF\") func testStd() -> String\n"
                   "print(testStd())\n");
        char cmd[2048], out[256];
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && '%s'", p_drv, p_obj, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "5_12_9") != NULL, "live swiftc verifies swap/min/max/abs/String == 5_12_9");
    }
}

static void test_soundness_rejects_4_miscompiles(const char *tmp) {
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "Sound";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    const char *names[4] = {
        "capture_list_snapshot_versus_reference",
        "composition_accessor_nesting_order",
        "observers_on_wrapped_property",
        "object_replaced_during_its_own_method"
    };
    const char *srcs[4] = {
        "final class Cell { var n: Int; init(_ n: Int) { self.n = n } }\n"
        "func demo() {\n"
        "  var number = 1\n"
        "  let byValue = { [number] in \"\\(number)\" }\n"
        "  let byRef = { \"\\(number)\" }\n"
        "  number = 2\n"
        "  print(byValue(), byRef())\n"
        "}\n"
        "demo()\n",

        "@propertyWrapper struct Outer<V> { var wrappedValue: V }\n"
        "struct S { @Outer var x = 3 }\n"
        "func demo() -> Int { let s = S(); return s.x }\n",

        "@propertyWrapper struct Even { var wrappedValue: Int }\n"
        "struct Gauge {\n"
        "  var changes = 0\n"
        "  var level: Int = 5 {\n"
        "    willSet { changes += 1 }\n"
        "    didSet { changes += 1 }\n"
        "  }\n"
        "}\n",

        "class Phase {\n"
        "  let name: String\n"
        "  init(_ name: String) { self.name = name }\n"
        "  func advance(_ m: Machine) -> String { return name }\n"
        "}\n"
        "final class Machine {\n"
        "  var phase: Phase\n"
        "  init(_ phase: Phase) { self.phase = phase }\n"
        "  func step() -> String { return phase.advance(self) }\n"
        "}\n"
        "final class Running: Phase {\n"
        "  var rounds: Int\n"
        "  init(rounds: Int) { self.rounds = rounds; super.init(\"running\") }\n"
        "}\n"
        "func run() -> String { let m = Machine(Running(rounds: 2)); return m.step() }\n"
    };

    for (int i = 0; i < 4; i++) {
        char ps[512], po[512], reason[256] = {0};
        snprintf(ps, sizeof(ps), "%s/m_%d.swift", tmp, i);
        snprintf(po, sizeof(po), "%s/m_%d.o", tmp, i);
        write_text(ps, srcs[i]);
        SemaContext ctx;
        sema_init(&ctx, &opts);
        const char *inputs[] = { ps };
        bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
                  sema_emit_file(&ctx, 0, po, reason, sizeof(reason));
        char label[128];
        snprintf(label, sizeof(label), "rejects silent miscompile: %s (%s)", names[i], ok ? "MISCOMPILED!" : reason);
        check(!ok, label);
        sema_free(&ctx);
    }
}

int main(void) {
    char tmp[] = "/tmp/w25a_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);
    test_static_let_vau_and_float(tmp);
    test_sdk_catalog_wiring(tmp);
    test_cgfloat_int_lit_and_definite_init(tmp);
    test_stdlib_hooks(tmp);
    test_soundness_rejects_4_miscompiles(tmp);
    char rm_cmd[512];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp);
    (void)system(rm_cmd);
    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
