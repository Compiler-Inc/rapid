#define _POSIX_C_SOURCE 200809L

#include "../sdk/rapidmod.h"
#include "../sdk/sdk_swift.h"
#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/parser.h"
#include "../src/typecheck.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

static int run_check_file(const char *path, const SdkSwift *sdk, const RMod *rmod, bool json) {
    uint32_t len = 0;
    char *src = read_file_all(path, &len);
    if (!src) {
        fprintf(stderr, "error: cannot read '%s'\n", path);
        return 2;
    }

    Arena arena;
    arena_init(&arena, 65536u);

    ParseResult pr;
    double p0 = now_ms();
    SourceFile *sf = parse_source_file(&arena, src, len, &pr);
    double parse_ms = now_ms() - p0;

    if (!sf || !pr.ok) {
        if (json) {
            printf("{\"ok\":false,\"parse_ok\":false,\"parse_errors\":%u,\"parse_ms\":%.4f,\"tc_ms\":0,\"diags\":[",
                   pr.error_count, parse_ms);
            if (pr.first_error.msg) {
                char msg[256];
                snprintf(msg, sizeof(msg), "%u:%u: error: %s",
                         pr.first_error.loc.line, pr.first_error.loc.col, pr.first_error.msg);
                json_print_escaped(stdout, msg);
            }
            printf("]}\n");
        } else {
            fprintf(stderr, "%u:%u: error: %s\n",
                    pr.first_error.loc.line, pr.first_error.loc.col,
                    pr.first_error.msg ? pr.first_error.msg : "parse error");
        }
        arena_free(&arena);
        free(src);
        return 2;
    }

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.sdk = sdk;
    opts.print_diags = !json;
    opts.diag_stream = stderr;
    opts.check_missing_return = true;
    if (rmod) {
        opts.mods = &rmod;
        opts.mod_count = 1;
    }

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    bool ok = tc_check_file(ctx, sf, &res);

    if (json) {
        printf("{\"ok\":%s,\"parse_ok\":true,\"errors\":%u,\"warnings\":%u,"
               "\"tvars\":%u,\"constraints\":%u,\"resolved\":%u,"
               "\"overloads\":%u,\"dots\":%u,\"parse_ms\":%.4f,\"tc_ms\":%.4f,\"diags\":[",
               ok ? "true" : "false",
               res.error_count, res.warning_count,
               res.tvar_count, res.constraint_count, res.resolved_expr_count,
               res.overload_resolutions, res.dot_resolutions,
               parse_ms, res.elapsed_ms);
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

    tc_destroy(ctx);
    arena_free(&arena);
    free(src);
    return ok ? 0 : 1;
}

static int g_fails = 0;

static void check_inferred_expr(const char *label, const char *code, const SdkSwift *sdk,
                                const char *expected_var, const char *expected_type,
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
    opts.check_missing_return = true;

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    bool ok = tc_check_file(ctx, sf, &res);

    if (ok != expect_ok) {
        fprintf(stderr, "[FAIL] %s: expected ok=%d got ok=%d (errors=%u)\n",
                label, (int)expect_ok, (int)ok, res.error_count);
        tc_print_diags(ctx, stderr);
        g_fails++;
    } else if (expect_ok && expected_var && expected_type) {
        /* Find top-level let/var init expression and check tc_expr_type */
        const AstExpr *init_expr = NULL;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            const AstDecl *d = sf->decls[i];
            if (!d || (d->kind != DECL_LET && d->kind != DECL_VAR)) continue;
            for (uint32_t b = 0; b < d->as.var_decl.binding_count; b++) {
                const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
                if (pb->pattern && pb->pattern->kind == PAT_IDENT &&
                    sv_eq_cstr(pb->pattern->as.ident.name, expected_var)) {
                    init_expr = pb->init;
                }
            }
        }
        TcType *ty = init_expr ? tc_expr_type(ctx, init_expr) : NULL;
        char buf[128] = "<null>";
        if (ty) tc_format_type(ctx, ty, buf, sizeof(buf));
        if (strcmp(buf, expected_type) != 0) {
            fprintf(stderr, "[FAIL] %s: %s inferred '%s', expected '%s'\n",
                    label, expected_var, buf, expected_type);
            g_fails++;
        } else {
            printf("[PASS] %-30s %s: %-18s (%.3f ms)\n", label, expected_var, buf, res.elapsed_ms);
        }
    } else {
        printf("[PASS] %-30s ok=%d errors=%u (%.3f ms)\n", label, (int)ok, res.error_count, res.elapsed_ms);
    }

    tc_destroy(ctx);
    arena_free(&arena);
}

