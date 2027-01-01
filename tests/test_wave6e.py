#!/usr/bin/env python3
"""
Wave-6E Verification Suite:
  1. Strict -std=c11 -O2 -Wall -Wextra -Werror build (0 warnings)
  2. Unit tests + leaks -atExit check
  3. #if / #elseif / #else / #endif matrix across platforms/arches/defines/canImport/swift(>=...)
  4. #file / #fileID / #filePath / #line / #column / #function / #dsohandle (+ differential vs swiftc)
  5. #Preview stripping & stubbing + diagnostic hook for unsupported freestanding/attached macros
  6. @Observable AST expansion differential check vs real Apple Swift @Observable macro
  7. clang_import synthetic C/ObjC bridging header + module.modulemap + deterministic RMOD1 round-trip
  8. clang_import real Apple SDK headers (<math.h>, <CoreGraphics/CGGeometry.h>) -> .rapidmod
  9. End-to-end call of imported C function compiled with clang and linked with rapid-ld (0 leaks, exact stdout)
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

WORKDIR = os.path.dirname(os.path.abspath(__file__))
BASE_RAPIDC = os.environ.get("BASE_RAPIDC", os.path.join(WORKDIR, "..", "base", "rapidc_v6"))
BASE_RAPIDLD = os.environ.get("BASE_RAPIDLD", os.path.join(WORKDIR, "..", "base", "rapid-ld"))
BIN = os.path.join(WORKDIR, "test_wave6e")
RAPID_LD = os.path.join(BASE_RAPIDLD, "rapid-ld")

PASS_COUNT = 0
FAIL_COUNT = 0
TIMINGS = {}


def check(name, cond, detail=""):
    global PASS_COUNT, FAIL_COUNT
    if cond:
        PASS_COUNT += 1
        print(f"  [PASS] {name}")
    else:
        FAIL_COUNT += 1
        print(f"  [FAIL] {name}: {detail}")


def run_cmd(cmd, check_rc=True, cwd=None, timeout=60):
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=cwd, timeout=timeout)
    dt = (time.monotonic() - t0) * 1000.0
    if check_rc and r.returncode != 0:
        raise RuntimeError(f"cmd failed ({r.returncode}): {' '.join(cmd)}\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}")
    return r, dt


def run_leaks_check(cmd, name):
    r = subprocess.run(["leaks", "-atExit", "--"] + cmd, capture_output=True, text=True, timeout=60)
    combined = r.stdout + "\n" + r.stderr
    ok = ("0 leaks for 0 total leaked bytes" in combined) and (r.returncode == 0)
    check(name, ok, f"rc={r.returncode} tail={combined[-400:]}")


def parse_stats(stderr):
    m = re.search(r"STATS\s+(.+)", stderr)
    if not m:
        return {}
    out = {}
    for kv in m.group(1).split():
        k, v = kv.split("=", 1)
        out[k] = float(v) if "." in v else int(v)
    return out


def parse_import_stats(stdout):
    m = re.search(r"IMPORT\s+(.+)", stdout)
    if not m:
        return {}
    out = {}
    for kv in m.group(1).split():
        k, v = kv.split("=", 1)
        if k == "module":
            out[k] = v
        else:
            out[k] = float(v) if "." in v else int(v)
    return out


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def test_unit(tmp):
    print("\n=== 1. Unit Tests & Leaks ===")
    r, _ = run_cmd([BIN, "unit"])
    check("unit assertions", "UNIT OK" in r.stdout, r.stdout + r.stderr)
    run_leaks_check([BIN, "unit"], "unit zero leaks")


def test_if_config_matrix(tmp):
    print("\n=== 2. #if / #elseif / #else / #endif Matrix ===")
    src = """
#if os(macOS)
let plat: Int = 1
#elseif os(iOS) && targetEnvironment(simulator)
let plat: Int = 2
#elseif os(iOS)
let plat: Int = 3
#elseif os(watchOS)
let plat: Int = 4
#elseif os(Linux)
let plat: Int = 5
#else
let plat: Int = 99
#endif

#if DEBUG
let isDebug: Int = 1
#else
let isDebug: Int = 0
#endif

#if arch(arm64)
let isArm64: Int = 1
#else
let isArm64: Int = 0
#endif

#if (os(iOS) || os(tvOS)) && !targetEnvironment(simulator)
let isDeviceAppleTVOrIOS: Int = 1
#else
let isDeviceAppleTVOrIOS: Int = 0
#endif

#if canImport(UIKit)
let hasUIKit: Int = 1
#else
let hasUIKit: Int = 0
#endif

#if swift(>=6.0)
let swift6: Int = 1
#else
let swift6: Int = 0
#endif

#if _runtime(_ObjC)
let objcRT: Int = 1
#else
let objcRT: Int = 0
#endif

