/*
 * test_wave23g.c — Wave-23G verification & benchmark suite for rapid-ld.
 *
 * Tests multi-object Swift + ObjC + SwiftUI fixtures (ObjC categories/protocols/
 * classrefs/selrefs/imageinfo merge, __swift5_* reflection metadata, weak defs/
 * imports & LC_LOAD_WEAK_DYLIB, re-exported TBDs, N_ABS symbols, >128 MiB arm64
 * branch islands, and a medium-app multi-module scale benchmark) using BOTH
 * rapid-ld and Apple ld, asserting identical live execution output and printing
 * side-by-side link times in milliseconds.
 *
 * Compile & run on macOS arm64:
 *   clang -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -o test_wave23g test_wave23g.c
 *   ./test_wave23g [rapid-ld] [ios_sim_symmap.bin] [sim_udid]
 */
#include <errno.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MH_WEAK_DEFINES
#define MH_WEAK_DEFINES 0x00008000u
#endif
#ifndef MH_BINDS_TO_WEAK
#define MH_BINDS_TO_WEAK 0x00010000u
#endif
#ifndef LC_LOAD_WEAK_DYLIB
#define LC_LOAD_WEAK_DYLIB (0x18 | LC_REQ_DYLD)
#endif

static const char *g_rld = "./rapid-ld";
static const char *g_symmap = "./ios_sim_symmap.bin";
static const char *g_sim = "575E08F8-4153-4858-B8A3-B12A079C20CF";
static char g_sdk[1024];
static char g_tmp[1024];
static int g_pass = 0;
static int g_fail = 0;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static void failf(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "  FAIL: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    g_fail++;
}

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "fatal: cannot write %s: %s\n", path, strerror(errno));
        exit(2);
    }
    fputs(content, f);
    fclose(f);
}

static void make_dir(const char *path) {
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "fatal: mkdir %s: %s\n", path, strerror(errno));
        exit(2);
    }
}

static char *run_capture(char *const argv[], int *out_rc, double *out_ms) {
    int pfd[2];
    if (pipe(pfd) != 0) {
        fprintf(stderr, "fatal: pipe failed\n");
        exit(2);
    }
    double t0 = now_ms();
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        fprintf(stderr, "fatal: fork failed\n");
        exit(2);
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (len + 1024 >= cap) {
            cap *= 2;
            buf = realloc(buf, cap);
        }
        ssize_t n = read(pfd[0], buf + len, cap - len - 1);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(pfd[0]);
    buf[len] = '\0';
    int status = 0;
    waitpid(pid, &status, 0);
    double dt = now_ms() - t0;
    if (out_ms) *out_ms = dt;
    if (out_rc) {
        *out_rc = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    }
    return buf;
}

static bool run_checked(char *const argv[], const char *label, double *out_ms) {
    int rc = 0;
    char *out = run_capture(argv, &rc, out_ms);
    if (rc != 0) {
        failf("%s (rc=%d)\n%s", label, rc, out);
        free(out);
        return false;
    }
    free(out);
    return true;
}

static char *trim_trailing(char *s) {
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r')) s[--l] = '\0';
    return s;
}

static bool inspect_macho(const char *path, uint32_t *out_flags,
                          uint64_t *out_imginfo_sz, uint64_t *out_protolist_sz,
                          bool *out_has_weak_dylib, const char *check_dylib_name,
                          bool *out_found_dylib) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    struct mach_header_64 mh;
    if (fread(&mh, sizeof(mh), 1, f) != 1 || mh.magic != MH_MAGIC_64) {
        fclose(f);
        return false;
    }
    if (out_flags) *out_flags = mh.flags;
    if (out_imginfo_sz) *out_imginfo_sz = 0;
    if (out_protolist_sz) *out_protolist_sz = 0;
    if (out_has_weak_dylib) *out_has_weak_dylib = false;
    if (out_found_dylib) *out_found_dylib = false;

    uint8_t *cmds = malloc(mh.sizeofcmds ? mh.sizeofcmds : 1);
    if (mh.sizeofcmds > 0 && fread(cmds, mh.sizeofcmds, 1, f) != 1) {
        free(cmds);
        fclose(f);
        return false;
    }
    fclose(f);

    const uint8_t *p = cmds;
    for (uint32_t i = 0; i < mh.ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)p;
            const struct section_64 *secs = (const struct section_64 *)(p + sizeof(*seg));
            for (uint32_t s = 0; s < seg->nsects; s++) {
                if (strncmp(secs[s].sectname, "__objc_imageinfo", 16) == 0 && out_imginfo_sz) {
                    *out_imginfo_sz = secs[s].size;
                }
                if (strncmp(secs[s].sectname, "__objc_protolist", 16) == 0 && out_protolist_sz) {
                    *out_protolist_sz = secs[s].size;
                }
            }
        } else if (lc->cmd == LC_LOAD_WEAK_DYLIB) {
            if (out_has_weak_dylib) *out_has_weak_dylib = true;
            if (check_dylib_name && out_found_dylib) {
                const struct dylib_command *dc = (const struct dylib_command *)p;
                const char *dn = (const char *)(p + dc->dylib.name.offset);
                if (strstr(dn, check_dylib_name) != NULL) *out_found_dylib = true;
            }
        } else if (lc->cmd == LC_LOAD_DYLIB) {
            if (check_dylib_name && out_found_dylib) {
                const struct dylib_command *dc = (const struct dylib_command *)p;
                const char *dn = (const char *)(p + dc->dylib.name.offset);
                if (strstr(dn, check_dylib_name) != NULL) *out_found_dylib = true;
            }
        }
        p += lc->cmdsize;
    }
    free(cmds);
    return true;
}

