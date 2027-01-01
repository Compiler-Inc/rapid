#define _POSIX_C_SOURCE 200809L

#include "../sdk/rapidmod.h"
#include "../sdk/sdk_swift.h"
#include "../sdk/sdk_swift_v2.h"
#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/parser.h"
#include "../src/typecheck.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static char *read_file_all(const char *path, uint32_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = '\0';
    *out_len = (uint32_t)got;
    return buf;
}

static void json_print_escaped(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') { fputc('\\', out); fputc(*p, out); }
        else if (*p == '\n') fputs("\\n", out);
        else if (*p == '\r') fputs("\\r", out);
        else if (*p == '\t') fputs("\\t", out);
        else if (*p < 0x20) fprintf(out, "\\u%04x", *p);
        else fputc(*p, out);
    }
    fputc('"', out);
}

static void emit_json_result(TcContext *ctx, bool ok, const TcResult *res, double parse_ms) {
    printf("{\"ok\":%s,\"parse_ok\":true,\"errors\":%u,\"warnings\":%u,"
           "\"tvars\":%u,\"constraints\":%u,\"resolved\":%u,"
           "\"overloads\":%u,\"dots\":%u,\"parse_ms\":%.4f,\"tc_ms\":%.4f,\"diags\":[",
           ok ? "true" : "false",
           res->error_count, res->warning_count,
           res->tvar_count, res->constraint_count, res->resolved_expr_count,
           res->overload_resolutions, res->dot_resolutions,
           parse_ms, res->elapsed_ms);
    uint32_t dc = tc_diag_count(ctx);
    for (uint32_t i = 0; i < dc; i++) {
        const TcDiag *d = tc_diag_at(ctx, i);
        char buf[512];
        snprintf(buf, sizeof(buf), "%u:%u: %s: %s",
                 d->line, d->col,
                 d->severity == TC_DIAG_ERROR ? "error" : "warning",
                 d->msg);
        if (i > 0) fputc(',', stdout);
        json_print_escaped(stdout, buf);
    }
    printf("]}\n");
}

static int run_check_files_cli(const char *const *paths, size_t count,
                               const SdkSwift *sdk, const SdkSwiftV2 *sdk_v2, bool json) {
    if (count == 0) return 2;

    char **srcs = (char **)calloc(count, sizeof(char *));
    Arena *arenas = (Arena *)calloc(count, sizeof(Arena));
    const SourceFile **sfs = (const SourceFile **)calloc(count, sizeof(const SourceFile *));
    if (!srcs || !arenas || !sfs) return 2;

    double p0 = now_ms();
    for (size_t i = 0; i < count; i++) {
        uint32_t len = 0;
        srcs[i] = read_file_all(paths[i], &len);
        if (!srcs[i]) {
            fprintf(stderr, "error: cannot read '%s'\n", paths[i]);
            for (size_t j = 0; j < i; j++) { arena_free(&arenas[j]); free(srcs[j]); }
            free(srcs); free(arenas); free(sfs);
            return 2;
        }
        arena_init(&arenas[i], 65536u);
        ParseResult pr;
        SourceFile *sf = parse_source_file(&arenas[i], srcs[i], len, &pr);
        if (!sf || !pr.ok) {
            double parse_ms = now_ms() - p0;
            if (json) {
                printf("{\"ok\":false,\"parse_ok\":false,\"parse_errors\":%u,\"parse_ms\":%.4f,\"tc_ms\":0,\"diags\":[",
                       pr.error_count, parse_ms);
                if (pr.first_error.msg) {
                    char msg[256];
                    snprintf(msg, sizeof(msg), "%s:%u:%u: error: %s",
                             paths[i], pr.first_error.loc.line, pr.first_error.loc.col, pr.first_error.msg);
                    json_print_escaped(stdout, msg);
                }
                printf("]}\n");
            } else {
                fprintf(stderr, "%s:%u:%u: error: %s\n",
                        paths[i], pr.first_error.loc.line, pr.first_error.loc.col,
                        pr.first_error.msg ? pr.first_error.msg : "parse error");
            }
            for (size_t j = 0; j <= i; j++) { arena_free(&arenas[j]); free(srcs[j]); }
            free(srcs); free(arenas); free(sfs);
            return 2;
        }
        sfs[i] = sf;
    }
    double parse_ms = now_ms() - p0;

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.sdk = sdk;
    opts.sdk_v2 = sdk_v2;
    opts.print_diags = !json;
    opts.diag_stream = stderr;
    opts.check_missing_return = true;

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    memset(&res, 0, sizeof(res));
    bool ok = (count == 1)
        ? tc_check_file(ctx, sfs[0], &res)
        : tc_check_files(ctx, sfs, count, &res);

    if (json) emit_json_result(ctx, ok, &res, parse_ms);

    tc_destroy(ctx);
    for (size_t i = 0; i < count; i++) {
        arena_free(&arenas[i]);
        free(srcs[i]);
    }
    free(srcs);
    free(arenas);
    free(sfs);
    return ok ? 0 : 1;
}

