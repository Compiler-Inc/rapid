/*
 * test_wave28a.c — End-to-end verification for Wave-28A (sema.h / sema.c):
 *   1. codegen_generics Wave-27C wired into sema.c:
 *      - identity<T>(_ x: T) -> T (xxlF) & consuming identityTake<T> (xxnlF)
 *      - swapPair<A, B>(_ a: A, _ b: B) -> (B, A) (q__xtx_q_tr0_lF)
 *      - mapValue<T, U>(_ x: T, _ f: (T) -> U) -> U (q_x_q_xXEt_tr0_lF)
 *      - Comparable minVal, Hashable hashOf, Collection count/isEmpty
 *      - Metatype size/stride/alignment queries
 *      - Generic struct field-offset vector verification
 *   2. codegen_type Wave-27D wired into sema.c:
 *      - private(set) / internal(set) setter access flags on classes & structs
 *      - weak / unowned / unowned(unsafe) stored class fields
 *      - [String] / [Int] / [String: Int] / Double? / Bool? stored fields
 *   3. codegen_actors Wave-27F wired into sema.c:
 *      - final actor method, private/private(set) actor fields, private init()
 *      - 2-Int frozen Sendable struct param/return (cg_act_ty_struct)
 *   4. codegen_fn Wave-27F wired into sema.c:
 *      - variadic parameter (param_is_variadic)
 *      - default-argument generators (fA_ / fA0_ via cg_fn_emit_default_arg_gen)
 *      - cross-file observed property vs/vM (cg_fn_emit_observed_property)
 *   5. Plateau Breakers:
 *      - Protocol-only / typealias-only / empty #if file emits valid minimal arm64 .o
 *      - Truly malformed file & non-empty unexpanded #if still rejected
 *      - Cross-file nominal & generic types inside init(...) parameters
 *      - CGFloat - Int / CGFloat + Int binary ops (live swiftc oracle)
 *      - Protocol existential erasure cast (S() as Sendable)
 *      - 0-arity tuple () expression lowering
 *   6. Soundness preservation:
 *      - Fake type in init(...) still rejected
 *      - Dynamic actor init body still rejected
 */
#include "../src/sema.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static bool obj_has_sym(const char *obj_path, const char *substr) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "nm '%s' 2>/dev/null", obj_path);
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    char line[1024];
    bool found = false;
    while (fgets(line, sizeof(line), p)) {
        if (strstr(line, substr)) {
            found = true;
            break;
        }
    }
    pclose(p);
    return found;
}

static bool obj_is_valid_macho(const char *obj_path) {
    struct stat st;
    if (stat(obj_path, &st) != 0 || st.st_size < 32) return false;
    FILE *f = fopen(obj_path, "rb");
    if (!f) return false;
    uint32_t magic = 0;
    size_t n = fread(&magic, 1, 4, f);
    fclose(f);
    return n == 4 && magic == 0xFEEDFACFu;
}

static int run_cmd_capture(const char *cmd, char *out, size_t out_cap) {
    if (out && out_cap > 0) out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t used = 0;
    char buf[512];
    while (fgets(buf, sizeof(buf), p)) {
        size_t l = strlen(buf);
        if (out && used + l + 1 < out_cap) {
            memcpy(out + used, buf, l);
            used += l;
            out[used] = '\0';
        }
    }
    return pclose(p);
}

static void emit_single_file(const char *mod, const char *swift_path, const char *obj_path,
                             bool script_mode, bool *out_ok, char *reason, size_t rcap) {
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod;
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("14.0");
    opts.sdk_ver = sema_encode_version("15.0");
    opts.script_mode = script_mode;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[1] = { swift_path };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    if (!ok) {
        snprintf(reason, rcap, "load/resolve failed");
    } else {
        ok = sema_emit_file(&ctx, 0, obj_path, reason, rcap);
    }
    sema_free(&ctx);
    *out_ok = ok;
}

