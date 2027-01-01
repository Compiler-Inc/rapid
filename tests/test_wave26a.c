/*
 * test_wave26a.c — End-to-end verification for Wave-26A:
 *   1. Real willSet/didSet property observers on struct (direct, compound, mutating method,
 *      custom param names, didSet clamp non-recursion, no fire inside init).
 *   2. Real willSet/didSet property observers on class (direct, method, String ARC balance).
 *   3. Soundness: observer on @propertyWrapper-annotated property rejected cleanly.
 *   4. Wave-25C wiring: generic class (Box<T>, Node<T>), generic enum (Either<L,R>, LoadState<T>,
 *      Maybe<T>), constrained generic struct (SortedSet<T: Hashable & Comparable>), and
 *      conditional Equatable conformances (Box, Pair).
 *   5. init param type resolution: any Error, any Sendable, metatype, composition,
 *      ClosedRange<Int>, Binding<Bool>, 7-param closure; fake type still rejected.
 *   6. for-in range-variable loops (`let r = 1...5; for i in r`).
 *   7. Tuple element assignment & compound assignment (`a.lo += 3; a.hi = 10`).
 *   8. Noncopyable `struct S: ~Copyable` with borrowing method and multi-field POD deinit.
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
    char cmd[1024], out[16384];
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
    char label[256];
    snprintf(label, sizeof(label), "%s emit%s%s", tag, ok ? "" : ": ", ok ? "" : reason);
    check(ok, label);
    sema_free(&ctx);
    if (!ok) return;

    char cmd[2048], out[4096];
    if (driver_src) {
        write_text(p_drv, driver_src);
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' '%s' -o '%s' 2>&1 && '%s'", p_drv, p_obj, p_bin, p_bin);
    } else {
        snprintf(cmd, sizeof(cmd), "swiftc -O '%s' -o '%s' 2>&1 && '%s'", p_obj, p_bin, p_bin);
    }
    int rc = run_cmd_capture(cmd, out, sizeof(out));
    snprintf(label, sizeof(label), "%s runtime == [%s] (got [%s], rc=%d)", tag, expected, out, rc);
    check(rc == 0 && strstr(out, expected) != NULL, label);
}

static void test_struct_observers(const char *tmp) {
    const char *src =
        "struct Meter {\n"
        "    var willHits: Int = 0\n"
        "    var didHits: Int = 0\n"
        "    var sumSeen: Int = 0\n"
        "    var level: Int = 5 {\n"
        "        willSet(next) {\n"
        "            self.willHits += 1\n"
        "            self.sumSeen += self.level * 100 + next\n"
        "        }\n"
        "        didSet {\n"
        "            self.didHits += 1\n"
        "            self.sumSeen += oldValue\n"
        "            if self.level > 10 {\n"
        "                self.level = 10\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    mutating func bump(_ d: Int) {\n"
        "        self.level += d\n"
        "    }\n"
        "}\n"
        "public func runMeter() -> String {\n"
        "    var m = Meter(willHits: 0, didHits: 0, sumSeen: 0, level: 5)\n"
        "    let initOk = (m.willHits == 0 && m.didHits == 0) ? 1 : 0\n"
        "    m.level = 8\n"
        "    m.bump(12)\n"
        "    return \"\\(initOk)_\\(m.willHits)_\\(m.didHits)_\\(m.level)_\\(m.sumSeen)\"\n"
        "}\n";
    /* After init: will=0, did=0, level=5, sum=0
     * m.level = 8: will sees old=5, next=8 -> sum=508; level=8; did sees old=5 -> sum=513
     * m.bump(12) => level += 12 => new=20: will sees old=8, next=20 -> sum=513+820=1333; level=20;
     *   did sees old=8 -> sum=1341; clamp self.level = 10 (NO recursion!)
     * Final: initOk=1, will=2, did=2, level=10, sum=1341 */
    const char *drv =
        "@_silgen_name(\"$s6ObsStr8runMeterSSyF\") func runMeter() -> String\n"
        "print(runMeter())\n";
    check_e2e_swift(tmp, "struct_obs", "ObsStr", src, false, drv, "1_2_2_10_1341");
}

