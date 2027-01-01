#!/usr/bin/env python3
"""Wave-7E verification suite for rapid-ld (run on remote arm64 macOS host)."""
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import time


def run(cmd, timeout=30, check=True, cwd=None, env=None):
    t0 = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, cwd=cwd, env=env)
    dt = (time.monotonic() - t0) * 1000.0
    if check and r.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={r.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
        )
    return r, dt


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_macho(path, is_exec=True, check_stdout=None, env=None):
    run(["dyld_info", "-validate_only", path], timeout=30)
    run(["codesign", "--verify", "--strict", path], timeout=30)
    if is_exec:
        r, dt = run([path], timeout=5, env=env)
        if check_stdout is not None and r.stdout != check_stdout:
            raise RuntimeError(
                f"Output mismatch for {path}:\nGOT:  {r.stdout!r}\nWANT: {check_stdout!r}"
            )
        return r.stdout, dt
    return "", 0.0


def test_archive_forcing(rld, symmap, tmp):
    print("[1/5] Testing -ObjC, -all_load, -force_load ...")
    d = os.path.join(tmp, "ar_tests")
    os.makedirs(d, exist_ok=True)

    # ObjC base class in main.m, category in archive member cat.m, unused C ctor in archive member c_ctor.c
    base_m = os.path.join(d, "main.m")
    with open(base_m, "w") as f:
        f.write(r"""
#import <Foundation/Foundation.h>
#include <stdio.h>

@interface W7EGreeter : NSObject
- (const char *)baseMsg;
@end

@implementation W7EGreeter
- (const char *)baseMsg { return "base"; }
@end

int main(void) {
    @autoreleasepool {
        W7EGreeter *g = [[W7EGreeter alloc] init];
        SEL sel = NSSelectorFromString(@"catMsg");
        if ([g respondsToSelector:sel]) {
            const char *(*fn)(id, SEL) = (const char *(*)(id, SEL))[g methodForSelector:sel];
            printf("OBJC:%s:%s\n", [g baseMsg], fn(g, sel));
        } else {
            printf("OBJC:%s:MISSING\n", [g baseMsg]);
        }
    }
    return 0;
}
""")

    cat_m = os.path.join(d, "cat.m")
    with open(cat_m, "w") as f:
        f.write(r"""
#import <Foundation/Foundation.h>

@interface W7EGreeter : NSObject
@end

@interface W7EGreeter (W7EExtra)
- (const char *)catMsg;
@end

@implementation W7EGreeter (W7EExtra)
- (const char *)catMsg { return "category_loaded"; }
@end
""")

    # Plain ObjC file with NO class or category (only __objc_imageinfo + a C constructor)
    empty_m = os.path.join(d, "empty_objc.m")
    with open(empty_m, "w") as f:
        f.write(r"""
#import <Foundation/Foundation.h>
#include <stdio.h>
__attribute__((constructor))
static void empty_objc_ctor(void) {
    printf("CTOR_EMPTY_OBJC\n");
}
""")

    # Plain C constructor member in archive A
    ctor_a = os.path.join(d, "ctor_a.c")
    with open(ctor_a, "w") as f:
        f.write(r"""
#include <stdio.h>
__attribute__((constructor))
static void ctor_a_fn(void) {
    printf("CTOR_A\n");
}
""")

    # Plain C constructor member in archive B
    ctor_b = os.path.join(d, "ctor_b.c")
    with open(ctor_b, "w") as f:
        f.write(r"""
#include <stdio.h>
__attribute__((constructor))
static void ctor_b_fn(void) {
    printf("CTOR_B\n");
}
""")

    # Simple C main for -all_load / -force_load tests
    cmain = os.path.join(d, "cmain.c")
    with open(cmain, "w") as f:
        f.write(r"""
#include <stdio.h>
int main(void) {
    printf("MAIN_OK\n");
    return 0;
}
""")

    for src, obj in [
        (base_m, "main.o"),
        (cat_m, "cat.o"),
        (empty_m, "empty_objc.o"),
        (ctor_a, "ctor_a.o"),
        (ctor_b, "ctor_b.o"),
        (cmain, "cmain.o"),
    ]:
        flags = ["-arch", "arm64", "-c", src, "-o", os.path.join(d, obj)]
        if src.endswith(".m"):
            flags.insert(2, "-fobjc-arc")
        run(["clang"] + flags)

    lib_objc = os.path.join(d, "libobjc_test.a")
    lib_a = os.path.join(d, "liba.a")
    lib_b = os.path.join(d, "libb.a")
    run(["ar", "rcs", lib_objc, os.path.join(d, "cat.o"), os.path.join(d, "empty_objc.o")])
    run(["ar", "rcs", lib_a, os.path.join(d, "ctor_a.o")])
    run(["ar", "rcs", lib_b, os.path.join(d, "ctor_b.o")])

    # 1a: Without -ObjC, category is NOT loaded.
    out_no_objc = os.path.join(d, "t_no_objc")
    run([rld, "--platform", "macos", "--symmap", symmap, "-o", out_no_objc, os.path.join(d, "main.o"), lib_objc])
    verify_macho(out_no_objc, check_stdout="OBJC:base:MISSING\n")

    # 1b: With -ObjC, category IS loaded, empty_objc.o ctor is NOT loaded!
    out_objc = os.path.join(d, "t_objc")
    run([rld, "--platform", "macos", "--symmap", symmap, "-ObjC", "-o", out_objc, os.path.join(d, "main.o"), lib_objc])
    verify_macho(out_objc, check_stdout="OBJC:base:category_loaded\n")

    # 1c: -all_load loads both CTOR_A and CTOR_B.
    out_all = os.path.join(d, "t_all_load")
    run([rld, "--platform", "macos", "--symmap", symmap, "-all_load", "-o", out_all, os.path.join(d, "cmain.o"), lib_a, lib_b])
    verify_macho(out_all, check_stdout="CTOR_A\nCTOR_B\nMAIN_OK\n")

    # 1d: -force_load liba.a loads ONLY CTOR_A, NOT CTOR_B (both with and without duplicate positional liba.a).
    out_fl1 = os.path.join(d, "t_force_load_1")
    run([rld, "--platform", "macos", "--symmap", symmap, "-force_load", lib_a, "-o", out_fl1, os.path.join(d, "cmain.o"), lib_b])
    verify_macho(out_fl1, check_stdout="CTOR_A\nMAIN_OK\n")

    out_fl2 = os.path.join(d, "t_force_load_2")
    run([rld, "--platform", "macos", "--symmap", symmap, "-force_load", lib_a, "-o", out_fl2, os.path.join(d, "cmain.o"), lib_a, lib_b])
    verify_macho(out_fl2, check_stdout="CTOR_A\nMAIN_OK\n")

    # Determinism across -j1, -j4, -j8, -j18 (same output basename because CodeDirectory embeds basename)
    hashes = {}
    for j in (1, 4, 8, 18):
        jd = os.path.join(d, f"det_{j}")
        os.makedirs(jd, exist_ok=True)
        op = os.path.join(jd, "t_objc")
        run([rld, f"-j{j}", "--platform", "macos", "--symmap", symmap, "-ObjC", "-o", op, os.path.join(d, "main.o"), lib_objc])
        hashes[j] = sha256(op)
    assert len(set(hashes.values())) == 1, f"-ObjC non-deterministic: {hashes}"
    print(f"  PASS (-ObjC, -all_load, -force_load, sha256={list(hashes.values())[0][:16]}...)")