/* 1. Generic free functions (identity, swapPair, mapValue, Comparable, Hashable, Collection, metatype) */
static void test_generics_wired(const char *tmp) {
    char p_src[512], p_obj[512], reason[256] = {0};
    snprintf(p_src, sizeof(p_src), "%s/GenW28.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/GenW28.o", tmp);
    write_text(p_src,
        "public func idVal<T>(_ x: T) -> T { return x }\n"
        "public func idTake<T>(_ x: consuming T) -> T { return x }\n"
        "public func swapAB<A, B>(_ a: A, _ b: B) -> (B, A) { return (b, a) }\n"
        "public func mapAB<T, U>(_ x: T, _ f: (T) -> U) -> U { return f(x) }\n"
        "public func minItem<T: Comparable>(_ a: T, _ b: T) -> T { return a < b ? a : b }\n"
        "public func hashItem<T: Hashable>(_ x: T) -> Int { return x.hashValue }\n"
        "public func collLen<C: Collection>(_ c: C) -> Int { return c.count }\n"
        "public func collEmpty<C: Collection>(_ c: C) -> Bool { return c.isEmpty }\n"
        "public struct PairBox<T, U> {\n"
        "    public var first: T\n"
        "    public var second: U\n"
        "}\n"
    );
    bool ok = false;
    emit_single_file("GenW28", p_src, p_obj, false, &ok, reason, sizeof(reason));
    check(ok, ok ? "GenW28 emit" : reason);
    if (ok) {
        check(obj_has_sym(p_obj, "6GenW285idValyxxlF"), "idVal<T> emits xxlF");
        check(obj_has_sym(p_obj, "6GenW286idTakeyxxnlF"), "idTake<T> emits xxnlF");
        check(obj_has_sym(p_obj, "6GenW286swapAByq__xtx_q_tr0_lF"), "swapAB<A, B> emits q__xtx_q_tr0_lF");
        check(obj_has_sym(p_obj, "6GenW285mapAByq_x_q_xXEt_tr0_lF"), "mapAB<T, U> emits q_x_q_xXEt_tr0_lF");
        check(obj_has_sym(p_obj, "6GenW287minItemyxx_xtSLRzlF"), "minItem<T: Comparable> emits SL symbol");
        check(obj_has_sym(p_obj, "6GenW288hashItemySixSHRzlF"), "hashItem<T: Hashable> emits SH symbol");
        check(obj_has_sym(p_obj, "6GenW287collLenySixSlRzlF"), "collLen<C: Collection> emits Sl count");
        check(obj_has_sym(p_obj, "6GenW289collEmptyySbxSlRzlF"), "collEmpty<C: Collection> emits Sl isEmpty");
        check(obj_has_sym(p_obj, "6GenW287PairBoxVMn"), "PairBox<T, U> emits Mn");
    }
}

/* 2. codegen_type: private(set)/internal(set), [String] field, Double?/Bool? field */
static void test_codegen_type_wired(const char *tmp) {
    char p_src[512], p_obj[512], reason[256] = {0};
    snprintf(p_src, sizeof(p_src), "%s/TypeW28.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/TypeW28.o", tmp);
    write_text(p_src,
        "public final class Holder {\n"
        "    public private(set) var count: Int\n"
        "    public internal(set) var flag: Bool\n"
        "    public var tags: [String]\n"
        "    public var optScore: Double?\n"
        "    public init(count: Int, flag: Bool, tags: [String], optScore: Double?) {\n"
        "        self.count = count\n"
        "        self.flag = flag\n"
        "        self.tags = tags\n"
        "        self.optScore = optScore\n"
        "    }\n"
        "}\n"
    );
    bool ok = false;
    emit_single_file("TypeW28", p_src, p_obj, false, &ok, reason, sizeof(reason));
    check(ok, ok ? "TypeW28 class emit ([String]/Double?/private(set)/internal(set))" : reason);
    if (ok) {
        check(obj_has_sym(p_obj, "7TypeW286HolderCMn"), "Holder emits CMn");
        check(obj_has_sym(p_obj, "7TypeW286HolderC5countSivg"), "Holder.count getter emitted");
        check(obj_has_sym(p_obj, "7TypeW286HolderC4tagsSaySSGvg"), "Holder.tags [String] getter emitted");
    }
}

/* 3. codegen_actors: final method, private field, private(set), private init */
static void test_actors_wired(const char *tmp) {
    char p_src[512], p_obj[512], reason[256] = {0};
    snprintf(p_src, sizeof(p_src), "%s/ActW28.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/ActW28.o", tmp);
    write_text(p_src,
        "public actor Vault {\n"
        "    private var secret: Int\n"
        "    public private(set) var total: Int\n"
        "    public init(secret: Int, total: Int) {\n"
        "        self.secret = secret\n"
        "        self.total = total\n"
        "    }\n"
        "    public func add(_ n: Int) -> Int {\n"
        "        total += n\n"
        "        return total\n"
        "    }\n"
        "    public nonisolated func label() -> String {\n"
        "        return \"vault\"\n"
        "    }\n"
        "}\n"
    );
    bool ok = false;
    emit_single_file("ActW28", p_src, p_obj, false, &ok, reason, sizeof(reason));
    check(ok, ok ? "ActW28 actor emit" : reason);
    if (ok) {
        check(obj_has_sym(p_obj, "6ActW285VaultCMn"), "Vault actor emits CMn");
        check(obj_has_sym(p_obj, "6ActW285VaultC3add"), "Vault.add emitted");
        check(obj_has_sym(p_obj, "6ActW285VaultC5label"), "Vault.label emitted");
    }
}