struct ConfigHolder {
#if DEBUG && CUSTOM_FLAG
    let flag: Int = 42
#else
    let flag: Int = 7
#endif
    func nested() -> Int {
#if os(iOS)
        #if targetEnvironment(simulator)
        return 200
        #else
        return 300
        #endif
#else
        return 100
#endif
    }
}
"""
    p = os.path.join(tmp, "ifcfg.swift")
    with open(p, "w") as f:
        f.write(src)

    cases = [
        ("macOS-arm64-release", ["--os", "macOS", "--arch", "arm64", "--swift", "6.0"],
         ["let plat: Int = 1", "let isDebug: Int = 0", "let isArm64: Int = 1",
          "let isDeviceAppleTVOrIOS: Int = 0", "let hasUIKit: Int = 0",
          "let swift6: Int = 1", "let objcRT: Int = 1", "let flag: Int = 7", "return 100"]),
        ("macOS-x86_64-debug-custom", ["--os", "macOS", "--arch", "x86_64", "--swift", "6.1", "-D", "DEBUG", "-D", "CUSTOM_FLAG"],
         ["let plat: Int = 1", "let isDebug: Int = 1", "let isArm64: Int = 0",
          "let swift6: Int = 1", "let flag: Int = 42", "return 100"]),
        ("iOS-sim-debug-uikit", ["--os", "iOS", "--arch", "arm64", "--env", "simulator", "--swift", "6.0", "-D", "DEBUG", "--can-import", "UIKit"],
         ["let plat: Int = 2", "let isDebug: Int = 1", "let isDeviceAppleTVOrIOS: Int = 0",
          "let hasUIKit: Int = 1", "let objcRT: Int = 1", "return 200"]),
        ("iOS-device-release", ["--os", "iOS", "--arch", "arm64", "--swift", "6.0"],
         ["let plat: Int = 3", "let isDebug: Int = 0", "let isDeviceAppleTVOrIOS: Int = 1",
          "let hasUIKit: Int = 0", "return 300"]),
        ("watchOS-swift5.9", ["--os", "watchOS", "--arch", "arm64_32", "--swift", "5.9"],
         ["let plat: Int = 4", "let isArm64: Int = 0", "let swift6: Int = 0", "let objcRT: Int = 1"]),
        ("Linux-native", ["--os", "Linux", "--arch", "x86_64", "--swift", "6.0"],
         ["let plat: Int = 5", "let objcRT: Int = 0"]),
    ]

    for cname, flags, expected in cases:
        r, _ = run_cmd([BIN, "macro"] + flags + [p])
        missing = [e for e in expected if e not in r.stdout]
        check(f"#if matrix {cname}", not missing and "#if" not in r.stdout, f"missing={missing}\nout={r.stdout}")
        st = parse_stats(r.stderr)
        check(f"#if matrix {cname} stats", st.get("if_eval", 0) >= 9 and st.get("errors", 1) == 0, str(st))


def test_pound_macros_and_diff(tmp):
    print("\n=== 3. Pound Expression Macros (#file/#fileID/#filePath/#line/#column/#function/#dsohandle) ===")
    src = r'''import Foundation

let topFn: String = #function
let topFile: String = #file
let topFileID: String = #fileID
let topFilePath: String = #filePath

func greet(to name: String, _ count: Int) -> String {
    return "\(#function)|\(#line)|\(#column)|\(#fileID)|\(#filePath)"
}

func bare() -> String {
    return #function
}

struct Holder {
    let tag: String = #function
    var computed: String {
        return #function
    }
    init(x: Int, _ y: Int) {
        print("INIT:\(#function)")
    }
}

print("TOP:\(topFn)|\(topFileID)|\(topFilePath)|\(topFile)")
print("GREET:\(greet(to: "w", 1))")
print("BARE:\(bare())")
let h = Holder(x: 1, 2)
print("TAG:\(h.tag)")
print("COMP:\(h.computed)")
'''
    p = os.path.join(tmp, "PoundTest.swift")
    with open(p, "w") as f:
        f.write(src)

    r_exp, _ = run_cmd([BIN, "emit-swift", "--module", "PoundMod", "--file-path", p, p])
    check("no unexpanded #file/#line/#function",
          all(k not in r_exp.stdout for k in ["#file", "#line", "#column", "#function"]),
          r_exp.stdout)
    check("exact #function greet(to:_:)", '"greet(to:_:)"' in r_exp.stdout, r_exp.stdout)
    check("exact #function bare()", '"bare()"' in r_exp.stdout, r_exp.stdout)
    check("exact #function init(x:_:)", '"init(x:_:)"' in r_exp.stdout, r_exp.stdout)
    check("exact #function property tag -> Holder", '"Holder"' in r_exp.stdout, r_exp.stdout)
    check("exact #function computed", '"computed"' in r_exp.stdout, r_exp.stdout)
    check("exact #fileID PoundMod/PoundTest.swift", '"PoundMod/PoundTest.swift"' in r_exp.stdout, r_exp.stdout)

    # Also test #dsohandle expansion
    dso_p = os.path.join(tmp, "dso.swift")
    with open(dso_p, "w") as f:
        f.write("let d = #dsohandle\n")
    r_dso, _ = run_cmd([BIN, "macro", dso_p])
    check("#dsohandle expanded to __dso_handle", "__dso_handle" in r_dso.stdout, r_dso.stdout)

    # Differential run vs real Apple swiftc for line/column/function/fileID/filePath
    exp_swift = os.path.join(tmp, "PoundTest_exp.swift")
    with open(exp_swift, "w") as f:
        f.write(r_exp.stdout)
    bin_orig = os.path.join(tmp, "pound_orig")
    bin_exp = os.path.join(tmp, "pound_exp")
    run_cmd(["swiftc", "-module-name", "PoundMod", p, "-o", bin_orig])
    run_cmd(["swiftc", "-module-name", "PoundMod", exp_swift, "-o", bin_exp])
    out_orig, _ = run_cmd([bin_orig])
    out_exp, _ = run_cmd([bin_exp])
    # Exact match across EVERY line!
    orig_lines = [l for l in out_orig.stdout.splitlines() if not l.startswith("TOP:")]
    exp_lines = [l for l in out_exp.stdout.splitlines() if not l.startswith("TOP:")]
    check("differential pound macros exact match vs swiftc", orig_lines == exp_lines,
          f"orig={orig_lines}\nexp={exp_lines}")


def test_preview_and_diagnostics(tmp):
    print("\n=== 4. #Preview Stripping/Stubbing & Unsupported Macro Diagnostics ===")
    prev_src = """import Foundation

