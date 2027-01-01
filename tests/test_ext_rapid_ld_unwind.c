/* Links multi-object C++, Objective-C, and DWARF-fallback programs with rapid-ld
 * without -no_compact_unwind, verifies __TEXT,__unwind_info and __TEXT,__eh_frame
 * via llvm-objdump, and compares runtime behavior against the platform linker.
 * usage: test path/to/rapid-ld */
#define _DARWIN_C_SOURCE 1
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned checks, failures;
static char tool[PATH_MAX];

static bool check(bool ok, const char *title, const char *what) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "%s: %s\n", title, what);
    }
    return ok;
}

static int shell(const char *command) {
    pid_t child = fork();
    if (child < 0) return -1;
    if (!child) {
        alarm(60);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t result;
    do result = waitpid(child, &status, 0); while (result < 0 && errno == EINTR);
    return result == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static char *read_all(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *data = NULL;
    long length = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    if (length >= 0 && !fseek(file, 0, SEEK_SET) && (data = malloc((size_t)length + 1))) {
        *size = fread(data, 1, (size_t)length, file);
        data[*size] = 0;
    }
    fclose(file);
    return data;
}

static bool write_all(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = fputs(text, file) >= 0;
    return !fclose(file) && ok;
}

static bool same_files(const char *a, const char *b) {
    size_t n = 0, m = 0;
    char *x = read_all(a, &n), *y = read_all(b, &m);
    bool ok = x && y && n && n == m && !memcmp(x, y, n);
    free(x);
    free(y);
    return ok;
}

static bool has_section(const char *path, const char *seg, const char *sect) {
    size_t size = 0;
    char *image = read_all(path, &size);
    bool found = false;
    if (!image || size < 32) { free(image); return false; }
    uint32_t ncmds = 0;
    memcpy(&ncmds, image + 16, 4);
    const char *cmd = image + 32;
    for (uint32_t i = 0; i < ncmds && !found; ++i) {
        uint32_t id = 0, cmdsize = 0;
        memcpy(&id, cmd, 4);
        memcpy(&cmdsize, cmd + 4, 4);
        if (id == 0x19 && cmdsize >= 72) {
            uint32_t nsects = 0;
            memcpy(&nsects, cmd + 64, 4);
            for (uint32_t j = 0; j < nsects; ++j) {
                const char *s = cmd + 72 + (size_t)j * 80;
                if (!strncmp(s, sect, 16) && !strncmp(s + 16, seg, 16)) {
                    found = true;
                    break;
                }
            }
        }
        cmd += cmdsize;
    }
    free(image);
    return found;
}

static const char cpp_throw_src[] =
    "#include <stdio.h>\n"
    "struct Err { int code; };\n"
    "struct Guard {\n"
    "    const char *name;\n"
    "    explicit Guard(const char *n) : name(n) {}\n"
    "    ~Guard() { printf(\"dtor:%s\\n\", name); }\n"
    "};\n"
    "template <typename T>\n"
    "__attribute__((noinline)) int weak_throw(T x) {\n"
    "    try { if (x) throw Err{(int)x}; }\n"
    "    catch (const Err &e) { return e.code + 100; }\n"
    "    return 0;\n"
    "}\n"
    "__attribute__((noinline)) void throw_from_other(int code) {\n"
    "    Guard g(\"other\");\n"
    "    if (code > 0) throw Err{code};\n"
    "}\n"
    "__attribute__((noinline)) int dead_throw(int x) {\n"
    "    try { if (x) throw Err{x}; }\n"
    "    catch (const Err &e) { return e.code; }\n"
    "    return 0;\n"
    "}\n"
    "int call_weak_a(int x) { return weak_throw<int>(x); }\n";

static const char cpp_catch_src[] =
    "#include <stdio.h>\n"
    "struct Err { int code; };\n"
    "void throw_from_other(int code);\n"
    "int call_weak_a(int x);\n"
    "template <typename T>\n"
    "__attribute__((noinline)) int weak_throw(T x) {\n"
    "    try { if (x) throw Err{(int)x}; }\n"
    "    catch (const Err &e) { return e.code + 100; }\n"
    "    return 0;\n"
    "}\n"
    "extern \"C\" int run_cpp(void) {\n"
    "    int caught = 0;\n"
    "    try {\n"
    "        throw_from_other(7);\n"
    "    } catch (const Err &e) {\n"
    "        caught = e.code;\n"
    "    }\n"
    "    int wa = call_weak_a(5);\n"
    "    int wb = weak_throw<int>(9);\n"
    "    printf(\"cpp:%d:%d:%d\\n\", caught, wa, wb);\n"
    "    return caught + wa + wb;\n"
    "}\n";

static const char objc_throw_src[] =
    "#import <Foundation/Foundation.h>\n"
    "__attribute__((noinline)) void objc_boom(void) {\n"
    "    @throw [NSException exceptionWithName:@\"TestErr\" reason:@\"boom\" userInfo:nil];\n"
    "}\n";

static const char objc_catch_src[] =
    "#import <Foundation/Foundation.h>\n"
    "#include <stdio.h>\n"
    "void objc_boom(void);\n"
    "int run_cpp(void);\n"
    "int dwarf_fn(int x);\n"
    "int main(void) {\n"
    "    int c = run_cpp();\n"
    "    int o = 0;\n"
    "    int f = 0;\n"
    "    @autoreleasepool {\n"
    "        @try {\n"
    "            objc_boom();\n"
    "        } @catch (NSException *ex) {\n"
    "            o = [[ex reason] isEqualToString:@\"boom\"] ? 11 : -1;\n"
    "        } @finally {\n"
    "            f = 13;\n"
    "        }\n"
    "    }\n"
    "    int d = dwarf_fn(42);\n"
    "    printf(\"objc:%d:%d dwarf:%d sum:%d\\n\", o, f, d, c + o + f + d);\n"
    "    return (c == 221 && o == 11 && f == 13 && d == 42) ? 0 : 1;\n"
    "}\n";

static const char dwarf_asm[] =
    ".text\n"
    ".globl _dwarf_fn\n"
    ".p2align 2\n"
    "_dwarf_fn:\n"
    "    .cfi_startproc\n"
    "    stp x29, x30, [sp, #-16]!\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset x30, -8\n"
    "    .cfi_offset x29, -16\n"
    "    mov x29, sp\n"
    "    .cfi_def_cfa_register x29\n"
    "    .cfi_remember_state\n"
    "    .cfi_restore_state\n"
    "    ldp x29, x30, [sp], #16\n"
    "    ret\n"
    "    .cfi_endproc\n"
    ".globl _dead_dwarf_fn\n"
    ".p2align 2\n"
    "_dead_dwarf_fn:\n"
    "    .cfi_startproc\n"
    "    stp x29, x30, [sp, #-16]!\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset x30, -8\n"
    "    .cfi_offset x29, -16\n"
    "    mov x29, sp\n"
    "    .cfi_def_cfa_register x29\n"
    "    .cfi_remember_state\n"
    "    .cfi_restore_state\n"
    "    mov w0, #99\n"
    "    ldp x29, x30, [sp], #16\n"
    "    ret\n"
    "    .cfi_endproc\n";

static const char dylib_cpp_src[] =
    "struct LibErr { int v; };\n"
    "__attribute__((noinline)) static void lib_throw(int v) { throw LibErr{v}; }\n"
    "extern \"C\" int lib_run(int v) {\n"
    "    try { lib_throw(v); }\n"
    "    catch (const LibErr &e) { return e.v * 3; }\n"
    "    return 0;\n"
    "}\n";

/* Two objects defining the same weak function with a DWARF compact unwind entry whose
 * __eh_frame FDE uses an ARM64_RELOC_SUBTRACTOR pair referencing the external weak symbol. */
static const char weak_dwarf_asm[] =
    ".text\n"
    ".globl _weak_dwarf_fn\n"
    ".weak_definition _weak_dwarf_fn\n"
    ".p2align 2\n"
    "_weak_dwarf_fn:\n"
    "    .cfi_startproc\n"
    "    stp x29, x30, [sp, #-16]!\n"
    "    .cfi_def_cfa_offset 16\n"
    "    .cfi_offset x30, -8\n"
    "    .cfi_offset x29, -16\n"
    "    mov x29, sp\n"
    "    .cfi_def_cfa_register x29\n"
    "    .cfi_remember_state\n"
    "    .cfi_restore_state\n"
    "    mov w0, #7\n"
    "    ldp x29, x30, [sp], #16\n"
    "    ret\n"
    "    .cfi_endproc\n"
    ".subsections_via_symbols\n";

static const char weak_dwarf_main_src[] =
    "#include <stdio.h>\n"
    "extern int weak_dwarf_fn(void);\n"
    "int main(void) {\n"
    "    int r = weak_dwarf_fn();\n"
    "    printf(\"weak_dwarf:%d\\n\", r);\n"
    "    return r == 7 ? 0 : 1;\n"
    "}\n";

static const char dylib_main_src[] =
    "#include <stdio.h>\n"
    "extern int lib_run(int v);\n"
    "int main(void) {\n"
    "    int r = lib_run(14);\n"
    "    printf(\"dylib:%d\\n\", r);\n"
    "    return r == 42 ? 0 : 1;\n"
    "}\n";

static bool generate_many_cpp(void) {
    FILE *f = fopen("many.cpp", "w");
    if (!f) return false;
    fputs("#include <stdio.h>\nstruct M { int v; };\n", f);
    for (int i = 0; i < 1100; ++i) {
        if (i == 10 || i == 1090) {
            fprintf(f, "__attribute__((noinline)) int f%d(int x) {\n"
                       "    try { if (x) throw M{x + %d}; }\n"
                       "    catch (const M &m) { return m.v; }\n"
                       "    return 0;\n}\n", i, i);
        } else if (i & 1) {
            fprintf(f, "__attribute__((noinline)) int f%d(int x) { volatile int a = x + %d; return a; }\n", i, i);
        } else {
            fprintf(f, "__attribute__((noinline)) int f%d(int x) { return x + %d; }\n", i, i);
        }
    }
    fputs("int main(void) {\n    int s = 0;\n", f);
    for (int i = 0; i < 1100; ++i) fprintf(f, "    s += f%d(%d);\n", i, (i == 10 || i == 1090) ? 1 : 0);
    fputs("    printf(\"many:%d\\n\", s);\n    return 0;\n}\n", f);
    return !fclose(f);
}

static bool prepare(void) {
    if (!write_all("throw.cpp", cpp_throw_src) || !write_all("catch.cpp", cpp_catch_src) ||
        !write_all("ot.m", objc_throw_src) || !write_all("oc.m", objc_catch_src) ||
        !write_all("dwarf.s", dwarf_asm) || !write_all("lib.cpp", dylib_cpp_src) ||
        !write_all("lib_main.c", dylib_main_src) || !write_all("wd1.s", weak_dwarf_asm) ||
        !write_all("wd2.s", weak_dwarf_asm) || !write_all("wd_main.c", weak_dwarf_main_src) ||
        !generate_many_cpp())
        return false;
    return !shell(
        "set -e\n"
        "xcrun clang++ -mmacosx-version-min=15.0 -arch arm64 -O2 -c throw.cpp -o throw.o\n"
        "xcrun clang++ -mmacosx-version-min=15.0 -arch arm64 -O2 -c catch.cpp -o catch.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -O2 -fobjc-arc -fobjc-exceptions -c ot.m -o ot.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -O2 -fobjc-arc -fobjc-exceptions -c oc.m -o oc.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -c dwarf.s -o dwarf.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -c wd1.s -o wd1.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -c wd2.s -o wd2.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -O2 -c wd_main.c -o wd_main.o\n"
        "xcrun clang++ -mmacosx-version-min=15.0 -arch arm64 -O2 -c lib.cpp -o lib.o\n"
        "xcrun clang -mmacosx-version-min=15.0 -arch arm64 -O2 -c lib_main.c -o lib_main.o\n"
        "xcrun clang++ -mmacosx-version-min=15.0 -arch arm64 -O2 -c many.cpp -o many.o\n");
}

#define MAC(L) "\"$" L "\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -lc++ -lobjc -framework Foundation "

static void test_mixed_unwind(const char *title, const char *extra, bool expect_unwind) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), MAC("LD") "throw.o catch.o ot.o oc.o dwarf.o %s -o theirs", extra);
    if (!check(!shell(cmd), title, "platform link failed")) return;
    snprintf(cmd, sizeof(cmd), MAC("RLD") "throw.o catch.o ot.o oc.o dwarf.o %s -o ours", extra);
    if (!check(!shell(cmd), title, "rapid-ld link failed")) return;
    check(has_section("ours", "__TEXT", "__unwind_info") == expect_unwind, title, "unexpected __unwind_info presence");
    if (expect_unwind) {
        check(has_section("ours", "__TEXT", "__eh_frame"), title, "missing __TEXT,__eh_frame");
        check(!shell("xcrun llvm-objdump --macho --unwind-info ours > unw.txt && "
                     "grep -q 'Version:.*0x1' unw.txt && "
                     "grep -q 'Personality functions: (count = 2)' unw.txt && "
                     "grep -q '0x030000' unw.txt"),
              title, "llvm-objdump --unwind-info missing expected v1/personalities/DWARF entries");
        check(!shell("codesign --verify --strict ours && dyld_info -validate_only ours > /dev/null"),
              title, "invalid Mach-O or signature");
        check(!shell("./theirs > theirs.txt 2>&1 && ./ours > ours.txt 2>&1"),
              title, "runtime exit status failed");
        check(same_files("theirs.txt", "ours.txt"), title, "stdout differs from platform linker");
    }
}