static int g_fails = 0;

static void check_case(const char *label, const char *code,
                       const SdkSwift *sdk, const SdkSwiftV2 *sdk_v2,
                       const char *expect_var, const char *expect_type,
                       bool expect_ok) {
    Arena arena;
    arena_init(&arena, 65536u);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, code, (uint32_t)strlen(code), &pr);
    if (!sf || !pr.ok) {
        fprintf(stderr, "[FAIL] %s: parse error (%u:%u: %s)\n",
                label, pr.first_error.loc.line, pr.first_error.loc.col,
                pr.first_error.msg ? pr.first_error.msg : "?");
        g_fails++;
        arena_free(&arena);
        return;
    }

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.sdk = sdk;
    opts.sdk_v2 = sdk_v2;
    opts.check_missing_return = true;

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    bool ok = tc_check_file(ctx, sf, &res);
    if (ok != expect_ok) {
        fprintf(stderr, "[FAIL] %s: expected ok=%d got ok=%d (errors=%u)\n",
                label, (int)expect_ok, (int)ok, res.error_count);
        tc_print_diags(ctx, stderr);
        g_fails++;
    } else if (expect_ok && expect_var && expect_type) {
        TcType *ty = tc_lookup_global_type(ctx, expect_var);
        char buf[128] = "<null>";
        if (ty) tc_format_type(ctx, ty, buf, sizeof(buf));
        if (strcmp(buf, expect_type) != 0) {
            fprintf(stderr, "[FAIL] %s: %s inferred '%s', expected '%s'\n",
                    label, expect_var, buf, expect_type);
            g_fails++;
        } else {
            printf("[PASS] %-34s %s: %-28s (%.3f ms)\n", label, expect_var, buf, res.elapsed_ms);
        }
    } else {
        printf("[PASS] %-34s ok=%d errors=%u (%.3f ms)\n", label, (int)ok, res.error_count, res.elapsed_ms);
    }

    tc_destroy(ctx);
    arena_free(&arena);
}

static void check_multi_case(const char *label, const char *const *codes, size_t n,
                             const SdkSwiftV2 *sdk_v2, bool expect_ok) {
    Arena *arenas = (Arena *)calloc(n, sizeof(Arena));
    const SourceFile **sfs = (const SourceFile **)calloc(n, sizeof(const SourceFile *));
    for (size_t i = 0; i < n; i++) {
        arena_init(&arenas[i], 65536u);
        ParseResult pr;
        SourceFile *sf = parse_source_file(&arenas[i], codes[i], (uint32_t)strlen(codes[i]), &pr);
        if (!sf || !pr.ok) {
            fprintf(stderr, "[FAIL] %s: file[%zu] parse error\n", label, i);
            g_fails++;
            for (size_t j = 0; j <= i; j++) arena_free(&arenas[j]);
            free(arenas); free(sfs);
            return;
        }
        sfs[i] = sf;
    }

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.sdk_v2 = sdk_v2;
    opts.check_missing_return = true;

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    bool ok = tc_check_files(ctx, sfs, n, &res);
    if (ok != expect_ok) {
        fprintf(stderr, "[FAIL] %s: expected ok=%d got ok=%d (errors=%u)\n",
                label, (int)expect_ok, (int)ok, res.error_count);
        tc_print_diags(ctx, stderr);
        g_fails++;
    } else {
        printf("[PASS] %-34s ok=%d errors=%u (%.3f ms)\n", label, (int)ok, res.error_count, res.elapsed_ms);
    }
    tc_destroy(ctx);
    for (size_t i = 0; i < n; i++) arena_free(&arenas[i]);
    free(arenas);
    free(sfs);
}