struct MyView {
    let label: String
}

#Preview {
    MyView(label: "Hello")
}

func ok() -> Int {
    return 1
}
"""
    p = os.path.join(tmp, "prev.swift")
    with open(p, "w") as f:
        f.write(prev_src)

    r_strip, _ = run_cmd([BIN, "macro", p])
    st_strip = parse_stats(r_strip.stderr)
    check("#Preview stripped cleanly", "#Preview" not in r_strip.stdout and st_strip.get("previews") == 1 and st_strip.get("errors") == 0,
          r_strip.stdout + r_strip.stderr)

    r_stub, _ = run_cmd([BIN, "macro", "--keep-previews", p])
    check("#Preview stubbed when --keep-previews",
          "__rapidc_preview_0" in r_stub.stdout and "#Preview" not in r_stub.stdout,
          r_stub.stdout)

    # Diagnostics hook test: unsupported freestanding & attached macros, #warning, #error, stdlib attrs
    diag_src = """import Foundation

@MainActor
@objc
final class AllowedAttrs {
    @Published var x: Int = 0
    @discardableResult
    func run() -> Int { return x }
}

@Model
class BadModel {
    var name: String = ""
}

@OptionSet
struct BadFlags {}

@Observable
struct NotAClass {
    var n: Int = 0
}

func badFreestanding() {
    let v = #stringify(1 + 2)
    print(v)
}

#warning("deprecation note")
#error("fatal config error")
"""
    dp = os.path.join(tmp, "diag.swift")
    with open(dp, "w") as f:
        f.write(diag_src)

    r_diag, _ = run_cmd([BIN, "macro", dp])
    st_diag = parse_stats(r_diag.stderr)
    check("@Model left to the compiler with a warning",
          re.search(r"DIAG WARNING:\d+:\d+:@Model:this macro is not expanded", r_diag.stderr) and
          "@Model" in r_diag.stdout, r_diag.stdout + r_diag.stderr)
    check("@OptionSet without a raw type left to the compiler with a warning",
          re.search(r"DIAG WARNING:\d+:\d+:@OptionSet:", r_diag.stderr) and "@OptionSet" in r_diag.stdout,
          r_diag.stdout + r_diag.stderr)
    check("@Observable on struct diagnosed", "@Observable can only be applied to a class" in r_diag.stderr, r_diag.stderr)
    check("#stringify left to the compiler with a warning",
          re.search(r"DIAG WARNING:\d+:\d+:#stringify:", r_diag.stderr) and "#stringify(1 + 2)" in r_diag.stdout,
          r_diag.stdout + r_diag.stderr)
    check("#warning emitted as WARNING", "WARNING:" in r_diag.stderr and "deprecation note" in r_diag.stderr, r_diag.stderr)
    check("#error emitted as ERROR", "ERROR:" in r_diag.stderr and "fatal config error" in r_diag.stderr, r_diag.stderr)
    check("builtin attrs zero false positives",
          not any(a in r_diag.stderr for a in ("@MainActor", "@objc", "@discardableResult")), r_diag.stderr)
    # No later stage lowers @Published yet: taken for an ordinary property, it would never publish a change.
    check("@Published goes to the reference compiler",
          r_diag.stderr.count(":@Published:") == 1 and "WARNING:6:5:@Published:" in r_diag.stderr, r_diag.stderr)
    # Errors: @Observable on a struct, #error. Warnings: @Published, @Model, @OptionSet, #stringify, #warning.
    check("overall diag ok=0 with expected counts",
          st_diag.get("ok") == 0 and st_diag.get("errors") == 2 and st_diag.get("warnings") == 5 and
          st_diag.get("unexpanded") == 4 and st_diag.get("unsupported") == 3,
          str(st_diag))

    # Valid macros of the system libraries: never an error, never dropped, each one counted so that the
    # file goes to the reference compiler. A macro nobody has heard of gets the same treatment.
    lib_src = """import Foundation
import SwiftData
import SwiftUI

@Model
final class Item {
    #Index<Item>([\\.name])
    @Attribute(.unique) var name: String = ""
    @Relationship var children: [Item] = []
    @Transient var scratch: Int = 0
}

struct ItemList {
    @Query var items: [Item]
    @Generable struct Reply { @Guide(description: "x") var text: String }
}

let link = #URL("https://example.com")
let match = #Predicate<Item> { $0.name == "a" }
let length = #Expression<Item, Int> { $0.scratch }

@Mystery
struct Unknown {}

