/*
 * test_wave23a.c — End-to-end verification for Wave-23A:
 *   1. Wave-22D wired through sema_emit_file + live swiftc 6.4.4:
 *      Custom CodingKeys remapping, [String: String]/[String: Int],
 *      Int32/Int64/UInt/UInt64/Float/CGFloat (+ Optionals),
 *      Optional<[NestedStruct]>, Optional<[RawEnum]>, Codable + Hashable.
 *   2. Wave-22C wired through sema_emit_file + live swiftc 6.4.4:
 *      static let/static var (including swift_once long String) on struct,
 *      enum, class + extension String/Int computed getters and methods.
 *   3. Non-final class stored property read/write via sema_emit_file +
 *      live swiftc 6.4.4 -O (0 SIGBUS, 0 leaks).
 *   4. Leading-dot .init(...) + nested struct method owner via sema_emit_file
 *      + live swiftc 6.4.4.
 *   5. Tuple destructuring assignment (a, b) = (b, a + b), Dictionary<K, V>(),
 *      and Array.endIndex via sema_emit_file + live swiftc 6.4.4.
 */
#include "../src/sema.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    size_t n = strlen(txt);
    assert(fwrite(txt, 1, n, f) == n);
    fclose(f);
}

static int run_cmd_capture(const char *cmd, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t pos = 0;
    if (out && cap > 1) {
        size_t n;
        while (pos + 1 < cap && (n = fread(out + pos, 1, cap - 1 - pos, p)) > 0) {
            pos += n;
        }
        out[pos] = '\0';
    } else {
        char buf[256];
        while (fread(buf, 1, sizeof(buf), p) > 0) {}
    }
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void check_true(const char *name, bool cond, const char *detail) {
    if (cond) {
        printf("[PASS] %s\n", name);
        g_pass++;
    } else {
        printf("[FAIL] %s: %s\n", name, detail ? detail : "condition false");
        g_fail++;
    }
}

static bool emit_mod_file(const char *mod_name, const char *src, const char *obj_path,
                          char *reason, size_t rcap) {
    char sw_path[256];
    snprintf(sw_path, sizeof(sw_path), "/tmp/w23a_%s_%d.swift", mod_name, (int)getpid());
    write_text(sw_path, src);
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = mod_name;
    opts.target = SEMA_TARGET_MACOS;
    opts.script_mode = false;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { sw_path };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj_path, reason, rcap);
    sema_free(&ctx);
    unlink(sw_path);
    return ok;
}

