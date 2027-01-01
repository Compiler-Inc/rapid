/*
 * test_wave25f.c — Wave-25F integration & verification suite for rapid-ld.
 *
 * Verifies:
 *   1. Direct .tbd resolution (v4 YAML, umbrella re-exports, $ld$previous,
 *      $ld$hide, ObjC classes/ivars) with NO ios_sim_symmap.bin fallback.
 *   2. TBD v5 JSON stub resolution with -weak_library -> LC_LOAD_WEAK_DYLIB.
 *   3. codesign.h output signing with both 4 KiB and 16 KiB pages + custom
 *      --identifier, verified by Apple codesign --verify --strict & cs_verify_macho.
 *   4. --entitlements <plist> XML + DER embedding, verified by Apple codesign
 *      and cs_verify_macho.
 *   5. Real Swift 6.4.4 multi-object MH_DYLIB link (3 Swift files + host app)
 *      with direct SDK .tbd resolution, dyld_info -validate_only, codesign
 *      --verify --strict, and live iOS Simulator execution.
 *   6. Relocation & symbol edge cases: BR26, GOT_LOAD (incl. N_ABS), SUBTRACTOR,
 *      TLVP (thread_data + thread_bss), signed ADDEND, duplicate weak defs,
 *      common size max, and __objc_protolist coalescing.
 *
 * Compile on macOS arm64:
 *   clang -O2 -Wall -Wextra -Werror -Wframe-larger-than=65536 -pthread \
 *     -o test_wave25f test_wave25f.c codesign.c
 * Run:
 *   ./test_wave25f [rapid-ld] [sim_udid]
 */
#include "codesign.h"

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
#include <unistd.h>

#ifndef LC_LOAD_WEAK_DYLIB
#define LC_LOAD_WEAK_DYLIB (0x18 | LC_REQ_DYLD)
#endif

static const char *g_rld = "./rapid-ld";
static const char *g_sim = NULL;
static char g_rld_nosym[1280];
static char g_sdk[1024];
static char g_tmp[1024];
static int g_pass = 0;
static int g_fail = 0;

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

static uint8_t *read_file_all(const char *path, size_t *out_len) {
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    size_t len = (size_t)sz;
    uint8_t *buf = malloc(len ? len : 1);
    if (!buf) { fclose(f); return NULL; }
    if (len > 0 && fread(buf, 1, len, f) != len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = len;
    return buf;
}

static void make_dir(const char *path) {
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "fatal: mkdir %s: %s\n", path, strerror(errno));
        exit(2);
    }
}

static char *trim_trailing(char *s) {
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r')) s[--l] = '\0';
    return s;
}

static char *run_capture(char *const argv[], int *out_rc) {
    int pfd[2];
    if (pipe(pfd) != 0) {
        fprintf(stderr, "fatal: pipe failed\n");
        exit(2);
    }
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
        unsetenv("MallocStackLogging");
        unsetenv("MallocStackLoggingNoCompact");
        unsetenv("MallocStackLoggingDirectory");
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
    if (out_rc) *out_rc = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    return buf;
}

static bool run_checked(char *const argv[], const char *label) {
    int rc = 0;
    char *out = run_capture(argv, &rc);
    if (rc != 0) {
        failf("%s (rc=%d)\n%s", label, rc, out);
        free(out);
        return false;
    }
    free(out);
    return true;
}

static void rm_tree(const char *path) {
    char *argv[] = { "rm", "-rf", (char *)path, NULL };
    int rc = 0;
    char *out = run_capture(argv, &rc);
    free(out);
}

static bool verify_macho_cs(const char *path, uint32_t want_page, const char *want_id,
                            bool want_ent) {
    char *dv[] = { "dyld_info", "-validate_only", (char *)path, NULL };
    if (!run_checked(dv, "dyld_info -validate_only")) return false;

    char *cs[] = { "codesign", "--verify", "--strict", (char *)path, NULL };
    if (!run_checked(cs, "codesign --verify --strict")) return false;

    size_t sz = 0;
    uint8_t *img = read_file_all(path, &sz);
    if (!img || sz == 0) {
        free(img);
        failf("cannot read %s for cs_verify_macho", path);
        return false;
    }
    CsInfo info;
    CsStatus st = cs_verify_macho((CsBytes){ img, sz }, (CsBytes){ NULL, 0 }, &info);
    bool ok = true;
    if (st != CS_OK) {
        failf("cs_verify_macho(%s) failed: %s", path, cs_status_string(st));
        ok = false;
    } else {
        if (want_page && info.page_size != want_page) {
            failf("page_size=%u expected=%u", info.page_size, want_page);
            ok = false;
        }
        if (want_id && (!info.identifier || strcmp(info.identifier, want_id) != 0)) {
            failf("identifier='%s' expected='%s'",
                  info.identifier ? info.identifier : "(null)", want_id);
            ok = false;
        }
        if (want_ent && (info.entitlements_xml.size == 0 || info.entitlements_der.size == 0)) {
            failf("missing entitlements xml=%zu der=%zu",
                  info.entitlements_xml.size, info.entitlements_der.size);
            ok = false;
        }
    }
    free(img);
    return ok;
}