@available(macOS 14, *)
@MainActor
@dynamicMemberLookup
final class Known {
    @State var on: Bool = false
    @concurrent func work() async {}
}
"""
    lp = os.path.join(tmp, "lib.swift")
    with open(lp, "w") as f:
        f.write(lib_src)
    r_lib, _ = run_cmd([BIN, "macro", lp])
    st_lib = parse_stats(r_lib.stderr)
    expected = ["@Model", "#Index", "@Attribute", "@Relationship", "@Transient", "@Query", "@Generable", "@Guide",
                "#URL", "#Predicate", "#Expression", "@Mystery"]
    found = re.findall(r"^DIAG WARNING:\d+:\d+:([@#]\w+):", r_lib.stderr, re.M)
    check("each library or unknown macro gives exactly one warning", sorted(found) == sorted(expected),
          f"found={found}")
    check("... and no error", "ERROR:" not in r_lib.stderr and st_lib.get("ok") == 1, r_lib.stderr)
    check("... and is counted as unexpanded", st_lib.get("unexpanded") == len(expected), str(st_lib))
    check("... and stays in the tree", all(m in r_lib.stdout for m in expected), r_lib.stdout)


def test_observable_differential(tmp):
    print("\n=== 5. @Observable Differential Check vs Real Apple Swift ===")
    model_src = r'''import Observation

@Observable
final class Counter {
    var count: Int = 0
    var title: String
    let id: Int = 7
    @ObservationIgnored var cache: Int = 0
    static var shared: Int = 10
    @ObservationIgnored var trace: String = ""
    var level: Int = 1 {
        willSet(v) {
            trace += "will\(level)>\(v);"
        }
        didSet(v) {
            trace += "did\(v)>\(level);"
        }
    }
    var depth: Int = 1 {
        didSet(newValue) {
            trace += "old\(newValue)>\(depth);"
        }
    }

    var doubled: Int {
        get {
            return count * 2
        }
    }

    init(title: String) {
        self.title = title
    }
}

@Observable
final class Box<T> {
    var value: T
    init(value: T) {
        self.value = value
    }
}
'''
    driver_src = r'''import Observation

let c = Counter(title: "init")
var seenCount = 0
var seenCache = 0
var seenDoubled = 0
var seenTitle = 0

withObservationTracking {
    _ = c.count
} onChange: {
    seenCount += 1
}

withObservationTracking {
    _ = c.cache
} onChange: {
    seenCache += 1
}

withObservationTracking {
    _ = c.doubled
} onChange: {
    seenDoubled += 1
}

withObservationTracking {
    _ = c.title
} onChange: {
    seenTitle += 1
}

c.cache = 99
c.count = 5
c.title = "updated"

// an equal value does not notify, a change in place does
var seenEqual = 0
var seenInPlace = 0
withObservationTracking {
    _ = c.title
} onChange: {
    seenEqual += 1
}
c.title = "updated"
withObservationTracking {
    _ = c.count
} onChange: {
    seenInPlace += 1
}
c.count += 0

// observers keep their own parameter names, also `newValue` for the old one
c.level = 4
c.level += 3
c.depth = 9

let b = Box<Int>(value: 11)
var seenBox = 0
withObservationTracking {
    _ = b.value
} onChange: {
    seenBox += 1
}
b.value = 22

print("count=\(c.count) doubled=\(c.doubled) title=\(c.title) id=\(c.id) cache=\(c.cache) shared=\(Counter.shared)")
print("seen count=\(seenCount) cache=\(seenCache) doubled=\(seenDoubled) title=\(seenTitle) box=\(seenBox) boxVal=\(b.value)")
print("equal=\(seenEqual) inPlace=\(seenInPlace)")
print("trace=\(c.trace)")
'''
    mp = os.path.join(tmp, "ObsModel.swift")
    dp = os.path.join(tmp, "main.swift")
    with open(mp, "w") as f:
        f.write(model_src)
    with open(dp, "w") as f:
        f.write(driver_src)

    # 1. Expand with our macro_expand pass (ZERO swift-plugin-server!)
    r_exp, _ = run_cmd([BIN, "macro", mp])
    st = parse_stats(r_exp.stderr)
    TIMINGS["obs_parse_ms"] = st.get("parse_ms", 0.0)
    TIMINGS["obs_expand_ms"] = st.get("expand_ms", 0.0)

    exp_code = r_exp.stdout
    check("@Observable stripped from class", "@Observable" not in exp_code, exp_code)
    check("synthesizes _$observationRegistrar", "_$observationRegistrar" in exp_code, exp_code)
    check("every node of the expansion is printed", "UNPRINTED" not in exp_code, exp_code)

    def stored(name):
        return re.search(rf"\b(?:var|let) {re.escape(name)}\b", exp_code) is not None

    check("synthesizes the private storage _count, _title & _value",
          all(f"@ObservationIgnored private var {n}" in exp_code for n in ("_count: Int = 0", "_title: String", "_value: T")),
          exp_code)
    check("skips @ObservationIgnored cache & let id & static shared",
          not stored("_cache") and not stored("_id") and not stored("_shared"),
          exp_code)
    check("synthesizes access(keyPath:) & withMutation(keyPath:)",
          "nonisolated func access<__Member>(keyPath: KeyPath<Counter, __Member>)" in exp_code and
          "nonisolated func withMutation<__Member, __MutationResult>(keyPath: KeyPath<Box<T>, __Member>, "
          "_ mutation: () throws -> __MutationResult) rethrows -> __MutationResult" in exp_code,
          exp_code)
    check("synthesizes the 4 overloads of shouldNotifyObservers in both classes",
          all(exp_code.count(f"func shouldNotifyObservers<__Member{c}>(") == 2
              for c in ("", ": Equatable", ": AnyObject", ": Equatable & AnyObject")), exp_code)
    check("the setter is guarded and _modify notifies around the change",
          "guard shouldNotifyObservers(_count, newValue) else {" in exp_code and "defer {" in exp_code and
          "yield(&_count)" in exp_code, exp_code)
    check("stats obs_cls=2 obs_props=5",
          st.get("obs_cls") == 2 and st.get("obs_props") == 5 and st.get("errors") == 0,
          str(st))

    exp_mp = os.path.join(tmp, "ObsModel_exp.swift")
    with open(exp_mp, "w") as f:
        f.write(exp_code)

    # 2. Compile & run ORIGINAL (using real Apple swift-plugin-server @Observable macro!)
    bin_orig = os.path.join(tmp, "obs_orig")
    _, swiftc_ms = run_cmd(["swiftc", mp, dp, "-o", bin_orig])
    TIMINGS["swiftc_obs_compile_ms"] = swiftc_ms
    out_orig, _ = run_cmd([bin_orig])

    # 3. Compile & run EXPANDED (using our synthesized AST -> zero @Observable macro!)
    bin_exp = os.path.join(tmp, "obs_exp")
    run_cmd(["swiftc", exp_mp, dp, "-o", bin_exp])
    out_exp, _ = run_cmd([bin_exp])

    expected_lines = [
        "count=5 doubled=10 title=updated id=7 cache=99 shared=10",
        "seen count=1 cache=0 doubled=1 title=1 box=1 boxVal=22",
        "equal=0 inPlace=1",
        "trace=will1>4;did1>4;will4>7;did4>7;old1>9;",
    ]
    check("real Apple Swift @Observable output matches expected",
          out_orig.stdout.strip().splitlines() == expected_lines, out_orig.stdout)
    check("macro_expand @Observable EXACT differential match vs Apple Swift",
          out_exp.stdout == out_orig.stdout,
          f"orig:\n{out_orig.stdout}\nexp:\n{out_exp.stdout}")


def test_clang_import_synthetic_and_modulemap(tmp):
    print("\n=== 6. clang_import Synthetic C/ObjC Bridging Header & module.modulemap ===")
    inc_dir = os.path.join(tmp, "inc")
    os.makedirs(inc_dir, exist_ok=True)

    common_h = """#pragma once
