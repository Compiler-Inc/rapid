#!/usr/bin/env python3
"""
Wave-5D verification harness (runs ALL compilation, linking, differential checks,
`leaks -atExit`, and iOS Simulator UIKit launch/screenshot on a remote host).

Owned outputs:
  - tests/_wave5d/uikit_demo.png (copied back from remote host)
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TESTS = os.path.join(ROOT, "tests")
OUT = os.path.join(TESTS, "_wave5d")
os.makedirs(OUT, exist_ok=True)

REMOTE_HOST = os.environ.get("RAPID_REMOTE_HOST", "localhost")
REMOTE_W5D = os.environ.get("RAPID_WORK_DIR", "~/.cache/rapid/w5d")
REMOTE_SRC = f"{REMOTE_W5D}/rapidc_v6/src"
REMOTE_TESTS = f"{REMOTE_W5D}/rapidc_v6/tests"
SIM_UDID = "60190FE8-D3B8-42A1-9E38-7722014E15BC"

REMOTE_SCRIPT = r'''
set -euo pipefail
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
W5D="${RAPID_WORK_DIR:-$HOME/.cache/rapid/w5d}"
SRC="$W5D/rapidc_v6/src"
TESTS="$W5D/rapidc_v6/tests"
OUT="$W5D/out"
RAPID_LD="${RAPID_LD:-$HOME/.cache/rapid/rapid-ld/rapid-ld}"
IOS_SYMMAP="${RAPID_IOS_SYMMAP:-$HOME/.cache/rapid/ios_sim_symmap.bin}"
SIM_UDID="60190FE8-D3B8-42A1-9E38-7722014E15BC"

rm -rf "$OUT"
mkdir -p "$OUT"

echo "=== [1/7] Build test_wave5d (-std=c11 -O2 -Wall -Wextra -Werror) ==="
clang -std=c11 -O2 -Wall -Wextra -Werror \
    "$SRC/codegen_abi.c" "$SRC/codegen_objc.c" "$TESTS/test_wave5d.c" \
    -o "$OUT/test_wave5d"
echo "BUILD_OK"

echo "=== [2/7] Emit Wave5DMod.o (macOS + iOS Sim) & Benchmark ==="
"$OUT/test_wave5d" --mode macos-mod --out "$OUT/Wave5DMod.o" --repeat 100
"$OUT/test_wave5d" --mode iossim-mod --out "$OUT/Wave5DMod_ios.o" --repeat 10
"$OUT/test_wave5d" --mode ios-app --out "$OUT/UIKitDemo.o" --repeat 10

echo "=== [3/7] Build macOS differential harness (C/ObjC + Swift) ==="
MAC_SDK=$(xcrun --sdk macosx --show-sdk-path)

cat > "$OUT/ref_swift.swift" << 'EOF'
import Foundation

public protocol Scorable {
    func score() -> Int
}
public struct SmallItem: Scorable {
    public var a: Int
    public var b: Int
    public func score() -> Int { a + b }
}
public struct BigTrivial: Scorable {
    public var a: Int, b: Int, c: Int, d: Int
    public func score() -> Int { a + b + c + d }
}
public struct LargeItem: Scorable {
    public var a: Int, b: Int, c: Int, d: Int
    public var tag: String
    public func score() -> Int { a + b + c + d + tag.count }
}
public class ObjItem: NSObject, Scorable {
    @objc public var base: Int = 10
    @objc public func greet(_ x: Int) -> Int { x + base }
    @objc public func score() -> Int { base * 3 }
    @objc public override var description: String { super.description }
}
public class SubObjItem: ObjItem {
    @objc public override func greet(_ x: Int) -> Int { super.greet(x) + 100 }
}

let s = SmallItem(a: 11, b: 31)
let bt = BigTrivial(a: 10, b: 20, c: 30, d: 40)
let tag = "heap-tag-string-over-15-bytes!"
let lg = LargeItem(a: 5, b: 6, c: 7, d: 8, tag: tag)
let oi = ObjItem()
let soi = SubObjItem()
let items: [any Scorable] = [s, bt, lg, oi]
let arrSum = items.reduce(0) { $0 + $1.score() }
print("small: \(s.score())")
print("big_trivial: \(bt.score())")
print("large: \(lg.score())")
print("obj_score: \(oi.score())")
print("obj_greet: \(oi.greet(7))")
print("subobj_greet: \(soi.greet(7))")
print("arr_sum: \(arrSum)")
print("desc_has_class: \(oi.description.contains("ObjItem"))")
print("stress_small: \(20000 * s.score())")
print("stress_big_trivial: \(20000 * bt.score())")
print("stress_large: \(20000 * lg.score())")
EOF

xcrun swiftc -sdk "$MAC_SDK" -target arm64-apple-macosx14.0 -Onone "$OUT/ref_swift.swift" -o "$OUT/ref_bin"
"$OUT/ref_bin" > "$OUT/ref_out.txt"
cat "$OUT/ref_out.txt"

cat > "$OUT/swift_arr_helper.swift" << 'EOF'
import Foundation
@_silgen_name("w5d_eval_array")
func w5d_eval_array(_ arr: UnsafeRawPointer) -> Int
EOF

cat > "$OUT/driver.m" << 'EOF'
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint64_t words[3];
    const void *meta;
    const void *wt;
} Exist40;

typedef struct {
    int64_t a, b;
} SmallItem;

typedef struct {
    int64_t a, b, c, d;
} BigTrivial;

typedef struct {
    int64_t a, b, c, d;
    uint64_t s0, s1;
} LargeItem;

extern Exist40 w5d_box_small(const void *val);
extern Exist40 w5d_box_big_trivial(const void *val);
extern Exist40 w5d_box_large(const void *val);
extern Exist40 w5d_box_obj(id obj);
extern int64_t w5d_eval_any(const Exist40 *e);
extern Exist40 w5d_copy_any(const Exist40 *e);
extern void w5d_destroy_any(Exist40 *e);
extern int64_t w5d_eval_array(const void *swift_arr_storage);
extern int64_t w5d_stress_small(int64_t n, const void *val);
extern int64_t w5d_stress_big_trivial(int64_t n, const void *val);
extern int64_t w5d_stress_large(int64_t n, const void *val);
extern void w5d_make_large_item(LargeItem *out, int64_t a, int64_t b, int64_t c, int64_t d, const char *cstr);
extern void w5d_destroy_large_item(LargeItem *item);

/* Swift stdlib helpers for building a genuine [any Scorable] array from C */
extern const void *swift_getExistentialTypeMetadata(uint64_t classConstraint, const void *superClass, size_t numProtocols, const void *const *protocols);
extern void swift_release(void *obj);

/* Simple Swift stdlib array builder via direct runtime call signature:
 * _allocateUninitializedArray returns (x0=arrayBridgeObj, x1=elementBasePtr). */
typedef struct {
    void *array;
    void *basePtr;
} AllocArrRes;
extern AllocArrRes _$ss27_allocateUninitializedArrayySayxG_BptBwlF(int64_t count, const void *elemMeta)
    __asm__("_$ss27_allocateUninitializedArrayySayxG_BptBwlF");
extern const void _ScorableMp __asm__("_$s9Wave5DMod8ScorableMp");

int main(void) {
    @autoreleasepool {
        SmallItem s = { 11, 31 };
        BigTrivial bt = { 10, 20, 30, 40 };
        LargeItem lg;
        memset(&lg, 0, sizeof(lg));
        w5d_make_large_item(&lg, 5, 6, 7, 8, "heap-tag-string-over-15-bytes!");

        Class oiCls = objc_getClass("ObjItem");
        if (!oiCls) oiCls = NSClassFromString(@"_TtC9Wave5DMod7ObjItem");
        Class soiCls = NSClassFromString(@"_TtC9Wave5DMod10SubObjItem");
        if (!oiCls || !soiCls) {
            fprintf(stderr, "ERROR: ObjC classes not registered (oi=%p soi=%p)\n", oiCls, soiCls);
            return 10;
        }
        id oi = [[oiCls alloc] init];
        id soi = [[soiCls alloc] init];

        Exist40 es = w5d_box_small(&s);
        Exist40 ebt = w5d_box_big_trivial(&bt);
        Exist40 elg = w5d_box_large(&lg);
        Exist40 eoi = w5d_box_obj(oi);

        int64_t s_score = w5d_eval_any(&es);
        int64_t bt_score = w5d_eval_any(&ebt);
        int64_t lg_score = w5d_eval_any(&elg);
        int64_t oi_score = w5d_eval_any(&eoi);

        /* Verify copy semantics independently (destroy originals before evaluating copies!) */
        Exist40 es2 = w5d_copy_any(&es);
        Exist40 ebt2 = w5d_copy_any(&ebt);
        Exist40 elg2 = w5d_copy_any(&elg);
        Exist40 eoi2 = w5d_copy_any(&eoi);
        w5d_destroy_any(&es);
        w5d_destroy_any(&ebt);
        w5d_destroy_any(&elg);
        w5d_destroy_any(&eoi);

        /* Verify copies survived original destruction */
        if (w5d_eval_any(&es2) != s_score || w5d_eval_any(&ebt2) != bt_score ||
            w5d_eval_any(&elg2) != lg_score || w5d_eval_any(&eoi2) != oi_score) {
            fprintf(stderr, "ERROR: existential copy mismatch!\n");
            return 11;
        }

        /* Build real Swift [any Scorable] array and pass to w5d_eval_array */
        const void *protos[1] = { &_ScorableMp };
        const void *existMeta = swift_getExistentialTypeMetadata(1, NULL, 1, protos);
        AllocArrRes ar = _$ss27_allocateUninitializedArrayySayxG_BptBwlF(4, existMeta);
        Exist40 *elems = (Exist40 *)ar.basePtr;
        elems[0] = w5d_copy_any(&es2);
        elems[1] = w5d_copy_any(&ebt2);
        elems[2] = w5d_copy_any(&elg2);
        elems[3] = w5d_copy_any(&eoi2);
        int64_t arrSum = w5d_eval_array(ar.array);
        swift_release(ar.array);

        w5d_destroy_any(&es2);
        w5d_destroy_any(&ebt2);
        w5d_destroy_any(&elg2);
        w5d_destroy_any(&eoi2);

        /* Verify ObjC dispatch + @objc override + super calls */
        typedef int64_t (*GreetFn)(id, SEL, int64_t);
        typedef NSString *(*DescFn)(id, SEL);
        int64_t oi_greet = ((GreetFn)objc_msgSend)(oi, @selector(greet:), 7);
        int64_t soi_greet = ((GreetFn)objc_msgSend)(soi, @selector(greet:), 7);
        NSString *desc = ((DescFn)objc_msgSend)(oi, @selector(description));
        BOOL desc_ok = [desc containsString:@"ObjItem"];

        int64_t st_s = w5d_stress_small(10000, &s);
        int64_t st_bt = w5d_stress_big_trivial(10000, &bt);
        int64_t st_lg = w5d_stress_large(10000, &lg);

        w5d_destroy_large_item(&lg);

        printf("small: %lld\n", (long long)s_score);
        printf("big_trivial: %lld\n", (long long)bt_score);
        printf("large: %lld\n", (long long)lg_score);
        printf("obj_score: %lld\n", (long long)oi_score);
        printf("obj_greet: %lld\n", (long long)oi_greet);
        printf("subobj_greet: %lld\n", (long long)soi_greet);
        printf("arr_sum: %lld\n", (long long)arrSum);
        printf("desc_has_class: %s\n", desc_ok ? "true" : "false");
        printf("stress_small: %lld\n", (long long)st_s);
        printf("stress_big_trivial: %lld\n", (long long)st_bt);
        printf("stress_large: %lld\n", (long long)st_lg);

        /* Also verify ObjC subclass alloc/description/release loop leaks 0 bytes */
        for (int i = 0; i < 1000; i++) {
            @autoreleasepool {
                id x = [[oiCls alloc] init];
                id y = [[soiCls alloc] init];
                (void)((DescFn)objc_msgSend)(x, @selector(description));
                (void)((GreetFn)objc_msgSend)(y, @selector(greet:), i);
            }
        }
    }
    return 0;
}
EOF

clang -fobjc-arc -O2 -arch arm64 -isysroot "$MAC_SDK" -mmacosx-version-min=14.0 -c "$OUT/driver.m" -o "$OUT/driver.o"

# Link with Apple ld (for swift runtime rpath) AND verify rapid-ld link + dyld_info!
SWIFT_LIB=$(dirname $(xcrun --find swiftc))/../lib/swift/macosx
xcrun ld -arch arm64 -platform_version macos 14.0 27.3 -syslibroot "$MAC_SDK" \
    "$OUT/Wave5DMod.o" "$OUT/driver.o" \
    -framework Foundation -lobjc -lSystem -lswiftCore -lswiftFoundation \
    -L"$SWIFT_LIB" -L/usr/lib/swift \
    -rpath /usr/lib/swift -rpath "$SWIFT_LIB" \
    -o "$OUT/test_mac_bin"

echo "=== [4/7] Differential check vs xcrun swiftc + leaks -atExit ==="
"$OUT/test_mac_bin" > "$OUT/got_out.txt"
cat "$OUT/got_out.txt"
diff -u "$OUT/ref_out.txt" "$OUT/got_out.txt"
echo "DIFF_MATCH_OK"

leaks -atExit -- "$OUT/test_mac_bin" > "$OUT/leaks.txt" 2>&1 || true
grep -E "leaks for|Process" "$OUT/leaks.txt"
grep -q "0 leaks for 0 total leaked bytes" "$OUT/leaks.txt"
echo "LEAKS_ZERO_OK"

echo "=== [5/7] Link with rapid-ld (iOS Sim symmap) & dyld_info ==="
"$RAPID_LD" --platform ios-simulator --minos 17.0 --sdk 27.3 --symmap "$IOS_SYMMAP" \
    --stats \
    "$OUT/UIKitDemo.o" \
    -framework UIKit -framework Foundation -framework QuartzCore -framework CoreGraphics \
    -lobjc -lSystem -lswiftCore -lswiftFoundation \
    -o "$OUT/UIKitDemo_bin"
xcrun dyld_info -validate_only "$OUT/UIKitDemo_bin"
echo "RAPID_LD_AND_DYLD_INFO_OK"

# Also link Wave5DMod_ios.o + verify it links cleanly with rapid-ld (dylib)
"$RAPID_LD" --platform ios-simulator --minos 17.0 --sdk 27.3 --symmap "$IOS_SYMMAP" \
    -dylib -install_name @rpath/libWave5DMod.dylib \
    "$OUT/Wave5DMod_ios.o" \
    -framework Foundation -lobjc -lSystem -lswiftCore -lswiftFoundation \
    -o "$OUT/libWave5DMod.dylib"
xcrun dyld_info -validate_only "$OUT/libWave5DMod.dylib"
echo "WAVE5D_IOS_DYLIB_OK"

echo "=== [6/7] Package, sign, install & launch UIKitDemo.app on iPhone 18 Pro Sim ==="
APP="$OUT/UIKitDemo.app"
rm -rf "$APP"
mkdir -p "$APP"
cp "$OUT/UIKitDemo_bin" "$APP/UIKitDemo"
chmod +x "$APP/UIKitDemo"

cat > "$APP/Info.plist" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>
    <string>UIKitDemo</string>
    <key>CFBundleIdentifier</key>
    <string>com.rapidc.wave5d.uikitdemo</string>
    <key>CFBundleName</key>
    <string>UIKitDemo</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSRequiresIPhoneOS</key>
    <true/>
    <key>MinimumOSVersion</key>
    <string>17.0</string>
    <key>UIDeviceFamily</key>
    <array><integer>1</integer></array>
    <key>UIApplicationSceneManifest</key>
    <dict>
        <key>UIApplicationSupportsMultipleScenes</key>
        <false/>
        <key>UISceneConfigurations</key>
        <dict>
            <key>UIWindowSceneSessionRoleApplication</key>
            <array>
                <dict>
                    <key>UISceneConfigurationName</key>
                    <string>Default Configuration</string>
                    <key>UISceneDelegateClassName</key>
                    <string>SceneDelegate</string>
                </dict>
            </array>
        </dict>
    </dict>
    <key>UILaunchScreen</key>
    <dict/>
    <key>UISupportedInterfaceOrientations</key>
    <array><string>UIInterfaceOrientationPortrait</string></array>
</dict>
</plist>
EOF

codesign --force --sign - "$APP"

echo "Booting simulator $SIM_UDID ..."
xcrun simctl boot "$SIM_UDID" 2>/dev/null || true
xcrun simctl bootstatus "$SIM_UDID" -b
xcrun simctl terminate "$SIM_UDID" com.rapidc.wave5d.uikitdemo 2>/dev/null || true
xcrun simctl uninstall "$SIM_UDID" com.rapidc.wave5d.uikitdemo 2>/dev/null || true
xcrun simctl install "$SIM_UDID" "$APP"
LAUNCH_OUT=$(xcrun simctl launch "$SIM_UDID" com.rapidc.wave5d.uikitdemo)
echo "LAUNCH: $LAUNCH_OUT"
APP_PID=$(echo "$LAUNCH_OUT" | awk '{print $2}')

sleep 3

echo "=== [7/7] Verify live process (0 crashes) & screenshot ==="
xcrun simctl spawn "$SIM_UDID" launchctl list | grep "com.rapidc.wave5d.uikitdemo" || {
    echo "ERROR: app is no longer running!"
    exit 20
}
xcrun simctl io "$SIM_UDID" screenshot "$OUT/uikit_demo.png"
ls -lh "$OUT/uikit_demo.png"
echo "SIM_SCREENSHOT_OK"
'''

def run(cmd, **kw):
    return subprocess.run(cmd, check=True, **kw)

def main():
    print("Syncing owned files to", REMOTE_HOST)
    run(["scp",
         os.path.join(SRC, "codegen_objc.h"),
         os.path.join(SRC, "codegen_objc.c"),
         f"{REMOTE_HOST}:{REMOTE_SRC}/"])
    run(["scp",
         os.path.join(TESTS, "test_wave5d.c"),
         f"{REMOTE_HOST}:{REMOTE_TESTS}/"])

    print("Running remote build, differential tests, leaks check, and iOS Sim launch...")
    res = subprocess.run(["ssh", REMOTE_HOST, "bash -s"], input=REMOTE_SCRIPT, text=True)
    if res.returncode != 0:
        sys.exit(res.returncode)

    local_png = os.path.join(OUT, "uikit_demo.png")
    run(["scp", f"{REMOTE_HOST}:{REMOTE_W5D}/out/uikit_demo.png", local_png])
    print(f"Screenshot saved to {local_png} ({os.path.getsize(local_png)} bytes)")

    # Shut down simulator to leave remote clean
    subprocess.run(["ssh", REMOTE_HOST, f"xcrun simctl shutdown {SIM_UDID} 2>/dev/null || true"], check=False)
    print("ALL WAVE-5D CHECKS PASSED")

if __name__ == "__main__":
    main()