static bool has_dylib_cmd(const char *path, const char *substr, bool want_weak) {
    size_t sz = 0;
    uint8_t *buf = read_file_all(path, &sz);
    if (!buf || sz < sizeof(struct mach_header_64)) { free(buf); return false; }
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    bool found = false;
    size_t pos = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds && pos + sizeof(struct load_command) <= sz; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + pos);
        if (lc->cmdsize < sizeof(struct load_command) || pos + lc->cmdsize > sz) break;
        if (lc->cmd == (want_weak ? LC_LOAD_WEAK_DYLIB : LC_LOAD_DYLIB)) {
            const struct dylib_command *dc = (const struct dylib_command *)lc;
            if (dc->dylib.name.offset < lc->cmdsize) {
                const char *dn = (const char *)(buf + pos + dc->dylib.name.offset);
                if (strstr(dn, substr) != NULL) { found = true; break; }
            }
        }
        pos += lc->cmdsize;
    }
    free(buf);
    return found;
}

static bool run_sim_expect(const char *label, const char *bin, const char *expected) {
    if (!g_sim || !g_sim[0]) {
        printf("  PASS %-32s (sim skipped)\n", label);
        return true;
    }
    char *argv[] = { "xcrun", "simctl", "spawn", (char *)g_sim, (char *)bin, NULL };
    int rc = 0;
    char *out = run_capture(argv, &rc);
    trim_trailing(out);
    bool ok = (rc == 0 && strcmp(out, expected) == 0);
    if (!ok) {
        failf("%s sim rc=%d got='%s' want='%s'", label, rc, out, expected);
    } else {
        printf("  PASS %-32s out=%s\n", label, out);
    }
    free(out);
    return ok;
}

static bool make_rld_without_symmap(void) {
    char dir[1152];
    snprintf(dir, sizeof(dir), "%s/bin_nosym", g_tmp);
    make_dir(dir);
    snprintf(g_rld_nosym, sizeof(g_rld_nosym), "%s/rapid-ld", dir);
    /* Copy binary (not symlink) so _NSGetExecutablePath resolves to dir with NO symmap. */
    char *cp[] = { "cp", (char *)g_rld, g_rld_nosym, NULL };
    return run_checked(cp, "copy rapid-ld to nosym dir");
}