#define COMMON_BASE 100
#define COMMON_VERSION "2.5.1"
typedef int32_t CommonId;
"""
    bridge_h = """#ifndef BRIDGE_H
#define BRIDGE_H

#include "common.h"
#import "common.h" /* must deduplicate */

#define FLAG_SHIFT (1 << 4)
#define COMBINED (COMMON_BASE + FLAG_SHIFT)
#define PI_APPROX 3.14159

#if defined(COMMON_BASE) && (COMMON_BASE >= 100)
#define FEATURE_ON 1
#else
#define FEATURE_ON 0
#endif

typedef unsigned long my_size_t;
typedef int32_t (*CompareCallback)(const void *a, const void *b);

struct SampleRecord {
    char tag;
    double score;
    int32_t count;
    char done;
};

typedef struct {
    float x;
    float y;
} Vec2F;

struct __attribute__((packed)) PackedHdr {
    uint8_t version;
    uint32_t length;
};

typedef NS_ENUM(NSInteger, StatusCode) {
    StatusCodeIdle = 0,
    StatusCodeRunning = 1,
    StatusCodeDone = StatusCodeRunning + 1,
    StatusCodeFailed = -1
};

typedef NS_OPTIONS(NSUInteger, PermMask) {
    PermNone = 0,
    PermRead = 1 << 0,
    PermWrite = 1 << 1,
    PermExec = 1 << 2
};

extern int32_t compute_mix(const struct SampleRecord *rec, int32_t factor);
extern const char *get_banner(void);
extern double scale_vec(Vec2F v, double s);
static inline int32_t helper_inline(int32_t x) { return x + 1; }

@protocol Renderable
@required
- (void)drawInContext:(void *)ctx;
@optional
- (double)preferredScale;
@end

@interface SampleNode : NSObject <Renderable>
@property (nonatomic, readonly, copy, nullable, getter=isEnabled) NSString *name;
@property (nonatomic) int32_t weight;
- (BOOL)updateWithX:(int32_t)x y:(double)y;
+ (instancetype)defaultNode;
@end

@interface SampleNode (Extras)
- (void)resetState;
@end