static bool has_swift5_section(const char *path, const char *sect_name) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    struct mach_header_64 mh;
    if (fread(&mh, sizeof(mh), 1, f) != 1 || mh.magic != MH_MAGIC_64) {
        fclose(f);
        return false;
    }
    uint8_t *cmds = malloc(mh.sizeofcmds ? mh.sizeofcmds : 1);
    if (mh.sizeofcmds > 0 && fread(cmds, mh.sizeofcmds, 1, f) != 1) {
        free(cmds);
        fclose(f);
        return false;
    }
    fclose(f);
    bool found = false;
    const uint8_t *p = cmds;
    for (uint32_t i = 0; i < mh.ncmds && !found; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)p;
            const struct section_64 *secs = (const struct section_64 *)(p + sizeof(*seg));
            for (uint32_t s = 0; s < seg->nsects; s++) {
                if (strncmp(secs[s].sectname, sect_name, 16) == 0 && secs[s].size > 0) {
                    found = true;
                    break;
                }
            }
        }
        p += lc->cmdsize;
    }
    free(cmds);
    return found;
}

static bool verify_and_compare(const char *name, const char *apple_bin, const char *rapid_bin,
                               double apple_ms, double rapid_ms) {
    char *dv_argv[] = { "dyld_info", "-validate_only", (char *)rapid_bin, NULL };
    if (!run_checked(dv_argv, "dyld_info -validate_only", NULL)) return false;

    char *cs_argv[] = { "codesign", "--verify", "--strict", (char *)rapid_bin, NULL };
    if (!run_checked(cs_argv, "codesign --verify --strict", NULL)) return false;

    char *run_a[] = { "xcrun", "simctl", "spawn", (char *)g_sim, (char *)apple_bin, NULL };
    char *run_r[] = { "xcrun", "simctl", "spawn", (char *)g_sim, (char *)rapid_bin, NULL };
    int rc_a = 0, rc_r = 0;
    char *out_a = run_capture(run_a, &rc_a, NULL);
    char *out_r = run_capture(run_r, &rc_r, NULL);
    bool ok = (rc_a == rc_r && strcmp(out_a, out_r) == 0);
    if (!ok) {
        failf("%s output mismatch (apple rc=%d, rapid rc=%d)\n  APPLE: %s\n  RAPID: %s",
              name, rc_a, rc_r, out_a, out_r);
    } else {
        double speedup = rapid_ms > 0.0 ? (apple_ms / rapid_ms) : 0.0;
        printf("  PASS %-32s apple=%6.2fms  rapid=%6.2fms  (%.2fx)  out=%s\n",
               name, apple_ms, rapid_ms, speedup, trim_trailing(out_r));
    }
    free(out_a);
    free(out_r);
    return ok;
}

static void rm_tree(const char *path) {
    char *argv[] = { "rm", "-rf", (char *)path, NULL };
    int rc = 0;
    char *out = run_capture(argv, &rc, NULL);
    free(out);
}

