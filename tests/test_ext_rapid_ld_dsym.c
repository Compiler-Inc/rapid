/* Native STABS debug-map verification for rapid-ld.
 *
 * Verifies that rapid-ld emits valid N_SO / N_OSO / N_BNSYM / N_FUN / N_ENSYM /
 * N_GSYM / N_STSYM debug-map entries (skipping linker-private l_* stubs) so
 * Apple's dsymutil and tools/dsym_emit.c work natively on rapid-ld outputs
 * across macOS, arm64-apple-ios-simulator, and arm64-apple-ios.
 *
 * Build:
 *   clang -std=c23 -O2 -Wall -Wextra -Werror -Icompiler -Itools -pthread \
 *       tests/test_ext_rapid_ld_dsym.c tools/dsym_emit.c compiler/debug_info.c \
 *       -o test_ext_rapid_ld_dsym
 *
 * Usage:
 *   ./test_ext_rapid_ld_dsym <rapid-ld>
 */
#define _DARWIN_C_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include "../tools/dsym_emit.h"

#include <errno.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/stab.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utime.h>

static unsigned checks, failures;
static char g_rapid_ld[PATH_MAX];

static bool check(bool ok, const char *ctx, const char *msg) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL [%s]: %s\n", ctx, msg);
    }
    return ok;
}