static void test_dylib(void) {
    static const char title[] = "dylib cpp unwind";
    if (!check(!shell("set -e\n"
                      "mkdir -p dt do\n"
                      "\"$LD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -lc++ -dylib -install_name @rpath/libu.dylib lib.o -o dt/libu.dylib\n"
                      "\"$RLD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -lc++ -dylib -install_name @rpath/libu.dylib lib.o -o do/libu.dylib\n"
                      "\"$LD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -rpath @loader_path/dt lib_main.o dt/libu.dylib -o d_theirs\n"
                      "\"$RLD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -rpath @loader_path/do lib_main.o do/libu.dylib -o d_ours\n"),
               title, "dylib link failed")) return;
    check(has_section("do/libu.dylib", "__TEXT", "__unwind_info"), title, "dylib missing __unwind_info");
    check(!shell("codesign --verify --strict do/libu.dylib && dyld_info -validate_only do/libu.dylib > /dev/null"),
          title, "invalid dylib");
    check(!shell("./d_theirs > d_theirs.txt 2>&1 && ./d_ours > d_ours.txt 2>&1"), title, "runtime failed");
    check(same_files("d_theirs.txt", "d_ours.txt"), title, "stdout mismatch");
}

static void test_coalesced_weak_dwarf(void) {
    static const char title[] = "coalesced weak DWARF unwind";
    if (!check(!shell("set -e\n"
                      "\"$LD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem wd_main.o wd1.o wd2.o -o wd_theirs\n"
                      "\"$RLD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem wd_main.o wd1.o wd2.o -o wd_ours\n"
                      "\"$RLD\" -arch arm64 -dead_strip -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem wd_main.o wd1.o wd2.o -o wd_ours_ds\n"),
               title, "link failed")) return;
    check(has_section("wd_ours", "__TEXT", "__unwind_info"), title, "missing __unwind_info");
    check(has_section("wd_ours", "__TEXT", "__eh_frame"), title, "missing __eh_frame");
    check(!shell("codesign --verify --strict wd_ours && dyld_info -validate_only wd_ours > /dev/null && "
                 "codesign --verify --strict wd_ours_ds && dyld_info -validate_only wd_ours_ds > /dev/null"),
          title, "invalid Mach-O or signature");
    check(!shell("./wd_theirs > wd_theirs.txt 2>&1 && ./wd_ours > wd_ours.txt 2>&1 && ./wd_ours_ds > wd_ours_ds.txt 2>&1"),
          title, "runtime failed");
    check(same_files("wd_theirs.txt", "wd_ours.txt") && same_files("wd_theirs.txt", "wd_ours_ds.txt"),
          title, "stdout mismatch");
}