def test_tlv(rld, symmap, tmp):
    print("[2/5] Testing Thread-Local Variables (TLV) ...")
    d = os.path.join(tmp, "tlv_tests")
    os.makedirs(d, exist_ok=True)

    # Split across 2 translation units to exercise both local (adrp+add) and extern (adrp+ldr -> add) TLV relocs.
    defs_c = os.path.join(d, "tlv_defs.c")
    with open(defs_c, "w") as f:
        f.write(r"""
_Thread_local int ext_init = 100;
_Thread_local int ext_zero;
_Thread_local long long ext_wide = 0x123456789LL;

long long read_defs(int add) {
    ext_init += add;
    ext_zero += add * 2;
    ext_wide += add;
    return (long long)ext_init + (long long)ext_zero + ext_wide;
}
""")

    main_c = os.path.join(d, "tlv_main.c")
    with open(main_c, "w") as f:
        f.write(r"""
#include <pthread.h>
#include <stdio.h>

extern _Thread_local int ext_init;
extern _Thread_local int ext_zero;
extern long long read_defs(int add);

static _Thread_local int s_init = 42;
static _Thread_local int s_bss;

struct Result {
    int id;
    int init_before;
    int bss_before;
    int s_init_after;
    int s_bss_after;
    int ext_init_after;
    int ext_zero_after;
    long long sum;
};

static void *worker(void *arg) {
    struct Result *res = (struct Result *)arg;
    res->init_before = s_init;
    res->bss_before = s_bss;
    s_init += res->id * 10;
    s_bss += res->id * 3;
    res->s_init_after = s_init;
    res->s_bss_after = s_bss;
    res->sum = read_defs(res->id);
    res->ext_init_after = ext_init;
    res->ext_zero_after = ext_zero;
    return NULL;
}

int main(void) {
    pthread_t t1, t2;
    struct Result r1 = { .id = 1 }, r2 = { .id = 2 };

    /* Main thread mutation must not leak to worker threads. */
    s_init = 999;
    s_bss = 777;
    ext_init = 555;
    ext_zero = 333;

    pthread_create(&t1, NULL, worker, &r1);
    pthread_create(&t2, NULL, worker, &r2);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    printf("MAIN: %d %d %d %d\n", s_init, s_bss, ext_init, ext_zero);
    printf("T1: %d %d %d %d %d %d %lld\n",
           r1.init_before, r1.bss_before, r1.s_init_after, r1.s_bss_after,
           r1.ext_init_after, r1.ext_zero_after, r1.sum);
    printf("T2: %d %d %d %d %d %d %lld\n",
           r2.init_before, r2.bss_before, r2.s_init_after, r2.s_bss_after,
           r2.ext_init_after, r2.ext_zero_after, r2.sum);
    return 0;
}
""")

    defs_o = os.path.join(d, "tlv_defs.o")
    main_o = os.path.join(d, "tlv_main.o")
    run(["clang", "-arch", "arm64", "-O2", "-c", defs_c, "-o", defs_o])
    run(["clang", "-arch", "arm64", "-O2", "-c", main_c, "-o", main_o])

    apple_bin = os.path.join(d, "tlv_apple")
    run(["clang", "-arch", "arm64", defs_o, main_o, "-o", apple_bin])
    apple_out, _ = verify_macho(apple_bin)

    # Test determinism across -j1, -j4, -j8, -j18 (same output basename)
    hashes = {}
    for j in (1, 4, 8, 18):
        jd = os.path.join(d, f"det_{j}")
        os.makedirs(jd, exist_ok=True)
        rb = os.path.join(jd, "tlv_rapid")
        run([rld, f"-j{j}", "--platform", "macos", "--symmap", symmap, "-o", rb, defs_o, main_o])
        got, _ = verify_macho(rb, check_stdout=apple_out)
        hdr, _ = run(["otool", "-hv", rb])
        assert "MH_HAS_TLV_DESCRIPTORS" in hdr.stdout, f"Missing MH_HAS_TLV_DESCRIPTORS in {rb}:\n{hdr.stdout}"
        hashes[j] = sha256(rb)
    assert len(set(hashes.values())) == 1, f"TLV exe non-deterministic: {hashes}"

    # Also test MH_DYLIB with TLV!
    dylib_c = os.path.join(d, "tlv_dylib.c")
    with open(dylib_c, "w") as f:
        f.write(r"""
static _Thread_local int d_init = 11;
static _Thread_local int d_bss;
int dylib_bump(int x) {
    d_init += x;
    d_bss += x * 5;
    return d_init + d_bss;
}
""")
    dylib_o = os.path.join(d, "tlv_dylib.o")
    dylib_out = os.path.join(d, "libtlv.dylib")
    run(["clang", "-arch", "arm64", "-O2", "-c", dylib_c, "-o", dylib_o])
    run([rld, "--platform", "macos", "--symmap", symmap, "-dylib", "-install_name", "@rpath/libtlv.dylib", "-o", dylib_out, dylib_o])
    verify_macho(dylib_out, is_exec=False)
    dhdr, _ = run(["otool", "-hv", dylib_out])
    assert "MH_HAS_TLV_DESCRIPTORS" in dhdr.stdout, f"Missing MH_HAS_TLV_DESCRIPTORS in dylib:\n{dhdr.stdout}"

    driver_c = os.path.join(d, "tlv_driver.c")
    with open(driver_c, "w") as f:
        f.write(r"""
#include <pthread.h>
#include <stdio.h>
extern int dylib_bump(int x);
static void *th(void *arg) {
    int *out = (int *)arg;
    out[0] = dylib_bump(2);
    out[1] = dylib_bump(3);
    return NULL;
}
int main(void) {
    int a[2] = {0}, b[2] = {0};
    pthread_t t;
    pthread_create(&t, NULL, th, a);
    pthread_join(t, NULL);
    b[0] = dylib_bump(10);
    b[1] = dylib_bump(1);
    printf("DYLIB:%d,%d;%d,%d\n", a[0], a[1], b[0], b[1]);
    return 0;
}
""")
    driver_o = os.path.join(d, "tlv_driver.o")
    driver_bin = os.path.join(d, "tlv_driver")
    run(["clang", "-arch", "arm64", "-O2", "-c", driver_c, "-o", driver_o])
    run([rld, "--platform", "macos", "--symmap", symmap, "-rpath", d, "-o", driver_bin, driver_o, dylib_out])
    verify_macho(driver_bin, check_stdout="DYLIB:23,41;71,77\n")

    print(f"  PASS (exe + dylib TLV, exact Apple ld stdout match, sha256={list(hashes.values())[0][:16]}...)")