/* ---------- Test 1: ObjC Categories, Protocols, Classrefs, Selrefs, ImageInfo ---------- */
static void test_objc_metadata(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/objc", g_tmp);
    make_dir(dir);

    char oc1[1280], oc2[1280], oc3[1280], o1[1280], o2[1280], o3[1280];
    snprintf(oc1, sizeof(oc1), "%s/oc1.m", dir);
    snprintf(oc2, sizeof(oc2), "%s/oc2.m", dir);
    snprintf(oc3, sizeof(oc3), "%s/oc3.m", dir);
    snprintf(o1, sizeof(o1), "%s/oc1.o", dir);
    snprintf(o2, sizeof(o2), "%s/oc2.o", dir);
    snprintf(o3, sizeof(o3), "%s/oc3.o", dir);

    write_file(oc1,
        "#import <Foundation/Foundation.h>\n"
        "@protocol SampleProto <NSObject>\n"
        "- (int)baseScore;\n"
        "@end\n"
        "@interface SampleBase : NSObject <SampleProto>\n"
        "- (int)baseScore;\n"
        "@end\n"
        "@implementation SampleBase\n"
        "- (int)baseScore { return 10; }\n"
        "@end\n");

    write_file(oc2,
        "#import <Foundation/Foundation.h>\n"
        "@protocol SampleProto <NSObject>\n"
        "- (int)baseScore;\n"
        "@end\n"
        "@interface SampleBase : NSObject <SampleProto>\n"
        "@end\n"
        "@interface SampleBase (ExtraA)\n"
        "- (int)extraA;\n"
        "@end\n"
        "@implementation SampleBase (ExtraA)\n"
        "- (int)extraA { return 12; }\n"
        "@end\n");

    write_file(oc3,
        "#import <Foundation/Foundation.h>\n"
        "#include <stdio.h>\n"
        "@protocol SampleProto <NSObject>\n"
        "- (int)baseScore;\n"
        "@end\n"
        "@interface SampleBase : NSObject <SampleProto>\n"
        "@end\n"
        "@interface SampleBase (ExtraA)\n"
        "- (int)extraA;\n"
        "@end\n"
        "@interface SampleBase (ExtraB)\n"
        "- (int)extraB;\n"
        "@end\n"
        "@implementation SampleBase (ExtraB)\n"
        "- (int)extraB { return 20; }\n"
        "@end\n"
        "int main(void) {\n"
        "  @autoreleasepool {\n"
        "    SampleBase *b = [[SampleBase alloc] init];\n"
        "    int conforms = [b conformsToProtocol:@protocol(SampleProto)] ? 1 : 0;\n"
        "    printf(\"OBJC:%d:%d\\n\", [b baseScore] + [b extraA] + [b extraB], conforms);\n"
        "  }\n"
        "  return 0;\n"
        "}\n");

    char *c1[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-c", oc1, "-o", o1, NULL };
    char *c2[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-c", oc2, "-o", o2, NULL };
    char *c3[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-c", oc3, "-o", o3, NULL };
    if (!run_checked(c1, "compile oc1.m", NULL) || !run_checked(c2, "compile oc2.m", NULL) || !run_checked(c3, "compile oc3.m", NULL)) return;

    char bin_a[1280], bin_r[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/objc_apple", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/objc_rapid", dir);
    double ta = 0, tr = 0;
    char *la[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                   "-syslibroot", g_sdk, "-e", "_main", "-o", bin_a, o1, o2, o3,
                   "-lSystem", "-lobjc", "-framework", "Foundation", NULL };
    char *lr[] = { (char *)g_rld, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "--symmap", (char *)g_symmap, "-o", bin_r, o1, o2, o3, NULL };
    if (!run_checked(la, "apple ld objc", &ta) || !run_checked(lr, "rapid-ld objc", &tr)) return;

    uint64_t img_a = 0, img_r = 0, pl_a = 0, pl_r = 0;
    inspect_macho(bin_a, NULL, &img_a, &pl_a, NULL, NULL, NULL);
    inspect_macho(bin_r, NULL, &img_r, &pl_r, NULL, NULL, NULL);
    if (img_r != 8) {
        failf("objc_imageinfo size=%llu (expected 8, apple=%llu)",
              (unsigned long long)img_r, (unsigned long long)img_a);
        return;
    }
    if (pl_r != pl_a) {
        failf("objc_protolist size mismatch: rapid=%llu apple=%llu",
              (unsigned long long)pl_r, (unsigned long long)pl_a);
        return;
    }
    if (verify_and_compare("objc_cat_proto_imageinfo", bin_a, bin_r, ta, tr)) g_pass++;
}

/* ---------- Test 2: Full Swift + SwiftUI + __swift5_* Reflection Sections ---------- */
static void test_swift5_and_swiftui(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/swift5", g_tmp);
    make_dir(dir);

    char mod_sw[1280], main_sw[1280], mod_o[1280], main_o[1280], mod_m[1280];
    snprintf(mod_sw, sizeof(mod_sw), "%s/Kit.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(mod_o, sizeof(mod_o), "%s/Kit.o", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(mod_m, sizeof(mod_m), "%s/Kit.swiftmodule", dir);

    write_file(mod_sw,
        "import Foundation\n"
        "import SwiftUI\n"
        "public protocol Describeable {\n"
        "    associatedtype Tag\n"
        "    var tag: Tag { get }\n"
        "}\n"
        "public enum MultiPayload {\n"
        "    case empty\n"
        "    case number(Int64)\n"
        "    case pair(Int32, Int32)\n"
        "    case label(String)\n"
        "}\n"
        "public struct Box<T: Equatable>: Describeable {\n"
        "    public typealias Tag = String\n"
        "    public var value: T\n"
        "    public var tag: String { \"box\" }\n"
        "}\n"
        "public struct BannerView: View {\n"
        "    public let text: String\n"
        "    public var body: some View {\n"
        "        VStack { Text(text); Image(systemName: \"bolt\") }\n"
        "    }\n"
        "}\n"
        "func applyEscaping(_ fn: @escaping (Int) -> Int) -> Int { fn(10) }\n"
        "public func runClosure(_ base: Int) -> Int {\n"
        "    let offset = base + 5\n"
        "    return applyEscaping { x in x + offset }\n"
        "}\n"
        "public func describeAll() -> String {\n"
        "    let b = Box(value: 7)\n"
        "    let m = Mirror(reflecting: b)\n"
        "    let labels = m.children.compactMap { $0.label }.joined(separator: \",\")\n"
        "    let mp: [MultiPayload] = [.empty, .number(99), .pair(3, 4), .label(\"ok\")]\n"
        "    var acc = 0\n"
        "    for item in mp {\n"
        "        switch item {\n"
        "        case .empty: acc += 1\n"
        "        case .number(let n): acc += Int(n)\n"
        "        case .pair(let x, let y): acc += Int(x + y)\n"
        "        case .label(let s): acc += s.count\n"
        "        }\n"
        "    }\n"
        "    let v = BannerView(text: \"W23G\")\n"
        "    return \"SW:\\(v.text):\\(b.tag):\\(labels):\\(acc):\\(runClosure(2))\"\n"
        "}\n");

    write_file(main_sw,
        "import Foundation\n"
        "import Kit\n"
        "print(describeAll())\n");

    char *s1[] = { "swiftc", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                   "-parse-as-library", "-emit-object", "-emit-module", "-emit-module-path", mod_m,
                   "-O", "-module-name", "Kit", mod_sw, "-o", mod_o, NULL };
    char *s2[] = { "swiftc", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                   "-emit-object", "-I", dir, "-module-name", "App", main_sw, "-o", main_o, NULL };
    if (!run_checked(s1, "swiftc Kit.swift", NULL) || !run_checked(s2, "swiftc main.swift", NULL)) return;

    char bin_a[1280], bin_r[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/swift_apple", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/swift_rapid", dir);
    double ta = 0, tr = 0;
    char *la[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                   "-syslibroot", g_sdk, "-e", "_main", "-o", bin_a, mod_o, main_o,
                   "-lSystem", "-lobjc", "-framework", "Foundation", "-framework", "SwiftUI", NULL };
    char *lr[] = { (char *)g_rld, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "--symmap", (char *)g_symmap, "-o", bin_r, mod_o, main_o, NULL };
    if (!run_checked(la, "apple ld swift5", &ta) || !run_checked(lr, "rapid-ld swift5", &tr)) return;

    const char *req_secs[] = {
        "__swift5_types", "__swift5_proto", "__swift5_protos",
        "__swift5_fieldmd", "__swift5_assocty", "__swift5_reflstr", "__swift5_typeref",
        NULL
    };
    for (int i = 0; req_secs[i]; i++) {
        if (has_swift5_section(bin_a, req_secs[i]) && !has_swift5_section(bin_r, req_secs[i])) {
            failf("missing %s in rapid-ld output", req_secs[i]);
            return;
        }
    }
    if (verify_and_compare("swift5_reflection_swiftui", bin_a, bin_r, ta, tr)) g_pass++;
}

/* ---------- Test 3: Weak Defs, Unresolved Weak Imports, MH_WEAK_DEFINES/BINDS_TO_WEAK ---------- */
static void test_weak_and_abs(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/weak", g_tmp);
    make_dir(dir);

    char w1[1280], w2[1280], abs_s[1280], o1[1280], o2[1280], oabs[1280];
    snprintf(w1, sizeof(w1), "%s/w1.c", dir);
    snprintf(w2, sizeof(w2), "%s/w2.c", dir);
    snprintf(abs_s, sizeof(abs_s), "%s/abs.s", dir);
    snprintf(o1, sizeof(o1), "%s/w1.o", dir);
    snprintf(o2, sizeof(o2), "%s/w2.o", dir);
    snprintf(oabs, sizeof(oabs), "%s/abs.o", dir);

    write_file(w1,
        "#include <stdint.h>\n"
        "#include <stdio.h>\n"
        "__attribute__((weak)) int weak_pick(void) { return 11; }\n"
        "extern int absent_opt_fn(void) __attribute__((weak_import));\n"
        "extern char abs_magic_val[];\n"
        "int main(void) {\n"
        "  int opt = absent_opt_fn ? absent_opt_fn() : 99;\n"
        "  uintptr_t av = (uintptr_t)abs_magic_val;\n"
        "  printf(\"WK:%d:%d:0x%lx\\n\", weak_pick(), opt, (unsigned long)av);\n"
        "  return 0;\n"
        "}\n");

    write_file(w2,
        "__attribute__((weak)) int weak_pick(void) { return 22; }\n");

    write_file(abs_s,
        ".globl _abs_magic_val\n"
        ".set _abs_magic_val, 0x1234\n");

    char *c1[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", w1, "-o", o1, NULL };
    char *c2[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", w2, "-o", o2, NULL };
    char *c3[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", abs_s, "-o", oabs, NULL };
    if (!run_checked(c1, "compile w1.c", NULL) || !run_checked(c2, "compile w2.c", NULL) || !run_checked(c3, "compile abs.s", NULL)) return;

    char bin_a[1280], bin_r[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/weak_apple", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/weak_rapid", dir);
    double ta = 0, tr = 0;
    char *la[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                   "-syslibroot", g_sdk, "-undefined", "dynamic_lookup", "-e", "_main",
                   "-o", bin_a, o1, o2, oabs, "-lSystem", NULL };
    char *lr[] = { (char *)g_rld, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "--symmap", (char *)g_symmap, "-o", bin_r, o1, o2, oabs, NULL };
    if (!run_checked(la, "apple ld weak+abs", &ta) || !run_checked(lr, "rapid-ld weak+abs", &tr)) return;

    uint32_t flags = 0;
    inspect_macho(bin_r, &flags, NULL, NULL, NULL, NULL, NULL);
    if (!(flags & MH_WEAK_DEFINES) || !(flags & MH_BINDS_TO_WEAK)) {
        failf("missing weak header flags in rapid-ld output: 0x%x", flags);
        return;
    }
    if (verify_and_compare("weak_defs_imports_abs", bin_a, bin_r, ta, tr)) g_pass++;
}

/* ---------- Test 4: Re-exported TBD v4 + -weak_library -> LC_LOAD_WEAK_DYLIB ---------- */
static void test_reexported_tbd(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/tbd", g_tmp);
    make_dir(dir);

    char child_c[1280], child_o[1280], child_dy[1280], umb_dy[1280];
    char child_tbd[1280], umb_tbd[1280], main_c[1280], main_o[1280];
    snprintf(child_c, sizeof(child_c), "%s/child.c", dir);
    snprintf(child_o, sizeof(child_o), "%s/child.o", dir);
    snprintf(child_dy, sizeof(child_dy), "%s/libChild.dylib", dir);
    snprintf(umb_dy, sizeof(umb_dy), "%s/libUmbrella.dylib", dir);
    snprintf(child_tbd, sizeof(child_tbd), "%s/libChild.tbd", dir);
    snprintf(umb_tbd, sizeof(umb_tbd), "%s/libUmbrella.tbd", dir);
    snprintf(main_c, sizeof(main_c), "%s/tbd_main.c", dir);
    snprintf(main_o, sizeof(main_o), "%s/tbd_main.o", dir);

    write_file(child_c, "int child_add(int a, int b) { return a + b + 100; }\n");
    write_file(main_c,
        "#include <stdio.h>\n"
        "extern int child_add(int a, int b);\n"
        "int main(void) { printf(\"TBD:%d\\n\", child_add(15, 27)); return 0; }\n");

    char *cc[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", child_c, "-o", child_o, NULL };
    char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", main_c, "-o", main_o, NULL };
    if (!run_checked(cc, "compile child.c", NULL) || !run_checked(cm, "compile tbd_main.c", NULL)) return;

    char *ldc[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                    "-syslibroot", g_sdk, "-dylib", "-install_name", "@rpath/libChild.dylib",
                    "-o", child_dy, child_o, "-lSystem", NULL };
    if (!run_checked(ldc, "link libChild.dylib", NULL)) return;

    char *ldu[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                    "-syslibroot", g_sdk, "-dylib", "-install_name", "@rpath/libUmbrella.dylib",
                    "-reexport_library", child_dy, "-o", umb_dy, "-lSystem", NULL };
    if (!run_checked(ldu, "link libUmbrella.dylib", NULL)) return;

    write_file(child_tbd,
        "--- !tapi-tbd\n"
        "tbd-version: 4\n"
        "targets: [ arm64-ios-simulator ]\n"
        "install-name: '@rpath/libChild.dylib'\n"
        "current-version: 1.0.0\n"
        "compatibility-version: 1.0.0\n"
        "exports:\n"
        "  - targets: [ arm64-ios-simulator ]\n"
        "    symbols: [ _child_add ]\n"
        "...\n");

    write_file(umb_tbd,
        "--- !tapi-tbd\n"
        "tbd-version: 4\n"
        "targets: [ arm64-ios-simulator ]\n"
        "install-name: '@rpath/libUmbrella.dylib'\n"
        "current-version: 1.0.0\n"
        "compatibility-version: 1.0.0\n"
        "reexported-libraries:\n"
        "  - targets: [ arm64-ios-simulator ]\n"
        "    libraries: [ '@rpath/libChild.dylib' ]\n"
        "...\n");

    char bin_a[1280], bin_r[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/tbd_apple", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/tbd_rapid", dir);
    double ta = 0, tr = 0;
    char *la[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                   "-syslibroot", g_sdk, "-rpath", dir, "-L", dir, "-e", "_main",
                   "-o", bin_a, main_o, "-weak_library", umb_tbd, "-lSystem", NULL };
    char *lr[] = { (char *)g_rld, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "--symmap", (char *)g_symmap, "-rpath", dir, "-L", dir,
                   "-o", bin_r, main_o, "-weak_library", umb_tbd, NULL };
    if (!run_checked(la, "apple ld reexport tbd", &ta) || !run_checked(lr, "rapid-ld reexport tbd", &tr)) return;

    bool has_weak = false, found_umb = false;
    inspect_macho(bin_r, NULL, NULL, NULL, &has_weak, "libUmbrella.dylib", &found_umb);
    if (!has_weak || !found_umb) {
        failf("expected LC_LOAD_WEAK_DYLIB libUmbrella.dylib (has_weak=%d found=%d)", has_weak, found_umb);
        return;
    }
    if (verify_and_compare("reexported_tbd_weak_dylib", bin_a, bin_r, ta, tr)) g_pass++;
}

/* ---------- Test 5: Large Binary >128 MiB arm64 Branch Islands ---------- */
static void test_branch_islands(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/big", g_tmp);
    make_dir(dir);

    char sa[1280], sp[1280], sb[1280], oa[1280], op[1280], ob[1280];
    snprintf(sa, sizeof(sa), "%s/big_a.s", dir);
    snprintf(sp, sizeof(sp), "%s/big_pad.s", dir);
    snprintf(sb, sizeof(sb), "%s/big_b.s", dir);
    snprintf(oa, sizeof(oa), "%s/big_a.o", dir);
    snprintf(op, sizeof(op), "%s/big_pad.o", dir);
    snprintf(ob, sizeof(ob), "%s/big_b.o", dir);

    write_file(sa,
        ".text\n"
        ".globl _far_fn\n"
        ".p2align 2\n"
        "_far_fn:\n"
        "  mov w0, #77\n"
        "  ret\n"
        ".subsections_via_symbols\n");

    write_file(sp,
        ".text\n"
        ".globl _pad_1\n"
        "_pad_1:\n"
        ".space 0x04200000\n"
        ".globl _pad_2\n"
        "_pad_2:\n"
        ".space 0x04200000\n"
        ".subsections_via_symbols\n");

    write_file(sb,
        ".text\n"
        ".globl _main\n"
        ".p2align 2\n"
        "_main:\n"
        "  stp x29, x30, [sp, #-16]!\n"
        "  bl _far_fn\n"
        "  ldp x29, x30, [sp], #16\n"
        "  ret\n"
        ".subsections_via_symbols\n");

    char *ca[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", sa, "-o", oa, NULL };
    char *cp[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", sp, "-o", op, NULL };
    char *cb[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", sb, "-o", ob, NULL };
    if (!run_checked(ca, "compile big_a.s", NULL) ||
        !run_checked(cp, "compile big_pad.s", NULL) ||
        !run_checked(cb, "compile big_b.s", NULL)) return;

    char bin_a[1280], bin_r[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/big_apple", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/big_rapid", dir);
    double ta = 0, tr = 0;
    char *la[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                   "-syslibroot", g_sdk, "-e", "_main", "-o", bin_a, oa, op, ob, "-lSystem", NULL };
    char *lr[] = { (char *)g_rld, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "--symmap", (char *)g_symmap, "-o", bin_r, oa, op, ob, NULL };
    if (!run_checked(la, "apple ld >128MB", &ta) || !run_checked(lr, "rapid-ld >128MB", &tr)) return;

    if (verify_and_compare("branch_islands_134MB", bin_a, bin_r, ta, tr)) g_pass++;
}

/* ---------- Test 6: Medium Multi-Module App Benchmark (40+ objs: Swift + ObjC + SwiftUI + C) ---------- */
static void test_medium_app_bench(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/med", g_tmp);
    make_dir(dir);

    const int n_c_mods = 24;
    const int n_objc_mods = 12;
    const int n_sw_mods = 6;
    const int total_objs = n_c_mods + n_objc_mods + n_sw_mods + 1;
    char **objs = calloc((size_t)total_objs, sizeof(char *));
    int oi = 0;

    char src[1280], obj[1280], buf[4096];
    for (int i = 0; i < n_c_mods; i++) {
        snprintf(src, sizeof(src), "%s/cmod_%02d.c", dir, i);
        snprintf(obj, sizeof(obj), "%s/cmod_%02d.o", dir, i);
        snprintf(buf, sizeof(buf),
            "__attribute__((weak)) int shared_bias(void) { return 3; }\n"
            "int cmod_%02d(int x) { return x + %d + shared_bias(); }\n",
            i, i + 1);
        write_file(src, buf);
        char *cc[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-O2", "-c", src, "-o", obj, NULL };
        if (!run_checked(cc, "compile cmod", NULL)) goto cleanup;
        objs[oi++] = strdup(obj);
    }

    for (int i = 0; i < n_objc_mods; i++) {
        snprintf(src, sizeof(src), "%s/ocmod_%02d.m", dir, i);
        snprintf(obj, sizeof(obj), "%s/ocmod_%02d.o", dir, i);
        snprintf(buf, sizeof(buf),
            "#import <Foundation/Foundation.h>\n"
            "@protocol MedProto <NSObject>\n"
            "- (int)val;\n"
            "@end\n"
            "@interface MedObj%02d : NSObject <MedProto>\n"
            "@end\n"
            "@implementation MedObj%02d\n"
            "- (int)val { return %d; }\n"
            "@end\n"
            "int ocmod_%02d(void) { @autoreleasepool { return [[[MedObj%02d alloc] init] val]; } }\n",
            i, i, (i + 1) * 2, i, i);
        write_file(src, buf);
        char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-O2", "-c", src, "-o", obj, NULL };
        if (!run_checked(cm, "compile ocmod", NULL)) goto cleanup;
        objs[oi++] = strdup(obj);
    }

    for (int i = 0; i < n_sw_mods; i++) {
        snprintf(src, sizeof(src), "%s/SwMod%02d.swift", dir, i);
        snprintf(obj, sizeof(obj), "%s/SwMod%02d.o", dir, i);
        char mname[32];
        snprintf(mname, sizeof(mname), "SwMod%02d", i);
        snprintf(buf, sizeof(buf),
            "import Foundation\n"
            "import SwiftUI\n"
            "public struct Card%02d: View {\n"
            "    public let value: Int\n"
            "    public var body: some View { Text(\"\\(value)\") }\n"
            "}\n"
            "@_cdecl(\"swmod_%02d\")\n"
            "public func swmod_%02d(_ x: Int32) -> Int32 {\n"
            "    let c = Card%02d(value: Int(x) + %d)\n"
            "    let m = Mirror(reflecting: c)\n"
            "    return Int32(c.value + m.children.count)\n"
            "}\n",
            i, i, i, i, i + 1);
        write_file(src, buf);
        char *cs[] = { "swiftc", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                       "-parse-as-library", "-emit-object", "-O", "-module-name", mname, src, "-o", obj, NULL };
        if (!run_checked(cs, "compile SwMod", NULL)) goto cleanup;
        objs[oi++] = strdup(obj);
    }

    {
        char main_c[1280], main_o[1280];
        snprintf(main_c, sizeof(main_c), "%s/med_main.c", dir);
        snprintf(main_o, sizeof(main_o), "%s/med_main.o", dir);
        FILE *f = fopen(main_c, "w");
        fprintf(f, "#include <stdio.h>\n");
        for (int i = 0; i < n_c_mods; i++) fprintf(f, "extern int cmod_%02d(int);\n", i);
        for (int i = 0; i < n_objc_mods; i++) fprintf(f, "extern int ocmod_%02d(void);\n", i);
        for (int i = 0; i < n_sw_mods; i++) fprintf(f, "extern int swmod_%02d(int);\n", i);
        fprintf(f, "int main(void) {\n  int s = 0;\n");
        for (int i = 0; i < n_c_mods; i++) fprintf(f, "  s += cmod_%02d(%d);\n", i, i);
        for (int i = 0; i < n_objc_mods; i++) fprintf(f, "  s += ocmod_%02d();\n", i);
        for (int i = 0; i < n_sw_mods; i++) fprintf(f, "  s += swmod_%02d(%d);\n", i, i);
        fprintf(f, "  printf(\"MED:%%d\\n\", s);\n  return 0;\n}\n");
        fclose(f);
        char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-O2", "-c", main_c, "-o", main_o, NULL };
        if (!run_checked(cm, "compile med_main.c", NULL)) goto cleanup;
        objs[oi++] = strdup(main_o);
    }

    {
        char bin_a[1280], bin_r[1280];
        snprintf(bin_a, sizeof(bin_a), "%s/med_apple", dir);
        snprintf(bin_r, sizeof(bin_r), "%s/med_rapid", dir);

        char **la = calloc((size_t)(oi + 24), sizeof(char *));
        int k = 0;
        la[k++] = "ld"; la[k++] = "-arch"; la[k++] = "arm64";
        la[k++] = "-platform_version"; la[k++] = "ios-simulator"; la[k++] = "17.0"; la[k++] = "27.3";
        la[k++] = "-syslibroot"; la[k++] = g_sdk; la[k++] = "-e"; la[k++] = "_main";
        la[k++] = "-o"; la[k++] = bin_a;
        for (int i = 0; i < oi; i++) la[k++] = objs[i];
        la[k++] = "-lSystem"; la[k++] = "-lobjc";
        la[k++] = "-framework"; la[k++] = "Foundation";
        la[k++] = "-framework"; la[k++] = "SwiftUI";
        la[k++] = NULL;

        char **lr = calloc((size_t)(oi + 24), sizeof(char *));
        k = 0;
        lr[k++] = (char *)g_rld;
        lr[k++] = "--platform"; lr[k++] = "ios-simulator";
        lr[k++] = "--minos"; lr[k++] = "17.0";
        lr[k++] = "--sdk"; lr[k++] = "27.3";
        lr[k++] = "--symmap"; lr[k++] = (char *)g_symmap;
        lr[k++] = "-o"; lr[k++] = bin_r;
        for (int i = 0; i < oi; i++) lr[k++] = objs[i];
        lr[k++] = NULL;

        double ta = 0, tr = 0;
        bool ok = run_checked(la, "apple ld medium app", &ta) && run_checked(lr, "rapid-ld medium app", &tr);
        free(la);
        free(lr);
        if (ok) {
            uint64_t img_r = 0;
            inspect_macho(bin_r, NULL, &img_r, NULL, NULL, NULL, NULL);
            if (img_r != 8) {
                failf("medium app __objc_imageinfo size=%llu (expected 8)", (unsigned long long)img_r);
            } else if (tr >= 100.0) {
                failf("medium app rapid-ld link time %.2fms exceeded 100ms target", tr);
            } else if (verify_and_compare("medium_app_43objs", bin_a, bin_r, ta, tr)) {
                g_pass++;
            }
        }
    }

cleanup:
    for (int i = 0; i < oi; i++) free(objs[i]);
    free(objs);
}

int main(int argc, char **argv) {
    if (argc > 1) g_rld = argv[1];
    if (argc > 2) g_symmap = argv[2];
    if (argc > 3) g_sim = argv[3];

    char *sdk_argv[] = { "xcrun", "--sdk", "iphonesimulator", "--show-sdk-path", NULL };
    int rc = 0;
    char *sdk_out = run_capture(sdk_argv, &rc, NULL);
    if (rc != 0 || !sdk_out[0]) {
        fprintf(stderr, "fatal: cannot find iphonesimulator SDK\n");
        free(sdk_out);
        return 2;
    }
    trim_trailing(sdk_out);
    snprintf(g_sdk, sizeof(g_sdk), "%s", sdk_out);
    free(sdk_out);

    snprintf(g_tmp, sizeof(g_tmp), "/tmp/w23g_%d", (int)getpid());
    make_dir(g_tmp);

    printf("=== Wave-23G Test Suite (rapid-ld vs Apple ld on iOS Simulator) ===\n");
    test_objc_metadata();
    test_swift5_and_swiftui();
    test_weak_and_abs();
    test_reexported_tbd();
    test_branch_islands();
    test_medium_app_bench();

    rm_tree(g_tmp);
    printf("=== Summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