static int run_cmd(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (!pid) {
        alarm(120);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t r;
    do r = waitpid(pid, &status, 0); while (r < 0 && errno == EINTR);
    if (r != pid) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

static uint8_t *read_file(const char *path, size_t *out_size) {
    *out_size = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    uint8_t *buf = malloc((size_t)len + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = len ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (n != (size_t)len) { free(buf); return NULL; }
    buf[n] = 0;
    *out_size = n;
    return buf;
}

static bool write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0;
    return !fclose(f) && ok;
}

static void trim_nl(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}

static bool read_line_cmd(const char *cmd, char *out, size_t cap) {
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    bool ok = fgets(out, (int)cap, p) != NULL;
    int rc = pclose(p);
    if (!ok || rc != 0) return false;
    trim_nl(out);
    return out[0] != 0;
}

static bool read_uuid(const char *path, char *out, size_t cap) {
    char cmd[PATH_MAX + 64];
    int n = snprintf(cmd, sizeof(cmd), "dwarfdump --uuid '%s'", path);
    if (n < 0 || (size_t)n >= sizeof(cmd)) return false;
    char line[PATH_MAX + 128];
    if (!read_line_cmd(cmd, line, sizeof(line))) return false;
    const char *p = strstr(line, "UUID: ");
    if (!p) return false;
    p += 6;
    const char *sp = strchr(p, ' ');
    size_t len = sp ? (size_t)(sp - p) : strlen(p);
    if (!len || len >= cap) return false;
    memcpy(out, p, len);
    out[len] = 0;
    return true;
}

static bool find_sym_addr(const char *bin, const char *name, uint64_t *out_addr) {
    size_t sz = 0;
    uint8_t *buf = read_file(bin, &sz);
    if (!buf || sz < sizeof(struct mach_header_64)) { free(buf); return false; }
    struct mach_header_64 mh;
    memcpy(&mh, buf, sizeof(mh));
    if (mh.magic != MH_MAGIC_64 || mh.sizeofcmds > sz - sizeof(mh)) { free(buf); return false; }
    struct symtab_command st = {0};
    size_t pos = sizeof(mh), stop = pos + mh.sizeofcmds;
    for (uint32_t i = 0; i < mh.ncmds && pos + sizeof(struct load_command) <= stop; ++i) {
        struct load_command lc;
        memcpy(&lc, buf + pos, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize > stop - pos) break;
        if (lc.cmd == LC_SYMTAB && lc.cmdsize == sizeof(st)) memcpy(&st, buf + pos, sizeof(st));
        pos += lc.cmdsize;
    }
    bool found = false;
    if (st.cmd && st.symoff <= sz && st.stroff <= sz &&
        st.nsyms <= (sz - st.symoff) / sizeof(struct nlist_64) &&
        st.strsize <= sz - st.stroff) {
        const char *str = (const char *)buf + st.stroff;
        for (uint32_t i = 0; i < st.nsyms; ++i) {
            struct nlist_64 nl;
            memcpy(&nl, buf + st.symoff + (size_t)i * sizeof(nl), sizeof(nl));
            if (nl.n_type & N_STAB) continue;
            if ((nl.n_type & N_TYPE) != N_SECT || !nl.n_un.n_strx || nl.n_un.n_strx >= st.strsize)
                continue;
            if (!strcmp(str + nl.n_un.n_strx, name)) {
                *out_addr = nl.n_value;
                found = true;
                break;
            }
        }
    }
    free(buf);
    return found;
}

typedef struct StabSummary {
    unsigned n_so, n_oso, n_bnsym, n_fun, n_fun_end, n_ensym, n_gsym, n_stsym;
    unsigned bad_gsym, bad_private, bad_fun_size;
    unsigned pext_defs;
    bool saw_so_src_a, saw_so_src_main, saw_oso_a, saw_oso_main, saw_oso_ar;
    uint64_t oso_mtime_a;
    char oso_sample[PATH_MAX];
} StabSummary;

static bool inspect_stabs(const char *bin, StabSummary *out) {
    *out = (StabSummary){0};
    size_t sz = 0;
    uint8_t *buf = read_file(bin, &sz);
    if (!buf || sz < sizeof(struct mach_header_64)) { free(buf); return false; }
    struct mach_header_64 mh;
    memcpy(&mh, buf, sizeof(mh));
    if (mh.magic != MH_MAGIC_64 || mh.sizeofcmds > sz - sizeof(mh)) { free(buf); return false; }
    struct symtab_command st = {0};
    struct dysymtab_command dy = {0};
    size_t pos = sizeof(mh), stop = pos + mh.sizeofcmds;
    for (uint32_t i = 0; i < mh.ncmds && pos + sizeof(struct load_command) <= stop; ++i) {
        struct load_command lc;
        memcpy(&lc, buf + pos, sizeof(lc));
        if (lc.cmdsize < sizeof(lc) || lc.cmdsize > stop - pos) break;
        if (lc.cmd == LC_SYMTAB && lc.cmdsize == sizeof(st)) memcpy(&st, buf + pos, sizeof(st));
        if (lc.cmd == LC_DYSYMTAB && lc.cmdsize == sizeof(dy)) memcpy(&dy, buf + pos, sizeof(dy));
        pos += lc.cmdsize;
    }
    if (!st.cmd || !dy.cmd ||
        dy.ilocalsym != 0 || dy.iextdefsym != dy.nlocalsym ||
        dy.iundefsym != dy.iextdefsym + dy.nextdefsym ||
        dy.iundefsym + dy.nundefsym != st.nsyms) {
        free(buf);
        return false;
    }
    if (st.symoff > sz || st.stroff > sz ||
        st.nsyms > (sz - st.symoff) / sizeof(struct nlist_64) ||
        st.strsize > sz - st.stroff) {
        free(buf);
        return false;
    }
    const char *str = (const char *)buf + st.stroff;
    for (uint32_t i = 0; i < st.nsyms; ++i) {
        struct nlist_64 nl;
        memcpy(&nl, buf + st.symoff + (size_t)i * sizeof(nl), sizeof(nl));
        if (nl.n_un.n_strx >= st.strsize) { free(buf); return false; }
        const char *name = nl.n_un.n_strx ? str + nl.n_un.n_strx : "";
        if (!(nl.n_type & N_STAB)) {
            if ((nl.n_type & N_PEXT) && (nl.n_type & N_TYPE) == N_SECT) ++out->pext_defs;
            if (!(nl.n_type & N_EXT) && !strncmp(name, "l_", 2)) ++out->bad_private;
            continue;
        }
        if (i >= dy.nlocalsym) { free(buf); return false; }
        switch (nl.n_type) {
        case N_SO:
            ++out->n_so;
            if (!strcmp(name, "alpha.c")) out->saw_so_src_a = true;
            if (!strcmp(name, "main.c")) out->saw_so_src_main = true;
            break;
        case N_OSO:
            ++out->n_oso;
            if (nl.n_desc != 1 || nl.n_sect != 0) { free(buf); return false; }
            if (strstr(name, "alpha.o")) {
                out->saw_oso_a = true;
                out->oso_mtime_a = nl.n_value;
                snprintf(out->oso_sample, sizeof(out->oso_sample), "%s", name);
            }
            if (strstr(name, "main.o")) out->saw_oso_main = true;
            if (strstr(name, "libbeta.a(beta.o)")) out->saw_oso_ar = true;
            break;
        case N_BNSYM: ++out->n_bnsym; break;
        case N_ENSYM: ++out->n_ensym; break;
        case N_FUN:
            if (*name) {
                ++out->n_fun;
                if (!strncmp(name, "l_", 2)) ++out->bad_private;
            } else {
                ++out->n_fun_end;
                if (!nl.n_value) ++out->bad_fun_size;
            }
            break;
        case N_GSYM:
            ++out->n_gsym;
            if (nl.n_value != 0 || nl.n_sect != 0) ++out->bad_gsym;
            break;
        case N_STSYM:
            ++out->n_stsym;
            if (!strncmp(name, "l_", 2)) ++out->bad_private;
            break;
        default: break;
        }
    }
    free(buf);
    return true;
}

static bool verify_dwarf_ok(const char *ctx, const char *path) {
    char cmd[PATH_MAX + 128];
    snprintf(cmd, sizeof(cmd), "dwarfdump --verify '%s' > verify.log 2>&1", path);
    int rc = run_cmd(cmd);
    size_t sz = 0;
    uint8_t *log = read_file("verify.log", &sz);
    bool ok = rc == 0 && log && strstr((const char *)log, "No errors.") != NULL;
    if (!ok) {
        fprintf(stderr, "dwarfdump --verify failed for %s (rc=%d):\n%s\n",
                path, rc, log ? (const char *)log : "(no log)");
    }
    free(log);
    return check(ok, ctx, "dwarfdump --verify reports No errors");
}

static bool verify_atos_sym(const char *ctx, const char *dsym, const char *bin,
                            const char *sym, const char *expect_fn, const char *expect_loc) {
    uint64_t addr = 0;
    if (!check(find_sym_addr(bin, sym, &addr), ctx, sym)) return false;
    char cmd[PATH_MAX + 128], line[1024];
    snprintf(cmd, sizeof(cmd), "atos -o '%s' 0x%llx", dsym, (unsigned long long)addr);
    if (!read_line_cmd(cmd, line, sizeof(line))) {
        return check(false, ctx, "atos invocation failed");
    }
    bool ok = strstr(line, expect_fn) && strstr(line, expect_loc);
    if (!ok) {
        fprintf(stderr, "atos mismatch [%s] %s (0x%llx) => '%s' (want %s and %s)\n",
                ctx, sym, (unsigned long long)addr, line, expect_fn, expect_loc);
    }
    return check(ok, ctx, expect_loc);
}

static const char alpha_c[] =
    "static volatile int s_init = 42;\n"
    "static volatile int s_bss;\n"
    "int g_init = 7;\n"
    "int g_bss;\n"
    "__attribute__((visibility(\"hidden\"))) int p_init = 9;\n"
    "__attribute__((visibility(\"hidden\"))) int p_bss;\n"
    "__attribute__((noinline)) static int s_fn(int x) { return x + s_init + s_bss; }\n"
    "__attribute__((noinline)) __attribute__((visibility(\"hidden\"))) int p_fn(int x) {\n"
    "    return x + p_init + p_bss;\n"
    "}\n"
    "__attribute__((noinline)) int dead_fn(int x) { return x * 13; }\n"
    "__attribute__((noinline)) int g_fn(int x) {\n"
    "    return s_fn(x) + p_fn(x) + g_init + g_bss;\n"
    "}\n";

static const char beta_c[] =
    "static volatile int b_bias = 5;\n"
    "__attribute__((noinline)) int beta_fn(int x) { return x + b_bias; }\n";

static const char stub_s[] =
    ".text\n"
    ".globl _stub_caller\n"
    "_stub_caller:\n"
    "    b l_private_stub\n"
    "l_private_stub:\n"
    "    mov w0, #1\n"
    "    ret\n";

static const char main_c[] =
    "extern int g_fn(int x);\n"
    "extern int beta_fn(int x);\n"
    "extern int stub_caller(void);\n"
    "int main(void) {\n"
    "    return (g_fn(1) + beta_fn(2) + stub_caller() == 68) ? 0 : 1;\n"
    "}\n";

static const char swift_helper[] =
    "@inline(never)\n"
    "public func swiftAdd(_ a: Int, _ b: Int) -> Int {\n"
    "    return a + b\n"
    "}\n";

static const char swift_main[] =
    "import Darwin\n"
    "let v = swiftAdd(19, 23)\n"
    "exit(Int32(v == 42 ? 0 : 1))\n";

static void run_platform_case(const char *tag, const char *sdk_name, const char *platform_name,
                              const char *target_triple, const char *min_ver, const char *sdk_ver) {
    char cmd[4096], sdk_path[PATH_MAX];
    snprintf(cmd, sizeof(cmd), "xcrun --sdk %s --show-sdk-path 2>/dev/null", sdk_name);
    if (!read_line_cmd(cmd, sdk_path, sizeof(sdk_path))) {
        printf("SKIP [%s]: SDK %s unavailable\n", tag, sdk_name);
        return;
    }

    char ctx[64], exe[64];
    snprintf(ctx, sizeof(ctx), "%s", tag);
    snprintf(exe, sizeof(exe), "app_%s", tag);

    /* Keep canonical basenames in a per-platform subdir so alpha.o/libbeta.a match cleanly. */
    char dir[64];
    snprintf(dir, sizeof(dir), "p_%s", tag);
    char cwd[PATH_MAX];
    if (!check(getcwd(cwd, sizeof(cwd)) != NULL, ctx, "getcwd")) return;
    mkdir(dir, 0755);
    if (!check(chdir(dir) == 0, ctx, "chdir")) return;

    write_file("alpha.c", alpha_c);
    write_file("beta.c", beta_c);
    write_file("stub.s", stub_s);
    write_file("main.c", main_c);

    snprintf(cmd, sizeof(cmd),
             "clang -target %s -isysroot '%s' -g -O1 -c alpha.c -o alpha.o && "
             "clang -target %s -isysroot '%s' -g -O1 -c beta.c -o beta.o && "
             "ar rcs libbeta.a beta.o && "
             "clang -target %s -isysroot '%s' -g -c stub.s -o stub.o && "
             "clang -target %s -isysroot '%s' -g -O1 -c main.c -o main.o",
             target_triple, sdk_path, target_triple, sdk_path,
             target_triple, sdk_path, target_triple, sdk_path);
    if (!check(run_cmd(cmd) == 0, ctx, "compile objects")) { chdir(cwd); return; }

    snprintf(cmd, sizeof(cmd),
             "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
             "alpha.o stub.o main.o libbeta.a -o '%s' > link.log 2>&1",
             g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path, exe);
    if (!check(run_cmd(cmd) == 0, ctx, "rapid-ld link")) { chdir(cwd); return; }

    StabSummary ss;
    if (check(inspect_stabs(exe, &ss), ctx, "inspect STABS & LC_DYSYMTAB")) {
        check(ss.saw_so_src_a && ss.saw_so_src_main, ctx, "N_SO carries DW_AT_name source filenames");
        check(ss.saw_oso_a && ss.saw_oso_main && ss.saw_oso_ar, ctx, "N_OSO covers objects and archive member");
        check(ss.oso_mtime_a != 0, ctx, "N_OSO records non-zero object mtime");
        check(ss.n_bnsym == ss.n_fun && ss.n_fun == ss.n_fun_end && ss.n_fun == ss.n_ensym,
              ctx, "balanced BNSYM/FUN/FUN_END/ENSYM entries");
        check(ss.n_fun >= 5, ctx, "expected >= 5 N_FUN entries");
        check(ss.bad_fun_size == 0, ctx, "all N_FUN sizes non-zero");
        check(ss.n_gsym >= 4 && ss.bad_gsym == 0, ctx, "zero-valued N_GSYM for globals and N_PEXT");
        check(ss.n_stsym >= 3, ctx, "N_STSYM emitted for static data");
        check(ss.pext_defs >= 3, ctx, "N_PEXT definitions retained in local symtab");
        check(ss.bad_private == 0, ctx, "linker-private l_* stubs omitted from symtab and STABS");
    }

    char dsym[96], ours[96];
    snprintf(dsym, sizeof(dsym), "%s.dSYM", exe);
    snprintf(ours, sizeof(ours), "%s.ours.dSYM", exe);
    snprintf(cmd, sizeof(cmd), "dsymutil '%s' -o '%s' > dsymutil.log 2>&1", exe, dsym);
    if (check(run_cmd(cmd) == 0, ctx, "Apple dsymutil succeeded")) {
        verify_dwarf_ok(ctx, dsym);
        char u_bin[64], u_dsym[64];
        check(read_uuid(exe, u_bin, sizeof(u_bin)) &&
              read_uuid(dsym, u_dsym, sizeof(u_dsym)) &&
              !strcmp(u_bin, u_dsym),
              ctx, "UUID matches between rapid-ld binary and dsymutil dSYM");

        verify_atos_sym(ctx, dsym, exe, "_main", "main", "main.c:");
        verify_atos_sym(ctx, dsym, exe, "_g_fn", "g_fn", "alpha.c:");
        verify_atos_sym(ctx, dsym, exe, "_s_fn", "s_fn", "alpha.c:");
        verify_atos_sym(ctx, dsym, exe, "_p_fn", "p_fn", "alpha.c:");
        verify_atos_sym(ctx, dsym, exe, "_beta_fn", "beta_fn", "beta.c:");

        if (!strcmp(platform_name, "macos")) {
            snprintf(cmd, sizeof(cmd), "./'%s'", exe);
            check(run_cmd(cmd) == 0, ctx, "linked binary executes and exits 0");

            /* Also verify tools/dsym_emit.c reads rapid-ld's N_OSO debug map natively (archive + C). */
            write_file("main_ds.c",
                       "extern int beta_fn(int x);\n"
                       "int main(void) { return (beta_fn(2) == 7) ? 0 : 1; }\n");
            snprintf(cmd, sizeof(cmd),
                     "clang -target %s -isysroot '%s' -g -O1 -c main_ds.c -o main_ds.o && "
                     "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
                     "main_ds.o libbeta.a -o app_nodbg_stub > nostub.log 2>&1",
                     target_triple, sdk_path, g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path);
            if (check(run_cmd(cmd) == 0, ctx, "rapid-ld C+archive link for dsym_emit")) {
                DsStatus ds = dsym_emit("app_nodbg_stub", ours);
                if (ds != DS_OK) fprintf(stderr, "dsym_emit failed: %s\n", dsym_status_string(ds));
                if (check(ds == DS_OK, ctx, "dsym_emit reads rapid-ld N_OSO debug map")) {
                    verify_dwarf_ok(ctx, ours);
                    char u_ns[64], u_ours[64];
                    check(read_uuid("app_nodbg_stub", u_ns, sizeof(u_ns)) &&
                          read_uuid(ours, u_ours, sizeof(u_ours)) && !strcmp(u_ns, u_ours),
                          ctx, "dsym_emit UUID matches rapid-ld binary");
                    verify_atos_sym(ctx, ours, "app_nodbg_stub", "_main", "main", "main_ds.c:");
                    verify_atos_sym(ctx, ours, "app_nodbg_stub", "_beta_fn", "beta_fn", "beta.c:");
                }
            }

            /* -dead_strip must drop dead_fn from STABS while keeping live debug info intact. */
            snprintf(cmd, sizeof(cmd),
                     "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
                     "-dead_strip alpha.o stub.o main.o libbeta.a -o app_dead > dead.log 2>&1",
                     g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path);
            if (check(run_cmd(cmd) == 0, ctx, "rapid-ld -dead_strip link")) {
                uint64_t dead_addr = 0;
                check(!find_sym_addr("app_dead", "_dead_fn", &dead_addr),
                      ctx, "dead_fn stripped from symtab");
                snprintf(cmd, sizeof(cmd), "dsymutil app_dead -o app_dead.dSYM > dead_du.log 2>&1");
                if (check(run_cmd(cmd) == 0, ctx, "dsymutil on -dead_strip binary")) {
                    verify_dwarf_ok(ctx, "app_dead.dSYM");
                    verify_atos_sym(ctx, "app_dead.dSYM", "app_dead", "_g_fn", "g_fn", "alpha.c:");
                }
            }

            /* -reproducible normalizes N_OSO mtime to 0 and keeps output byte-identical across mtimes. */
            snprintf(cmd, sizeof(cmd),
                     "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
                     "--identifier repro_probe -reproducible -oso_prefix . alpha.o stub.o main.o libbeta.a -o r1 > r1.log 2>&1",
                     g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path);
            if (check(run_cmd(cmd) == 0, ctx, "reproducible link 1")) {
                struct utimbuf ut = { .actime = 1700001234, .modtime = 1700001234 };
                utime("alpha.o", &ut);
                snprintf(cmd, sizeof(cmd),
                         "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
                         "--identifier repro_probe -reproducible -oso_prefix . alpha.o stub.o main.o libbeta.a -o r2 > r2.log 2>&1",
                         g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path);
                if (check(run_cmd(cmd) == 0, ctx, "reproducible link 2")) {
                    StabSummary sr;
                    if (check(inspect_stabs("r1", &sr), ctx, "inspect reproducible STABS")) {
                        check(sr.oso_mtime_a == 0, ctx, "-reproducible zeroes N_OSO mtime");
                        check(!strcmp(sr.oso_sample, "alpha.o"), ctx, "-oso_prefix . strips cwd");
                    }
                    check(run_cmd("cmp -s r1 r2") == 0,
                          ctx, "-reproducible -oso_prefix outputs are byte-identical across mtimes");
                    check(run_cmd("dsymutil r1 -o r1.dSYM > r1_du.log 2>&1") == 0,
                          ctx, "dsymutil succeeds with -reproducible -oso_prefix");
                }
            }

            /* -S omits all STABS debug map entries. */
            snprintf(cmd, sizeof(cmd),
                     "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' -lSystem "
                     "-S alpha.o stub.o main.o libbeta.a -o app_strip > strip.log 2>&1",
                     g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path);
            if (check(run_cmd(cmd) == 0, ctx, "rapid-ld -S link")) {
                StabSummary sstrip;
                if (check(inspect_stabs("app_strip", &sstrip), ctx, "inspect -S STABS")) {
                    check(sstrip.n_so == 0 && sstrip.n_oso == 0 && sstrip.n_fun == 0 &&
                          sstrip.n_gsym == 0 && sstrip.n_stsym == 0,
                          ctx, "-S emits zero STABS entries");
                }
            }

            /* Multi-file Swift binary with Apple swiftc -g linked by rapid-ld. */
            write_file("Helper.swift", swift_helper);
            write_file("main.swift", swift_main);
            write_file("ofm.json",
                       "{\"Helper.swift\":{\"object\":\"Helper.o\"},\"main.swift\":{\"object\":\"SwiftMain.o\"}}\n");
            snprintf(cmd, sizeof(cmd),
                     "swiftc -sdk '%s' -target %s -g -module-name Probe "
                     "-emit-object -output-file-map ofm.json Helper.swift main.swift",
                     sdk_path, target_triple);
            if (run_cmd(cmd) == 0) {
                snprintf(cmd, sizeof(cmd),
                         "'%s' -arch arm64 -platform_version %s %s %s -syslibroot '%s' "
                         "-L'%s/usr/lib/swift' -L/usr/lib/swift -lSystem -lswiftCore "
                         "-lswiftDarwin -lswift_Concurrency -lobjc "
                         "Helper.o SwiftMain.o -o swift_app > swift_link.log 2>&1",
                         g_rapid_ld, platform_name, min_ver, sdk_ver, sdk_path, sdk_path);
                if (check(run_cmd(cmd) == 0, "swift", "rapid-ld link multi-file Swift")) {
                    check(run_cmd("./swift_app") == 0, "swift", "swift_app exits 0");
                    if (check(run_cmd("dsymutil swift_app -o swift_app.dSYM > swift_du.log 2>&1") == 0,
                              "swift", "dsymutil on rapid-ld Swift binary")) {
                        verify_dwarf_ok("swift", "swift_app.dSYM");
                        char su1[64], su2[64];
                        check(read_uuid("swift_app", su1, sizeof(su1)) &&
                              read_uuid("swift_app.dSYM", su2, sizeof(su2)) &&
                              !strcmp(su1, su2),
                              "swift", "Swift binary/dSYM UUID match");
                        verify_atos_sym("swift", "swift_app.dSYM", "swift_app",
                                        "_$s5Probe8swiftAddyS2i_SitF", "swiftAdd", "Helper.swift:");
                        DsStatus sds = dsym_emit("swift_app", "swift_app.ours.dSYM");
                        if (sds != DS_OK)
                            fprintf(stderr, "swift dsym_emit failed: %s\n", dsym_status_string(sds));
                        if (check(sds == DS_OK, "swift", "dsym_emit reads rapid-ld Swift N_OSO debug map")) {
                            verify_dwarf_ok("swift", "swift_app.ours.dSYM");
                            char su3[64];
                            check(read_uuid("swift_app.ours.dSYM", su3, sizeof(su3)) && !strcmp(su1, su3),
                                  "swift", "Swift dsym_emit UUID match");
                            verify_atos_sym("swift", "swift_app.ours.dSYM", "swift_app",
                                            "_$s5Probe8swiftAddyS2i_SitF", "swiftAdd", "Helper.swift:");
                        }
                    }
                }
            }
        }
    }

    chdir(cwd);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <rapid-ld>\n", argv[0]);
        return 2;
    }
    if (!realpath(argv[1], g_rapid_ld)) {
        fprintf(stderr, "invalid rapid-ld path: %s\n", argv[1]);
        return 2;
    }
    char tmpl[] = "/tmp/rld_dsym_test_XXXXXX";
    char *wd = mkdtemp(tmpl);
    if (!wd) { perror("mkdtemp"); return 2; }
    if (chdir(wd) != 0) { perror("chdir"); return 2; }

    run_platform_case("macos", "macosx", "macos", "arm64-apple-macos15.0", "15.0", "15.0");
    run_platform_case("ios_sim", "iphonesimulator", "ios-simulator",
                      "arm64-apple-ios17.0-simulator", "17.0", "17.0");
    run_platform_case("ios_dev", "iphoneos", "ios", "arm64-apple-ios17.0", "17.0", "17.0");

    char cleanup[PATH_MAX + 32];
    snprintf(cleanup, sizeof(cleanup), "rm -rf '%s'", wd);
    (void)run_cmd(cleanup);

    printf("test_ext_rapid_ld_dsym: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