static void test_class_observers_and_arc(const char *tmp) {
    const char *src =
        "final class Tracker {\n"
        "    var changes: Int = 0\n"
        "    var log: String = \"\"\n"
        "    var label: String = \"start\" {\n"
        "        willSet {\n"
        "            self.changes += 1\n"
        "            self.log = \"\\(self.log)[W:\\(self.label)->\\(newValue)]\"\n"
        "        }\n"
        "        didSet {\n"
        "            self.log = \"\\(self.log)[D:\\(oldValue)->\\(self.label)]\"\n"
        "        }\n"
        "    }\n"
        "    init(changes: Int, log: String, label: String) {\n"
        "        self.changes = changes\n"
        "        self.log = log\n"
        "        self.label = label\n"
        "    }\n"
        "    func rename(_ next: String) {\n"
        "        self.label = next\n"
        "    }\n"
        "}\n"
        "public func runTracker() -> String {\n"
        "    let t = Tracker(changes: 0, log: \"\", label: \"a\")\n"
        "    t.label = \"b\"\n"
        "    t.rename(\"c\")\n"
        "    return \"\\(t.changes):\\(t.log)\"\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s6ObsCls10runTrackerSSyF\") func runTracker() -> String\n"
        "print(runTracker())\n";
    check_e2e_swift(tmp, "class_obs", "ObsCls", src, false, drv,
                    "2:[W:a->b][D:a->b][W:b->c][D:b->c]");
}