static int run_selftest(const SdkSwift *sdk, const SdkSwiftV2 *sdk_v2) {
    printf("=== Wave-8C C11 Type Checker Selftest ===\n");

    /* 1. Wrapping & bitwise operators */
    check_case("wrap_int",
        "let a = 1000\nlet b = 250\nlet v = (a &+ b) &* 2 &- 500\n",
        sdk, sdk_v2, "v", "Int", true);
    check_case("wrap_int64_bitwise",
        "let a: Int64 = 1\nlet b: Int64 = 2\nlet v = ((a &+ b) << 3) | (~a & b) ^ (a &* b)\n",
        sdk, sdk_v2, "v", "Int64", true);
    check_case("wrap_reject_string",
        "let v = \"a\" &+ \"b\"\n",
        sdk, sdk_v2, NULL, NULL, false);
    check_case("shift_reject_double",
        "let x: Double = 1.5\nlet v = x << 2\n",
        sdk, sdk_v2, NULL, NULL, false);

    /* 2. Universal KeyPath subscript */
    check_case("kp_read_struct",
        "struct S { var a: Int; let b: Int }\n"
        "let s = S(a: 4, b: 9)\n"
        "let kp = \\S.b\n"
        "let v = s[keyPath: kp]\n",
        sdk, sdk_v2, "v", "Int", true);
    check_case("kp_write_struct_var",
        "struct S { var a: Int }\n"
        "var s = S(a: 1)\n"
        "let kp = \\S.a\n"
        "s[keyPath: kp] = 88\n",
        sdk, sdk_v2, "kp", "WritableKeyPath<S, Int>", true);
    check_case("kp_reject_write_readonly",
        "struct S { let a: Int }\n"
        "var s = S(a: 1)\n"
        "let kp = \\S.a\n"
        "s[keyPath: kp] = 88\n",
        sdk, sdk_v2, NULL, NULL, false);
    check_case("kp_reject_write_let_base",
        "struct S { var a: Int }\n"
        "let s = S(a: 1)\n"
        "let kp = \\S.a\n"
        "s[keyPath: kp] = 88\n",
        sdk, sdk_v2, NULL, NULL, false);
    check_case("kp_class_ref_writable_on_let",
        "class Box { var x: Int = 0 }\n"
        "let b = Box()\n"
        "let kp = \\Box.x\n"
        "b[keyPath: kp] = 42\n",
        sdk, sdk_v2, "kp", "ReferenceWritableKeyPath<Box, Int>", true);

    /* 3. Subclass init resolution */
    check_case("subclass_inherit_init_and_super",
        "class Base { func val() -> Int { return 10 } }\n"
        "class Sub: Base { override func val() -> Int { return super.val() + 5 } }\n"
        "let v: Base = Sub()\n"
        "let r = v.val()\n",
        sdk, sdk_v2, "r", "Int", true);
    check_case("subclass_inherit_param_init",
        "class Base { let x: Int; init(x: Int) { self.x = x } }\n"
        "class Sub: Base { var y: Int = 0 }\n"
        "let v = Sub(x: 7)\n",
        sdk, sdk_v2, "v", "Sub", true);
    check_case("subclass_reject_missing_init",
        "class Base { let x: Int; init(x: Int) { self.x = x } }\n"
        "class Sub: Base { var y: Int = 0 }\n"
        "let v = Sub()\n",
        sdk, sdk_v2, NULL, NULL, false);

    /* 4. Closure HOF inference & bare operator & Any upcast */
    check_case("hof_filter_map_reduce_op",
        "let a = [1, 2, 3, 4, 5, 6]\n"
        "let v = a.filter { $0 % 2 == 0 }.map { $0 * 10 }.reduce(0, +)\n",
        sdk, sdk_v2, "v", "Int", true);
    check_case("hof_keypath_as_func",
        "let words = [\"hi\", \"swift\"]\n"
        "let v = words.map(\\.count)\n",
        sdk, sdk_v2, "v", "[Int]", true);
    check_case("any_upcast_and_cast",
        "let a: Any = 42\n"
        "let ok: Bool = a is Int\n"
        "let n: Int? = a as? Int\n"
        "let f: Int = a as! Int\n"
        "let _ = print(a, 1, \"x\", true)\n",
        sdk, sdk_v2, "a", "Any", true);
    check_case("hof_reject_bad_ret_type",
        "let a = [1, 2, 3]\n"
        "let v: [String] = a.map { $0 * 2 }\n",
        sdk, sdk_v2, NULL, NULL, false);

    /* 5. Multi-file module checking */
    {
        const char *m_ok[3] = {
            "func greet(_ u: User) -> String { return u.shout() }\n"
            "let total = kBase + 5\n",
            "struct User { let name: String }\n"
            "let kBase = 10\n",
            "extension User { func shout() -> String { return name.uppercased() } }\n",
        };
        check_multi_case("multi_file_valid_3way", m_ok, 3, sdk_v2, true);

        const char *m_bad[2] = {
            "func use() -> Int { return makeUser() }\n",
            "struct User { let name: String }\n"
            "func makeUser() -> User { return User(name: \"a\") }\n",
        };
        check_multi_case("multi_file_reject_mismatch", m_bad, 2, sdk_v2, false);
    }

    /* 6. RSWK2 53-framework SDK lookups */
    if (sdk_v2) {
        check_case("rswk2_mapkit_corelocation",
            "import MapKit\nimport CoreLocation\n"
            "let m = MKMapView()\n"
            "let v = m.centerCoordinate\n"
            "let view: UIView = m\n",
            sdk, sdk_v2, "v", "CLLocationCoordinate2D", true);
        check_case("rswk2_avfoundation_player",
            "import AVFoundation\n"
            "let p = AVPlayer()\n"
            "let _ = p.play()\n"
            "let obj: NSObject = p\n",
            sdk, sdk_v2, "p", "AVPlayer", true);
        check_case("rswk2_swiftui_color_dot",
            "import SwiftUI\n"
            "let c: Color = .blue\n",
            sdk, sdk_v2, "c", "Color", true);
        check_case("rswk2_reject_bad_subclass",
            "import MapKit\nimport AVFoundation\n"
            "let m = MKMapView()\n"
            "let bad: AVPlayer = m\n",
            sdk, sdk_v2, NULL, NULL, false);
    }

    printf("=== Wave-8C Selftest finished: %d failure(s) ===\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *sdk_path = NULL;
    const char *sdk_v2_path = NULL;
    const char *check_paths[64];
    size_t check_count = 0;
    bool selftest = false;
    bool json = false;
    bool in_multi = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sdk") == 0 && i + 1 < argc) { sdk_path = argv[++i]; in_multi = false; }
        else if (strcmp(argv[i], "--sdk-v2") == 0 && i + 1 < argc) { sdk_v2_path = argv[++i]; in_multi = false; }
        else if (strcmp(argv[i], "--check") == 0 && i + 1 < argc) { check_paths[check_count++] = argv[++i]; in_multi = false; }
        else if (strcmp(argv[i], "--check-multi") == 0) { in_multi = true; }
        else if (strcmp(argv[i], "--selftest") == 0) { selftest = true; in_multi = false; }
        else if (strcmp(argv[i], "--json") == 0) { json = true; in_multi = false; }
        else if (in_multi && check_count < 64) { check_paths[check_count++] = argv[i]; }
        else {
            fprintf(stderr, "Usage: %s [--sdk path] [--sdk-v2 path] [--json] (--selftest | --check f | --check-multi f1 f2 ...)\n", argv[0]);
            return 2;
        }
    }

    SdkSwift *sdk = sdk_path ? sdk_open(sdk_path) : NULL;
    if (sdk_path && !sdk) {
        fprintf(stderr, "error: failed to open RSWK1 SDK '%s'\n", sdk_path);
        return 2;
    }
    SdkSwiftV2 *sdk_v2 = sdk_v2_path ? sdk_v2_open(sdk_v2_path) : NULL;
    if (sdk_v2_path && !sdk_v2) {
        fprintf(stderr, "error: failed to open RSWK2 SDK '%s'\n", sdk_v2_path);
        if (sdk) sdk_close(sdk);
        return 2;
    }

    int rc = 0;
    if (selftest || check_count == 0) {
        rc = run_selftest(sdk, sdk_v2);
    } else {
        rc = run_check_files_cli(check_paths, check_count, sdk, sdk_v2, json);
    }

    if (sdk_v2) sdk_v2_close(sdk_v2);
    if (sdk) sdk_close(sdk);
    return rc;
}