static int run_selftest(const SdkSwift *sdk) {
    printf("=== Wave-6B C11 Type Checker Selftest ===\n");

    check_inferred_expr("generic_identity_int",
        "func identity<T>(_ x: T) -> T { return x }\nlet v = identity(42)\n",
        sdk, "v", "Int", true);

    check_inferred_expr("generic_identity_str",
        "func identity<T>(_ x: T) -> T { return x }\nlet v = identity(\"hello\")\n",
        sdk, "v", "String", true);

    check_inferred_expr("array_map_shorthand",
        "let arr = [1, 2, 3]\nlet v = arr.map { $0 + 1 }\n",
        sdk, "v", "[Int]", true);

    check_inferred_expr("array_map_to_string",
        "let arr = [1, 2, 3]\nlet v = arr.map { String($0) }\n",
        sdk, "v", "[String]", true);

    check_inferred_expr("array_filter_shorthand",
        "let arr = [1, 2, 3]\nlet v = arr.filter { $0 > 0 }\n",
        sdk, "v", "[Int]", true);

    check_inferred_expr("array_compactMap",
        "let raw = [\"1\", \"x\", \"3\"]\nlet v = raw.compactMap { Int($0) }\n",
        sdk, "v", "[Int]", true);

    check_inferred_expr("array_reduce_int",
        "let arr = [1, 2, 3, 4]\nlet v = arr.reduce(0) { $0 + $1 }\n",
        sdk, "v", "Int", true);

    check_inferred_expr("generic_struct_init",
        "struct Box<T> { let value: T }\nlet v = Box(value: 3.14)\n",
        sdk, "v", "Box<Double>", true);

    check_inferred_expr("overload_int_vs_string",
        "func pick(_ x: Int) -> Bool { return true }\n"
        "func pick(_ x: String) -> Double { return 1.0 }\n"
        "let v = pick(\"hi\")\n",
        sdk, "v", "Double", true);

    check_inferred_expr("dot_syntax_enum",
        "enum Mode { case alpha, beta(Int) }\nlet v: Mode = .alpha\n",
        sdk, "v", "Mode", true);

    check_inferred_expr("dot_syntax_optional_some",
        "let v: Int? = .some(7)\n",
        sdk, "v", "Int?", true);

    check_inferred_expr("optional_chain_prop",
        "let s: String? = \"abc\"\nlet v = s?.count\n",
        sdk, "v", "Int?", true);

    check_inferred_expr("nil_coalesce",
        "let s: String? = nil\nlet v = s ?? \"fallback\"\n",
        sdk, "v", "String", true);

    check_inferred_expr("dict_subscript_opt",
        "let d = [\"a\": 1, \"b\": 2]\nlet v = d[\"a\"]\n",
        sdk, "v", "Int?", true);

    check_inferred_expr("tuple_field_access",
        "let p = (x: 10, y: 20.5)\nlet v = p.y\n",
        sdk, "v", "Double", true);

    check_inferred_expr("reject_let_mutation",
        "let x = 1\nx = 2\n",
        sdk, NULL, NULL, false);

    check_inferred_expr("reject_bad_closure_arg",
        "let arr = [1, 2, 3]\nlet v = arr.map { $0 + \"bad\" }\n",
        sdk, NULL, NULL, false);

    check_inferred_expr("reject_missing_return",
        "func f(_ x: Int) -> Int { let y = x + 1 }\n",
        sdk, NULL, NULL, false);

    /* RMOD1 import test */
    {
        const char *rmod_path = "/tmp/wave6b_selftest.rmod";
        RModFieldSpec fields[2] = {
            { "x", "Int", 0, 8, 8, true },
            { "y", "Double", 8, 8, 8, false },
        };
        RModStructSpec st = {
            .name = "GeoPoint", .size = 16, .align = 8, .stride = 16,
            .fields = fields, .field_count = 2,
        };
        RModParamSpec fps[1] = {
            { "_", "p", "GeoPoint", 0 },
        };
        RModFuncSpec fn = {
            .name = "measure", .return_type = "Double",
            .params = fps, .param_count = 1,
        };
        RModSpec spec = {
            .module_name = "GeomLib",
            .platform = "macos", .minos = "15.0",
            .structs = &st, .struct_count = 1,
            .funcs = &fn, .func_count = 1,
        };
        if (rmod_write(rmod_path, &spec) != 0) {
            fprintf(stderr, "[FAIL] rmod_write failed\n");
            g_fails++;
        } else {
            RMod *rm = rmod_open(rmod_path);
            if (!rm) {
                fprintf(stderr, "[FAIL] rmod_open failed\n");
                g_fails++;
            } else {
                const char *code = "import GeomLib\nlet p = GeoPoint(x: 1, y: 2.5)\nlet v = measure(p)\n";
                Arena arena;
                arena_init(&arena, 32768u);
                ParseResult pr;
                SourceFile *sf = parse_source_file(&arena, code, (uint32_t)strlen(code), &pr);
                TcOptions opts = { .mods = (const RMod *const *)&rm, .mod_count = 1, .check_missing_return = true };
                TcContext *ctx = tc_create(&opts);
                TcResult res;
                bool ok = sf && pr.ok && tc_check_file(ctx, sf, &res);
                if (!ok) {
                    fprintf(stderr, "[FAIL] rmod_import_valid\n");
                    tc_print_diags(ctx, stderr);
                    g_fails++;
                } else {
                    printf("[PASS] %-30s ok=1 errors=0 (%.3f ms)\n", "rmod_import_valid", res.elapsed_ms);
                }
                tc_destroy(ctx);
                arena_free(&arena);

                /* Invalid call against imported RMOD1 */
                const char *bad_code = "import GeomLib\nlet v = measure(42)\n";
                arena_init(&arena, 32768u);
                sf = parse_source_file(&arena, bad_code, (uint32_t)strlen(bad_code), &pr);
                ctx = tc_create(&opts);
                bool bad_ok = sf && pr.ok && tc_check_file(ctx, sf, &res);
                if (bad_ok) {
                    fprintf(stderr, "[FAIL] rmod_import_reject_bad_arg unexpectedly accepted\n");
                    g_fails++;
                } else {
                    printf("[PASS] %-30s ok=0 errors=%u (%.3f ms)\n", "rmod_import_reject_bad_arg", res.error_count, res.elapsed_ms);
                }
                tc_destroy(ctx);
                arena_free(&arena);
                rmod_close(rm);
            }
            unlink(rmod_path);
        }
    }

    if (sdk) {
        check_inferred_expr("sdk_swiftui_color_blue",
            "import SwiftUI\nlet v: Color = .blue\n",
            sdk, "v", "Color", true);
        check_inferred_expr("sdk_swiftui_align_center",
            "import SwiftUI\nlet v: Alignment = .center\n",
            sdk, "v", "Alignment", true);
        check_inferred_expr("sdk_swiftui_font_system",
            "import SwiftUI\nlet v: Font = .system(size: 16)\n",
            sdk, "v", "Font", true);
        check_inferred_expr("sdk_swiftui_color_bad",
            "import SwiftUI\nlet v: Color = .notARealColorXYZ\n",
            sdk, NULL, NULL, false);
    }

    printf("=== Selftest finished: %d failure(s) ===\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *sdk_path = NULL;
    const char *rmod_path = NULL;
    const char *check_path = NULL;
    bool selftest = false;
    bool json = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sdk") == 0 && i + 1 < argc) sdk_path = argv[++i];
        else if (strcmp(argv[i], "--rmod") == 0 && i + 1 < argc) rmod_path = argv[++i];
        else if (strcmp(argv[i], "--check") == 0 && i + 1 < argc) check_path = argv[++i];
        else if (strcmp(argv[i], "--selftest") == 0) selftest = true;
        else if (strcmp(argv[i], "--json") == 0) json = true;
        else {
            fprintf(stderr, "Usage: %s [--sdk path] [--rmod path] [--json] (--selftest | --check file.swift)\n", argv[0]);
            return 2;
        }
    }

    SdkSwift *sdk = sdk_path ? sdk_open(sdk_path) : NULL;
    if (sdk_path && !sdk) {
        fprintf(stderr, "error: failed to open SDK '%s'\n", sdk_path);
        return 2;
    }
    RMod *rmod = rmod_path ? rmod_open(rmod_path) : NULL;
    if (rmod_path && !rmod) {
        fprintf(stderr, "error: failed to open RMOD '%s'\n", rmod_path);
        if (sdk) sdk_close(sdk);
        return 2;
    }

    int rc = 0;
    if (selftest) {
        rc = run_selftest(sdk);
    } else if (check_path) {
        rc = run_check_file(check_path, sdk, rmod, json);
    } else {
        rc = run_selftest(sdk);
    }

    if (rmod) rmod_close(rmod);
    if (sdk) sdk_close(sdk);
    return rc;
}