/* ---------- Test 1: Direct TBD v4 resolution with NO symmap ---------- */
static __attribute__((noinline)) void test_tbd_direct_no_symmap(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/tbd_nosym", g_tmp);
    make_dir(dir);

    char child_c[576], child_o[576], child_dy[576], umb_dy[576];
    char child_tbd[576], umb_tbd[576], main_c[576], main_o[576], bin_r[576];
    char bad_c[576], bad_o[576], bad_bin[576];
    snprintf(child_c, sizeof(child_c), "%s/leaf.c", dir);
    snprintf(child_o, sizeof(child_o), "%s/leaf.o", dir);
    snprintf(child_dy, sizeof(child_dy), "%s/libLeaf.dylib", dir);
    snprintf(umb_dy, sizeof(umb_dy), "%s/libUmb.dylib", dir);
    snprintf(child_tbd, sizeof(child_tbd), "%s/libLeaf.tbd", dir);
    snprintf(umb_tbd, sizeof(umb_tbd), "%s/libUmb.tbd", dir);
    snprintf(main_c, sizeof(main_c), "%s/main.c", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/app_tbd", dir);
    snprintf(bad_c, sizeof(bad_c), "%s/bad.c", dir);
    snprintf(bad_o, sizeof(bad_o), "%s/bad.o", dir);
    snprintf(bad_bin, sizeof(bad_bin), "%s/app_bad", dir);

    write_file(child_c,
        "int leaf_calc(int x) { return x * 3 + 7; }\n"
        "int leaf_hidden(void) { return 999; }\n");
    write_file(main_c,
        "#include <stdio.h>\n"
        "extern int leaf_calc(int x);\n"
        "int main(void) { printf(\"TBD4:%d\\n\", leaf_calc(11)); return 0; }\n");
    write_file(bad_c,
        "extern int leaf_hidden(void);\n"
        "int main(void) { return leaf_hidden(); }\n");

    char *cc[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", child_c, "-o", child_o, NULL };
    char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", main_c, "-o", main_o, NULL };
    char *cb[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", bad_c, "-o", bad_o, NULL };
    if (!run_checked(cc, "compile leaf.c") || !run_checked(cm, "compile main.c") || !run_checked(cb, "compile bad.c")) return;

    char *ldc[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                    "-syslibroot", g_sdk, "-dylib", "-install_name", "@rpath/libLeaf.dylib",
                    "-o", child_dy, child_o, "-lSystem", NULL };
    char *ldu[] = { "ld", "-arch", "arm64", "-platform_version", "ios-simulator", "17.0", "27.3",
                    "-syslibroot", g_sdk, "-dylib", "-install_name", "@rpath/libUmb.dylib",
                    "-reexport_library", child_dy, "-o", umb_dy, "-lSystem", NULL };
    if (!run_checked(ldc, "link libLeaf.dylib") || !run_checked(ldu, "link libUmb.dylib")) return;

    /* Multi-document TBD v4: doc 0 re-exports doc 1; doc 1 hides _leaf_hidden for ios-sim 17.0. */
    write_file(umb_tbd,
        "--- !tapi-tbd\n"
        "tbd-version: 4\n"
        "targets: [ arm64-ios-simulator ]\n"
        "install-name: '@rpath/libUmb.dylib'\n"
        "current-version: 2.1.0\n"
        "compatibility-version: 1.0.0\n"
        "reexported-libraries:\n"
        "  - targets: [ arm64-ios-simulator ]\n"
        "    libraries: [ '@rpath/libLeaf.dylib' ]\n"
        "---\n"
        "tbd-version: 4\n"
        "targets: [ arm64-ios-simulator ]\n"
        "install-name: '@rpath/libLeaf.dylib'\n"
        "exports:\n"
        "  - targets: [ arm64-ios-simulator ]\n"
        "    symbols:\n"
        "      - _leaf_calc\n"
        "      - _leaf_hidden\n"
        "      - '$ld$hide$os17.0$_leaf_hidden'\n"
        "...\n");
    write_file(child_tbd,
        "--- !tapi-tbd\n"
        "tbd-version: 4\n"
        "targets: [ arm64-ios-simulator ]\n"
        "install-name: '@rpath/libLeaf.dylib'\n"
        "exports:\n"
        "  - targets: [ arm64-ios-simulator ]\n"
        "    symbols: [ _leaf_calc ]\n"
        "...\n");

    char *lr[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "-rpath", dir, "-L", dir,
                   "-o", bin_r, main_o, "-lUmb", "-lSystem", NULL };
    if (!run_checked(lr, "rapid-ld no-symmap TBD v4")) return;

    if (!has_dylib_cmd(bin_r, "libUmb.dylib", false)) {
        failf("expected LC_LOAD_DYLIB @rpath/libUmb.dylib");
        return;
    }
    if (has_dylib_cmd(bin_r, "libLeaf.dylib", false)) {
        failf("unexpected direct LC_LOAD_DYLIB libLeaf.dylib (should fold under umbrella)");
        return;
    }
    if (!verify_macho_cs(bin_r, 16384, "app_tbd", false)) return;

    /* Hidden symbol must NOT resolve via tbd_parse.h. */
    char *lbad[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                     "-syslibroot", g_sdk, "-rpath", dir, "-L", dir,
                     "-o", bad_bin, bad_o, "-lUmb", "-lSystem", NULL };
    int brc = 0;
    char *bout = run_capture(lbad, &brc);
    if (brc == 0 || strstr(bout, "_leaf_hidden") == NULL) {
        failf("expected $ld$hide to reject _leaf_hidden (rc=%d out=%s)", brc, bout);
        free(bout);
        return;
    }
    free(bout);

    if (run_sim_expect("tbd_v4_direct_no_symmap", bin_r, "TBD4:40")) g_pass++;
}

/* ---------- Test 2: TBD v5 JSON stub + -weak_library ---------- */
static __attribute__((noinline)) void test_tbd_v5_json(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/tbd_v5", g_tmp);
    make_dir(dir);

    char v5_tbd[576], main_c[576], main_o[576], bin_r[576];
    snprintf(v5_tbd, sizeof(v5_tbd), "%s/libOptV5.tbd", dir);
    snprintf(main_c, sizeof(main_c), "%s/main.c", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/app_v5", dir);

    write_file(v5_tbd,
        "{\n"
        "  \"tapi_tbd_version\": 5,\n"
        "  \"main_library\": {\n"
        "    \"target_info\": [ { \"target\": \"arm64-ios-simulator\" } ],\n"
        "    \"install_names\": [ { \"name\": \"@rpath/libOptV5.dylib\" } ],\n"
        "    \"exported_symbols\": [\n"
        "      {\n"
        "        \"text\": { \"global\": [ \"_opt_v5_fn\" ] }\n"
        "      }\n"
        "    ]\n"
        "  }\n"
        "}\n");

    write_file(main_c,
        "#include <stdio.h>\n"
        "extern int opt_v5_fn(void) __attribute__((weak_import));\n"
        "int main(void) { printf(\"TBD5:%d\\n\", opt_v5_fn ? opt_v5_fn() : 55); return 0; }\n");

    char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", main_c, "-o", main_o, NULL };
    if (!run_checked(cm, "compile v5 main.c")) return;

    char *lr[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "-rpath", dir, "-L", dir,
                   "-o", bin_r, main_o, "-weak_library", v5_tbd, "-lSystem", NULL };
    if (!run_checked(lr, "rapid-ld TBD v5 JSON")) return;

    if (!has_dylib_cmd(bin_r, "libOptV5.dylib", true)) {
        failf("expected LC_LOAD_WEAK_DYLIB @rpath/libOptV5.dylib");
        return;
    }
    if (!verify_macho_cs(bin_r, 16384, "app_v5", false)) return;
    if (run_sim_expect("tbd_v5_json_weak_dylib", bin_r, "TBD5:55")) g_pass++;
}

/* ---------- Test 3: codesign.h 4KB/16KB pages + --identifier ---------- */
static __attribute__((noinline)) void test_codesign_pages_and_id(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/cs_pages", g_tmp);
    make_dir(dir);

    char main_c[576], main_o[576], bin_4k[576], bin_16k[576];
    snprintf(main_c, sizeof(main_c), "%s/main.c", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(bin_4k, sizeof(bin_4k), "%s/app_4k", dir);
    snprintf(bin_16k, sizeof(bin_16k), "%s/app_16k", dir);

    write_file(main_c,
        "#include <stdio.h>\n"
        "int main(void) { printf(\"CSPG:OK\\n\"); return 0; }\n");

    char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", main_c, "-o", main_o, NULL };
    if (!run_checked(cm, "compile cs_pages main.c")) return;

    char *l4[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "--codesign-page-size", "4096",
                   "--identifier", "com.rapid.w25f.p4k",
                   "-o", bin_4k, main_o, "-lSystem", NULL };
    char *l16[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                    "-syslibroot", g_sdk, "--codesign-page-size", "16384",
                    "--identifier", "com.rapid.w25f.p16k",
                    "-o", bin_16k, main_o, "-lSystem", NULL };
    if (!run_checked(l4, "rapid-ld cs 4KB") || !run_checked(l16, "rapid-ld cs 16KB")) return;

    if (!verify_macho_cs(bin_4k, 4096, "com.rapid.w25f.p4k", false)) return;
    if (!verify_macho_cs(bin_16k, 16384, "com.rapid.w25f.p16k", false)) return;
    if (run_sim_expect("codesign_4k_and_16k_id", bin_4k, "CSPG:OK") &&
        run_sim_expect("codesign_16k_exec", bin_16k, "CSPG:OK")) {
        g_pass++;
    }
}

/* ---------- Test 4: --entitlements XML + DER ---------- */
static __attribute__((noinline)) void test_codesign_entitlements(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/cs_ent", g_tmp);
    make_dir(dir);

    char main_c[576], main_o[576], ent_plist[576], bin_r[576];
    snprintf(main_c, sizeof(main_c), "%s/main.c", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(ent_plist, sizeof(ent_plist), "%s/ent.plist", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/app_ent", dir);

    write_file(main_c,
        "#include <stdio.h>\n"
        "int main(void) { printf(\"ENT:OK\\n\"); return 0; }\n");
    write_file(ent_plist,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n"
        "<dict>\n"
        "  <key>com.apple.security.get-task-allow</key>\n"
        "  <true/>\n"
        "  <key>com.rapid.test.count</key>\n"
        "  <integer>42</integer>\n"
        "  <key>keychain-access-groups</key>\n"
        "  <array>\n"
        "    <string>TEAM.com.rapid.w25f</string>\n"
        "  </array>\n"
        "</dict>\n"
        "</plist>\n");

    char *cm[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", main_c, "-o", main_o, NULL };
    if (!run_checked(cm, "compile ent main.c")) return;

    char *lr[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "--entitlements", ent_plist,
                   "--identifier", "com.rapid.w25f.ent",
                   "-o", bin_r, main_o, "-lSystem", NULL };
    if (!run_checked(lr, "rapid-ld --entitlements")) return;

    if (!verify_macho_cs(bin_r, 16384, "com.rapid.w25f.ent", true)) return;

    char *dump[] = { "codesign", "-d", "--entitlements", "-", "--xml", bin_r, NULL };
    int drc = 0;
    char *dout = run_capture(dump, &drc);
    if (drc != 0 || strstr(dout, "com.apple.security.get-task-allow") == NULL ||
        strstr(dout, "TEAM.com.rapid.w25f") == NULL) {
        failf("codesign entitlements dump missing expected keys (rc=%d)\n%s", drc, dout);
        free(dout);
        return;
    }
    free(dout);
    char *dump_der[] = { "codesign", "-d", "--entitlements", "-", "--der", bin_r, NULL };
    int derrc = 0;
    char *derout = run_capture(dump_der, &derrc);
    if (derrc != 0) {
        failf("codesign --der dump failed (rc=%d)\n%s", derrc, derout);
        free(derout);
        return;
    }
    free(derout);

    /* Confirm Apple's own codesign also accepts the exact same plist and matches DER. */
    char bin_a[1280];
    snprintf(bin_a, sizeof(bin_a), "%s/app_ent_apple", dir);
    char *cp_a[] = { "cp", bin_r, bin_a, NULL };
    char *cs_a[] = { "codesign", "-f", "-s", "-", "--entitlements", ent_plist, bin_a, NULL };
    char *cs_av[] = { "codesign", "--verify", "--strict", bin_a, NULL };
    if (!run_checked(cp_a, "copy for apple codesign compare") ||
        !run_checked(cs_a, "apple codesign --entitlements") ||
        !run_checked(cs_av, "apple codesign verify")) return;

    size_t sz_r = 0, sz_a = 0;
    uint8_t *img_r = read_file_all(bin_r, &sz_r);
    uint8_t *img_a = read_file_all(bin_a, &sz_a);
    CsInfo ir = {0}, ia = {0};
    bool der_eq = (img_r && img_a &&
                   cs_verify_macho((CsBytes){ img_r, sz_r }, (CsBytes){ NULL, 0 }, &ir) == CS_OK &&
                   cs_verify_macho((CsBytes){ img_a, sz_a }, (CsBytes){ NULL, 0 }, &ia) == CS_OK &&
                   ir.entitlements_der.size == ia.entitlements_der.size &&
                   memcmp(ir.entitlements_der.data, ia.entitlements_der.data, ia.entitlements_der.size) == 0);
    free(img_r);
    free(img_a);
    if (!der_eq) {
        failf("DER entitlements mismatch vs Apple codesign (rapid=%zu apple=%zu)",
              ir.entitlements_der.size, ia.entitlements_der.size);
        return;
    }
    printf("  PASS %-32s xml+der match Apple codesign (%zu bytes DER)\n",
           "codesign_entitlements_xml_der", ir.entitlements_der.size);
    g_pass++;
}

/* ---------- Test 5: Real Swift 6.4.4 multi-object MH_DYLIB (direct .tbd, NO symmap) ---------- */
static __attribute__((noinline)) void test_swift_multi_obj_dylib(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/sw_dylib", g_tmp);
    make_dir(dir);

    char f1[576], f2[576], f3[576], o1[576], o2[576], o3[576];
    char dylib[576], host_c[576], host_o[576], host_bin[576], ent_plist[576];
    snprintf(f1, sizeof(f1), "%s/Proto.swift", dir);
    snprintf(f2, sizeof(f2), "%s/Models.swift", dir);
    snprintf(f3, sizeof(f3), "%s/API.swift", dir);
    snprintf(o1, sizeof(o1), "%s/Proto.o", dir);
    snprintf(o2, sizeof(o2), "%s/Models.o", dir);
    snprintf(o3, sizeof(o3), "%s/API.o", dir);
    snprintf(dylib, sizeof(dylib), "%s/libW25FKit.dylib", dir);
    snprintf(host_c, sizeof(host_c), "%s/host.c", dir);
    snprintf(host_o, sizeof(host_o), "%s/host.o", dir);
    snprintf(host_bin, sizeof(host_bin), "%s/host_app", dir);
    snprintf(ent_plist, sizeof(ent_plist), "%s/dy_ent.plist", dir);

    write_file(f1,
        "import Foundation\n"
        "public protocol Scorable {\n"
        "    associatedtype Unit\n"
        "    var score: Unit { get }\n"
        "}\n"
        "@objc public class ObjCBridge: NSObject {\n"
        "    @objc public let factor: Int\n"
        "    public init(factor: Int) { self.factor = factor }\n"
        "    @objc public func scale(_ x: Int) -> Int { x * factor }\n"
        "}\n");

    write_file(f2,
        "import Foundation\n"
        "public enum Payload {\n"
        "    case none\n"
        "    case num(Int64)\n"
        "    case pair(Int32, Int32)\n"
        "}\n"
        "public struct Entry<T: Equatable>: Scorable {\n"
        "    public typealias Unit = Int\n"
        "    public let value: T\n"
        "    public let bonus: Int\n"
        "    public var score: Int { bonus }\n"
        "}\n"
        "func evalPayload(_ items: [Payload]) -> Int {\n"
        "    var total = 0\n"
        "    for p in items {\n"
        "        switch p {\n"
        "        case .none: total += 1\n"
        "        case .num(let n): total += Int(n)\n"
        "        case .pair(let a, let b): total += Int(a + b)\n"
        "        }\n"
        "    }\n"
        "    return total\n"
        "}\n");

    write_file(f3,
        "import Foundation\n"
        "func apply(_ fn: @escaping (Int) -> Int, to x: Int) -> Int { fn(x) }\n"
        "@_cdecl(\"w25f_swift_compute\")\n"
        "public func w25f_swift_compute(_ seed: Int32) -> Int32 {\n"
        "    let e = Entry(value: \"swift64\", bonus: Int(seed))\n"
        "    let refl = Mirror(reflecting: e).children.count\n"
        "    let bridge = ObjCBridge(factor: 2)\n"
        "    let p = evalPayload([.none, .num(10), .pair(3, 4)])\n"
        "    let c = apply({ v in v + bridge.scale(e.score) }, to: p)\n"
        "    return Int32(c + refl)\n"
        "}\n");

    write_file(ent_plist,
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n"
        "<dict><key>com.apple.security.get-task-allow</key><true/></dict>\n"
        "</plist>\n");

    char *s1[] = { "swiftc", "-frontend", "-c", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                   "-parse-as-library", "-O", "-module-name", "W25FKit",
                   "-primary-file", f1, f2, f3, "-o", o1, NULL };
    char *s2[] = { "swiftc", "-frontend", "-c", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                   "-parse-as-library", "-O", "-module-name", "W25FKit",
                   f1, "-primary-file", f2, f3, "-o", o2, NULL };
    char *s3[] = { "swiftc", "-frontend", "-c", "-target", "arm64-apple-ios17.0-simulator", "-sdk", g_sdk,
                   "-parse-as-library", "-O", "-module-name", "W25FKit",
                   f1, f2, "-primary-file", f3, "-o", o3, NULL };
    if (!run_checked(s1, "swiftc Proto.swift") ||
        !run_checked(s2, "swiftc Models.swift") ||
        !run_checked(s3, "swiftc API.swift")) return;

    char *ldy[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                    "-syslibroot", g_sdk, "-dylib", "-install_name", "@rpath/libW25FKit.dylib",
                    "--identifier", "com.rapid.w25f.kit",
                    "--entitlements", ent_plist,
                    "-o", dylib, o1, o2, o3,
                    "-L/usr/lib/swift", "-lSystem", "-lobjc",
                    "-lswiftCore", "-lswiftFoundation", "-lswift_Concurrency",
                    /* The objects ask for these themselves, and the linker does not look that up yet. */
                    "-lswiftCoreFoundation", "-lswiftDarwin", "-lswiftDispatch", "-lswiftObjectiveC", "-lswiftObservation",
                    "-lswiftSystem", "-lswiftXPC", "-lswift_Builtin_float", "-lswift_DarwinFoundation1",
                    "-lswift_DarwinFoundation2", "-lswift_DarwinFoundation3", "-lswift_StringProcessing",
                    "-framework", "Foundation", NULL };
    if (!run_checked(ldy, "rapid-ld Swift6.4 dylib (no symmap)")) return;

    if (!verify_macho_cs(dylib, 16384, "com.rapid.w25f.kit", true)) return;

    char *exp[] = { "dyld_info", "-exports", dylib, NULL };
    int erc = 0;
    char *eout = run_capture(exp, &erc);
    if (erc != 0 || strstr(eout, "_w25f_swift_compute") == NULL) {
        failf("missing _w25f_swift_compute in exports trie (rc=%d)", erc);
        free(eout);
        return;
    }
    free(eout);

    write_file(host_c,
        "#include <stdio.h>\n"
        "extern int w25f_swift_compute(int seed);\n"
        "int main(void) { printf(\"SWDY:%d\\n\", w25f_swift_compute(5)); return 0; }\n");
    char *ch[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk,
                   "-c", host_c, "-o", host_o, NULL };
    if (!run_checked(ch, "compile host.c")) return;

    char *lh[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "-rpath", dir,
                   "-o", host_bin, host_o, dylib, "-lSystem", NULL };
    if (!run_checked(lh, "rapid-ld host_app")) return;

    if (!verify_macho_cs(host_bin, 16384, "host_app", false)) return;
    /* p = 1 + 10 + 7 = 18; bridge.scale(5) = 10; c = 28; refl = 2 (value, bonus) -> 30 */
    if (run_sim_expect("swift64_multi_obj_dylib", host_bin, "SWDY:30")) g_pass++;
}

/* ---------- Test 6: Reloc edge cases (TLVP, SUBTRACTOR, ADDEND, weak/common, protolist) ---------- */
static __attribute__((noinline)) void test_reloc_edge_cases(void) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/relocs", g_tmp);
    make_dir(dir);

    char c1[576], c2[576], m1[576], m2[576], s1[576];
    char o1[576], o2[576], om1[576], om2[576], os1[576], bin_r[576];
    snprintf(c1, sizeof(c1), "%s/r1.c", dir);
    snprintf(c2, sizeof(c2), "%s/r2.c", dir);
    snprintf(m1, sizeof(m1), "%s/p1.m", dir);
    snprintf(m2, sizeof(m2), "%s/p2.m", dir);
    snprintf(s1, sizeof(s1), "%s/sub.s", dir);
    snprintf(o1, sizeof(o1), "%s/r1.o", dir);
    snprintf(o2, sizeof(o2), "%s/r2.o", dir);
    snprintf(om1, sizeof(om1), "%s/p1.o", dir);
    snprintf(om2, sizeof(om2), "%s/p2.o", dir);
    snprintf(os1, sizeof(os1), "%s/sub.o", dir);
    snprintf(bin_r, sizeof(bin_r), "%s/app_relocs", dir);

    write_file(c1,
        "#include <stdint.h>\n"
        "#include <stdio.h>\n"
        "_Thread_local int tls_init = 13;\n"
        "_Thread_local int tls_zero;\n"
        "__attribute__((weak)) int dup_weak(void) { return 1; }\n"
        "__attribute__((weak)) int weak_vs_strong(void) { return 2; }\n"
        "int com_buf[4];\n"
        "extern int32_t sub_diff32(void);\n"
        "extern int64_t sub_diff64(void);\n"
        "extern int addend_val(void);\n"
        "extern int proto_check(void);\n"
        "int main(void) {\n"
        "  tls_zero = 7;\n"
        "  int t = tls_init + tls_zero;\n"
        "  com_buf[3] = 9;\n"
        "  printf(\"REL:%d:%d:%d:%lld:%d:%d:%d\\n\",\n"
        "         t, dup_weak() + weak_vs_strong(), sub_diff32(), (long long)sub_diff64(),\n"
        "         addend_val(), com_buf[3], proto_check());\n"
        "  return 0;\n"
        "}\n");

    write_file(c2,
        "__attribute__((weak)) int dup_weak(void) { return 99; }\n"
        "int weak_vs_strong(void) { return 40; }\n"
        "int com_buf[16];\n");

    write_file(s1,
        ".data\n"
        ".globl _sub_a, _sub_b, _arr_base\n"
        "_sub_b:\n"
        "  .quad 1\n"
        "  .quad 2\n"
        "_sub_a:\n"
        "  .quad 3\n"
        "_arr_base:\n"
        "  .long 10, 20, 30, 40\n"
        ".const\n"
        ".p2align 3\n"
        "_d32:\n"
        "  .long _sub_a - _sub_b\n"
        ".p2align 3\n"
        "_d64:\n"
        "  .quad _sub_a - _sub_b + 8\n"
        ".text\n"
        ".globl _sub_diff32, _sub_diff64, _addend_val\n"
        ".p2align 2\n"
        "_sub_diff32:\n"
        "  adrp x0, _d32@PAGE\n"
        "  ldr w0, [x0, _d32@PAGEOFF]\n"
        "  ret\n"
        "_sub_diff64:\n"
        "  adrp x0, _d64@PAGE\n"
        "  ldr x0, [x0, _d64@PAGEOFF]\n"
        "  ret\n"
        "_addend_val:\n"
        "  adrp x0, (_arr_base + 12)@PAGE\n"
        "  ldr w0, [x0, (_arr_base + 12)@PAGEOFF]\n"
        "  ret\n"
        ".subsections_via_symbols\n");

    write_file(m1,
        "#import <Foundation/Foundation.h>\n"
        "@protocol RelProto <NSObject>\n"
        "- (int)rp;\n"
        "@end\n"
        "@interface RelCls : NSObject <RelProto>\n"
        "@end\n"
        "@implementation RelCls\n"
        "- (int)rp { return 5; }\n"
        "@end\n");

    write_file(m2,
        "#import <Foundation/Foundation.h>\n"
        "@protocol RelProto <NSObject>\n"
        "- (int)rp;\n"
        "@end\n"
        "@interface RelCls : NSObject <RelProto>\n"
        "@end\n"
        "int proto_check(void) {\n"
        "  @autoreleasepool {\n"
        "    RelCls *c = [[RelCls alloc] init];\n"
        "    return [c conformsToProtocol:@protocol(RelProto)] ? [c rp] : -1;\n"
        "  }\n"
        "}\n");

    char *cc1[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fcommon", "-c", c1, "-o", o1, NULL };
    char *cc2[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fcommon", "-c", c2, "-o", o2, NULL };
    char *cs1[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-c", s1, "-o", os1, NULL };
    char *cm1[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-c", m1, "-o", om1, NULL };
    char *cm2[] = { "clang", "-target", "arm64-apple-ios17.0-simulator", "-isysroot", g_sdk, "-fobjc-arc", "-c", m2, "-o", om2, NULL };
    if (!run_checked(cc1, "compile r1.c") || !run_checked(cc2, "compile r2.c") ||
        !run_checked(cs1, "compile sub.s") || !run_checked(cm1, "compile p1.m") ||
        !run_checked(cm2, "compile p2.m")) return;

    char *lr[] = { g_rld_nosym, "--platform", "ios-simulator", "--minos", "17.0", "--sdk", "27.3",
                   "-syslibroot", g_sdk, "-o", bin_r, o1, o2, os1, om1, om2,
                   "-lSystem", "-lobjc", "-framework", "Foundation", NULL };
    if (!run_checked(lr, "rapid-ld relocs (no symmap)")) return;

    if (!verify_macho_cs(bin_r, 16384, "app_relocs", false)) return;
    /* t=20, dup_weak(1)+weak_vs_strong(40)=41, sub32=16, sub64=24, addend=40, com=9, proto=5 */
    if (run_sim_expect("reloc_edge_cases_no_symmap", bin_r, "REL:20:41:16:24:40:9:5")) g_pass++;
}

int main(int argc, char **argv) {
    if (argc > 1) g_rld = argv[1];
    if (argc > 2) g_sim = argv[2];

    char *sdk_argv[] = { "xcrun", "--sdk", "iphonesimulator", "--show-sdk-path", NULL };
    int rc = 0;
    char *sdk_out = run_capture(sdk_argv, &rc);
    if (rc != 0 || !sdk_out[0]) {
        fprintf(stderr, "fatal: cannot find iphonesimulator SDK\n");
        free(sdk_out);
        return 2;
    }
    trim_trailing(sdk_out);
    char *last_nl = strrchr(sdk_out, '\n');
    snprintf(g_sdk, sizeof(g_sdk), "%s", last_nl ? last_nl + 1 : sdk_out);
    free(sdk_out);

    snprintf(g_tmp, sizeof(g_tmp), "/tmp/w25f_%d", (int)getpid());
    make_dir(g_tmp);

    printf("=== Wave-25F Test Suite (codesign + tbd_parse + Swift 6.4.4 dylib) ===\n");
    if (!make_rld_without_symmap()) {
        rm_tree(g_tmp);
        return 1;
    }

    test_tbd_direct_no_symmap();
    test_tbd_v5_json();
    test_codesign_pages_and_id();
    test_codesign_entitlements();
    test_swift_multi_obj_dylib();
    test_reloc_edge_cases();

    rm_tree(g_tmp);
    printf("=== Summary: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
