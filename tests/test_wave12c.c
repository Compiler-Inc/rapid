#define _POSIX_C_SOURCE 200809L

#include "../sdk/rapidmod.h"
#include "../sdk/sdk_swift.h"
#include "../sdk/sdk_swift_v2.h"
#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/parser.h"
#include "../src/typecheck.h"

#include <sys/stat.h>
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

static bool check_snippet_with_rmods(const char *src, const RMod *const *mods, uint32_t mod_count,
                                     bool expect_ok, const char *label, const char *expect_substr) {
    Arena arena;
    arena_init(&arena, 65536u);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pr);
    if (!sf || !pr.ok) {
        fprintf(stderr, "FAIL [%s]: parse error: %s\n",
                label, pr.first_error.msg ? pr.first_error.msg : "unknown");
        arena_free(&arena);
        return false;
    }

    TcOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.mods = mods;
    opts.mod_count = mod_count;
    opts.check_missing_return = true;

    TcContext *ctx = tc_create(&opts);
    TcResult res;
    bool ok = tc_check_file(ctx, sf, &res);

    bool pass = (ok == expect_ok);
    if (pass && !expect_ok && expect_substr) {
        bool found = false;
        for (uint32_t i = 0; i < tc_diag_count(ctx); i++) {
            const TcDiag *d = tc_diag_at(ctx, i);
            if (d && d->msg && strstr(d->msg, expect_substr)) { found = true; break; }
        }
        if (!found) pass = false;
    }
    if (!pass) {
        fprintf(stderr, "FAIL [%s]: expected ok=%d got ok=%d (errors=%u)\n",
                label, expect_ok ? 1 : 0, ok ? 1 : 0, res.error_count);
        tc_print_diags(ctx, stderr);
    }
    tc_destroy(ctx);
    arena_free(&arena);
    return pass;
}

static bool check_snippet_reverse_rmods(const char *src, const RMod *a, const RMod *b,
                                        bool expect_ok, const char *label) {
    Arena arena;
    arena_init(&arena, 65536u);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pr);
    if (!sf || !pr.ok) {
        fprintf(stderr, "FAIL [%s]: parse error\n", label);
        arena_free(&arena);
        return false;
    }
    TcContext *ctx = tc_create(NULL);
    /* Reverse order + diamond duplicate! */
    tc_add_rmod(ctx, b);
    tc_add_rmod(ctx, a);
    tc_add_rmod(ctx, a);
    tc_add_rmod(ctx, b);
    TcResult res;
    bool ok = tc_check_file(ctx, sf, &res);
    bool pass = (ok == expect_ok);
    if (!pass) {
        fprintf(stderr, "FAIL [%s]: expected ok=%d got ok=%d (errors=%u)\n",
                label, expect_ok ? 1 : 0, ok ? 1 : 0, res.error_count);
        tc_print_diags(ctx, stderr);
    }
    tc_destroy(ctx);
    arena_free(&arena);
    return pass;
}