static void test_multipage(void) {
    static const char title[] = "multipage >1021 entries";
    if (!check(!shell("set -e\n"
                      "\"$LD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -lc++ many.o -o m_theirs\n"
                      "\"$RLD\" -arch arm64 -platform_version macos 15.0 15.0 -syslibroot \"$SDK\" -lSystem -lc++ many.o -o m_ours\n"),
               title, "multipage link failed")) return;
    check(!shell("xcrun llvm-objdump --macho --unwind-info m_ours > munw.txt && "
                 "grep -q 'Number of indices in array:.*0x[3-9a-f]' munw.txt"),
          title, "expected >= 2 second-level pages");
    check(!shell("./m_theirs > m_theirs.txt 2>&1 && ./m_ours > m_ours.txt 2>&1"), title, "runtime failed");
    check(same_files("m_theirs.txt", "m_ours.txt"), title, "stdout mismatch");
}

int main(int argc, char **argv) {
    char cwd[PATH_MAX], temp[] = "unwind.XXXXXX", command[64];
    if (argc != 2) {
        fprintf(stderr, "usage: %s path/to/rapid-ld\n", argv[0]);
        return 2;
    }
    if (!realpath(argv[1], tool) || !getcwd(cwd, sizeof(cwd)) || !mkdtemp(temp) || chdir(temp)) {
        perror(argv[1]);
        return 1;
    }
    setenv("RLD", tool, 1);
    if (!shell("xcrun -f ld > ld.path && xcrun --show-sdk-path > sdk.path")) {
        size_t size = 0;
        char *ld = read_all("ld.path", &size);
        if (ld) { ld[strcspn(ld, "\n")] = 0; setenv("LD", ld, 1); free(ld); }
        char *sdk = read_all("sdk.path", &size);
        if (sdk) { sdk[strcspn(sdk, "\n")] = 0; setenv("SDK", sdk, 1); free(sdk); }
    }
    if (check(getenv("LD") && getenv("SDK") && prepare(), "inputs", "could not compile them")) {
        test_mixed_unwind("mixed cpp+objc+dwarf", "", true);
        test_mixed_unwind("mixed dead_strip", "-dead_strip", true);
        test_mixed_unwind("no_compact_unwind", "-no_compact_unwind", false);
        test_dylib();
        test_coalesced_weak_dwarf();
        test_multipage();
    }
    if (chdir(cwd)) return 1;
    snprintf(command, sizeof(command), "rm -rf %s", temp);
    if (shell(command)) return 1;
    printf("%u checks, %u failures\n", checks, failures);
    return failures != 0;
}