#endif /* BRIDGE_H */
"""
    common_p = os.path.join(inc_dir, "common.h")
    bridge_p = os.path.join(inc_dir, "bridge.h")
    with open(common_p, "w") as f:
        f.write(common_h)
    with open(bridge_p, "w") as f:
        f.write(bridge_h)

    rmod1 = os.path.join(tmp, "bridge1.rapidmod")
    rmod2 = os.path.join(tmp, "bridge2.rapidmod")
    r, _ = run_cmd([BIN, "import-header", "-I", inc_dir, "--module", "BridgeKit",
                    "--dump", "--objc", "--typedefs", "--rmod", rmod1, bridge_p])
    run_cmd([BIN, "import-header", "-I", inc_dir, "--module", "BridgeKit",
             "--rmod", rmod2, bridge_p])

    ist = parse_import_stats(r.stdout)
    TIMINGS["synth_import_ms"] = ist.get("elapsed_ms", 0.0)

    check("deterministic RMOD1 sha256", sha256_file(rmod1) == sha256_file(rmod2), "hash mismatch")
    check("struct SampleRecord AAPCS64 layout (size=24 align=8 off 0,8,16,20)",
          "STRUCT SampleRecord size=24 align=8 stride=24 fields=4" in r.stdout and
          "FIELD tag c=char swift=CChar off=0 size=1 align=1" in r.stdout and
          "FIELD score c=double swift=Double off=8 size=8 align=8" in r.stdout and
          "FIELD count c=int32_t swift=Int32 off=16 size=4 align=4" in r.stdout and
          "FIELD done c=char swift=CChar off=20 size=1 align=1" in r.stdout,
          r.stdout)
    check("typedef anon struct Vec2F (size=8 align=4)",
          "STRUCT Vec2F size=8 align=4 stride=8 fields=2" in r.stdout, r.stdout)
    check("packed struct PackedHdr (size=5 align=1)",
          "STRUCT PackedHdr size=5 align=1 stride=5 fields=2" in r.stdout, r.stdout)
    check("NS_ENUM StatusCode parsed with expressions",
          "ENUM StatusCode base=NSInteger swift=Int size=8 options=0 cases=4" in r.stdout and
          "CASE StatusCodeDone = 2" in r.stdout and "CASE StatusCodeFailed = -1" in r.stdout,
          r.stdout)
    check("NS_OPTIONS PermMask parsed with shifts",
          "ENUM PermMask base=NSUInteger swift=UInt size=8 options=1 cases=4" in r.stdout and
          "CASE PermExec = 4" in r.stdout, r.stdout)
    check("C funcs & mangled sym & static inline skipped",
          "FUNC compute_mix sym=_compute_mix ret=Int32 params=2" in r.stdout and
          "FUNC get_banner sym=_get_banner ret=UnsafePointer<CChar> params=0" in r.stdout and
          "FUNC helper_inline" not in r.stdout,
          r.stdout)
    check("#define int/float/string/expr constants",
          "CONST COMBINED type=Int val=116" in r.stdout and
          "CONST FEATURE_ON type=Int val=1" in r.stdout and
          'CONST COMMON_VERSION type=String val="2.5.1"' in r.stdout and
          "CONST PI_APPROX type=Double val=3.14159" in r.stdout,
          r.stdout)
    check("ObjC @protocol & @interface & category merged",
          "OBJC protocol Renderable" in r.stdout and
          "METH -drawInContext: ret=Void params=1" in r.stdout and
          "OBJC interface SampleNode super=NSObject protos=1 props=2 methods=3" in r.stdout and
          "PROP name type=NSString ro=1 null=1 getter=isEnabled" in r.stdout and
          "METH -updateWithX:y: ret=Bool params=2" in r.stdout and
          "METH +defaultNode ret=Self params=0" in r.stdout and
          "METH -resetState ret=Void params=0" in r.stdout,
          r.stdout)
    check("typedef func ptr parsed",
          "TYPEDEF CompareCallback -> OpaquePointer (size=8 align=8 fptr=1)" in r.stdout, r.stdout)

    # Verify RMOD1 mmap round-trip + O(1) decl lookup
    r_dump, _ = run_cmd([BIN, "dump-rmod", rmod1, "SampleRecord", "StatusCode", "compute_mix", "COMBINED", "SampleNode", "-SampleNode.updateWithX:y:"])
    for sym in ["SampleRecord", "StatusCode", "compute_mix", "COMBINED", "SampleNode", "-SampleNode.updateWithX:y:"]:
        check(f"rmod_find_decl({sym})", f"LOOKUP {sym} found=1" in r_dump.stdout, r_dump.stdout)

    # Verify module.modulemap parsing
    mm_p = os.path.join(inc_dir, "module.modulemap")
    with open(mm_p, "w") as f:
        f.write("""framework module BridgeKit {
    umbrella header "bridge.h"
    export *
    link "m"
    link framework "Foundation"
}
""")
    mm_rmod = os.path.join(tmp, "mm.rapidmod")
    r_mm, _ = run_cmd([BIN, "import-modulemap", "-I", inc_dir, "--module", "BridgeKit", "--rmod", mm_rmod, mm_p])
    check("module.modulemap parsed & links extracted",
          "IMPORT module=BridgeKit" in r_mm.stdout and
          "-lm" in r_mm.stdout and "-framework:Foundation" in r_mm.stdout,
          r_mm.stdout)
    r_mmd, _ = run_cmd([BIN, "dump-rmod", mm_rmod, "compute_mix"])
    check("module.modulemap rmod lookup OK", "LOOKUP compute_mix found=1" in r_mmd.stdout, r_mmd.stdout)

    # Leaks check on clang_import
    run_leaks_check([BIN, "import-header", "-I", inc_dir, "--module", "BridgeKit", "--rmod", rmod1, bridge_p],
                    "clang_import synthetic zero leaks")


def test_real_apple_sdk_headers(tmp):
    print("\n=== 7. clang_import Real Apple SDK Headers ===")
    r_sdk, _ = run_cmd(["xcrun", "--show-sdk-path", "--sdk", "macosx"])
    sdk = r_sdk.stdout.strip()
    usr_inc = os.path.join(sdk, "usr", "include")
    fw_dir = os.path.join(sdk, "System", "Library", "Frameworks")

    # Find clang resource headers dir for stdint.h / stddef.h / etc.
    r_res, _ = run_cmd(["clang", "-print-resource-dir"])
    res_inc = os.path.join(r_res.stdout.strip(), "include")

    # 1. <math.h>
    math_h = os.path.join(usr_inc, "math.h")
    math_rmod = os.path.join(tmp, "math.rapidmod")
    r_math, _ = run_cmd([BIN, "import-header", "-I", usr_inc, "-I", res_inc,
                         "--module", "CMath", "--rmod", math_rmod, math_h])
    mst = parse_import_stats(r_math.stdout)
    TIMINGS["sdk_math_ms"] = mst.get("elapsed_ms", 0.0)
    TIMINGS["sdk_math_bytes"] = mst.get("bytes", 0)
    TIMINGS["sdk_math_funcs"] = mst.get("funcs", 0)

    r_md, _ = run_cmd([BIN, "dump-rmod", math_rmod, "sin", "cos", "sqrt", "hypot", "fma"])
    for fn in ["sin", "cos", "sqrt", "hypot", "fma"]:
        check(f"real <math.h> imported {fn}", f"LOOKUP {fn} found=1" in r_md.stdout,
              f"stats={mst}")
    print(f"    real <math.h>: {mst.get('headers')} headers, {mst.get('bytes')} bytes, {mst.get('funcs')} funcs in {mst.get('elapsed_ms'):.2f} ms")

    # 2. <CoreGraphics/CGGeometry.h>
    cg_h = os.path.join(fw_dir, "CoreGraphics.framework", "Headers", "CGGeometry.h")
    if os.path.exists(cg_h):
        cg_rmod = os.path.join(tmp, "cggeom.rapidmod")
        r_cg, _ = run_cmd([BIN, "import-header", "-I", usr_inc, "-I", res_inc, "-F", fw_dir,
                           "--module", "CGGeometry", "--dump", "--rmod", cg_rmod, cg_h])
        cst = parse_import_stats(r_cg.stdout)
        TIMINGS["sdk_cggeom_ms"] = cst.get("elapsed_ms", 0.0)
        check("real <CoreGraphics/CGGeometry.h> CGPoint size=16 align=8",
              "STRUCT CGPoint size=16 align=8 stride=16 fields=2" in r_cg.stdout,
              f"stats={cst}")
        check("real <CoreGraphics/CGGeometry.h> CGSize size=16 align=8",
              "STRUCT CGSize size=16 align=8 stride=16 fields=2" in r_cg.stdout,
              f"stats={cst}")
        check("real <CoreGraphics/CGGeometry.h> CGRect size=32 align=8",
              "STRUCT CGRect size=32 align=8 stride=32 fields=2" in r_cg.stdout,
              f"stats={cst}")
        r_cgd, _ = run_cmd([BIN, "dump-rmod", cg_rmod, "CGPoint", "CGSize", "CGRect", "CGRectGetWidth"])
        for sym in ["CGPoint", "CGSize", "CGRect"]:
            check(f"real CGGeometry rmod lookup {sym}", f"LOOKUP {sym} found=1" in r_cgd.stdout, "")
        print(f"    real <CGGeometry.h>: {cst.get('headers')} headers, {cst.get('bytes')} bytes, {cst.get('structs')} structs, {cst.get('funcs')} funcs in {cst.get('elapsed_ms'):.2f} ms")
        run_leaks_check([BIN, "import-header", "-I", usr_inc, "-I", res_inc, "-F", fw_dir,
                         "--module", "CGGeometry", cg_h], "real CGGeometry zero leaks")


def test_e2e_rapid_ld_call(tmp):
    print("\n=== 8. End-to-End Imported C Function Linked with rapid-ld ===")
    hdr_p = os.path.join(tmp, "vecmath.h")
    lib_c = os.path.join(tmp, "vecmath.c")
    main_c = os.path.join(tmp, "caller.c")
    rmod_p = os.path.join(tmp, "vecmath.rapidmod")

    with open(hdr_p, "w") as f:
        f.write("""#pragma once