def test_branch26_islands(rld, symmap, tmp):
    print("[3/5] Testing BRANCH26 >128 MiB branch islands ...")
    d = os.path.join(tmp, "b26_tests")
    os.makedirs(d, exist_ok=True)

    caller_s = os.path.join(d, "caller.s")
    with open(caller_s, "w") as f:
        f.write(r"""
.text
.align 2
.globl _main
_main:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov w0, #19
    bl _far_callee
    /* Also test calling external _printf across >136 MiB padding to __stubs */
    mov x19, x0
    bl _far_tail_entry
    add w0, w0, w19
    adrp x8, l_fmt@PAGE
    add x8, x8, l_fmt@PAGEOFF
    str x0, [sp, #-16]!
    mov x0, x8
    bl _printf
    add sp, sp, #16
    mov w0, #0
    ldp x29, x30, [sp], #16
    ret

.section __TEXT,__cstring,cstring_literals
l_fmt:
    .asciz "ISLAND:%d\n"
""")

    # 136 MiB padding section in __TEXT,__text separating caller and callee!
    pad_s = os.path.join(d, "pad.s")
    with open(pad_s, "w") as f:
        f.write(r"""
.text
.align 2
.globl _pad_block
_pad_block:
    .space 142606336
""")

    callee_s = os.path.join(d, "callee.s")
    with open(callee_s, "w") as f:
        f.write(r"""
.text
.align 2
.globl _far_callee
_far_callee:
    /* Returns w0 * 2 + 4 = 42 for w0=19 */
    lsl w0, w0, #1
    add w0, w0, #4
    ret

.globl _far_tail_entry
_far_tail_entry:
    /* Tail-call via 'b' back across the 136 MiB gap to _near_helper inside caller? Even better: local target! */
    mov w0, #7
    b _far_tail_leaf

.globl _far_tail_leaf
_far_tail_leaf:
    add w0, w0, #3
    ret
""")

    # Also test a REVERSE >136 MiB branch (callee before pad, caller after pad)!
    rev_callee_s = os.path.join(d, "rev_callee.s")
    with open(rev_callee_s, "w") as f:
        f.write(r"""
.text
.align 2
.globl _rev_target
_rev_target:
    mov w0, #31
    ret
""")

    # Also test a pure tail-call 'b' across the >136 MiB gap back to _rev_target in rev_callee.s!
    rev_caller_s = os.path.join(d, "rev_caller.s")
    with open(rev_caller_s, "w") as f:
        f.write(r"""
.text
.align 2
.globl _rev_tail_bounce
_rev_tail_bounce:
    b _rev_target

.globl _main
_main:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _rev_target
    mov x19, x0
    bl _rev_tail_bounce
    add w1, w0, w19
    adrp x0, l_rfmt@PAGE
    add x0, x0, l_rfmt@PAGEOFF
    str x1, [sp, #-16]!
    bl _printf
    add sp, sp, #16
    mov w0, #0
    ldp x29, x30, [sp], #16
    ret

.section __TEXT,__cstring,cstring_literals
l_rfmt:
    .asciz "REV:%d\n"
""")

    caller_o = os.path.join(d, "caller.o")
    pad_o = os.path.join(d, "pad.o")
    callee_o = os.path.join(d, "callee.o")
    rev_callee_o = os.path.join(d, "rev_callee.o")
    rev_caller_o = os.path.join(d, "rev_caller.o")
    for s, o in [
        (caller_s, caller_o),
        (pad_s, pad_o),
        (callee_s, callee_o),
        (rev_callee_s, rev_callee_o),
        (rev_caller_s, rev_caller_o),
    ]:
        run(["clang", "-arch", "arm64", "-c", s, "-o", o])

    # Forward + external _printf island test + determinism across -j1, -j4, -j8, -j18 (same output basename)
    hashes = {}
    for j in (1, 4, 8, 18):
        jd = os.path.join(d, f"det_{j}")
        os.makedirs(jd, exist_ok=True)
        out = os.path.join(jd, "fwd_island")
        _, dt = run([rld, f"-j{j}", "--platform", "macos", "--symmap", symmap, "-o", out, caller_o, pad_o, callee_o], timeout=60)
        verify_macho(out, check_stdout="ISLAND:52\n")
        hashes[j] = sha256(out)
        if j == 1:
            print(f"    fwd island -j1 link: {dt:.1f} ms")
        elif j == 8:
            print(f"    fwd island -j8 link: {dt:.1f} ms")
    assert len(set(hashes.values())) == 1, f"BRANCH26 forward island non-deterministic: {hashes}"

    # Reverse island test (bl + tail-call b across >136 MiB gap)
    rev_out = os.path.join(d, "rev_island")
    run([rld, "--platform", "macos", "--symmap", symmap, "-o", rev_out, rev_callee_o, pad_o, rev_caller_o], timeout=60)
    verify_macho(rev_out, check_stdout="REV:62\n")

    print(f"  PASS (fwd + _printf + rev bl/b >136 MiB islands, sha256={list(hashes.values())[0][:16]}...)")


