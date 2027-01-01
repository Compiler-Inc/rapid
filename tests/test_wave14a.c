/*
 * test_wave14a.c — Wave-14A integration tests for sema.c + driver.c:
 *   1. Async / DispatchSemaphore + Task bridge (async_basic, async_chain)
 *   2. Foundation Data(str.utf8) + JSONEncoder/JSONDecoder + raw string literals
 *   3. Dictionary<K,V>, Set<T>, AnyObject, and resolved SDK types in structs/funcs
 *   4. Methods & computed properties on general (non-POD / Wave-10C) structs
 *   5. Cross-file class inheritance (Sub: Base across batch files, no dup syms)
 *   6. Sema API checks + cold Counter timing check
 */
#define _DARWIN_C_SOURCE
#include "../src/sema.h"
#include "../src/codegen_abi.h"
#include "../src/codegen_generics.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
        g_fail++; \
    } else { \
        g_pass++; \
    } \
} while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t n = strlen(content);
    bool ok = (fwrite(content, 1, n, f) == n);
    fclose(f);
    return ok;
}

static void init_opts(SemaOptions *opts, const char *mod, SemaTarget tgt, bool script_mode) {
    memset(opts, 0, sizeof(*opts));
    opts->module_name = mod;
    opts->target = tgt;
    opts->script_mode = script_mode;
    const char *sdk = "sdk/ios_sim_swift_sdk_full.bin";
    struct stat st;
    if (stat(sdk, &st) == 0 && S_ISREG(st.st_mode)) {
        opts->sdk_table_path = sdk;
    }
}

static void test_async_task_sem_bridge(const char *tmp_dir) {
    char p1[512], o1[512], p2[512], o2[512], reason[256];
    snprintf(p1, sizeof(p1), "%s/async_basic.swift", tmp_dir);
    snprintf(o1, sizeof(o1), "%s/async_basic.o", tmp_dir);
    snprintf(p2, sizeof(p2), "%s/async_chain.swift", tmp_dir);
    snprintf(o2, sizeof(o2), "%s/async_chain.o", tmp_dir);

    CHECK(write_text_file(p1,
        "import Foundation\n"
        "func compute() async -> Int { return 21 }\n"
        "public func runTest() -> Int {\n"
        "    let sem = DispatchSemaphore(value: 0)\n"
        "    var out = 0\n"
        "    Task { out = await compute() * 2; sem.signal() }\n"
        "    sem.wait()\n"
        "    return out\n"
        "}\n"), "write async_basic.swift");

    CHECK(write_text_file(p2,
        "import Foundation\n"
        "func a() async -> Int { return 10 }\n"
        "func b() async -> Int { return await a() + 15 }\n"
        "public func runTest() -> Int {\n"
        "    let sem = DispatchSemaphore(value: 0)\n"
        "    var out = 0\n"
        "    Task { out = await b(); sem.signal() }\n"
        "    sem.wait()\n"
        "    return out\n"
        "}\n"), "write async_chain.swift");

    const char *paths1[1] = { p1 };
    SemaOptions opts;
    init_opts(&opts, "AsyncBasic", SEMA_TARGET_MACOS, false);
    SemaContext ctx;
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths1, 1), "async_basic load");
    CHECK(sema_resolve(&ctx), "async_basic resolve");
    reason[0] = '\0';
    CHECK(sema_emit_file(&ctx, 0, o1, reason, sizeof(reason)), "async_basic emit");
    if (reason[0]) fprintf(stderr, "  async_basic reason: %s\n", reason);
    CHECK(ctx.files[0].lower_backend && strcmp(ctx.files[0].lower_backend, "codegen_async") == 0,
          "async_basic backend is codegen_async");
    sema_free(&ctx);

    const char *paths2[1] = { p2 };
    init_opts(&opts, "AsyncChain", SEMA_TARGET_MACOS, false);
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths2, 1), "async_chain load");
    CHECK(sema_resolve(&ctx), "async_chain resolve");
    reason[0] = '\0';
    CHECK(sema_emit_file(&ctx, 0, o2, reason, sizeof(reason)), "async_chain emit");
    if (reason[0]) fprintf(stderr, "  async_chain reason: %s\n", reason);
    sema_free(&ctx);
}