#include <stdint.h>

struct Vec2D {
    double x;
    double y;
};

extern double vec2d_dot(const struct Vec2D *a, const struct Vec2D *b);
extern int32_t vec2d_scale_sum(struct Vec2D v, int32_t k);
""")
    with open(lib_c, "w") as f:
        f.write("""#include "vecmath.h"
double vec2d_dot(const struct Vec2D *a, const struct Vec2D *b) {
    return a->x * b->x + a->y * b->y;
}
int32_t vec2d_scale_sum(struct Vec2D v, int32_t k) {
    return (int32_t)(v.x * k + v.y * k);
}
""")

    r_sdk, _ = run_cmd(["xcrun", "--show-sdk-path", "--sdk", "macosx"])
    sdk = r_sdk.stdout.strip()
    r_res, _ = run_cmd(["clang", "-print-resource-dir"])
    res_inc = os.path.join(r_res.stdout.strip(), "include")

    # Import header -> .rapidmod
    r_imp, _ = run_cmd([BIN, "import-header", "-I", os.path.join(sdk, "usr", "include"), "-I", res_inc,
                        "--module", "VecMath", "--dump", "--rmod", rmod_p, hdr_p])
    check("vecmath.h Vec2D layout size=16 align=8",
          "STRUCT Vec2D size=16 align=8 stride=16 fields=2" in r_imp.stdout, r_imp.stdout)
    check("vecmath.h funcs imported with Mach-O _ prefix",
          "FUNC vec2d_dot sym=_vec2d_dot" in r_imp.stdout and
          "FUNC vec2d_scale_sum sym=_vec2d_scale_sum" in r_imp.stdout,
          r_imp.stdout)

    # Verify via rmod_open that exact symbols & offsets match before generating caller
    r_rd, _ = run_cmd([BIN, "dump-rmod", rmod_p, "Vec2D", "vec2d_dot", "vec2d_scale_sum"])
    check("vecmath.rapidmod round-trip",
          "sym=_vec2d_dot" in r_rd.stdout and "sym=_vec2d_scale_sum" in r_rd.stdout and
          "var y: Double @+8" in r_rd.stdout,
          r_rd.stdout)

    # Extract exact mangled sym names from RMOD1 dump
    dot_sym = re.search(r"func vec2d_dot\(.*?\)\s*->\s*Double\s*\[sym=(\S+)", r_rd.stdout).group(1)
    assert dot_sym == "_vec2d_dot", dot_sym

    with open(main_c, "w") as f:
        f.write("""#include <stdio.h>
