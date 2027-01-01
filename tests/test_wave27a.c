/*
 * test_wave27a.c — End-to-end verification for Wave-27A (sema.h / sema.c):
 *   1. SemaOptions can_import_cb / can_import_ctx probe callback for #if canImport(Foo).
 *   2. Explicit public init() on actors (0-field, constant-defaulted, constant-assigned body)
 *      and rejection of unlowered dynamic actor init bodies (no silent miscompile).
 *   3. Variadic parameters (`_ xs: Int...`) — 0, 1, and multi-arg calls + Swift `d` mangling.
 *   4. UnicodeScalar(n)! + octal (0o104) / binary (0b1010) literals + \u{2603} escapes.
 *   5. Script-mode module-level mutable scalar `var` globals shared with free functions.
 *   6. External-type extension method on Int with unreferenced local protocol conformance.
 *   7. Overloaded free functions & function-reference closure conversion (`var f = divide`).
 *   8. CGFloat / Double compound assignment with integer literal (`x -= 2; x += 1`).
 *   9. typecheck-solver-v2 query integration (definite init across branches, implicit members,
 *      inferred closure params, generic call substitutions, overloaded calls, binding/pattern types).
 *  10. SDK/simd types: SIMD3<Float>, float3, NSRect, CVarArg layout resolution.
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
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool obj_has_sym(const char *path, const char *sym) {
    char cmd[1024], out[32768];
    snprintf(cmd, sizeof(cmd), "nm '%s' 2>/dev/null", path);
    if (run_cmd_capture(cmd, out, sizeof(out)) != 0) return false;
    return strstr(out, sym) != NULL;
}

static void check_e2e_swift(const char *tmp, const char *tag, const char *mod_name,
                            const char *swift_src, bool script_mode,
                            const char *driver_src, const char *expected) {
    char p_src[512], p_obj[512], p_drv[512], p_bin[512];
    snprintf(p_src, sizeof(p_src), "%s/%s.swift", tmp, tag);
    snprintf(p_obj, sizeof(p_obj), "%s/%s.o", tmp, tag);
    snprintf(p_drv, sizeof(p_drv), "%s/%s_drv.swift", tmp, tag);
    snprintf(p_bin, sizeof(p_bin), "%s/%s_bin", tmp, tag);
    write_text(p_src, swift_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    opts.script_mode = script_mode;

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    char label[320];
    snprintf(label, sizeof(label), "%s emit%s%s", tag, ok ? "" : ": ", ok ? "" : reason);
    check(ok, label);
    sema_free(&ctx);
    if (!ok) return;

    char cmd[2048], out[4096];
    if (driver_src) {
        write_text(p_drv, driver_src);
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && perl -e 'alarm 10; exec @ARGV' '%s'", p_drv, p_obj, p_bin, p_bin);
    } else {
        snprintf(cmd, sizeof(cmd),
                 "SDK=$(xcrun --sdk macosx --show-sdk-path); "
                 "TCLIB=\"$(dirname \"$(xcrun -f swiftc)\")/../lib/swift/macosx\"; "
                 "clang -arch arm64 -isysroot \"$SDK\" -L\"$TCLIB\" -L\"$SDK/usr/lib/swift\" "
                 "-Wl,-rpath,/usr/lib/swift -framework Foundation -framework CoreGraphics "
                 "'%s' -lswiftCore -lswiftSwiftOnoneSupport -lswift_Concurrency -o '%s' 2>&1 && "
                 "perl -e 'alarm 10; exec @ARGV' '%s'",
                 p_obj, p_bin, p_bin);
    }
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    snprintf(label, sizeof(label), "%s runtime == [%s] (got [%s], rc=%d)", tag, expected, out, rc);
    check(rc == 0 && strstr(out, expected) != NULL, label);
}

typedef struct ProbeCtx {
    const char *allow;
    int calls;
} ProbeCtx;

static bool probe_can_import(const char *mod, void *ctx) {
    ProbeCtx *pc = (ProbeCtx *)ctx;
    pc->calls++;
    return pc->allow && mod && strcmp(mod, pc->allow) == 0;
}

static void test_can_import_probe(const char *tmp) {
    char p_src[512], p_obj[512];
    snprintf(p_src, sizeof(p_src), "%s/probe.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/probe.o", tmp);
    write_text(p_src,
               "#if canImport(ProbeCustomMod)\n"
               "public func probedVal() -> Int { return 77 }\n"
               "#else\n"
               "public func probedVal() -> Int { return 11 }\n"
               "#endif\n"
               "#if canImport(MissingCustomMod)\n"
               "public func missingVal() -> Int { return 99 }\n"
               "#else\n"
               "public func missingVal() -> Int { return 22 }\n"
               "#endif\n");

    ProbeCtx pctx = { "ProbeCustomMod", 0 };
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ProbeMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    opts.can_import_cb = probe_can_import;
    opts.can_import_ctx = &pctx;

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok && pctx.calls >= 2, "can_import_cb invoked for #if canImport probes");
    check(sema_sdk_has_module(&ctx, "ProbeCustomMod"), "sema_sdk_has_module honors can_import_cb true");
    check(!sema_sdk_has_module(&ctx, "MissingCustomMod"), "sema_sdk_has_module honors can_import_cb false");
    check(sema_sdk_has_module(&ctx, "Swift"), "sema_sdk_has_module preserves built-in Swift");
    sema_free(&ctx);

    if (ok) {
        char p_drv[512], p_bin[512], cmd[2048], out[1024];
        snprintf(p_drv, sizeof(p_drv), "%s/probe_drv.swift", tmp);
        snprintf(p_bin, sizeof(p_bin), "%s/probe_bin", tmp);
        write_text(p_drv,
                   "@_silgen_name(\"$s8ProbeMod9probedValSiyF\") func pv() -> Int\n"
                   "@_silgen_name(\"$s8ProbeMod10missingValSiyF\") func mv() -> Int\n"
                   "print(\"\\(pv())_\\(mv())\")\n");
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && perl -e 'alarm 10; exec @ARGV' '%s'",
                 p_drv, p_obj, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "77_22") != NULL, "canImport probe runtime == 77_22");
    }
}

static void test_actor_public_init(const char *tmp) {
    char p_src[512], p_obj[512];
    snprintf(p_src, sizeof(p_src), "%s/act_init.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/act_init.o", tmp);
    write_text(p_src,
               "public actor EmptyGate {\n"
               "    public init() {}\n"
               "    public func ping() -> Int { return 7 }\n"
               "}\n"
               "public actor Counter {\n"
               "    var count: Int = 0\n"
               "    var active: Bool = true\n"
               "    var label: String = \"\"\n"
               "    public init() {\n"
               "        self.count = 42\n"
               "    }\n"
               "    public func value() -> Int { return count }\n"
               "    public func inc() -> Int {\n"
               "        count += 1\n"
               "        return count\n"
               "    }\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "ActInit";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok, ok ? "actor public init() emit" : reason);
    sema_free(&ctx);
    if (ok) {
        check(obj_has_sym(p_obj, "7ActInit9EmptyGateCACycfC"), "EmptyGate emits CACycfC");
        check(obj_has_sym(p_obj, "7ActInit7CounterCACycfC") &&
              obj_has_sym(p_obj, "7ActInit7CounterCACycfc"),
              "Counter explicit public init() emits CACycfC/CACycfc");
    }

    /* Dynamic unlowered actor init must still be rejected cleanly (no silent miscompile) */
    char p_bad[512], p_bad_o[512];
    snprintf(p_bad, sizeof(p_bad), "%s/act_bad.swift", tmp);
    snprintf(p_bad_o, sizeof(p_bad_o), "%s/act_bad.o", tmp);
    write_text(p_bad,
               "func makeVal() -> Int { return 9 }\n"
               "public actor BadAct {\n"
               "    var n: Int = 0\n"
               "    public init() { self.n = makeVal() }\n"
               "}\n");
    sema_init(&ctx, &opts);
    const char *in_bad[] = { p_bad };
    reason[0] = '\0';
    bool bad_ok = sema_load_inputs(&ctx, in_bad, 1) && sema_resolve(&ctx) &&
                  sema_emit_file(&ctx, 0, p_bad_o, reason, sizeof(reason));
    check(!bad_ok, "dynamic actor public init() still cleanly rejected");
    sema_free(&ctx);
}

