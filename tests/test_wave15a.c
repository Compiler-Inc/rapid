/*
 * test_wave15a.c — End-to-end verification for Wave-15A:
 *   1. Dictionary<K, V> (literal, count, isEmpty, subscript get/set/nil, for-in)
 *   2. Set<T> (literal, count, isEmpty, contains, insert, remove, for-in)
 *   3. Result<T, E> (success/failure, switch stmt/expr, throwing .get())
 *   4. Indirect >32B struct return & parameter ABI
 *   5. AnyObject reference type & casting
 *   6. for-in ... where (range & array)
 *   7. Subscript & field assignment targets
 *   8. ~Copyable value-type deinit emission & scope-exit call
 *   9. RMOD2 class + protocol export/import round-trip
 */
#include "../src/sema.h"
#include "../sdk/rapidmod.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static const char *find_rapid_ld(void) {
    const char *env_ld = getenv("RAPID_LD");
    static const char *cands[4];
    size_t n = 0;
    if (env_ld && env_ld[0]) cands[n++] = env_ld;
    cands[n++] = "linker/rapid-ld";
    cands[n++] = "../rapid-ld/rapid-ld";
    cands[n] = NULL;
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], X_OK) == 0) return cands[i];
    }
    return NULL;
}

static const char *find_symmap(void) {
    const char *env_map = getenv("RAPID_MACOS_SYMMAP");
    static const char *cands[3];
    size_t n = 0;
    if (env_map && env_map[0]) cands[n++] = env_map;
    cands[n++] = "linker/macos_symmap.bin";
    cands[n] = NULL;
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], R_OK) == 0) return cands[i];
    }
    return NULL;
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = 0;
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static void check_e2e(const char *name, const char *swift_src, const char *expected_out, bool compare_swiftc) {
    char sw_path[128], obj_path[128], exe_path[128], ref_exe[128], cmd[1024];
    snprintf(sw_path, sizeof(sw_path), "/tmp/w15a_%s.swift", name);
    snprintf(obj_path, sizeof(obj_path), "/tmp/w15a_%s.o", name);
    snprintf(exe_path, sizeof(exe_path), "/tmp/w15a_%s", name);
    snprintf(ref_exe, sizeof(ref_exe), "/tmp/w15a_%s_ref", name);
    unlink(obj_path);
    unlink(exe_path);
    unlink(ref_exe);
    write_text(sw_path, swift_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W15ATest";
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = true;

    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    char reason[256] = {0};
    if (ok) ok = sema_emit_file(&ctx, 0, obj_path, reason, sizeof(reason));
    sema_free(&ctx);

    if (!ok) {
        printf("[FAIL] %s: compile failed: %s\n", name, reason);
        g_fail++;
        return;
    }

    const char *rld = find_rapid_ld();
    const char *symmap = find_symmap();
    assert(rld && symmap);

    char link_out[2048];
    snprintf(cmd, sizeof(cmd), "%s --platform macos --symmap %s -o %s %s 2>&1",
             rld, symmap, exe_path, obj_path);
    int lrc = run_cmd_capture(cmd, link_out, sizeof(link_out));
    const char *linker_used = "rapid-ld";
    if (lrc != 0) {
        char sdk_path[256] = {0};
        run_cmd_capture("xcrun --sdk macosx --show-sdk-path", sdk_path, sizeof(sdk_path));
        size_t sl = strlen(sdk_path);
        while (sl > 0 && (sdk_path[sl - 1] == '\n' || sdk_path[sl - 1] == '\r')) sdk_path[--sl] = '\0';
        char cl_out[2048];
        snprintf(cmd, sizeof(cmd),
                 "clang -arch arm64 -isysroot %s -L %s/usr/lib/swift -Wl,-rpath,/usr/lib/swift "
                 "-framework Foundation -framework CoreGraphics %s -lswiftCore -lswiftSwiftOnoneSupport "
                 "-lswift_Concurrency -o %s 2>&1",
                 sdk_path, sdk_path, obj_path, exe_path);
        int crc = run_cmd_capture(cmd, cl_out, sizeof(cl_out));
        if (crc != 0) {
            printf("[FAIL] %s: link failed (rapid-ld: %s | clang: %s)\n", name, link_out, cl_out);
            g_fail++;
            return;
        }
        linker_used = "clang";
    }

    char run_out[4096];
    snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", exe_path);
    int rrc = run_cmd_capture(cmd, run_out, sizeof(run_out));
    if (rrc != 0) {
        printf("[FAIL] %s: run failed (rc=%d): %s\n", name, rrc, run_out);
        g_fail++;
        return;
    }

    if (expected_out && strcmp(run_out, expected_out) != 0) {
        printf("[FAIL] %s: stdout mismatch\n  expected: %s\n  got:      %s\n",
               name, expected_out, run_out);
        g_fail++;
        return;
    }

    if (compare_swiftc) {
        char sc_out[1024];
        snprintf(cmd, sizeof(cmd), "swiftc -o %s %s 2>&1", ref_exe, sw_path);
        int src = run_cmd_capture(cmd, sc_out, sizeof(sc_out));
        if (src != 0) {
            printf("[FAIL] %s: swiftc failed: %s\n", name, sc_out);
            g_fail++;
            return;
        }
        char ref_out[4096];
        snprintf(cmd, sizeof(cmd), "timeout 5 %s 2>&1", ref_exe);
        int rfrc = run_cmd_capture(cmd, ref_out, sizeof(ref_out));
        if (rfrc != 0 || strcmp(run_out, ref_out) != 0) {
            printf("[FAIL] %s: swiftc diff\n  swiftc (rc=%d): %s\n  rapidc (rc=%d): %s\n",
                   name, rfrc, ref_out, rrc, run_out);
            g_fail++;
            return;
        }
    }

    printf("[PASS] %s (link=%s)\n", name, linker_used);
    g_pass++;
    unlink(sw_path);
    unlink(obj_path);
    unlink(exe_path);
    unlink(ref_exe);
}

static void check_rmod2_roundtrip(void) {
    const char *base_sw = "/tmp/w15a_mod_base.swift";
    const char *rmod_path = "/tmp/w15a_mod_base.rapidmod";
    const char *app_sw = "/tmp/w15a_mod_app.swift";
    unlink(base_sw); unlink(rmod_path); unlink(app_sw);

    write_text(base_sw,
        "public protocol Drawable {\n"
        "    func area() -> Int\n"
        "}\n"
        "public class Shape {\n"
        "    public var x: Int\n"
        "    public var y: Int\n"
        "    public init(x: Int, y: Int) {\n"
        "        self.x = x\n"
        "        self.y = y\n"
        "    }\n"
        "    public func sum() -> Int {\n"
        "        return self.x + self.y\n"
        "    }\n"
        "}\n"
    );

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "BaseMod";
    opts.target = SEMA_TARGET_MACOS;
    opts.emit_rapidmod_path = rmod_path;

    SemaContext ctx1;
    sema_init(&ctx1, &opts);
    const char *in1[1] = { base_sw };
    bool ok = sema_load_inputs(&ctx1, in1, 1) && sema_resolve(&ctx1);
    sema_free(&ctx1);
    if (!ok) {
        printf("[FAIL] rmod2_roundtrip: write failed\n");
        g_fail++;
        return;
    }

    RMod *rm = rmod_open(rmod_path);
    if (!rm || !rmod_has_v2(rm)) {
        printf("[FAIL] rmod2_roundtrip: not RMOD2\n");
        if (rm) rmod_close(rm);
        g_fail++;
        return;
    }
    const RMod2Class *rc = rmod_find_class(rm, "Shape");
    const RMod2Protocol *rp = rmod_find_protocol(rm, "Drawable");
    if (!rc || rc->field_count != 2 || rc->vtable_count < 1 || !rp || rp->req_count < 1) {
        printf("[FAIL] rmod2_roundtrip: missing class/proto metadata (rc=%p rp=%p)\n",
               (const void *)rc, (const void *)rp);
        rmod_close(rm);
        g_fail++;
        return;
    }
    rmod_close(rm);

    write_text(app_sw,
        "import BaseMod\n"
        "public class Box: Shape {\n"
        "    public var w: Int\n"
        "    public init(x: Int, y: Int, w: Int) {\n"
        "        self.w = w\n"
        "        super.init(x: x, y: y)\n"
        "    }\n"
        "    public func total() -> Int {\n"
        "        return self.x + self.y + self.w\n"
        "    }\n"
        "}\n"
    );

    const char *imports[1] = { rmod_path };
    SemaOptions opts2;
    memset(&opts2, 0, sizeof(opts2));
    opts2.module_name = "AppMod";
    opts2.target = SEMA_TARGET_MACOS;
    opts2.import_rapidmods = imports;
    opts2.import_count = 1;

    SemaContext ctx2;
    sema_init(&ctx2, &opts2);
    const char *in2[1] = { app_sw };
    ok = sema_load_inputs(&ctx2, in2, 1) && sema_resolve(&ctx2);
    const SemaDecl *imp_shape = sema_find_decl(&ctx2, "Shape");
    const SemaDecl *imp_draw = sema_find_decl(&ctx2, "Drawable");
    const SemaDecl *box_decl = sema_find_decl(&ctx2, "Box");
    bool roundtrip_ok = ok && imp_shape && imp_shape->kind == SEMA_DECL_CLASS &&
                        imp_shape->is_imported && imp_shape->field_count == 2 &&
                        imp_draw && imp_draw->is_protocol && imp_draw->is_imported &&
                        box_decl && box_decl->kind == SEMA_DECL_CLASS &&
                        box_decl->super_name && strcmp(box_decl->super_name, "Shape") == 0;
    sema_free(&ctx2);

    unlink(base_sw); unlink(rmod_path); unlink(app_sw);
    if (!roundtrip_ok) {
        printf("[FAIL] rmod2_roundtrip: import resolution failed\n");
        g_fail++;
        return;
    }
    printf("[PASS] rmod2_roundtrip\n");
    g_pass++;
}

int main(void) {
    check_e2e("dict_ops",
        "var d: [String: Int] = [\"a\": 1, \"b\": 2]\n"
        "print(d.count)\n"
        "print(d.isEmpty)\n"
        "print(d[\"a\"] ?? -1)\n"
        "d[\"c\"] = 3\n"
        "d[\"a\"] = 10\n"
        "print(d.count)\n"
        "print(d[\"a\"] ?? -1)\n"
        "d[\"b\"] = nil\n"
        "print(d.count)\n"
        "print(d[\"b\"] ?? -1)\n"
        "var sum = 0\n"
        "for (_, v) in d {\n"
        "    sum += v\n"
        "}\n"
        "print(sum)\n",
        "2\nfalse\n1\n3\n10\n2\n-1\n13\n",
        true);

    check_e2e("set_ops",
        "var s: Set<Int> = Set([1, 2, 3, 2])\n"
        "print(s.count)\n"
        "print(s.isEmpty)\n"
        "print(s.contains(2))\n"
        "print(s.contains(9))\n"
        "s.insert(9)\n"
        "print(s.contains(9))\n"
        "s.remove(1)\n"
        "print(s.count)\n"
        "var sum = 0\n"
        "for x in s {\n"
        "    sum += x\n"
        "}\n"
        "print(sum)\n",
        "3\nfalse\ntrue\nfalse\ntrue\n3\n14\n",
        true);

    check_e2e("result_ops",
        "enum MyErr: Error { case bad }\n"
        "let okRes: Result<Int, MyErr> = .success(42)\n"
        "let errRes: Result<Int, MyErr> = .failure(.bad)\n"
        "switch okRes {\n"
        "case .success(let v): print(v)\n"
        "case .failure(_): print(-1)\n"
        "}\n"
        "switch errRes {\n"
        "case .success(let v): print(v)\n"
        "case .failure(_): print(-1)\n"
        "}\n"
        "func unwrap(_ r: Result<Int, MyErr>) throws -> Int {\n"
        "    return try r.get()\n"
        "}\n"
        "let x = switch okRes {\n"
        "case .success(let v): v + 1\n"
        "case .failure(_): 0\n"
        "}\n"
        "print(x)\n",
        "42\n-1\n43\n",
        true);

    check_e2e("indirect_big_struct",
        "struct Big {\n"
        "    var a: Int\n"
        "    var b: Int\n"
        "    var c: Int\n"
        "    var d: Int\n"
        "    var e: Int\n"
        "}\n"
        "func makeBig(_ k: Int) -> Big {\n"
        "    return Big(a: k, b: k + 1, c: k + 2, d: k + 3, e: k + 4)\n"
        "}\n"
        "func sumBig(_ x: Big) -> Int {\n"
        "    return x.a + x.b + x.c + x.d + x.e\n"
        "}\n"
        "let b = makeBig(10)\n"
        "print(sumBig(b))\n",
        "60\n",
        true);

    check_e2e("anyobject_cast",
        "class Node {\n"
        "    var val: Int\n"
        "    init(val: Int) { self.val = val }\n"
        "}\n"
        "let n = Node(val: 77)\n"
        "let obj: AnyObject = n as AnyObject\n"
        "let back = obj as? Node\n"
        "print(back != nil)\n",
        "true\n",
        false);

    check_e2e("for_in_where",
        "var rsum = 0\n"
        "for i in 1...10 where i % 2 == 0 {\n"
        "    rsum += i\n"
        "}\n"
        "print(rsum)\n"
        "let arr = [1, 2, 3, 4, 5]\n"
        "var asum = 0\n"
        "for x in arr where x > 2 {\n"
        "    asum += x\n"
        "}\n"
        "print(asum)\n",
        "30\n12\n",
        true);

    check_e2e("assign_targets",
        "var arr = [10, 20, 30]\n"
        "arr[1] = 99\n"
        "print(arr[1])\n"
        "struct Pt { var x: Int; var y: Int }\n"
        "var p = Pt(x: 1, y: 2)\n"
        "p.x = 7\n"
        "print(p.x + p.y)\n"
        "class Box { var v: Int; init(v: Int) { self.v = v } }\n"
        "var b = Box(v: 3)\n"
        "b.v = 11\n"
        "print(b.v)\n",
        "99\n9\n11\n",
        true);

    check_e2e("noncopyable_deinit",
        "struct Token: ~Copyable {\n"
        "    var id: Int\n"
        "    deinit { print(\"bye\") }\n"
        "}\n"
        "func scope() {\n"
        "    let t = Token(id: 1)\n"
        "    print(t.id)\n"
        "}\n"
        "scope()\n",
        "1\nbye\n",
        true);

    check_rmod2_roundtrip();

    printf("\n=== test_wave15a: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