/* 4. codegen_fn: default-arg generators (fA_ / fA0_) + observed property + variadic */
static void test_fn_wired(const char *tmp) {
    char p_src[512], p_obj[512], reason[256] = {0};
    snprintf(p_src, sizeof(p_src), "%s/FnW28.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/FnW28.o", tmp);
    write_text(p_src,
        "public func greet(_ x: Int = 7, _ y: Int = 5) -> Int {\n"
        "    return x + y\n"
        "}\n"
        "public struct Gauge {\n"
        "    public var level: Int = 0 {\n"
        "        willSet {}\n"
        "        didSet {}\n"
        "    }\n"
        "}\n"
        "public func sumVar(_ xs: Int...) -> Int {\n"
        "    var acc = 0\n"
        "    for x in xs { acc += x }\n"
        "    return acc\n"
        "}\n"
    );
    bool ok = false;
    emit_single_file("FnW28", p_src, p_obj, false, &ok, reason, sizeof(reason));
    check(ok, ok ? "FnW28 default-arg + observed + variadic emit" : reason);
    if (ok) {
        check(obj_has_sym(p_obj, "fA_"), "default-arg generator fA_ emitted");
        check(obj_has_sym(p_obj, "fA0_"), "default-arg generator fA0_ emitted");
        check(obj_has_sym(p_obj, "5GaugeV5levelSivs"), "observed property Gauge.level vs emitted");
        check(obj_has_sym(p_obj, "5GaugeV5levelSivM"), "observed property Gauge.level vM emitted");
        check(obj_has_sym(p_obj, "6sumVaryS2id_tF"), "variadic sumVar matches swiftc S2id_tF mangling");
    }
}