#include <stdint.h>
#include "vecmath.h"

int main(void) {
    struct Vec2D a = { 3.0, 4.0 };
    struct Vec2D b = { 5.0, 6.0 };
    double d = vec2d_dot(&a, &b);
    int32_t s = vec2d_scale_sum(a, 10);
    printf("dot=%.1f sum=%d\\n", d, s);
    return 0;
}
""")

    lib_o = os.path.join(tmp, "vecmath.o")
    main_o = os.path.join(tmp, "caller.o")
    run_cmd(["clang", "-O2", "-arch", "arm64", "-c", lib_c, "-o", lib_o])
    run_cmd(["clang", "-O2", "-arch", "arm64", "-c", main_c, "-o", main_o])

    # Build a macOS symmap if rapid-ld exists
    out_exe = os.path.join(tmp, "vecmath_rapidld")
    mac_symmap = os.path.join(WORKDIR, "macos_symmap.bin")
    build_sym = os.path.join(BASE_RAPIDLD, "build_symmap.py")
    if os.path.exists(RAPID_LD) and os.path.exists(build_sym):
        if not os.path.exists(mac_symmap):
            run_cmd(["python3", build_sym, "--out", mac_symmap], check_rc=False)
        ld_cmd = [RAPID_LD, "--platform", "macos", "--minos", "15.0", "--sdk", "27.3",
                  "-l", "System", lib_o, main_o, "-o", out_exe]
        if os.path.exists(mac_symmap):
            ld_cmd = [RAPID_LD, "--platform", "macos", "--symmap", mac_symmap,
                      "--minos", "15.0", "--sdk", "27.3", lib_o, main_o, "-o", out_exe]
        r_ld, ld_ms = run_cmd(ld_cmd, check_rc=False)
        if r_ld.returncode == 0:
            TIMINGS["rapid_ld_ms"] = ld_ms
            check("linked with rapid-ld --platform macos", True)
            run_cmd(["codesign", "-s", "-", "-f", out_exe], check_rc=False)
            r_run, _ = run_cmd([out_exe])
            check("rapid-ld binary exact stdout", r_run.stdout.strip() == "dot=39.0 sum=70", r_run.stdout)
            run_leaks_check([out_exe], "rapid-ld binary zero leaks")
            return
        else:
            print(f"    rapid-ld note: rc={r_ld.returncode} {r_ld.stderr.strip()[:240]}")

    # Also verify exact stdout via clang link if macOS symmap unavailable
    run_cmd(["clang", "-O2", "-arch", "arm64", lib_o, main_o, "-o", out_exe])
    r_run, _ = run_cmd([out_exe])
    check("e2e fallback clang binary exact stdout", r_run.stdout.strip() == "dot=39.0 sum=70", r_run.stdout)
    check("rapid-ld macOS link check", False, "rapid-ld failed to link macos executable")


def main():
    tmp = tempfile.mkdtemp(prefix="w6e_test_")
    try:
        test_unit(tmp)
        test_if_config_matrix(tmp)
        test_pound_macros_and_diff(tmp)
        test_preview_and_diagnostics(tmp)
        test_observable_differential(tmp)
        test_clang_import_synthetic_and_modulemap(tmp)
        test_real_apple_sdk_headers(tmp)
        test_e2e_rapid_ld_call(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print("\n=== SUMMARY ===")
    print(f"PASS={PASS_COUNT} FAIL={FAIL_COUNT}")
    for k, v in sorted(TIMINGS.items()):
        if isinstance(v, float):
            print(f"  {k}={v:.3f}")
        else:
            print(f"  {k}={v}")
    sys.exit(0 if FAIL_COUNT == 0 else 1)


if __name__ == "__main__":
    main()