def test_ios_sim_regression(rld, ios_symmap, base_dir, tmp):
    print("[4/5] Testing iOS Simulator symmap regression ...")
    d = os.path.join(tmp, "ios_reg")
    os.makedirs(d, exist_ok=True)

    # Check if work_counter/obj exists and rewrite paths relative to base_dir
    fl_orig = os.path.join(base_dir, "work_tests", "objs.filelist")
    if os.path.isfile(fl_orig):
        fl = os.path.join(d, "objs.filelist")
        with open(fl_orig) as f_in, open(fl, "w") as f_out:
            for ln in f_in:
                ln = ln.strip()
                if not ln:
                    continue
                marker = "work_counter/"
                if marker in ln:
                    rel = ln[ln.index(marker):]
                    ln = os.path.join(base_dir, rel)
                f_out.write(ln + "\n")
        extra_args = []
        rt_r, _ = run(["clang", "--print-runtime-dir"], check=False)
        if rt_r.returncode == 0:
            rt_a = os.path.join(rt_r.stdout.strip(), "libclang_rt.iossim.a")
            if os.path.isfile(rt_a):
                extra_args.append(rt_a)
        if not extra_args:
            rt_a = "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/clang/21/lib/darwin/libclang_rt.iossim.a"
            if os.path.isfile(rt_a):
                extra_args.append(rt_a)
        out = os.path.join(d, "fl_Counter")
        _, dt = run([rld, "--platform", "ios-simulator", "--symmap", ios_symmap, "-filelist", fl, "-o", out] + extra_args)
        run(["dyld_info", "-validate_only", out])
        run(["codesign", "--verify", "--strict", out])
        hashes = {}
        for j in (1, 4, 8, 18):
            jd = os.path.join(d, f"det_{j}")
            os.makedirs(jd, exist_ok=True)
            oj = os.path.join(jd, "fl_Counter")
            run([rld, f"-j{j}", "--platform", "ios-simulator", "--symmap", ios_symmap, "-filelist", fl, "-o", oj] + extra_args)
            hashes[j] = sha256(oj)
        assert len(set(hashes.values())) == 1, f"iOS Counter non-deterministic: {hashes}"
        print(f"  PASS (fl_Counter linked in {dt:.1f} ms, dyld_info + codesign OK, sha256={list(hashes.values())[0][:16]}...)")
    else:
        print("  SKIP (no work_tests/objs.filelist found)")

    # Also test iOS Simulator TLV dylib link (both initialized+bss AND bss-only)!
    sdk_r = run(["xcrun", "--sdk", "iphonesimulator", "--show-sdk-path"])[0].stdout.strip()
    tlv_s = os.path.join(d, "ios_tlv.c")
    with open(tlv_s, "w") as f:
        f.write("_Thread_local int ios_t = 7; _Thread_local int ios_z; int ios_get(void) { return ios_t + ios_z; }\n")
    tlv_o = os.path.join(d, "ios_tlv.o")
    tlv_dy = os.path.join(d, "libiostlv.dylib")
    run(["clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", sdk_r, "-O2", "-c", tlv_s, "-o", tlv_o])
    run([rld, "--platform", "ios-simulator", "--symmap", ios_symmap, "-dylib", "-install_name", "@rpath/libiostlv.dylib", "-o", tlv_dy, tlv_o])
    run(["dyld_info", "-validate_only", tlv_dy])
    run(["codesign", "--verify", "--strict", tlv_dy])
    print("  PASS (iOS Simulator TLV dylib dyld_info + codesign OK)")

    # BSS-only TLV executable check (no __thread_data section at all!)
    bss_c = os.path.join(d, "bss_tlv.c")
    with open(bss_c, "w") as f:
        f.write(
            "#include <pthread.h>\n#include <stdio.h>\n"
            "static _Thread_local int bz;\n"
            "static void *f(void *a) { *(int *)a = bz; bz = 99; return NULL; }\n"
            "int main(void) { bz = 12; int seen = -1; pthread_t t; pthread_create(&t, NULL, f, &seen); pthread_join(t, NULL); printf(\"BSS:%d:%d\\n\", bz, seen); return 0; }\n"
        )
    bss_o = os.path.join(d, "bss_tlv.o")
    bss_bin = os.path.join(d, "bss_tlv")
    mac_symmap = os.path.join(base_dir, "work_tests", "legacy_macos_symmap.bin")
    run(["clang", "-arch", "arm64", "-O2", "-c", bss_c, "-o", bss_o])
    run([rld, "--platform", "macos", "--symmap", mac_symmap, "-o", bss_bin, bss_o])
    verify_macho(bss_bin, check_stdout="BSS:12:0\n")
    print("  PASS (BSS-only TLV exe without __thread_data OK)")