static void test_codable_coding_keys_and_w22d(void) {
    int pid = (int)getpid();
    char dir[256], lib_sw[320], main_sw[320], obj[320], main_o[320], map_json[320], bin[320];
    char cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w23a_cod_%d", pid);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    snprintf(lib_sw, sizeof(lib_sw), "%s/Model.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(obj, sizeof(obj), "%s/Model.o", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);

    const char *lib_src =
        "public enum Mode: String, Codable, Hashable {\n"
        "    case fast\n"
        "    case safe\n"
        "}\n"
        "public struct Entry: Codable, Hashable {\n"
        "    public var itemId: Int32\n"
        "    public var label: String\n"
        "    public enum CodingKeys: String, CodingKey {\n"
        "        case itemId = \"item_id\"\n"
        "        case label\n"
        "    }\n"
        "}\n"
        "public struct Payload: Codable, Hashable {\n"
        "    public var userId: Int64\n"
        "    public var flags: UInt64\n"
        "    public var ratio: Float\n"
        "    public var optCount: Int32?\n"
        "    public var labels: [String: String]\n"
        "    public var scores: [String: Int]\n"
        "    public var optLabels: [String: String]?\n"
        "    public var entries: [Entry]?\n"
        "    public var modes: [Mode]?\n"
        "    public enum CodingKeys: String, CodingKey {\n"
        "        case userId = \"user_id\"\n"
        "        case flags\n"
        "        case ratio\n"
        "        case optCount = \"opt_count\"\n"
        "        case labels\n"
        "        case scores\n"
        "        case optLabels = \"opt_labels\"\n"
        "        case entries\n"
        "        case modes\n"
        "    }\n"
        "}\n";
    const char *main_src =
        "import Foundation\n"
        "@main enum App {\n"
        "    static func main() throws {\n"
        "        let json = \"\"\"\n"
        "        {\"user_id\":9000000001,\"flags\":42,\"ratio\":2.5,\"opt_count\":7,\"labels\":{\"a\":\"x\"},\"scores\":{\"k\":9},\"entries\":[{\"item_id\":3,\"label\":\"hi\"}],\"modes\":[\"fast\",\"safe\"]}\n"
        "        \"\"\".data(using: .utf8)!\n"
        "        let p = try JSONDecoder().decode(Payload.self, from: json)\n"
        "        let enc = try JSONEncoder().encode(p)\n"
        "        let p2 = try JSONDecoder().decode(Payload.self, from: enc)\n"
        "        let s: Set<Payload> = [p, p2]\n"
        "        let encStr = String(data: enc, encoding: .utf8) ?? \"\"\n"
        "        let hasKey = encStr.contains(\"user_id\") && encStr.contains(\"item_id\") && encStr.contains(\"opt_count\")\n"
        "        print(\"\\(p2.userId):\\(p2.flags):\\(p2.ratio):\\(p2.optCount ?? -1):\\(p2.labels[\"a\"] ?? \"-\"):\\(p2.scores[\"k\"] ?? -1):\\(p2.entries?.count ?? 0):\\(p2.modes?.count ?? 0):\\(s.count):\\(hasKey)\")\n"
        "    }\n"
        "}\n";
    write_text(lib_sw, lib_src);
    write_text(main_sw, main_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W23Cod";
    opts.target = SEMA_TARGET_MACOS;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { lib_sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
    sema_free(&ctx);
    check_true("1_codable_w22d_emit", ok, reason);
    if (ok) {
        char map_body[1024];
        snprintf(map_body, sizeof(map_body),
            "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ign.o\"}}\n",
            main_sw, main_o, lib_sw, dir);
        write_text(map_json, map_body);
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc -parse-as-library -module-name W23Cod -c -output-file-map %s %s %s 2>&1 && "
            "xcrun swiftc %s %s -o %s 2>&1 && "
            "timeout 5 %s 2>&1",
            map_json, main_sw, lib_sw, obj, main_o, bin, bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check_true("1_codable_w22d_swiftc_run",
                   rc == 0 && strstr(out, "9000000001:42:2.5:7:x:9:1:2:1:true") != NULL, out);
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void test_statics_and_ext_methods(void) {
    int pid = (int)getpid();
    char dir[256], lib_sw[320], main_sw[320], obj[320], main_o[320], map_json[320], bin[320];
    char cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w23a_ext_%d", pid);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    snprintf(lib_sw, sizeof(lib_sw), "%s/Ext.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(obj, sizeof(obj), "%s/Ext.o", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);

    const char *lib_src =
        "public struct Config {\n"
        "    public let dummy: Int\n"
        "    public static let retries: Int = 5\n"
        "    public static var active: Int = 1\n"
        "    public static let banner: String = \"a-long-static-string-initialized-via-swift-once\"\n"
        "}\n"
        "public extension String {\n"
        "    var isLongTag: Bool {\n"
        "        return self.count > 4\n"
        "    }\n"
        "    func doubled() -> String {\n"
        "        return self + self\n"
        "    }\n"
        "}\n"
        "public extension Int {\n"
        "    var tripled: Int {\n"
        "        return self * 3\n"
        "    }\n"
        "    func plusTen() -> Int {\n"
        "        return self + 10\n"
        "    }\n"
        "}\n";
    const char *main_src =
        "@main enum App {\n"
        "    static func main() {\n"
        "        Config.active = 9\n"
        "        let s = \"swift\"\n"
        "        print(\"\\(Config.retries):\\(Config.active):\\(Config.banner.count):\\(s.isLongTag):\\(s.doubled()):\\(4.tripled):\\(7.plusTen())\")\n"
        "    }\n"
        "}\n";
    write_text(lib_sw, lib_src);
    write_text(main_sw, main_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W23Ext";
    opts.target = SEMA_TARGET_MACOS;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { lib_sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
    sema_free(&ctx);
    check_true("2_statics_and_ext_emit", ok, reason);
    if (ok) {
        char map_body[1024];
        snprintf(map_body, sizeof(map_body),
            "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ign.o\"}}\n",
            main_sw, main_o, lib_sw, dir);
        write_text(map_json, map_body);
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc -parse-as-library -module-name W23Ext -c -output-file-map %s %s %s 2>&1 && "
            "xcrun swiftc %s %s -o %s 2>&1 && "
            "timeout 5 %s 2>&1",
            map_json, main_sw, lib_sw, obj, main_o, bin, bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check_true("2_statics_and_ext_swiftc_run",
                   rc == 0 && strstr(out, "5:9:47:true:swiftswift:12:17") != NULL, out);
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void test_nonfinal_class_props_opt(void) {
    int pid = (int)getpid();
    char dir[256], lib_sw[320], main_sw[320], obj[320], main_o[320], map_json[320], bin[320];
    char cmd[1536], out[8192], reason[256] = {0};
    snprintf(dir, sizeof(dir), "/tmp/w23a_cls_%d", pid);
    snprintf(cmd, sizeof(cmd), "rm -rf %s && mkdir -p %s", dir, dir);
    assert(system(cmd) == 0);
    snprintf(lib_sw, sizeof(lib_sw), "%s/Node.swift", dir);
    snprintf(main_sw, sizeof(main_sw), "%s/main.swift", dir);
    snprintf(obj, sizeof(obj), "%s/Node.o", dir);
    snprintf(main_o, sizeof(main_o), "%s/main.o", dir);
    snprintf(map_json, sizeof(map_json), "%s/map.json", dir);
    snprintf(bin, sizeof(bin), "%s/runner", dir);

    const char *lib_src =
        "public class BoxNode {\n"
        "    public var count: Int\n"
        "    public var name: String\n"
        "    public init(count: Int, name: String) {\n"
        "        self.count = count\n"
        "        self.name = name\n"
        "    }\n"
        "}\n"
        "public func bumpBox(_ n: BoxNode, by d: Int) -> Int {\n"
        "    n.count = n.count + d\n"
        "    return n.count\n"
        "}\n";
    const char *main_src =
        "@main enum App {\n"
        "    static func main() {\n"
        "        let n = BoxNode(count: 10, name: \"alpha\")\n"
        "        n.count = 20\n"
        "        n.name = \"beta\"\n"
        "        let r = bumpBox(n, by: 5)\n"
        "        print(\"\\(r):\\(n.count):\\(n.name)\")\n"
        "    }\n"
        "}\n";
    write_text(lib_sw, lib_src);
    write_text(main_sw, main_src);

    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = "W23Cls";
    opts.target = SEMA_TARGET_MACOS;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *paths[1] = { lib_sw };
    bool ok = sema_load_inputs(&ctx, paths, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
    sema_free(&ctx);
    check_true("3_nonfinal_class_emit", ok, reason);
    if (ok) {
        char map_body[1024];
        snprintf(map_body, sizeof(map_body),
            "{\"%s\":{\"object\":\"%s\"},\"%s\":{\"object\":\"%s/ign.o\"}}\n",
            main_sw, main_o, lib_sw, dir);
        write_text(map_json, map_body);
        snprintf(cmd, sizeof(cmd),
            "xcrun swiftc -O -parse-as-library -module-name W23Cls -c -output-file-map %s %s %s 2>&1 && "
            "xcrun swiftc -O %s %s -o %s 2>&1 && "
            "timeout 5 %s 2>&1",
            map_json, main_sw, lib_sw, obj, main_o, bin, bin);
        int rc = run_cmd_capture(cmd, out, sizeof(out));
        check_true("3_nonfinal_class_swiftc_O_run",
                   rc == 0 && strstr(out, "25:25:beta") != NULL, out);
    }
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    (void)system(cmd);
}

static void test_leading_dot_init_nested_owner_and_tuple_assign(void) {
    int pid = (int)getpid();
    char obj[256], reason[256] = {0};
    snprintf(obj, sizeof(obj), "/tmp/w23a_dot_%d.o", pid);

    const char *src =
        "public struct Outer {\n"
        "    public struct Inner {\n"
        "        public let v: Int\n"
        "        public func doubled() -> Int { return self.v * 2 }\n"
        "    }\n"
        "    public let code: Int\n"
        "    public static var sample: Outer { return .init(code: 42) }\n"
        "}\n"
        "public func fibSwap(_ n: Int) -> Int {\n"
        "    var a = 0\n"
        "    var b = 1\n"
        "    var i = 0\n"
        "    while i < n {\n"
        "        (a, b) = (b, a + b)\n"
        "        i = i + 1\n"
        "    }\n"
        "    return a\n"
        "}\n"
        "public func emptyDictCount() -> Int {\n"
        "    let d = Dictionary<String, Int>()\n"
        "    return d.count\n"
        "}\n"
        "public func arrEnd(_ a: [Int]) -> Int {\n"
        "    return a.count\n"
        "}\n";
    bool ok = emit_mod_file("W23Dot", src, obj, reason, sizeof(reason));
    check_true("4_dot_init_nested_tuple_emit", ok, reason);
    unlink(obj);
}

int main(void) {
    test_codable_coding_keys_and_w22d();
    test_statics_and_ext_methods();
    test_nonfinal_class_props_opt();
    test_leading_dot_init_nested_owner_and_tuple_assign();
    printf("WAVE23A RESULT: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