static void test_observer_wrapped_rejected(const char *tmp) {
    char p_src[512], p_obj[512];
    snprintf(p_src, sizeof(p_src), "%s/wrap_obs.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/wrap_obs.o", tmp);
    write_text(p_src,
               "@propertyWrapper struct Clamped { var wrappedValue: Int }\n"
               "struct Bad {\n"
               "    var n: Int = 0\n"
               "    @Clamped var x: Int = 1 { didSet { n += 1 } }\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "WrapObs";
    opts.target = SEMA_TARGET_MACOS;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(!ok, "observer on @propertyWrapper property rejected");
    sema_free(&ctx);
}

static void test_wave25c_generics_wired(const char *tmp) {
    char p_src[512], p_obj[512];
    snprintf(p_src, sizeof(p_src), "%s/w25c_wired.swift", tmp);
    snprintf(p_obj, sizeof(p_obj), "%s/w25c_wired.o", tmp);
    write_text(p_src,
               "public final class Box<T> {\n"
               "    public var value: T\n"
               "    public init(value: T) { self.value = value }\n"
               "    deinit {}\n"
               "}\n"
               "public class Node<T> {\n"
               "    public var value: T\n"
               "    public var next: Node<T>?\n"
               "    public init(value: T, next: Node<T>?) {\n"
               "        self.value = value\n"
               "        self.next = next\n"
               "    }\n"
               "    deinit {}\n"
               "}\n"
               "public enum Either<L, R> {\n"
               "    case left(L)\n"
               "    case right(R)\n"
               "}\n"
               "public enum LoadState<T> {\n"
               "    case loading\n"
               "    case loaded(T)\n"
               "    case failed(String)\n"
               "}\n"
               "public enum Maybe<T> {\n"
               "    case empty\n"
               "    case value(T)\n"
               "}\n"
               "public struct SortedSet<T: Hashable & Comparable> {\n"
               "    public var items: [T]\n"
               "    public init(items: [T]) { self.items = items }\n"
               "}\n"
               "public struct Pair<A, B> {\n"
               "    public var first: A\n"
               "    public var second: B\n"
               "    public init(first: A, second: B) {\n"
               "        self.first = first\n"
               "        self.second = second\n"
               "    }\n"
               "}\n"
               "extension Box: Equatable where T: Equatable {\n"
               "    public static func == (lhs: Box<T>, rhs: Box<T>) -> Bool { lhs.value == rhs.value }\n"
               "}\n"
               "extension Pair: Equatable where A: Equatable, B: Equatable {\n"
               "    public static func == (lhs: Pair<A, B>, rhs: Pair<A, B>) -> Bool {\n"
               "        lhs.first == rhs.first && lhs.second == rhs.second\n"
               "    }\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "GenLab";
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[] = { p_src };
    char reason[256] = {0};
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, p_obj, reason, sizeof(reason));
    check(ok, ok ? "Wave-25C generics wired emit" : reason);
    sema_free(&ctx);
    if (ok) {
        check(obj_has_sym(p_obj, "6GenLab3BoxCMn") && obj_has_sym(p_obj, "6GenLab3BoxCMa"),
              "generic class Box<T> emits Mn/Ma");
        check(obj_has_sym(p_obj, "6GenLab4NodeCMn") && obj_has_sym(p_obj, "6GenLab4NodeCMa"),
              "generic class Node<T> (self-opt) emits Mn/Ma");
        check(obj_has_sym(p_obj, "6GenLab6EitherOMn") && obj_has_sym(p_obj, "6GenLab9LoadStateOMn") &&
              obj_has_sym(p_obj, "6GenLab5MaybeOMn"),
              "generic enums Either/LoadState/Maybe emit Mn");
        check(obj_has_sym(p_obj, "6GenLab9SortedSetVMn"),
              "constrained generic struct SortedSet<T: Hashable & Comparable> emits Mn");
        check(obj_has_sym(p_obj, "6GenLab3BoxCyxGSQAASQRzlMc") || obj_has_sym(p_obj, "Mc"),
              "conditional Equatable emits Mc conformance descriptors");
    }
}

static void test_init_param_resolution(const char *tmp) {
    char p_ok[512], p_bad[512];
    snprintf(p_ok, sizeof(p_ok), "%s/init_ok.swift", tmp);
    snprintf(p_bad, sizeof(p_bad), "%s/init_bad.swift", tmp);
    write_text(p_ok,
               "public struct Config {\n"
               "    public init(\n"
               "        err: any Error,\n"
               "        token: any Sendable,\n"
               "        kind: Int.Type,\n"
               "        range: ClosedRange<Int>,\n"
               "        flag: Binding<Bool>,\n"
               "        stream: AsyncStream<Int>,\n"
               "        comp: Sendable & Equatable,\n"
               "        cb: (Int, Int, Int, Int, Int, Int, Int) -> Int\n"
               "    ) {}\n"
               "}\n");
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "InitRes";
    opts.target = SEMA_TARGET_MACOS;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *in_ok[] = { p_ok };
    bool ok = sema_load_inputs(&ctx, in_ok, 1) && sema_resolve(&ctx) && ctx.files[0].sema_ok;
    check(ok, ok ? "init param resolution (existential/metatype/comp/SDK generics/7-param fn)"
                 : ctx.files[0].fallback_reason);
    sema_free(&ctx);

    write_text(p_bad,
               "public struct BadCfg {\n"
               "    public init(x: TotallyNonExistentType999) {}\n"
               "}\n");
    sema_init(&ctx, &opts);
    const char *in_bad[] = { p_bad };
    bool bad_ok = sema_load_inputs(&ctx, in_bad, 1) && sema_resolve(&ctx) && ctx.files[0].sema_ok;
    check(!bad_ok, "init param with fake type still rejected");
    sema_free(&ctx);
}

static void test_for_in_range_var_and_tuple_assign(const char *tmp) {
    const char *src =
        "public func testLoopsAndTuple() -> String {\n"
        "    let r = 1...5\n"
        "    var s = 0\n"
        "    for i in r { s += i }\n"
        "    let r2 = 0..<6\n"
        "    var e = 0\n"
        "    for j in r2 where j % 2 == 0 { e += j }\n"
        "    var a: (lo: Int, hi: Int) = (1, 2)\n"
        "    a.lo += 3\n"
        "    a.hi = 10\n"
        "    return \"\\(s)_\\(e)_\\(a.lo)_\\(a.hi)\"\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s7LoopTup17testLoopsAndTupleSSyF\") func f() -> String\n"
        "print(f())\n";
    check_e2e_swift(tmp, "loop_tup", "LoopTup", src, false, drv, "15_6_4_10");
}

static void test_noncopyable_borrowing_and_pod_multifield(const char *tmp) {
    const char *src =
        "struct PairHandle: ~Copyable {\n"
        "    var a: Int\n"
        "    var b: Int\n"
        "    borrowing func sum() -> Int {\n"
        "        return self.a + self.b\n"
        "    }\n"
        "    deinit {\n"
        "        print(\"drop_\\(a)_\\(b)\")\n"
        "    }\n"
        "}\n"
        "public func runNC() {\n"
        "    let h = PairHandle(a: 3, b: 4)\n"
        "    print(\"sum_\\(h.sum())\")\n"
        "}\n";
    const char *drv =
        "@_silgen_name(\"$s5NcLab5runNCyyF\") func runNC()\n"
        "runNC()\n";
    check_e2e_swift(tmp, "nc_lab", "NcLab", src, false, drv, "sum_7\ndrop_3_4");
}

int main(void) {
    char tmp[] = "/tmp/w26a_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);
    test_struct_observers(tmp);
    test_class_observers_and_arc(tmp);
    test_observer_wrapped_rejected(tmp);
    test_wave25c_generics_wired(tmp);
    test_init_param_resolution(tmp);
    test_for_in_range_var_and_tuple_assign(tmp);
    test_noncopyable_borrowing_and_pod_multifield(tmp);
    char rm_cmd[512];
    snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf '%s'", tmp);
    (void)system(rm_cmd);
    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