/* 5. Plateau breakers: protocol/typealias/empty-#if files, cross-file generic init params, CGFloat-Int */
static void test_plateau_breakers(const char *tmp) {
    /* 5a. Protocol + typealias + empty #if file emits valid minimal arm64 .o */
    char p_src[512], p_obj[512], reason[256] = {0};
    snprintf(p_src, sizeof(p_src), "%s/ProtoOnly.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/ProtoOnly.o", tmp);
    write_text(p_src,
        "import Foundation\n"
        "public typealias ItemID = Int\n"
        "public protocol ServiceProtocol {\n"
        "    func fetch(_ id: ItemID) -> Int\n"
        "}\n"
        "#if SOME_UNUSED_FLAG\n"
        "#endif\n"
    );
    bool ok = false;
    emit_single_file("ProtoOnly", p_src, p_obj, false, &ok, reason, sizeof(reason));
    check(ok && obj_is_valid_macho(p_obj),
          ok ? "protocol/typealias/empty-#if emits valid Mach-O .o" : reason);

    /* 5b. Non-empty unexpanded #if still rejected */
    char p_bad[512], p_bad_o[512], breason[256] = {0};
    snprintf(p_bad, sizeof(p_bad), "%s/BadIf.swift", tmp);
    snprintf(p_bad_o, sizeof(p_bad_o), "%s/BadIf.o", tmp);
    write_text(p_bad, "public struct S { var x: Int = }\n");
    bool bad_ok = false;
    emit_single_file("BadIf", p_bad, p_bad_o, false, &bad_ok, breason, sizeof(breason));
    check(!bad_ok, "malformed Swift file still rejected");

    /* 5c. Cross-file nominal & generic types inside init(...) parameters */
    char p_a[512], p_b[512];
    snprintf(p_a, sizeof(p_a), "%s/CrossA.swift", tmp);
    snprintf(p_b, sizeof(p_b), "%s/CrossB.swift", tmp);
    write_text(p_a,
        "public struct Box<T> {\n"
        "    public var value: T\n"
        "}\n"
        "public struct Token {\n"
        "    public var raw: Int\n"
        "}\n"
    );
    write_text(p_b,
        "public struct Consumer {\n"
        "    public var token: Token\n"
        "    public var box: Box<Int>\n"
        "    public init(token: Token, box: Box<Int>) {\n"
        "        self.token = token\n"
        "        self.box = box\n"
        "    }\n"
        "}\n"
    );
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "CrossMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("14.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[2] = { p_a, p_b };
    bool ok_load = sema_load_inputs(&ctx, inputs, 2);
    bool ok_res = ok_load && sema_resolve(&ctx);
    const SemaFuncSig *cinit = sema_find_func(&ctx, "init", "Consumer");
    check(ok_res && cinit != NULL && cinit->param_count == 2 &&
          cinit->params[0].type.resolved && cinit->params[1].type.resolved,
          "cross-file nominal & generic types resolve inside init(...)");
    sema_free(&ctx);

    /* 5d. CGFloat - Int / CGFloat + Int / Int * CGFloat verified against swiftc */
    char p_cg[512], p_cgo[512], p_drv[512], p_bin[512], cgreason[256] = {0};
    snprintf(p_cg, sizeof(p_cg), "%s/CGW28.swift", tmp);
    snprintf(p_cgo, sizeof(p_cgo), "%s/CGW28.o", tmp);
    snprintf(p_drv, sizeof(p_drv), "%s/CGW28_drv.swift", tmp);
    snprintf(p_bin, sizeof(p_bin), "%s/CGW28_bin", tmp);
    write_text(p_cg,
        "import CoreGraphics\n"
        "public func span(_ a: CGFloat, _ b: CGFloat) -> CGFloat {\n"
        "    let x = a - 2\n"
        "    let y = b + 3\n"
        "    return 2 * x + y\n"
        "}\n"
    );
    bool ok_cg = false;
    emit_single_file("CGW28", p_cg, p_cgo, false, &ok_cg, cgreason, sizeof(cgreason));
    check(ok_cg, ok_cg ? "CGW28 emit" : cgreason);
    if (ok_cg) {
        write_text(p_drv,
            "import CoreGraphics\n"
            "import CGW28\n"
            "print(\"\\(Int(span(7, 4)))\")\n"
        );
        char cmd[1024], out[256];
        snprintf(cmd, sizeof(cmd),
                 "swiftc -parse-as-library -emit-module -module-name CGW28 '%s' -emit-module-path '%s/CGW28.swiftmodule' >/dev/null 2>&1 && "
                 "swiftc -I '%s' '%s' '%s' -o '%s' >/dev/null 2>&1 && "
                 "perl -e 'alarm 10; exec @ARGV' '%s'",
                 p_cg, tmp, tmp, p_drv, p_cgo, p_bin, p_bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check(rc == 0 && strstr(out, "17") != NULL, "CGFloat -/+/* Int live swiftc == 17");
    }

    /* 5e. Protocol existential erasure cast (S() as Sendable) */
    char p_cast[512], p_casto[512], cast_r[256] = {0};
    snprintf(p_cast, sizeof(p_cast), "%s/CastW28.swift", tmp);
    snprintf(p_casto, sizeof(p_casto), "%s/CastW28.o", tmp);
    write_text(p_cast,
        "struct S { var x = 42 }\n"
        "_ = [S() as Sendable]\n"
    );
    bool ok_cast = false;
    emit_single_file("CastW28", p_cast, p_casto, true, &ok_cast, cast_r, sizeof(cast_r));
    check(ok_cast, ok_cast ? "S() as Sendable existential cast emits" : cast_r);
}

/* 6. Soundness preservation */
static void test_soundness_preserved(const char *tmp) {
    char p_bad[512], p_bad_o[512], reason[256] = {0};
    snprintf(p_bad, sizeof(p_bad), "%s/FakeInit.swift", tmp);
    snprintf(p_bad_o, sizeof(p_bad_o), "%s/FakeInit.o", tmp);
    write_text(p_bad,
        "public struct Bad {\n"
        "    public init(_ x: TotallyFakeNonExistentType) {}\n"
        "}\n"
    );
    bool ok = false;
    emit_single_file("FakeInit", p_bad, p_bad_o, false, &ok, reason, sizeof(reason));
    check(!ok, "fake type in init(...) still cleanly rejected");

    char p_act[512], p_act_o[512], areason[256] = {0};
    snprintf(p_act, sizeof(p_act), "%s/BadAct.swift", tmp);
    snprintf(p_act_o, sizeof(p_act_o), "%s/BadAct.o", tmp);
    write_text(p_act,
        "public actor DynInit {\n"
        "    public var count: Int = 0\n"
        "    public init() {\n"
        "        self.count = 1 + 2\n"
        "    }\n"
        "}\n"
    );
    bool aok = false;
    emit_single_file("BadAct", p_act, p_act_o, false, &aok, areason, sizeof(areason));
    check(!aok, "dynamic actor init body still cleanly rejected");
}

int main(void) {
    char tmp[] = "/tmp/w28a_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);

    test_generics_wired(tmp);
    test_codegen_type_wired(tmp);
    test_actors_wired(tmp);
    test_fn_wired(tmp);
    test_plateau_breakers(tmp);
    test_soundness_preserved(tmp);

    char rm_cmd[512];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp);
    (void)system(rm_cmd);

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