static int run_rmod_suite(void) {
    char dir[256];
    snprintf(dir, sizeof(dir), "/tmp/wave12c_rmod_%ld", (long)getpid());
    mkdir(dir, 0700);
    char path_a[512], path_b[512];
    snprintf(path_a, sizeof(path_a), "%s/ModA.rapidmod", dir);
    snprintf(path_b, sizeof(path_b), "%s/ModB.rapidmod", dir);

    /* ModA: Item (Equatable, Hashable, Codable), PlainA (no conformances), Status (enum), Mode (Int, CaseIterable), ErrA (Error) */
    RModFieldSpec item_fields[] = {
        { "id", "Int", 0, 8, 8, true },
        { "name", "String", 8, 16, 8, true },
        { "price", "Double", 24, 8, 8, false },
    };
    RModFieldSpec plain_fields[] = {
        { "raw", "Int", 0, 8, 8, true },
    };
    RModStructSpec a_structs[] = {
        { "Item", 32, 8, 32, 0, 0, "", "", "", "Equatable, Hashable, Codable", item_fields, 3 },
        { "PlainA", 8, 8, 8, 0, 0, "", "", "", "", plain_fields, 1 },
    };
    RModEnumCaseSpec status_cases[] = {
        { "active", "", "", 0, false, 0 },
        { "pending", "", "", 1, false, 0 },
        { "archived", "", "", 2, false, 0 },
    };
    RModEnumCaseSpec mode_cases[] = {
        { "auto", "", "0", 0, false, 0 },
        { "manual", "", "1", 1, false, 0 },
    };
    RModEnumCaseSpec err_cases[] = {
        { "notFound", "String", "", 0, true, 16 },
        { "offline", "", "", 1, false, 0 },
    };
    RModEnumSpec a_enums[] = {
        { "Status", "", 1, 1, 1, 253, RMOD_TAG_NO_PAYLOAD, 0, 1, 0, 3, 0, "", "", "", "", status_cases, 3 },
        { "Mode", "Int", 8, 8, 8, 0, RMOD_TAG_NO_PAYLOAD, 0, 8, 0, 2, RMOD_ENUM_FLAG_HAS_RAW_TYPE, "", "", "", "CaseIterable", mode_cases, 2 },
        { "ErrA", "", 16, 8, 16, 0, RMOD_TAG_SINGLE_PYLD, 0, 1, 1, 1, 0, "", "", "", "Error", err_cases, 2 },
    };
    RModSpec spec_a;
    memset(&spec_a, 0, sizeof(spec_a));
    spec_a.module_name = "ModA";
    spec_a.platform = "arm64-apple-ios";
    spec_a.minos = "17.0";
    spec_a.structs = a_structs;
    spec_a.struct_count = 2;
    spec_a.enums = a_enums;
    spec_a.enum_count = 3;

    /* ModB imports ModA: Order references ModA.Item, ModA.Status, ModA.Mode, ModA.ErrA transitively!
       Also adds extension method `Item.discounted(by:)` and static const `Item.empty`. */
    const char *b_imports[] = { "ModA" };
    RModFieldSpec order_fields[] = {
        { "item", "ModA.Item", 0, 32, 8, true },
        { "backup", "ModA.Item?", 32, 33, 8, true },
        { "history", "[ModA.Item]", 72, 8, 8, false },
        { "byKey", "[String: ModA.Item]", 80, 8, 8, false },
        { "status", "ModA.Status", 88, 1, 1, false },
        { "mode", "ModA.Mode", 96, 8, 8, true },
        { "tags", "Set<String>", 104, 8, 8, false },
    };
    RModStructSpec b_structs[] = {
        { "Order", 112, 8, 112, 0, 0, "", "", "", "", order_fields, 7 },
    };
    RModParamSpec disc_params[] = {
        { "by", "rate", "Double", 0 },
    };
    RModParamSpec make_params[] = {
        { "item", "item", "ModA.Item", 0 },
        { "status", "status", "ModA.Status", 0 },
    };
    RModParamSpec load_params[] = {
        { "id", "id", "Int", 0 },
    };
    RModFuncSpec b_funcs[] = {
        { "Item.discounted", "Double", "_$s4ModB4ItemE10discounted2byS2d_tF", 0, disc_params, 1 },
        { "makeOrder", "ModB.Order", "_$s4ModB9makeOrder4item6statusAA0D0V4ModA4ItemV_AI6StatusOtF", 0, make_params, 2 },
        { "fetchItem", "Result<ModA.Item, ModA.ErrA>", "_$s4ModB9fetchItem2ids6ResultOy4ModA0D0VAG4ErrAGOSi_tF", 0, load_params, 1 },
        { "Order.label", "String", "_$s4ModB5OrderV5labelSSyF", 0, NULL, 0 },
    };
    RModConstSpec b_consts[] = {
        { "Item.defaultName", "String", "unnamed", "_$s4ModB4ItemE11defaultNameSSvpZ", 0 },
        { "defaultStatus", "ModA.Status", "pending", "_$s4ModB13defaultStatus4ModA0C0OvpZ", 0 },
    };
    RModSpec spec_b;
    memset(&spec_b, 0, sizeof(spec_b));
    spec_b.module_name = "ModB";
    spec_b.platform = "arm64-apple-ios";
    spec_b.minos = "17.0";
    spec_b.imports = b_imports;
    spec_b.import_count = 1;
    spec_b.structs = b_structs;
    spec_b.struct_count = 1;
    spec_b.funcs = b_funcs;
    spec_b.func_count = 4;
    spec_b.consts = b_consts;
    spec_b.const_count = 2;

    if (rmod_write(path_a, &spec_a) != 0 || rmod_write(path_b, &spec_b) != 0) {
        fprintf(stderr, "error: rmod_write failed\n");
        return 2;
    }

    RMod *mod_a = rmod_open(path_a);
    RMod *mod_b = rmod_open(path_b);
    if (!mod_a || !mod_b) {
        fprintf(stderr, "error: rmod_open failed\n");
        if (mod_a) rmod_close(mod_a);
        if (mod_b) rmod_close(mod_b);
        return 2;
    }

    const RMod *mods_fwd[2] = { mod_a, mod_b };
    int passed = 0, total = 0;

    /* 1. Forward order: transitive types, fields, optionals, collections, Result, methods, extensions */
    const char *src_valid_full =
        "import ModB\n"
        "let it = Item(id: 1, name: \"Widget\", price: 9.5)\n"
        "let disc: Double = it.discounted(by: 0.2)\n"
        "let dn: String = Item.defaultName\n"
        "var ord: Order = makeOrder(item: it, status: .active)\n"
        "let p1: Double = ord.item.price\n"
        "let p2: Double? = ord.backup?.price\n"
        "let p3: String = ord.history[0].name\n"
        "let p4: Double? = ord.byKey[\"k\"]?.price\n"
        "let lbl: String = ord.label()\n"
        "let isAct: Bool = ord.status == .active\n"
        "let isActRev: Bool = .active == ord.status\n"
        "let notPend: Bool = ord.status != .pending\n"
        "let rawM: Int = ord.mode.rawValue\n"
        "let allModes: Int = Mode.allCases.count\n"
        "let parsedM: Mode? = Mode(rawValue: 1)\n"
        "let defSt: Status = defaultStatus\n"
        "switch ord.status {\n"
        "case .active: break\n"
        "case .pending: break\n"
        "case .archived: break\n"
        "}\n"
        "let res: Result<Item, ErrA> = fetchItem(id: 7)\n"
        "let mapped: Result<Double, ErrA> = res.map { $0.price * 2.0 }\n"
        "let flat: Result<String, ErrA> = res.flatMap { .success($0.name) }\n"
        "enum LocalErr: Error { case wrap(ErrA) }\n"
        "let remapped: Result<Item, LocalErr> = res.mapError { LocalErr.wrap($0) }\n"
        "let s1: Set<Item> = [it]\n"
        "let d1: [Item: String] = [it: \"ok\"]\n"
        "let eq: Bool = it == ord.item\n"
        "struct Wrapper: Codable { let item: Item }\n"
        "func got() throws -> Double {\n"
        "    let gotItem = try res.get()\n"
        "    return gotItem.price\n"
        "}\n";
    total++; if (check_snippet_with_rmods(src_valid_full, mods_fwd, 2, true, "rmod_fwd_full", NULL)) passed++;

    /* 2. Reverse order + diamond duplicates (ModB loaded BEFORE ModA, both added twice) */
    total++; if (check_snippet_reverse_rmods(src_valid_full, mod_a, mod_b, true, "rmod_rev_diamond")) passed++;

    /* 3. Module-qualified type names & extension in ModC on ModA type */
    const char *src_qual_ext =
        "import ModB\n"
        "extension Item {\n"
        "    func tagLine() -> String { return self.name }\n"
        "}\n"
        "let it: ModA.Item = ModA.Item(id: 2, name: \"Bolt\", price: 1.0)\n"
        "let ord: ModB.Order = makeOrder(item: it, status: .pending)\n"
        "let t: String = ord.item.tagLine()\n";
    total++; if (check_snippet_with_rmods(src_qual_ext, mods_fwd, 2, true, "rmod_qual_and_ext", NULL)) passed++;

    /* 4. Negative: invalid member on transitive struct */
    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let it = Item(id: 1, name: \"A\", price: 1.0)\n"
        "let ord = makeOrder(item: it, status: .active)\n"
        "let x = ord.item.nonexistent\n",
        mods_fwd, 2, false, "rmod_inv_field", "no member 'nonexistent'")) passed++;

    /* 5. Negative: invalid enum case in comparison & switch on transitive enum */
    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let s: Status = defaultStatus\n"
        "let bad = s == .nope\n",
        mods_fwd, 2, false, "rmod_inv_enum_eq", "no member 'nope'")) passed++;

    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let s: Status = defaultStatus\n"
        "let bad = .nope == s\n",
        mods_fwd, 2, false, "rmod_inv_enum_eq_rev", "no member 'nope'")) passed++;

    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let s: Status = defaultStatus\n"
        "switch s {\n"
        "case .nope: break\n"
        "default: break\n"
        "}\n",
        mods_fwd, 2, false, "rmod_inv_switch_case", "no member 'nope'")) passed++;

    /* 6. Negative: non-Hashable transitive struct in Set & Dictionary key */
    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let s: Set<PlainA> = []\n",
        mods_fwd, 2, false, "rmod_inv_set_nonhash", "Hashable")) passed++;

    /* 7. Negative: wrong argument type to cross-module extension method */
    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let it = Item(id: 1, name: \"A\", price: 1.0)\n"
        "let x = it.discounted(by: \"oops\")\n",
        mods_fwd, 2, false, "rmod_inv_ext_arg", "Double")) passed++;

    /* 8. Negative: PlainA does not conform to Equatable */
    total++; if (check_snippet_with_rmods(
        "import ModB\n"
        "let a = PlainA(raw: 1)\n"
        "let b = PlainA(raw: 2)\n"
        "let bad = a == b\n",
        mods_fwd, 2, false, "rmod_inv_plain_eq", "cannot be applied")) passed++;

    /* 9. Direct C query API check: tc_type_conforms_to */
    {
        TcContext *ctx = tc_create(NULL);
        tc_add_rmod(ctx, mod_b);
        tc_add_rmod(ctx, mod_a);
        const char *snippet = "let it = Item(id: 1, name: \"x\", price: 1.0)\n"
                              "let p = PlainA(raw: 1)\n"
                              "let st: Status = .active\n"
                              "let md: Mode = .auto\n";
        Arena arena;
        arena_init(&arena, 16384u);
        ParseResult pr;
        SourceFile *sf = parse_source_file(&arena, snippet, (uint32_t)strlen(snippet), &pr);
        TcResult res;
        bool ok = sf && pr.ok && tc_check_file(ctx, sf, &res);
        TcType *t_it = tc_lookup_global_type(ctx, "it");
        TcType *t_p  = tc_lookup_global_type(ctx, "p");
        TcType *t_st = tc_lookup_global_type(ctx, "st");
        TcType *t_md = tc_lookup_global_type(ctx, "md");
        bool qok = ok &&
                   tc_type_conforms_to(ctx, t_it, "Equatable") &&
                   tc_type_conforms_to(ctx, t_it, "Hashable") &&
                   tc_type_conforms_to(ctx, t_it, "Codable") &&
                   tc_type_conforms_to(ctx, t_it, "Encodable") &&
                   tc_type_conforms_to(ctx, t_it, "Decodable") &&
                   !tc_type_conforms_to(ctx, t_p, "Equatable") &&
                   !tc_type_conforms_to(ctx, t_p, "Hashable") &&
                   tc_type_conforms_to(ctx, t_st, "Equatable") &&
                   tc_type_conforms_to(ctx, t_st, "Hashable") &&
                   tc_type_conforms_to(ctx, t_md, "CaseIterable") &&
                   tc_type_conforms_to(ctx, t_md, "Equatable");
        total++;
        if (qok) passed++;
        else fprintf(stderr, "FAIL [rmod_query_api]: conformance query mismatch (ok=%d)\n", ok ? 1 : 0);
        tc_destroy(ctx);
        arena_free(&arena);
    }

    rmod_close(mod_b);
    rmod_close(mod_a);
    unlink(path_a);
    unlink(path_b);
    rmdir(dir);

    printf("RMOD_SUITE: %d/%d passed\n", passed, total);
    return (passed == total) ? 0 : 1;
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
    bool ok = tc_check_files(ctx, sfs, count, &res);

    if (json) emit_json_result(ctx, ok, &res, parse_ms);

    tc_destroy(ctx);
    for (size_t i = 0; i < count; i++) { arena_free(&arenas[i]); free(srcs[i]); }
    free(srcs); free(arenas); free(sfs);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s [--test-rmod] [--json] [--sdk path] [--sdk-v2 path] file.swift ...\n", argv[0]);
        return 2;
    }

    bool json = false;
    bool test_rmod = false;
    const char *sdk_path = NULL;
    const char *sdk_v2_path = NULL;
    const char *paths[64];
    size_t npaths = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) json = true;
        else if (strcmp(argv[i], "--test-rmod") == 0) test_rmod = true;
        else if (strcmp(argv[i], "--sdk") == 0 && i + 1 < argc) sdk_path = argv[++i];
        else if (strcmp(argv[i], "--sdk-v2") == 0 && i + 1 < argc) sdk_v2_path = argv[++i];
        else if (npaths < 64) paths[npaths++] = argv[i];
    }

    if (test_rmod) {
        return run_rmod_suite();
    }

    SdkSwift *sdk = sdk_path ? sdk_open(sdk_path) : NULL;
    SdkSwiftV2 *sdk_v2 = sdk_v2_path ? sdk_v2_open(sdk_v2_path) : NULL;
    int rc = run_check_files_cli(paths, npaths, sdk, sdk_v2, json);
    if (sdk) sdk_close(sdk);
    if (sdk_v2) sdk_v2_close(sdk_v2);
    return rc;
}