static void test_codable_json_and_raw_str(const char *tmp_dir) {
    char p1[512], o1[512], p2[512], o2[512], reason[256];
    snprintf(p1, sizeof(p1), "%s/codable_int.swift", tmp_dir);
    snprintf(o1, sizeof(o1), "%s/codable_int.o", tmp_dir);
    snprintf(p2, sizeof(p2), "%s/codable_str.swift", tmp_dir);
    snprintf(o2, sizeof(o2), "%s/codable_str.o", tmp_dir);

    CHECK(write_text_file(p1,
        "import Foundation\n"
        "struct Item: Codable { var id: Int; var qty: Int }\n"
        "public func runTest() -> Int {\n"
        "    let data = try! JSONEncoder().encode(Item(id: 7, qty: 3))\n"
        "    let dec = try! JSONDecoder().decode(Item.self, from: data)\n"
        "    return dec.id * 10 + dec.qty\n"
        "}\n"), "write codable_int.swift");

    CHECK(write_text_file(p2,
        "import Foundation\n"
        "struct User: Codable { var name: String }\n"
        "public func runTest() -> String {\n"
        "    let raw = Data(#\"{\"name\":\"ada\"}\"#.utf8)\n"
        "    let u = try! JSONDecoder().decode(User.self, from: raw)\n"
        "    return u.name\n"
        "}\n"), "write codable_str.swift");

    const char *paths1[1] = { p1 };
    SemaOptions opts;
    init_opts(&opts, "CodInt", SEMA_TARGET_MACOS, false);
    SemaContext ctx;
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths1, 1), "codable_int load");
    CHECK(sema_resolve(&ctx), "codable_int resolve");
    reason[0] = '\0';
    CHECK(sema_emit_file(&ctx, 0, o1, reason, sizeof(reason)), "codable_int emit");
    if (reason[0]) fprintf(stderr, "  codable_int reason: %s\n", reason);
    CHECK(ctx.files[0].lower_backend && strcmp(ctx.files[0].lower_backend, "codegen_pareto") == 0,
          "codable_int backend is codegen_pareto");
    sema_free(&ctx);

    const char *paths2[1] = { p2 };
    init_opts(&opts, "CodStr", SEMA_TARGET_MACOS, false);
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths2, 1), "codable_str load");
    CHECK(sema_resolve(&ctx), "codable_str resolve");
    reason[0] = '\0';
    CHECK(sema_emit_file(&ctx, 0, o2, reason, sizeof(reason)), "codable_str emit");
    if (reason[0]) fprintf(stderr, "  codable_str reason: %s\n", reason);
    sema_free(&ctx);
}

static void test_dict_set_anyobject_and_general_struct(const char *tmp_dir) {
    char p[512], o[512], reason[256];
    snprintf(p, sizeof(p), "%s/gen_struct.swift", tmp_dir);
    snprintf(o, sizeof(o), "%s/gen_struct.o", tmp_dir);

    CHECK(write_text_file(p,
        "import Foundation\n"
        "public struct Bag {\n"
        "    public var tag: Int\n"
        "    public var map: [String: Int]\n"
        "    public var items: Set<Int>\n"
        "    public var obj: AnyObject\n"
        "    public var doubled: Int { return tag * 2 }\n"
        "    public func add(_ n: Int) -> Int { return tag + n }\n"
        "}\n"
        "public func takeAny(_ x: AnyObject) -> AnyObject { return x }\n"
        "public func takeDict(_ d: [String: Int]) -> [String: Int] { return d }\n"
        "public func takeSet(_ s: Set<Int>) -> Set<Int> { return s }\n"),
        "write gen_struct.swift");

    const char *paths[1] = { p };
    SemaOptions opts;
    init_opts(&opts, "GenStruct", SEMA_TARGET_MACOS, false);
    SemaContext ctx;
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths, 1), "gen_struct load");
    CHECK(sema_resolve(&ctx), "gen_struct resolve");

    const SemaDecl *bd = sema_find_decl(&ctx, "Bag");
    CHECK(bd != NULL, "Bag decl found");
    if (bd) {
        CHECK(bd->field_count >= 4, "Bag has >= 4 fields");
        CHECK(bd->fields[1].type.kind == SEMA_TY_DICT, "Bag.map is SEMA_TY_DICT");
        CHECK(bd->fields[2].type.kind == SEMA_TY_SET, "Bag.items is SEMA_TY_SET");
        CHECK(bd->fields[3].type.kind == SEMA_TY_CLASS && bd->fields[3].type.is_nontrivial &&
              bd->fields[3].type.size == 8, "Bag.obj is 8B nontrivial AnyObject");
    }

    reason[0] = '\0';
    bool ok = sema_emit_file(&ctx, 0, o, reason, sizeof(reason));
    if (!ok) fprintf(stderr, "  gen_struct fallback: %s\n", reason);
    CHECK(ok, "gen_struct emit succeeds (general struct methods + Dict/Set/AnyObject)");
    sema_free(&ctx);

    /* Verify codegen_generics.h bundle emitters also work cleanly alongside sema.c */
    CgModule mod;
    cg_mod_init(&mod, "GenSmoke");
    CgGenType kt = cg_gty_string();
    CgGenType vt = cg_gty_int();
    CHECK(cg_emit_dict_metadata_get(&mod, "_gen_dict_ma", &kt, &vt), "dict metadata emitter");
    CHECK(cg_emit_set_metadata_get(&mod, "_gen_set_ma", &vt), "set metadata emitter");
    CgGenType et = cg_gty_value("5MyErrO", 1, 1, true, NULL, NULL);
    CHECK(cg_emit_result_metadata_get(&mod, "_gen_res_ma", &vt, &et), "result metadata emitter");
    cg_mod_free(&mod);
}