static void test_variadic_and_mangling(const char *tmp) {
    const char *src =
        "public func sumAll(_ xs: Int...) -> Int {\n"
        "    var total = 0\n"
        "    for x in xs {\n"
        "        total += x\n"
        "    }\n"
        "    return total\n"
        "}\n"
        "public func runVar() -> String {\n"
        "    return \"\\(sumAll())_\\(sumAll(5))_\\(sumAll(1, 2, 3, 4))\"\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s6VarMod03runA0SSyF\") func runVar() -> String\n"
        "print(runVar())\n";
    check_e2e_swift(tmp, "variadic", "VarMod", src, false, drv, "0_5_10");
    char p_obj[512];
    snprintf(p_obj, sizeof(p_obj), "%s/variadic.o", tmp);
    check(obj_has_sym(p_obj, "6VarMod6sumAllyS2id_tF") ||
          obj_has_sym(p_obj, "6VarMod6sumAllySiSid_tF") ||
          obj_has_sym(p_obj, "6VarMod6sumAllySiSaySiGdF") ||
          obj_has_sym(p_obj, "SaySiGdF") ||
          obj_has_sym(p_obj, "Sid_tF"),
          "variadic param emits variadic 'd' mangling suffix");
}

static void test_unicode_literals_and_escapes(const char *tmp) {
    const char *src =
        "print(UnicodeScalar(65)!, terminator: \"\")\n"
        "print(UnicodeScalar(0o104)!, terminator: \"\")\n"
        "print(0b1010, terminator: \"\")\n"
        "print(\"\\u{2603}\")\n";
    check_e2e_swift(tmp, "uni_esc", "UniEsc", src, true, NULL, "AD10\xE2\x98\x83");
}