def test_mt_stress(rld, ios_symmap, base_dir, tmp):
    print("[5/5] Running synthetic 1,801-object MT stress benchmark & determinism check ...")
    bench_gen = os.path.join(base_dir, "bench_gen.py")
    if not os.path.isfile(bench_gen):
        print("  SKIP (no bench_gen.py)")
        return
    d = os.path.join(tmp, "stress")
    os.makedirs(d, exist_ok=True)
    # Inspect bench_gen.py CLI or generate objects
    r, _ = run(["python3", bench_gen, "1800", d], check=False, timeout=120)
    if r.returncode != 0:
        print(f"  SKIP (bench_gen.py rc={r.returncode}: {r.stderr.strip()[:200]})")
        return
    fl = os.path.join(d, "objs.filelist")
    if not os.path.isfile(fl):
        objs = sorted(os.path.join(d, fn) for fn in os.listdir(d) if fn.endswith(".o"))
        with open(fl, "w") as f:
            for o in objs:
                f.write(o + "\n")
    with open(fl) as f:
        n_objs = sum(1 for ln in f if ln.strip())
    hashes = {}
    timings = {}
    for j in (1, 4, 8, 18):
        jd = os.path.join(d, f"det_{j}")
        os.makedirs(jd, exist_ok=True)
        out = os.path.join(jd, "stress_bin")
        # Warm once on j=18
        if j == 18:
            run([rld, f"-j{j}", "--platform", "ios-simulator", "--symmap", ios_symmap, "-filelist", fl, "-o", out], timeout=60)
        res, dt = run([rld, f"-j{j}", "--stats", "--platform", "ios-simulator", "--symmap", ios_symmap, "-filelist", fl, "-o", out], timeout=60)
        hashes[j] = sha256(out)
        timings[j] = dt
        stats_line = [ln for ln in res.stderr.splitlines() if ln.startswith("stats:")]
        print(f"    -j{j:2d} ({n_objs} objs): wall={dt:.1f} ms  {stats_line[0] if stats_line else ''}")
    assert len(set(hashes.values())) == 1, f"Stress link non-deterministic: {hashes}"
    print(f"  PASS (stress {n_objs} objs deterministic, sha256={list(hashes.values())[0][:16]}...)")


def main():
    if len(sys.argv) < 4:
        print("usage: test_wave7e.py <rapid-ld> <macos-symmap> <ios-sim-symmap> [base-dir]")
        sys.exit(2)
    rld = os.path.abspath(sys.argv[1])
    mac_symmap = os.path.abspath(sys.argv[2])
    ios_symmap = os.path.abspath(sys.argv[3])
    base_dir = os.path.abspath(sys.argv[4]) if len(sys.argv) > 4 else os.path.dirname(ios_symmap)

    tmp = tempfile.mkdtemp(prefix="w7e_test_")
    try:
        test_archive_forcing(rld, mac_symmap, tmp)
        test_tlv(rld, mac_symmap, tmp)
        test_branch26_islands(rld, mac_symmap, tmp)
        test_ios_sim_regression(rld, ios_symmap, base_dir, tmp)
        test_mt_stress(rld, ios_symmap, base_dir, tmp)
        print("\nALL WAVE-7E TESTS PASSED!")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