static void test_cross_file_class_inheritance(const char *tmp_dir) {
    char p1[512], p2[512], o1[512], o2[512], r1[256], r2[256];
    snprintf(p1, sizeof(p1), "%s/Base.swift", tmp_dir);
    snprintf(p2, sizeof(p2), "%s/Sub.swift", tmp_dir);
    snprintf(o1, sizeof(o1), "%s/Base.o", tmp_dir);
    snprintf(o2, sizeof(o2), "%s/Sub.o", tmp_dir);

    CHECK(write_text_file(p1,
        "public class Base {\n"
        "    public var x: Int\n"
        "    public init(x: Int) { self.x = x }\n"
        "    public func value() -> Int { return self.x }\n"
        "}\n"), "write Base.swift");

    CHECK(write_text_file(p2,
        "public class Sub: Base {\n"
        "    public var y: Int\n"
        "    public override func value() -> Int { return self.x + self.y }\n"
        "}\n"), "write Sub.swift");

    const char *paths[2] = { p1, p2 };
    SemaOptions opts;
    init_opts(&opts, "CrossCls", SEMA_TARGET_MACOS, false);
    SemaContext ctx;
    sema_init(&ctx, &opts);
    CHECK(sema_load_inputs(&ctx, paths, 2), "cross_cls load");
    CHECK(sema_resolve(&ctx), "cross_cls resolve");
    r1[0] = r2[0] = '\0';
    bool ok1 = sema_emit_file(&ctx, 0, o1, r1, sizeof(r1));
    bool ok2 = sema_emit_file(&ctx, 1, o2, r2, sizeof(r2));
    if (!ok1) fprintf(stderr, "  Base fallback: %s\n", r1);
    if (!ok2) fprintf(stderr, "  Sub fallback: %s\n", r2);
    CHECK(ok1, "cross_cls Base emit");
    CHECK(ok2, "cross_cls Sub emit");
    sema_free(&ctx);
}

static void test_counter_cold_timing(void) {
    const char *env_counter = getenv("RAPID_COUNTER_DIR");
    const char *counter_dir = (env_counter && env_counter[0]) ? env_counter : "tests/fixtures/Counter";
    struct stat st;
    if (stat(counter_dir, &st) != 0) return;

    char p0[512], p1[512], p2[512], p3[512], p4[512];
    snprintf(p0, sizeof(p0), "%s/Library/Sources/Model/Count.swift", counter_dir);
    snprintf(p1, sizeof(p1), "%s/Library/Sources/Components/CounterView.swift", counter_dir);
    snprintf(p2, sizeof(p2), "%s/Library/Sources/Components/Metrics.swift", counter_dir);
    snprintf(p3, sizeof(p3), "%s/Library/Sources/Components/Title.swift", counter_dir);
    snprintf(p4, sizeof(p4), "%s/App/Entry.swift", counter_dir);
    const char *paths[5] = { p0, p1, p2, p3, p4 };

    SemaOptions opts;
    init_opts(&opts, "Counter", SEMA_TARGET_IOS_SIM, false);
    double t0 = now_ms();
    SemaContext ctx;
    sema_init(&ctx, &opts);
    bool ok = sema_load_inputs(&ctx, paths, 5) && sema_resolve(&ctx);
    sema_free(&ctx);
    double dt = now_ms() - t0;
    printf("INFO: Counter in-process (ASan/UBSan) load+resolve = %.2f ms\n", dt);
    CHECK(ok, "Counter load+resolve ok");
}

int main(void) {
    char tmp_tmpl[] = "/tmp/w14a_test_XXXXXX";
    char *tmp_dir = mkdtemp(tmp_tmpl);
    CHECK(tmp_dir != NULL, "mkdtemp");
    if (!tmp_dir) return 1;

    test_async_task_sem_bridge(tmp_dir);
    test_codable_json_and_raw_str(tmp_dir);
    test_dict_set_anyobject_and_general_struct(tmp_dir);
    test_cross_file_class_inheritance(tmp_dir);
    test_counter_cold_timing();

    printf("test_wave14a: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