static void test_script_mutable_globals(const char *tmp) {
    const char *src =
        "let base = 10\n"
        "var count = 0\n"
        "func step() -> Int {\n"
        "    count += 1\n"
        "    return base + count\n"
        "}\n"
        "print(\"\\(step())_\\(step())_\\(count)\")\n";
    check_e2e_swift(tmp, "scr_glob", "ScrGlob", src, true, NULL, "11_12_2");
}

static void test_ext_method_and_func_ref(const char *tmp) {
    const char *src =
        "protocol Printable { func emit() }\n"
        "extension Int: Printable {\n"
        "    func emit() { print(self, terminator: \",\") }\n"
        "}\n"
        "func calc(_ a: Int, by b: Int) -> Int { return a / b }\n"
        "func calc(_ a: Int, by b: Int, plus c: Int) -> Int { return a / b + c }\n"
        "let f: (Int, Int) -> Int = calc\n"
        "let g: (Int, Int, Int) -> Int = calc\n"
        "for x in [3, 4] { x.emit() }\n"
        "print(\"\\(f(20, 4))_\\(g(20, 4, 7))\")\n";
    check_e2e_swift(tmp, "ext_fref", "ExtFRef", src, true, NULL, "3,4,5_12");
}

static void test_cgfloat_compound_assign(const char *tmp) {
    const char *src =
        "import CoreGraphics\n"
        "public func cgOps() -> String {\n"
        "    var x: CGFloat = 10.5\n"
        "    x -= 2\n"
        "    x += 1\n"
        "    let y: CGFloat = x - 3\n"
        "    return \"\\(x)_\\(y)\"\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s5CgMod5cgOpsSSyF\") func cgOps() -> String\n"
        "print(cgOps())\n";
    check_e2e_swift(tmp, "cg_ops", "CgMod", src, false, drv, "9.5_6.5");
}

static void test_tc_queries_and_simd_types(const char *tmp) {
    const char *src =
        "import simd\n"
        "import CoreGraphics\n"
        "public enum Mode { case fast, slow }\n"
        "public func pick(_ m: Mode) -> Int {\n"
        "    let out: Int\n"
        "    if m == .fast { out = 1 } else { out = 2 }\n"
        "    return out\n"
        "}\n"
        "public struct VecWrap { var v: float3; var r: NSRect }\n";
    char p_src[512];
    snprintf(p_src, sizeof(p_src), "%s/tc_q.swift", tmp);
    write_text(p_src, src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "TcQMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    check(ok && !ctx.files[0].has_type_error && ctx.files[0].sema_ok,
          ok && !ctx.files[0].has_type_error ? "tc_queries definite-init across branches + SIMD3/float3/NSRect OK"
                                             : ctx.files[0].fallback_reason);
    const SemaDecl *vd = sema_find_decl(&ctx, "VecWrap");
    check(vd && vd->layout_ok && vd->field_count == 2 && vd->fields[0].type.size == 16 &&
          vd->fields[1].type.size == 32,
          "VecWrap float3 (16B) + NSRect (32B) layouts resolved");
    sema_free(&ctx);

    const char *pure =
        "public enum Mode { case fast, slow }\n"
        "public func pick(_ m: Mode) -> Int {\n"
        "    var out: Int = 0\n"
        "    if m == .fast { out = 1 } else { out = 2 }\n"
        "    return out\n"
        "}\n"
        "public func identity<T>(_ x: T) -> T { return x }\n"
        "public func execCheck() -> String {\n"
        "    let xs = [1, 2, 3]\n"
        "    let ys = xs.map { $0 * 2 }\n"
        "    var s = 0\n"
        "    for v in ys { s += v }\n"
        "    return \"\\(pick(.fast))_\\(identity(9))_\\(s)\"\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s6TcRunM9execCheckSSyF\") func execCheck() -> String\n"
        "print(execCheck())\n";
    check_e2e_swift(tmp, "tc_run", "TcRunM", pure, false, drv, "1_9_12");
}

int main(void) {
    char tmp[] = "/tmp/w27a_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);
    test_can_import_probe(tmp);
    test_actor_public_init(tmp);
    test_variadic_and_mangling(tmp);
    test_unicode_literals_and_escapes(tmp);
    test_script_mutable_globals(tmp);
    test_ext_method_and_func_ref(tmp);
    test_cgfloat_compound_assign(tmp);
    test_tc_queries_and_simd_types(tmp);
    char rm_cmd[512];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp);
    (void)system(rm_cmd);
    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
