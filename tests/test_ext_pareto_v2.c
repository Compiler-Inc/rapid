/*
 * Conformances emitted by section 9 of codegen_pareto: generic structs,
 * Error and collections.
 *
 * Each case has one Swift module and one client. The module is built twice:
 * by the Swift compiler, and by our emitters. The same client is linked with
 * both at -Onone and at -O and has to print the same. The emitted programs
 * also have to run without leaks.
 *
 * Run from the root. `--keep DIR` leaves everything in DIR.
 */
#define _DARWIN_C_SOURCE
#include "../compiler/codegen_pareto.h"
#include "../compiler/codegen_generics.h"

#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static int g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define COUNT(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))

/* ---- Child processes with a time and a memory limit ---- */

#define MEMORY_LIMIT (4ull << 30)

static uint64_t group_footprint(pid_t group) {
    pid_t pids[256];
    int bytes = proc_listpids(PROC_PGRP_ONLY, (uint32_t)group, pids, sizeof(pids));
    uint64_t sum = 0;
    for (int i = 0; i < bytes / (int)sizeof(pids[0]); i++) {
        struct rusage_info_v4 r;
        if (pids[i] > 0 && !proc_pid_rusage(pids[i], RUSAGE_INFO_V4, (rusage_info_t *)&r))
            sum += r.ri_phys_footprint;
    }
    return sum;
}

/* Returns the exit status, or -1 for a signal or a limit. */
static int spawn_limited(const char *cmd, const char *out, double seconds) {
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t files;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    char *const args[] = { "sh", "-c", (char *)(uintptr_t)cmd, NULL };
    pid_t pid;
    CHECK(!posix_spawn(&pid, "/bin/sh", &files, &attr, args, environ));
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&files);
    struct timespec t0, now;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        int status;
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        CHECK(done == 0 || errno == EINTR);
        clock_gettime(CLOCK_MONOTONIC, &now);
        double dt = (double)(now.tv_sec - t0.tv_sec) + (double)(now.tv_nsec - t0.tv_nsec) / 1e9;
        uint64_t mem = group_footprint(pid);
        if (dt > seconds || mem > MEMORY_LIMIT) {
            kill(-pid, SIGKILL);
            waitpid(pid, &status, 0);
            fprintf(stderr, "killed after %.1fs with %llu MB: %s\n", dt,
                    (unsigned long long)(mem >> 20), cmd);
            return -1;
        }
        usleep(2000);
    }
}

static char *slurp(const char *path) {
    FILE *f = fopen(path, "r");
    CHECK(f && !fseek(f, 0, SEEK_END));
    long n = ftell(f);
    rewind(f);
    char *s = malloc((size_t)n + 1);
    CHECK(s && fread(s, 1, (size_t)n, f) == (size_t)n);
    s[n] = '\0';
    fclose(f);
    return s;
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void run_ok(double seconds, const char *log, const char *cmd) {
    int rc = spawn_limited(cmd, log, seconds);
    if (rc) {
        char *s = slurp(log);
        fprintf(stderr, "status %d: %s\n%.6000s\n", rc, cmd, s);
        free(s);
        exit(1);
    }
}

/* ---- One case ---- */

typedef struct {
    const char *name;   /* module */
    const char *flags;  /* for building the module */
    const char *module; /* its Swift source */
    const char *extra;  /* rest of that source: what the emitters replace, or NULL */
    const char *bodies; /* Swift linked with the emitters' object after `module`, or NULL */
    const char *client; /* main.swift */
    void (*emit)(CgModule *mod);
} Case;

static void run_case(const Case *c) {
    char cmd[2048], path[64], ref[64], log[64];
    CHECK(mkdir(c->name, 0755) == 0 && chdir(c->name) == 0);
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, c->name);
    c->emit(mod);
    CHECK(cg_mod_write_obj(mod, "emitted.o", CG_PLAT_MACOS));
    cg_mod_free(mod);
    free(mod);

    snprintf(path, sizeof(path), "%s.swift", c->name);
    char *text = malloc(strlen(c->module) + (c->extra ? strlen(c->extra) : 0) + 1);
    CHECK(text);
    strcpy(text, c->module);
    if (c->extra) strcat(text, c->extra);
    write_file(path, text);
    free(text);
    write_file("main.swift", c->client);
#define SWIFTC "xcrun swiftc -swift-version 5 -suppress-warnings "
    snprintf(cmd, sizeof(cmd), SWIFTC "-parse-as-library %s -module-name %s -emit-module "
             "-emit-object %s -o reference.o", c->flags, c->name, path);
    run_ok(120, "module.log", cmd);
    if (c->bodies) {
        write_file("Types.swift", c->module);
        write_file("Bodies.swift", c->bodies);
        snprintf(cmd, sizeof(cmd), SWIFTC "-parse-as-library -module-name %s -emit-object -wmo "
                 "Types.swift Bodies.swift -o bodies.o", c->name);
        run_ok(120, "bodies.log", cmd);
    }
    static const char *const opts[] = { "-Onone", "-O" };
    for (unsigned o = 0; o < 2; o++) {
        snprintf(cmd, sizeof(cmd), SWIFTC "%s -I . -module-name main -emit-object main.swift "
                 "-o main%s.o && " SWIFTC "main%s.o reference.o -o reference%s && "
                 SWIFTC "main%s.o emitted.o %s -o emitted%s", opts[o], opts[o], opts[o], opts[o],
                 opts[o], c->bodies ? "bodies.o" : "", opts[o]);
        run_ok(240, "client.log", cmd);
        snprintf(ref, sizeof(ref), "reference%s.txt", opts[o]);
        snprintf(log, sizeof(log), "emitted%s.txt", opts[o]);
        snprintf(cmd, sizeof(cmd), "SWIFT_DETERMINISTIC_HASHING=1 exec ./reference%s", opts[o]);
        run_ok(10, ref, cmd);
        snprintf(cmd, sizeof(cmd), "SWIFT_DETERMINISTIC_HASHING=1 exec ./emitted%s", opts[o]);
        run_ok(10, log, cmd);
        char *want = slurp(ref), *got = slurp(log);
        if (strcmp(want, got)) {
            fprintf(stderr, "FAIL %s %s: output differs\n--- reference\n%s--- emitted\n%s",
                    c->name, opts[o], want, got);
            exit(1);
        }
        CHECK(strlen(want) > 100);
        unsigned lines = 0;
        for (const char *p = want; *p; p++) lines += *p == '\n';
        free(want);
        free(got);
        snprintf(cmd, sizeof(cmd), "leaks -quiet -atExit -- ./emitted%s", opts[o]);
        run_ok(30, "leaks.log", cmd);
        char *leak = slurp("leaks.log");
        CHECK(strstr(leak, "0 leaks for 0 total leaked bytes"));
        free(leak);
        printf("[PASS] %s %s: %u lines equal, 0 bytes leaked\n", c->name, opts[o], lines);
    }
    CHECK(chdir("..") == 0);
}

/* ---- Generic structs ---- */

static const char gen_module[] =
"public struct Box<T> { public var value: T\n"
"  public init(value: T) { self.value = value } }\n"
"extension Box: Equatable where T: Equatable {}\n"
"extension Box: Hashable where T: Hashable {}\n"
"extension Box: Codable where T: Codable {}\n"
"public struct Rec<T> {\n"
"  public var id: Int; public var name: String; public var item: T; public var list: [T]\n"
"  public var opt: T?; public var ok: Bool; public var w: Double\n"
"  public init(id: Int, name: String, item: T, list: [T], opt: T?, ok: Bool, w: Double) {\n"
"    self.id = id; self.name = name; self.item = item; self.list = list; self.opt = opt\n"
"    self.ok = ok; self.w = w }\n"
"  enum CodingKeys: String, CodingKey { case id = \"_id\", name, item, list = \"the_list\", opt, ok, w }\n"
"}\n"
"extension Rec: Equatable where T: Equatable {}\n"
"extension Rec: Hashable where T: Hashable {}\n"
"extension Rec: Codable where T: Codable {}\n"
"public struct Two<A, B> { public var first: A; public var second: B\n"
"  public init(first: A, second: B) { self.first = first; self.second = second } }\n"
"extension Two: Equatable where A: Equatable, B: Equatable {}\n"
"extension Two: Hashable where A: Hashable, B: Hashable {}\n"
"extension Two: Encodable where A: Encodable, B: Encodable {}\n"
"extension Two: Decodable where A: Decodable, B: Decodable {}\n"
"public struct Page<T: Codable>: Codable { public var items: [T]; public var total: Int\n"
"  public init(items: [T], total: Int) { self.items = items; self.total = total } }\n"
"public struct Key<T: Hashable>: Hashable { public var raw: T\n"
"  public init(raw: T) { self.raw = raw } }\n"
"extension Key: Codable where T: Codable {}\n"
"public struct Tag<T>: Hashable, Codable { public var raw: String\n"
"  public init(raw: String) { self.raw = raw } }\n"
"public struct Duo<A, B> { public var a: Int; public var b: B; public var c: B?\n"
"  public init(a: Int, b: B, c: B?) { self.a = a; self.b = b; self.c = c } }\n"
"extension Duo: Equatable where B: Equatable {}\n"
"extension Duo: Hashable where B: Hashable {}\n"
"extension Duo: Codable where B: Codable {}\n"
"public struct Eq<T: Equatable>: Equatable { public var v: T; public var n: Double\n"
"  public init(v: T, n: Double) { self.v = v; self.n = n } }\n"
"extension Eq: Hashable where T: Hashable {}\n"
"extension Eq: Encodable where T: Encodable {}\n"
"extension Eq: Decodable where T: Decodable {}\n"
"public struct HashValue<T: Hashable>: Hashable { public var into: T?\n"
"  public init(into: T?) { self.into = into } }\n"
"public struct Many<K: Hashable, V> {\n"
"  public var k: K; public var v: V?; public var d: [V]\n"
"  public init(k: K, v: V?, d: [V]) { self.k = k; self.v = v; self.d = d } }\n"
"extension Many: Equatable where V: Equatable {}\n"
"extension Many: Hashable where V: Hashable {}\n"
"extension Many: Codable where K: Codable, V: Codable {}\n";

static const char gen_client[] =
"import Foundation\n"
"import GenM\n"
"final class Node: Hashable, Codable, CustomStringConvertible {\n"
"  let n: Int; init(_ n: Int) { self.n = n }\n"
"  static func == (a: Node, b: Node) -> Bool { a.n == b.n }\n"
"  func hash(into h: inout Hasher) { h.combine(n) }\n"
"  init(from d: Decoder) throws { let c = try d.singleValueContainer(); n = try c.decode(Int.self)\n"
"    if n < 0 { throw DecodingError.dataCorruptedError(in: c, debugDescription: \"negative\") } }\n"
"  func encode(to e: Encoder) throws { var c = e.singleValueContainer(); try c.encode(n) }\n"
"  var description: String { \"Node\\(n)\" }\n"
"}\n"
"struct Plain { var x = 1 }\n"
"struct Refuses: Encodable, Equatable { func encode(to e: Encoder) throws { throw Oops.no } }\n"
"enum Oops: Error { case no }\n"
"let enc = JSONEncoder(); enc.outputFormatting = [.sortedKeys]\n"
"let dec = JSONDecoder()\n"
"func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }\n"
"func hv<T: Hashable>(_ a: T) -> String { \"\\(a.hashValue) \\(a._rawHashValue(seed: 7))\" }\n"
"func uniq<T: Hashable>(_ a: [T]) -> Int { Set(a).count }\n"
"func trip<T: Codable & Equatable>(_ v: T, _ label: String) {\n"
"  do { let d = try enc.encode(v); print(label, String(decoding: d, as: UTF8.self))\n"
"    let r = try dec.decode(T.self, from: d); print(label, r == v, eq(r, v))\n"
"    let many = try dec.decode([T].self, from: try enc.encode([v, r, v])); print(label, many == [r, v, r])\n"
"  } catch { print(label, \"error\", error) } }\n"
"func bad<T: Decodable>(_ t: T.Type, _ json: String) {\n"
"  do { _ = try dec.decode(t, from: Data(json.utf8)); print(\"decoded?\") }\n"
"  catch DecodingError.keyNotFound(let k, let c) { print(\"missing\", k.stringValue, k.intValue as Any, k, c.codingPath.map(\\.stringValue)) }\n"
"  catch DecodingError.typeMismatch(let w, let c) { print(\"mismatch\", w, c.codingPath.map(\\.stringValue)) }\n"
"  catch DecodingError.dataCorrupted(let c) { print(\"corrupt\", c.debugDescription, c.codingPath.map(\\.stringValue)) }\n"
"  catch { print(\"other\", error) } }\n"
"func main() {\n"
"  trip(Box(value: 42), \"Box<Int>\"); trip(Box(value: \"a string long enough for the heap\"), \"Box<String>\")\n"
"  trip(Box(value: Box(value: [1.5, 2])), \"Box<Box<[Double]>>\"); trip(Box(value: Node(3)), \"Box<Node>\")\n"
"  print(eq(Box(value: 1), Box(value: 2)), Box(value: \"x\") == Box(value: \"x\"), Box(value: \"x\") != Box(value: \"y\"))\n"
"  print(hv(Box(value: 5)), hv(Box(value: \"five\")), uniq([Box(value: 1), Box(value: 2), Box(value: 1)]))\n"
"  let a = Rec(id: 7, name: \"seven of the long names\", item: Node(1), list: [Node(2), Node(3)], opt: Node(4), ok: true, w: 0.5)\n"
"  var b = a; trip(a, \"Rec\"); print(a == b, hv(a) == hv(b), uniq([a, b]))\n"
"  b.opt = nil; print(a == b, uniq([a, b])); trip(b, \"Rec nil\"); b = a\n"
"  b.w = .nan; print(a == b, b == b); b.w = 0; var c = b; c.w = -0.0; print(b == c, hv(b) == hv(c)); b = a\n"
"  b.ok = false; print(a == b); b = a; b.id = 8; print(a == b); b = a; b.name = \"\"; print(a == b)\n"
"  b = a; b.list = []; print(a == b, uniq([a, b])); b = a; b.item = Node(9); print(a == b)\n"
"  print(hv(Rec(id: 1, name: \"n\", item: 2, list: [3], opt: 4, ok: true, w: 5)))\n"
"  trip(Two(first: \"one\", second: [2, 3]), \"Two\"); trip(Two(first: Node(1), second: Box(value: Node(2))), \"Two nested\")\n"
"  print(hv(Two(first: 1, second: \"b\")), Two(first: 1, second: 2) == Two(first: 1, second: 3), Two(first: 0, second: 2) == Two(first: 1, second: 2))\n"
"  print([Two(first: 1, second: \"b\"): 5][Two(first: 1, second: \"b\")] as Any)\n"
"  if let d = try? enc.encode(Page(items: [Node(1), Node(2)], total: 2)), let p = try? dec.decode(Page<Node>.self, from: d) {\n"
"    print(String(decoding: d, as: UTF8.self), p.items, p.total) }\n"
"  trip(Key(raw: \"k\"), \"Key\"); print(hv(Key(raw: 3)), uniq([Key(raw: Node(1)), Key(raw: Node(1))]))\n"
"  trip(Tag<Plain>(raw: \"tag\"), \"Tag\"); print(hv(Tag<Never>(raw: \"tag\")))\n"
"  trip(Duo<Plain, String>(a: 1, b: \"b\", c: \"c\"), \"Duo\"); trip(Duo<Plain, Node>(a: 1, b: Node(2), c: nil), \"Duo nil\")\n"
"  print(hv(Duo<Plain, Int>(a: 1, b: 2, c: 3)))\n"
"  trip(Eq(v: Node(6), n: 2.25), \"Eq\"); print(hv(Eq(v: \"q\", n: 1)), eq(Eq(v: [Plain().x], n: 1), Eq(v: [1], n: 1)))\n"
"  print(hv(HashValue(into: 1)), hv(HashValue<Int>(into: nil)), HashValue(into: Node(1)) == HashValue(into: nil))\n"
"  let m = Many(k: Node(1), v: \"v\", d: [\"d\", \"e\"]); trip(m, \"Many\"); print(hv(m) == hv(m), uniq([m, m]), m == Many(k: Node(1), v: nil, d: []))\n"
"  /* Conditional casts go through the descriptors. */\n"
"  func can(_ v: Any) -> String { \"\\(v is any Equatable) \\(v is any Hashable) \\(v is any Encodable) \\(v is any Decodable)\" }\n"
"  print(can(Box(value: Plain())), can(Box(value: 1)), can(Two(first: 1, second: Plain())), can(Two(first: 1, second: 2)))\n"
"  print(can(Duo<Plain, Int>(a: 1, b: 2, c: 3)), can(Duo<Int, Plain>(a: 1, b: Plain(), c: nil)), can(Tag<Plain>(raw: \"\")), can(Eq(v: Refuses(), n: 0)))\n"
"  print(AnyHashable(Box(value: 1)) == AnyHashable(Box(value: 1)), AnyHashable(Box(value: 1)) == AnyHashable(Box(value: \"1\")))\n"
"  /* Failures: every field that was already decoded has to be released. */\n"
"  bad(Box<Int>.self, \"{}\"); bad(Box<Int>.self, \"[]\"); bad(Box<Node>.self, \"{\\\"value\\\":-1}\")\n"
"  let full = [\"\\\"_id\\\":1\", \"\\\"name\\\":\\\"a name on the heap for sure\\\"\", \"\\\"item\\\":2\", \"\\\"the_list\\\":[3,4]\", \"\\\"opt\\\":5\", \"\\\"ok\\\":true\", \"\\\"w\\\":1.5\"]\n"
"  for i in full.indices { var f = full; f.remove(at: i); bad(Rec<Node>.self, \"{\" + f.joined(separator: \",\") + \"}\")\n"
"    f = full; f[i] = String(f[i].prefix { $0 != \":\" }) + \":[-1]\"; bad(Rec<Node>.self, \"{\" + f.joined(separator: \",\") + \"}\") }\n"
"  bad(Two<Node, Node>.self, \"{\\\"first\\\":1,\\\"second\\\":-1}\"); bad(Many<Node, Node>.self, \"{\\\"k\\\":1,\\\"v\\\":2,\\\"d\\\":[3,-1]}\")\n"
"  bad([String: Page<Node>].self, \"{\\\"p\\\":{\\\"items\\\":[1,-2],\\\"total\\\":0}}\")\n"
"  do { _ = try enc.encode(Two(first: Node(1), second: Refuses())) } catch { print(\"encode\", error) }\n"
"  do { _ = try enc.encode(Eq(v: Refuses(), n: 1)) } catch { print(\"encode\", error) }\n"
"  for m in [Mirror(reflecting: a), Mirror(reflecting: Two(first: 1, second: \"s\"))] { print(m.children.map { $0.label ?? \"-\" }) }\n"
"}\n"
"main()\n";

#define T0 CG_GENERIC_T0
#define T1 CG_GENERIC_T1

static void emit_generic(CgModule *mod) {
    static const CgpWhere eq0[] = {{0, CGP_REQ_EQUATABLE}}, hash0[] = {{0, CGP_REQ_HASHABLE}};
    static const CgpWhere cod0[] = {{0, CGP_REQ_DECODABLE}, {0, CGP_REQ_ENCODABLE}};
    static const CgpWhere dec0[] = {{0, CGP_REQ_DECODABLE}}, enc0[] = {{0, CGP_REQ_ENCODABLE}};
    static const CgpWhere eq1[] = {{1, CGP_REQ_EQUATABLE}}, hash1[] = {{1, CGP_REQ_HASHABLE}};
    static const CgpWhere cod1[] = {{1, CGP_REQ_ENCODABLE}, {1, CGP_REQ_DECODABLE}}; /* any order */
    static const CgpWhere eq2[] = {{0, CGP_REQ_EQUATABLE}, {1, CGP_REQ_EQUATABLE}};
    static const CgpWhere hash2[] = {{0, CGP_REQ_HASHABLE}, {1, CGP_REQ_HASHABLE}};
    static const CgpWhere enc2[] = {{0, CGP_REQ_ENCODABLE}, {1, CGP_REQ_ENCODABLE}};
    static const CgpWhere dec2[] = {{0, CGP_REQ_DECODABLE}, {1, CGP_REQ_DECODABLE}};
    static const CgpWhere cod2[] = {
        {0, CGP_REQ_DECODABLE}, {0, CGP_REQ_ENCODABLE}, {1, CGP_REQ_DECODABLE}, {1, CGP_REQ_ENCODABLE}};
#define W(a) { a, COUNT(a), NULL }
    static const CgGenericField box[] = {{"value", T0, true}};
    static const CgGenericField rec[] = {
        {"id", CG_GENERIC_INT, true}, {"name", CG_GENERIC_STRING, true}, {"item", T0, true},
        {"list", CG_GENERIC_ARRAY_T0, true}, {"opt", CG_GENERIC_OPTIONAL_T0, true},
        {"ok", CG_GENERIC_BOOL, true}, {"w", CG_GENERIC_DOUBLE, true}};
    static const char *const rec_keys[] = {"_id", NULL, NULL, "the_list", NULL, NULL, NULL};
    static const CgGenericField two[] = {{"first", T0, true}, {"second", T1, true}};
    static const CgGenericField page[] = {{"items", CG_GENERIC_ARRAY_T0, true}, {"total", CG_GENERIC_INT, true}};
    static const CgGenericField key[] = {{"raw", T0, true}};
    static const CgGenericField tag[] = {{"raw", CG_GENERIC_STRING, true}};
    static const CgGenericField duo[] = {{"a", CG_GENERIC_INT, true}, {"b", T1, true}, {"c", CG_GENERIC_OPTIONAL_T1, true}};
    static const CgGenericField eqf[] = {{"v", T0, true}, {"n", CG_GENERIC_DOUBLE, true}};
    static const CgGenericField hvf[] = {{"into", CG_GENERIC_OPTIONAL_T0, true}};
    static const CgGenericField many[] = {{"k", T0, true}, {"v", CG_GENERIC_OPTIONAL_T1, true}, {"d", CG_GENERIC_ARRAY_T1, true}};
    enum { E = 1, H = 2, N = 4, D = 8 };
    static const struct {
        CgpGenericStructDesc d;
        int which;
        CgpGenericConformance eq, hash, enc, dec;
    } types[] = {
        {{"Box", 1, NULL, 0, box, 1, NULL}, E|H|N|D, W(eq0), W(hash0), W(cod0), W(cod0)},
        {{"Rec", 1, NULL, 0, rec, 7, rec_keys}, E|H|N|D, W(eq0), W(hash0), W(cod0), W(cod0)},
        {{"Two", 2, NULL, 0, two, 2, NULL}, E|H|N|D, W(eq2), W(hash2), W(enc2), W(dec2)},
        {{"Page", 1, cod0, 2, page, 2, NULL}, N|D, {0}, {0}, {0}, {0}},
        {{"Key", 1, hash0, 1, key, 1, NULL}, E|H|N|D, {0}, {0}, W(cod0), W(cod0)},
        {{"Tag", 1, NULL, 0, tag, 1, NULL}, E|H|N|D, {0}, {0}, {0}, {0}},
        {{"Duo", 2, NULL, 0, duo, 3, NULL}, E|H|N|D, W(eq1), W(hash1), W(cod1), W(cod1)},
        {{"Eq", 1, eq0, 1, eqf, 2, NULL}, E|H|N|D, {0}, W(hash0), W(enc0), W(dec0)},
        {{"HashValue", 1, hash0, 1, hvf, 1, NULL}, H, {0}, {0}, {0}, {0}},
        {{"Many", 2, hash0, 1, many, 3, NULL}, E|H|N|D, W(eq1), W(hash1), W(cod2), W(cod2)},
    };
    static const char *const mp[] = {"_$sSLMp", "_$sSeMp", "_$sSEMp", "_$sSQMp", "_$sSHMp"};
    for (unsigned i = 0; i < COUNT(types); i++) {
        const CgpGenericStructDesc *d = &types[i].d;
        CgGenericRequirement reqs[6];
        for (unsigned r = 0; r < d->ntype_reqs; r++)
            reqs[r] = (CgGenericRequirement){d->type_reqs[r].param_index, mp[d->type_reqs[r].proto]};
        CgGenericStructConstrainedDesc s = {d->name, d->nparams, reqs, d->ntype_reqs, d->fields, d->nfields};
        CHECK(cg_emit_generic_struct_constrained(mod, &s));
        char mc[CG_SYM_CAP], fn[CG_SYM_CAP], mc2[CG_SYM_CAP], fn2[CG_SYM_CAP];
        if (types[i].which & E) CHECK(cgp_conform_generic_equatable(mod, d, &types[i].eq, mc, sizeof(mc), fn, sizeof(fn)));
        if (types[i].which & H) CHECK(cgp_conform_generic_hashable(mod, d, &types[i].eq, &types[i].hash, mc, sizeof(mc), fn, sizeof(fn)));
        if (types[i].which & N) CHECK(cgp_conform_generic_encodable(mod, d, &types[i].enc, mc, sizeof(mc), fn, sizeof(fn)));
        if (types[i].which & D) {
            CHECK(cgp_conform_generic_decodable(mod, d, &types[i].dec, mc, sizeof(mc), fn, sizeof(fn)));
            CHECK(cgp_conform_generic_decodable(mod, d, &types[i].dec, mc2, sizeof(mc2), fn2, sizeof(fn2)));
            CHECK(!strcmp(mc, mc2) && !strcmp(fn, fn2));
        }
    }
    static const char *const symbols[] = {
        "_$s4GenM3BoxVyxGSQAASQRzlMc", "_$s4GenM3BoxVyxGSHAASHRzlMc", "_$s4GenM3BoxVyxGSEAASeRzSERzlMc",
        "_$s4GenM3BoxVyxGSeAASeRzSERzlMc", "_$s4GenM3TwoVyxq_GSQAASQRzSQR_rlMc",
        "_$s4GenM3TwoVyxq_GSeAASeRzSeR_rlMc", "_$s4GenM4PageVyxGSEAAMc", "_$s4GenM3KeyVyxGSEAASeRzSERzrlMc",
        "_$s4GenM3DuoVyxq_GSQAASQR_rlMc", "_$s4GenM2EqVyxGSHAASHRzrlMc",
        "_$s4GenM3BoxVAASQRzlE2eeoiySbACyxG_AEtFZ", "_$s4GenM3TwoVAASQRzSQR_rlE2eeoiySbACyxq_G_AEtFZ",
        "_$s4GenM3BoxVAASHRzlE4hash4intoys6HasherVz_tF", "_$s4GenM3BoxVAASHRzlE9hashValueSivg",
        "_$s4GenM9HashValueV04hashC0Sivg", "_$s4GenM9HashValueVyxGSHAASH04_rawbC04seedS2i_tFTW",
        "_$s4GenM3BoxVAASeRzSERzlE6encode2toys7Encoder_p_tKF",
        "_$s4GenM3BoxVAASeRzSERzlE4fromACyxGs7Decoder_p_tKcfC", "_$s4GenM4PageV4fromACyxGs7Decoder_p_tKcfC",
    };
    for (unsigned i = 0; i < COUNT(symbols); i++) {
        int s = me_find_sym(&mod->me, symbols[i]);
        if (s < 0) fprintf(stderr, "missing %s\n", symbols[i]);
        CHECK(s >= 0 && mod->me.syms[s].sec_idx >= 0);
    }
}

static void check_generic_refusals(void) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Bad");
    static const CgpWhere eq0[] = {{0, CGP_REQ_EQUATABLE}}, eq1[] = {{1, CGP_REQ_EQUATABLE}};
    static const CgpWhere redundant[] = {{0, CGP_REQ_EQUATABLE}, {0, CGP_REQ_HASHABLE}};
    static const CgpWhere swapped[] = {{0, CGP_REQ_HASHABLE}, {0, CGP_REQ_DECODABLE}};
    static const CgGenericField t0[] = {{"value", T0, true}}, t1[] = {{"value", T1, true}};
    CgpGenericConformance none = {0}, w0 = W(eq0), w1 = W(eq1), wh = {redundant + 1, 1, NULL};
    CgpGenericStructDesc d = {"Box", 1, NULL, 0, t0, 1, NULL};
    CHECK(!cgp_conform_generic_equatable(mod, NULL, &w0, NULL, 0, NULL, 0));
    CHECK(!cgp_conform_generic_equatable(mod, &d, NULL, NULL, 0, NULL, 0));
    CHECK(!cgp_conform_generic_equatable(mod, &d, &none, NULL, 0, NULL, 0)); /* T is not Equatable */
    CHECK(!cgp_conform_generic_equatable(mod, &d, &w1, NULL, 0, NULL, 0));   /* no second parameter */
    CHECK(!cgp_conform_generic_hashable(mod, &d, &none, &wh, NULL, 0, NULL, 0));
    CHECK(!cgp_conform_generic_hashable(mod, &d, &w0, &w0, NULL, 0, NULL, 0));
    CHECK(!cgp_conform_generic_encodable(mod, &d, &w0, NULL, 0, NULL, 0));
    CHECK(!cgp_conform_generic_decodable(mod, &d, &w0, NULL, 0, NULL, 0));
    d.fields = t1;
    CHECK(!cgp_conform_generic_equatable(mod, &d, &w0, NULL, 0, NULL, 0));
    d = (CgpGenericStructDesc){"Box", 1, redundant, 2, t0, 1, NULL};
    CHECK(!cgp_conform_generic_equatable(mod, &d, &none, NULL, 0, NULL, 0));
    d.type_reqs = swapped;
    CHECK(!cgp_conform_generic_equatable(mod, &d, &none, NULL, 0, NULL, 0));
    d = (CgpGenericStructDesc){"Empty", 1, NULL, 0, NULL, 0, NULL}; /* no CodingKeys to synthesize */
    CHECK(!cgp_conform_generic_encodable(mod, &d, &none, NULL, 0, NULL, 0));
    CHECK(!mod->header_emitted && mod->me.secs[mod->secs.text].len == 0);
    cg_mod_free(mod);
    free(mod);
}

/* ---- Error and strings ----
 * The types come from the Swift compiler, the conformances from us, except for
 * the enum and struct that also exercise our own type emitters. */

static const char err_types[] =
"import Foundation\n"
"public enum Plain { case a, b, c }\n"
"public enum Net { case offline, slow\n"
"  public var errorDescription: String? { self == .offline ? \"You are offline, all of you\" : nil }\n"
"  public var recoverySuggestion: String? { \"Try again\" } }\n"
"public enum Fail { case http(Int, String), gone\n"
"  public var errorDescription: String? { if case .http(let c, let m) = self { return \"HTTP \\(c): \\(m)\" }; return nil }\n"
"  public var debugDescription: String { \"Fail!\" } }\n"
"public struct Svc { public var code: Int; public var msg: String\n"
"  public init(code: Int, msg: String) { self.code = code; self.msg = msg }\n"
"  public var errorDescription: String? { msg }\n"
"  public static var errorDomain: String { \"svc.domain.with.a.long.name\" }\n"
"  public var errorCode: Int { code }\n"
"  public var errorUserInfo: [String: Any] { [\"k\": msg, NSLocalizedDescriptionKey: \"info \" + msg] } }\n"
"public struct OnlyCode { public var code: Int; public init(code: Int) { self.code = code }\n"
"  public var errorCode: Int { code } }\n"
"public struct Bare { public var ratio: Float; public var n: Int32; public init(ratio: Float, n: Int32) { self.ratio = ratio; self.n = n } }\n"
"public struct Big { public var a, b: String; public var c: Double; public init(a: String, b: String, c: Double) { self.a = a; self.b = b; self.c = c }\n"
"  public var errorDescription: String? { a }\n"
"  public var failureReason: String? { b }\n"
"  public var recoverySuggestion: String? { \"wait \\(c) s\" }\n"
"  public var helpAnchor: String? { a + b }\n"
"  public var description: String { \"Big(\\(a))\" }\n"
"  public var debugDescription: String { \"Big<\\(a),\\(b),\\(c)>\" } }\n"
"public struct Small { public var n: Int32; public var ok, on: Bool; public var h: UInt16; public var d: Double; public var e: Bool?\n"
"  public init(n: Int32, ok: Bool, on: Bool, h: UInt16, d: Double, e: Bool?) { self.n = n; self.ok = ok; self.on = on; self.h = h; self.d = d; self.e = e }\n"
"  public var description: String { \"\\(n) \\(ok) \\(on) \\(h) \\(d) \\(e as Any)\" }\n"
"  public var debugDescription: String { \"dbg \" + description } }\n"
"public final class Obj { public var tag: String; public init(_ t: String) { tag = t }\n"
"  public var errorDescription: String? { \"obj \" + tag }\n"
"  public static var errorDomain: String { \"obj.domain\" }\n"
"  public var errorCode: Int { tag.count }\n"
"  public var debugDescription: String { \"Obj(\" + tag + \")\" } }\n";

static const char err_extra[] =
"extension Plain: Error {}\nextension Net: LocalizedError {}\nextension Fail: LocalizedError, CustomDebugStringConvertible {}\n"
"extension Svc: LocalizedError, CustomNSError {}\nextension OnlyCode: CustomNSError {}\nextension Bare: Error {}\n"
"extension Big: LocalizedError, CustomStringConvertible, CustomDebugStringConvertible {}\n"
"extension Small: CustomStringConvertible, CustomDebugStringConvertible {}\n"
"extension Obj: LocalizedError, CustomNSError, CustomDebugStringConvertible {}\n"
"public enum Status: Int, Error, Codable { case notFound = 404, down = 503, odd = -7 }\n"
"public enum Level: UInt8, Error, Codable { case low = 3, high = 250 }\n"
"public enum Word: String, Error, Codable { case yes, no }\n"
"public struct Mini: Codable, Equatable, LocalizedError, CustomDebugStringConvertible {\n"
"  public var n: Int32; public var ok: Bool; public var on: Bool\n"
"  public init(n: Int32, ok: Bool, on: Bool) { self.n = n; self.ok = ok; self.on = on }\n"
"  public var errorDescription: String? { \"mini \\(n) \\(ok) \\(on)\" }\n"
"  public var debugDescription: String { \"Mini<\\(n) \\(ok) \\(on)>\" } }\n"
"public struct Shelf: Codable, Equatable { public var n: Int32; public var tags: [String]\n"
"  public init(n: Int32, tags: [String]) { self.n = n; self.tags = tags } }\n";

static const char err_bodies[] =
"struct MiniShadow { var n: Int32; var ok: Bool; var on: Bool\n"
"  @_silgen_name(\"$s4ErrM4MiniV16errorDescriptionSSSgvg\") func e() -> String? { \"mini \\(n) \\(ok) \\(on)\" }\n"
"  @_silgen_name(\"$s4ErrM4MiniV16debugDescriptionSSvg\") func d() -> String { \"Mini<\\(n) \\(ok) \\(on)>\" } }\n";

static const char err_client[] =
"import Foundation\nimport ErrM\n"
"func show(_ e: Error) {\n"
"  let n = e as NSError\n"
"  print(type(of: e), n.domain, n.code, n.userInfo.keys.sorted(), e._domain, e._code)\n"
"  print(\"  \", e.localizedDescription == n.localizedDescription, (e as? LocalizedError)?.errorDescription as Any,\n"
"    (e as? LocalizedError)?.failureReason as Any, (e as? LocalizedError)?.recoverySuggestion as Any, (e as? LocalizedError)?.helpAnchor as Any)\n"
"  print(\"  \", e.localizedDescription, n.localizedFailureReason as Any, n.localizedRecoverySuggestion as Any, n.helpAnchor as Any)\n"
"  print(\"  \", e is CustomNSError, e is LocalizedError, e is CustomDebugStringConvertible, String(reflecting: e), \"\\(e)\") }\n"
"func generic<E: Error>(_ e: E) -> String { \"\\(e._code) \\(e._domain) \\((e as NSError).code)\" }\n"
"func loc<E: LocalizedError>(_ e: E) -> String { \"\\(e.errorDescription ?? \"-\")|\\(e.failureReason ?? \"-\")|\\(e.recoverySuggestion ?? \"-\")|\\(e.helpAnchor ?? \"-\")\" }\n"
"func ns<E: CustomNSError>(_ e: E) -> String { \"\\(E.errorDomain) \\(e.errorCode) \\(e.errorUserInfo.count)\" }\n"
"func dbg<T: CustomDebugStringConvertible>(_ t: T) -> String { t.debugDescription }\n"
"func str<T: CustomStringConvertible>(_ t: T) -> String { t.description }\n"
"func raise(_ i: Int) throws {\n"
"  switch i { case 0: throw Plain.c; case 1: throw Status.down; case 2: throw Net.offline; case 3: throw Net.slow\n"
"  case 4: throw Fail.http(500, \"a message long enough for the heap\"); case 5: throw Fail.gone\n"
"  case 6: throw Svc(code: 9, msg: \"service message on the heap\"); case 7: throw OnlyCode(code: 77); case 8: throw Bare(ratio: 1.5, n: 2)\n"
"  case 9: throw Big(a: \"a long first string for big\", b: \"and a second one\", c: 2.5); case 10: throw Obj(\"tagged with something long\")\n"
"  case 11: throw Level.high; case 12: throw Word.no; case 13: throw Mini(n: -5, ok: true, on: false); case 14: throw Status.odd; default: return } }\n"
"func main() {\n"
"  for i in 0..<16 { do { try raise(i); print(\"none\") } catch { show(error) } }\n"
"  do { try raise(1) } catch let s as Status { print(\"typed\", s, s.rawValue) } catch { print(\"?\") }\n"
"  do { try raise(4) } catch Fail.http(let c, let m) { print(\"typed\", c, m) } catch { print(\"?\") }\n"
"  print(generic(Plain.b), generic(Status.odd), generic(Level.low), generic(Word.yes), generic(Svc(code: 3, msg: \"m\")), generic(Obj(\"four\")), generic(OnlyCode(code: 1)))\n"
"  print(loc(Net.slow), loc(Fail.gone), loc(Big(a: \"a\", b: \"b\", c: 1)), loc(Obj(\"o\")), loc(Mini(n: 1, ok: false, on: true)))\n"
"  print(ns(Svc(code: 3, msg: \"m\")), ns(OnlyCode(code: 4)), ns(Obj(\"five5\")))\n"
"  let s = Small(n: -3, ok: true, on: false, h: 65535, d: 0.25, e: nil), t = Small(n: .max, ok: false, on: true, h: 1, d: -1, e: true)\n"
"  print(dbg(s), str(s), dbg(t), \"\\(t)\", [s, t]); debugPrint(s, Fail.gone, Obj(\"x\"), Mini(n: 7, ok: true, on: true)); dump(t)\n"
"  let b = Big(a: \"x\", b: \"y\", c: 3); print(b, [b], dbg(b), String(describing: b), String(reflecting: b))\n"
"  let r: Result<Int, Error> = .failure(Status.notFound); print(r); if case .failure(let e) = r { print((e as NSError) == (Status.notFound as NSError)) }\n"
"  let ns = Svc(code: 5, msg: \"bridged through NSError and back\") as NSError; print((ns as Error) is Svc, (ns as? Svc)?.code as Any, ns.localizedDescription)\n"
"  let m = Mini(n: 9, ok: false, on: true); print(m.n, m.ok, m.on, m == Mini(n: 9, ok: true, on: true), m == m)\n"
"  if let d = try? JSONEncoder().encode([m]), let back = try? JSONDecoder().decode([Mini].self, from: d) { print(back, back == [m]) }\n"
"  struct Direct: Codable { var m: Mini; init(_ m: Mini) { self.m = m }; func encode(to e: Encoder) throws { try m.encode(to: e) }\n"
"    init(from d: Decoder) throws { m = try Mini(from: d) } }\n"
"  if let d = try? JSONEncoder().encode(Direct(m)), let back = try? JSONDecoder().decode(Direct.self, from: d) { print(back.m) }\n"
"  print((try? JSONDecoder().decode(Direct.self, from: Data(\"{}\".utf8))) as Any)\n"
"  /* Optionals of structs whose spare bit patterns are in an array or a Bool. */\n"
"  let shelves: [Shelf?] = [Shelf(n: 1, tags: [\"one long enough to be on the heap\"]), nil, Shelf(n: 2, tags: [])]\n"
"  print(MemoryLayout<Shelf?>.size, shelves.map { $0?.tags.count as Any }, shelves == [shelves[0], nil, shelves[2]], shelves.compactMap { $0 }.count)\n"
"  let minis: [Mini?] = [nil, m, nil]; print(MemoryLayout<Mini?>.size, minis as [Any?], minis.map { $0 == nil })\n"
"  if let d = try? JSONEncoder().encode(shelves), let back = try? JSONDecoder().decode([Shelf?].self, from: d) { print(back == shelves) }\n"
"  func size<T>(_ t: T.Type) -> String { \"\\(MemoryLayout<T?>.size) \\(MemoryLayout<Optional<T?>>.size)\" }\n"
"  print(size(Shelf.self), size(Mini.self), size(Status.self))\n"
"}\nmain()\n";

/* A type that the Swift compiler emitted, known by its symbols. */
typedef struct {
    CgpNominal n;
    char mn[128], ma[128];
} Known;

static const CgpNominal *known(Known *k, const char *module, const char *name, char kind, CgpValueAbi abi) {
    snprintf(k->mn, sizeof(k->mn), "_$s%zu%s%zu%s%cMn", strlen(module), module, strlen(name), name, kind);
    snprintf(k->ma, sizeof(k->ma), "_$s%zu%s%zu%s%cMa", strlen(module), module, strlen(name), name, kind);
    k->n = (CgpNominal){ name, kind, true, k->mn, NULL, k->ma, abi };
    return &k->n;
}

#define GP(o, s) { o, s, false }
#define FP(o, s) { o, s, true }
#define WORDS(size, n, ...) (CgpValueAbi){ size, false, n, { __VA_ARGS__ } }
#define BY_ADDRESS(size) (CgpValueAbi){ size, true, 0, { { 0, 0, false } } }

static void emit_struct(CgModule *mod, CgpStructDesc *d, const char *name, const CgpField *f, int n, bool codable) {
    memset(d, 0, sizeof(*d));
    d->name = name;
    d->nfields = n;
    for (int i = 0; i < n; i++) { d->fields[i] = f[i]; d->fields[i].is_var = true; }
    d->is_public = d->emit_memberwise_init = d->emit_prop_accessors = true;
    d->emit_codable = d->emit_equatable = codable;
    CHECK(cgp_emit_codable_struct(mod, d));
}

static void emit_enum(CgModule *mod, CgpRawEnumDesc *d, const char *name, CgpRawKind kind, int n, const CgpRawEnumCase *c) {
    memset(d, 0, sizeof(*d));
    d->name = name;
    d->raw_kind = kind;
    d->ncases = n;
    memcpy(d->cases, c, (size_t)n * sizeof(*c));
    d->is_public = d->emit_codable = d->emit_equatable = d->emit_hashable = true;
    CHECK(cgp_emit_codable_raw_enum(mod, d));
}

static void emit_errors(CgModule *mod) {
    Known k;
    char wl[CG_SYM_CAP], mc[CG_SYM_CAP];
#define F(s) "_$s4ErrM" s
    const CgpNominal *n = known(&k, "ErrM", "Plain", 'O', WORDS(1, 1, GP(0, 1)));
    CHECK(cgp_conform_error(mod, n, NULL, wl, sizeof(wl)));
    CHECK(!strcmp(wl, F("5PlainOACs5ErrorAAWl")));
    CHECK(cgp_conform_error(mod, n, NULL, wl, sizeof(wl))); /* no-op */
    CgpErrorDesc net = { .localized = true, .error_description_fn = F("3NetO16errorDescriptionSSSgvg"),
                         .recovery_suggestion_fn = F("3NetO18recoverySuggestionSSSgvg") };
    CHECK(cgp_conform_error(mod, known(&k, "ErrM", "Net", 'O', WORDS(1, 1, GP(0, 1))), &net, NULL, 0));
    /* (Int, String) and the tag, which is in the string's spare bits */
    CgpErrorDesc fail = { .localized = true, .error_description_fn = F("4FailO16errorDescriptionSSSgvg") };
    n = known(&k, "ErrM", "Fail", 'O', WORDS(24, 3, GP(0, 8), GP(8, 8), GP(16, 8)));
    CHECK(cgp_conform_error(mod, n, &fail, NULL, 0));
    CHECK(cgp_conform_custom_string(mod, n, true, F("4FailO16debugDescriptionSSvg"), NULL, 0));
    CgpErrorDesc svc = { .localized = true, .custom_ns = true,
                         .error_description_fn = F("3SvcV16errorDescriptionSSSgvg"),
                         .error_domain_fn = F("3SvcV11errorDomainSSvgZ"), .error_code_fn = F("3SvcV9errorCodeSivg"),
                         .error_user_info_fn = F("3SvcV13errorUserInfoSDySSypGvg") };
    CHECK(cgp_conform_error(mod, known(&k, "ErrM", "Svc", 'V', WORDS(24, 3, GP(0, 8), GP(8, 8), GP(16, 8))), &svc, NULL, 0));
    CgpErrorDesc code = { .custom_ns = true, .error_code_fn = F("8OnlyCodeV05errorC0Sivg") };
    CHECK(cgp_conform_error(mod, known(&k, "ErrM", "OnlyCode", 'V', WORDS(8, 1, GP(0, 8))), &code, NULL, 0));
    CHECK(cgp_conform_error(mod, known(&k, "ErrM", "Bare", 'V', WORDS(8, 2, FP(0, 4), GP(4, 4))), NULL, NULL, 0));
    CgpErrorDesc big = { .localized = true, .error_description_fn = F("3BigV16errorDescriptionSSSgvg"),
                         .failure_reason_fn = F("3BigV13failureReasonSSSgvg"),
                         .recovery_suggestion_fn = F("3BigV18recoverySuggestionSSSgvg"),
                         .help_anchor_fn = F("3BigV10helpAnchorSSSgvg") };
    n = known(&k, "ErrM", "Big", 'V', BY_ADDRESS(40));
    CHECK(cgp_conform_error(mod, n, &big, NULL, 0));
    CHECK(cgp_conform_custom_string(mod, n, false, F("3BigV11descriptionSSvg"), wl, sizeof(wl)));
    CHECK(!strcmp(wl, F("3BigVACs23CustomStringConvertibleAAWl")));
    CHECK(cgp_conform_custom_string(mod, n, true, F("3BigV16debugDescriptionSSvg"), NULL, 0));

    /* The register layout of a struct with small fields */
    CgpStructDesc small = { .name = "Small", .nfields = 6, .fields = {
        { .name = "n", .kind = CGP_TY_INT32 }, { .name = "ok", .kind = CGP_TY_BOOL }, { .name = "on", .kind = CGP_TY_BOOL },
        { .name = "h", .kind = CGP_TY_UINT16 }, { .name = "d", .kind = CGP_TY_DOUBLE }, { .name = "e", .kind = CGP_TY_OPT_BOOL } } };
    CgpValueAbi abi;
    CHECK(cgp_struct_value_abi(&small, &abi) && !abi.indirect && abi.nwords == 3 && abi.size == 17);
    CHECK(abi.words[0].size == 8 && abi.words[1].is_fp && abi.words[2].offset == 16 && abi.words[2].size == 1);
    n = known(&k, "ErrM", "Small", 'V', abi);
    CHECK(cgp_conform_custom_string(mod, n, false, F("5SmallV11descriptionSSvg"), NULL, 0));
    CHECK(cgp_conform_custom_string(mod, n, true, F("5SmallV16debugDescriptionSSvg"), NULL, 0));

    CgpErrorDesc obj = { .localized = true, .custom_ns = true,
                         .error_description_fn = F("3ObjC16errorDescriptionSSSgvg"),
                         .error_domain_fn = F("3ObjC11errorDomainSSvgZ"), .error_code_fn = F("3ObjC9errorCodeSivg") };
    n = known(&k, "ErrM", "Obj", 'C', BY_ADDRESS(0));
    CHECK(cgp_conform_error(mod, n, &obj, NULL, 0));
    CHECK(cgp_conform_custom_string(mod, n, true, F("3ObjC16debugDescriptionSSvg"), NULL, 0));

    static CgpRawEnumDesc status, level, word;
    emit_enum(mod, &status, "Status", CGP_RAW_INT, 3, (CgpRawEnumCase[]){
        { "notFound", NULL, 404 }, { "down", NULL, 503 }, { "odd", NULL, -7 } });
    emit_enum(mod, &level, "Level", CGP_RAW_UINT8, 2, (CgpRawEnumCase[]){ { "low", NULL, 3 }, { "high", NULL, 250 } });
    emit_enum(mod, &word, "Word", CGP_RAW_STRING, 2, (CgpRawEnumCase[]){ { "yes", NULL, 0 }, { "no", NULL, 0 } });
    CHECK(cgp_emit_std_error_raw_enum(mod, &status, mc, sizeof(mc), wl, sizeof(wl)));
    CHECK(!strcmp(mc, F("6StatusOs5ErrorAAMc")));
    CHECK(cgp_emit_std_error_raw_enum(mod, &level, mc, sizeof(mc), wl, sizeof(wl)));
    CHECK(cgp_emit_std_error_raw_enum(mod, &word, mc, sizeof(mc), wl, sizeof(wl)));

    static CgpStructDesc mini, shelf;
    emit_struct(mod, &mini, "Mini", (CgpField[]){ { .name = "n", .kind = CGP_TY_INT32 },
        { .name = "ok", .kind = CGP_TY_BOOL }, { .name = "on", .kind = CGP_TY_BOOL } }, 3, true);
    CgpErrorDesc me = { .localized = true, .error_description_fn = "_$s4ErrM4MiniV16errorDescriptionSSSgvg" };
    CgpNominal mn;
    CHECK(cgp_nominal_from_struct(&mini, &mn));
    CHECK(cgp_conform_error(mod, &mn, &me, NULL, 0));
    CHECK(cgp_conform_custom_string(mod, &mn, true, "_$s4ErrM4MiniV16debugDescriptionSSvg", NULL, 0));
    emit_struct(mod, &shelf, "Shelf", (CgpField[]){ { .name = "n", .kind = CGP_TY_INT32 },
        { .name = "tags", .kind = CGP_TY_ARRAY_STRING } }, 2, true);
#undef F
}

/* ---- Sequences and collections ---- */

static const char col_types[] =
"import Foundation\n"
"public struct Item { public var id: Int; public var name: String; public init(id: Int, name: String) { self.id = id; self.name = name } }\n"
"public struct Pair { public var n: Int32; public var ok: Bool; public init(n: Int32, ok: Bool) { self.n = n; self.ok = ok } }\n"
"public struct Wide { public var a, b: String; public var c: Double; public init(a: String, b: String, c: Double) { self.a = a; self.b = b; self.c = c } }\n"
"public enum Suit { case clubs, hearts, spades }\n"
"public struct Ring { public var items: [Item]; public init(items: [Item]) { self.items = items }\n"
"  public var startIndex: Int { items.startIndex }\n  public var endIndex: Int { items.endIndex }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n  public func index(before i: Int) -> Int { i - 1 }\n"
"  public subscript(position: Int) -> Item { items[position] } }\n"
"public struct Fwd { public var start, end: Int; public init(start: Int, end: Int) { self.start = start; self.end = end }\n"
"  public var startIndex: Int { start }\n  public var endIndex: Int { end }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n"
"  public subscript(position: Int) -> String { \"value number \\(position) on the heap\" } }\n"
"public struct Bidi { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { n }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n  public func index(before i: Int) -> Int { i - 1 }\n"
"  public subscript(position: Int) -> Int { position * position } }\n"
"public struct Short { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { n }\n"
"  public subscript(position: Int) -> Double { Double(position) / 2 } }\n"
"public struct Pairs { public var scale: Float; public var n: Int32; public init(scale: Float, n: Int32) { self.scale = scale; self.n = n }\n"
"  public var startIndex: Int { 2 }\n  public var endIndex: Int { 2 + Int(n) }\n"
"  public subscript(position: Int) -> Pair { Pair(n: Int32(Float(position) * scale), ok: position % 2 == 0) } }\n"
"public struct Large { public var a, b, c: String; public init(a: String, b: String, c: String) { self.a = a; self.b = b; self.c = c }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { 3 }\n  public var count: Int { 3 }\n  public var isEmpty: Bool { a.isEmpty && false }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n  public func index(before i: Int) -> Int { i - 1 }\n"
"  public subscript(position: Int) -> Wide { Wide(a: [a, b, c][position], b: b, c: Double(position)) } }\n"
"public final class Days { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { n }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n"
"  public subscript(position: Int) -> Date { Date(timeIntervalSinceReferenceDate: Double(position)) } }\n"
"public struct Links { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { n }\n"
"  public subscript(position: Int) -> URL { URL(string: \"https://example.com/a/long/path/\\(position)\")! } }\n"
"public struct Maybe { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { n }\n"
"  public subscript(position: Int) -> Int? { position % 2 == 0 ? position : nil } }\n"
"public struct Countdown { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public mutating func next() -> Int? { if n == 0 { return nil }; n -= 1; return n + 1 } }\n"
"public struct Words { public var text: [String]; public init(text: [String]) { self.text = text }\n"
"  public func makeIterator() -> WordIter { WordIter(rest: text, i: 0) } }\n"
"public struct WordIter { public var rest: [String]; public var i: Int\n"
"  public mutating func next() -> String? { if i >= rest.count { return nil }; i += 1; return rest[i - 1] } }\n"
"public struct Wrap { public var items: [Item]; public init(items: [Item]) { self.items = items }\n"
"  public func makeIterator() -> IndexingIterator<[Item]> { items.makeIterator() } }\n"
"public struct Ints { public var items: [Int]; public init(items: [Int]) { self.items = items }\n"
"  public func makeIterator() -> IndexingIterator<[Int]> { items.makeIterator() } }\n"
"public final class Gen { public var left: Int; public init(_ n: Int) { left = n }\n"
"  public func next() -> Item? { left -= 1; return left < 0 ? nil : Item(id: left, name: \"generated name \\(left) on the heap\") } }\n"
"public final class Feed { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public func makeIterator() -> Gen { Gen(n) } }\n"
"public struct WideIter { public var a, b, c: String; public var i: Int\n"
"  public mutating func next() -> Wide? { i += 1; return i > 3 ? nil : Wide(a: [a, b, c][i - 1], b: c, c: Double(i)) } }\n"
"public struct Wides { public var a, b, c: String; public init(a: String, b: String, c: String) { self.a = a; self.b = b; self.c = c }\n"
"  public func makeIterator() -> WideIter { WideIter(a: a, b: b, c: c, i: 0) } }\n"
"public struct Pears { public var n: Int32; public init(n: Int32) { self.n = n }\n"
"  public mutating func next() -> Pair? { n -= 1; return n < 0 ? nil : Pair(n: n, ok: n > 1) } }\n"
"public struct Floats { public var x: Float; public init(x: Float) { self.x = x }\n"
"  public mutating func next() -> Float? { x /= 2; return x < 1 ? nil : x } }\n"
"public struct Bools { public var n: UInt8; public init(n: UInt8) { self.n = n }\n"
"  public mutating func next() -> Bool? { if n == 0 { return nil }; n -= 1; return n % 2 == 0 } }\n"
"public struct Holes { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public mutating func next() -> String?? { if n == 0 { return nil }; n -= 1; return .some(n % 2 == 0 ? nil : \"hole number \\(n) on the heap\") } }\n"
"public struct Suits { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public mutating func next() -> Suit? { n += 1; return n == 1 ? .clubs : n == 2 ? .hearts : n == 3 ? .spades : nil } }\n"
"public struct Dates { public var n: Int; public init(n: Int) { self.n = n }\n"
"  public mutating func next() -> Date? { if n == 0 { return nil }; n -= 1; return Date(timeIntervalSinceReferenceDate: Double(n)) } }\n"
"public struct Loops { public var text: [String]; public init(text: [String]) { self.text = text }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { text.count }\n"
"  public func index(after i: Int) -> Int { i + 1 }\n  public subscript(position: Int) -> String { text[position] }\n"
"  public func makeIterator() -> WordIter { WordIter(rest: text.reversed(), i: 0) } }\n";

static const char col_extra[] =
"extension Ring: RandomAccessCollection {}\nextension Fwd: Collection {}\nextension Bidi: BidirectionalCollection {}\n"
"extension Short: RandomAccessCollection {}\nextension Pairs: RandomAccessCollection {}\nextension Large: BidirectionalCollection {}\n"
"extension Days: Collection {}\nextension Links: RandomAccessCollection {}\nextension Maybe: RandomAccessCollection {}\n"
"extension Countdown: Sequence, IteratorProtocol {}\nextension WordIter: IteratorProtocol {}\nextension Words: Sequence {}\n"
"extension Wrap: Sequence {}\nextension Ints: Sequence {}\nextension Gen: IteratorProtocol {}\nextension Feed: Sequence {}\n"
"extension WideIter: IteratorProtocol {}\nextension Wides: Sequence {}\nextension Pears: Sequence, IteratorProtocol {}\n"
"extension Floats: Sequence, IteratorProtocol {}\nextension Bools: Sequence, IteratorProtocol {}\nextension Holes: Sequence, IteratorProtocol {}\n"
"extension Suits: Sequence, IteratorProtocol {}\nextension Dates: Sequence, IteratorProtocol {}\nextension Loops: Collection {}\n"
"public struct Row { public var n: Int32; public var tags: [String]; public var on: Bool\n"
"  public init(n: Int32, tags: [String], on: Bool) { self.n = n; self.tags = tags; self.on = on } }\n"
"public struct Table: RandomAccessCollection { public var names: [String]; public var on: Bool; public var off: Bool\n"
"  public init(names: [String], on: Bool, off: Bool) { self.names = names; self.on = on; self.off = off }\n"
"  public var startIndex: Int { 0 }\n  public var endIndex: Int { names.count }\n"
"  public subscript(position: Int) -> Row { Row(n: Int32(position), tags: [names[position]], on: position == 1 ? on : off) } }\n";

static const char col_bodies[] =
"struct RowShadow { var n: Int32; var tags: [String]; var on: Bool }\n"
"struct TableShadow { var names: [String]; var on: Bool; var off: Bool\n"
"  @_silgen_name(\"$s4ColM5TableV10startIndexSivg\") func s() -> Int { 0 }\n"
"  @_silgen_name(\"$s4ColM5TableV8endIndexSivg\") func e() -> Int { names.count }\n"
"  @_silgen_name(\"$s4ColM5TableVyAA3RowVSicig\") func g(_ position: Int) -> RowShadow { RowShadow(n: Int32(position), tags: [names[position]], on: position == 1 ? on : off) } }\n";

static const char col_client[] =
"import Foundation\nimport ColM\n"
"func seq<S: Sequence>(_ label: String, _ s: @autoclosure () -> S, _ f: (S.Element) -> String) {\n"
"  var out: [String] = []; for e in s() { out.append(f(e)) }\n"
"  print(label, out, s().map(f), s().filter { f($0).count % 2 == 0 }.count, Array(s()).count, s().underestimatedCount)\n"
"  print(\" \", s().reduce(\"\") { $0 + f($1).prefix(3) }, s().first { !f($0).isEmpty }.map(f) as Any, s().contains { f($0) == \"zz\" })\n"
"  print(\" \", s().dropFirst().map(f), s().prefix(2).map(f), s().suffix(2).map(f), s().enumerated().map { \"\\($0):\\(f($1))\" }.joined(separator: \",\"))\n"
"  print(\" \", s().sorted { f($0) > f($1) }.map(f), s().reversed().map(f), zip(s(), 1...).map { f($0) + \"\\($1)\" }.last as Any, s().lazy.map(f).filter { $0 != \"\" }.first { _ in true } as Any)\n"
"  print(\" \", s().withContiguousStorageIfAvailable { $0.count } as Any, s().split(maxSplits: 1, whereSeparator: { f($0).hasSuffix(\"1\") }).map { $0.map(f) })\n"
"  var it = s().makeIterator(); var n = 0; while let e = it.next() { n += f(e).count }; print(\" \", n)\n"
"  do { try s().forEach { if f($0).count > 1 { throw CocoaError(.featureUnsupported) } }; print(\" no throw\") } catch { print(\" threw\") }\n"
"  if let a = s() as Any as? any Sequence { print(\" \", type(of: a), a.underestimatedCount) } }\n"
"func col<C: Collection>(_ label: String, _ c: C, _ f: @escaping (C.Element) -> String) where C.Index == Int {\n"
"  seq(label, c, f)\n"
"  print(\" \", c.count, c.isEmpty, c.startIndex, c.endIndex, c.first.map(f) as Any, c.indices.map { $0 }, type(of: c.indices), type(of: c[c.startIndex..<c.endIndex]))\n"
"  let i = c.index(c.startIndex, offsetBy: 1), e = c.index(c.startIndex, offsetBy: 9, limitedBy: c.endIndex)\n"
"  print(\" \", f(c[i]), e as Any, c.distance(from: i, to: c.endIndex), c.firstIndex { f($0) == f(c[i]) } as Any)\n"
"  let s = c[i...]; print(\" \", s.count, s.startIndex, s.map(f), s.dropFirst().map(f), s.indices.count, s.isEmpty, c.prefix(upTo: i).map(f), c.dropLast().map(f))\n"
"  var j = c.startIndex; c.formIndex(after: &j); _ = c.formIndex(&j, offsetBy: 1, limitedBy: c.endIndex); print(\" \", j, c.lazy.map(f).count, c.lazy.filter { f($0) != \"\" }.map(f))\n"
"  var rest = c[...]; var k = 0; while let x = rest.popFirst() { k += f(x).count }; print(\" \", k, c.randomElement() != nil, c[c.endIndex...].isEmpty) }\n"
"func bi<C: BidirectionalCollection>(_ label: String, _ c: C, _ f: @escaping (C.Element) -> String) where C.Index == Int {\n"
"  col(label, c, f)\n"
"  print(\" \", c.last.map(f) as Any, c.reversed().map(f), c.index(before: c.endIndex), c.index(c.endIndex, offsetBy: -2), c.lastIndex { f($0) != \"\" } as Any)\n"
"  print(\" \", c.reversed().dropFirst().first.map(f) as Any, c[...].last.map(f) as Any, c.suffix(2).reversed().map(f), c.indices.reversed().map { $0 }, c.distance(from: c.endIndex, to: c.startIndex))\n"
"  print(\" \", c.index(c.endIndex, offsetBy: -9, limitedBy: c.startIndex) as Any); var i = c.endIndex; c.formIndex(before: &i); print(\" \", i, f(c[i])) }\n"
"func ra<C: RandomAccessCollection>(_ label: String, _ c: C, _ f: @escaping (C.Element) -> String) where C.Index == Int, C.Indices == Range<Int> {\n"
"  bi(label, c, f)\n"
"  print(\" \", c[c.index(c.startIndex, offsetBy: c.count / 2)..<c.endIndex].count, c.shuffled().count, c.lazy.reversed().map(f).first as Any, c.dropLast(1).last.map(f) as Any, c.indices) }\n"
"func find<C: Collection>(_ c: C, _ e: C.Element) -> String where C.Element: Equatable { \"\\(c.firstIndex(of: e) as Any) \\(c.contains(e)) \\(c.elementsEqual(c)) \\(c.starts(with: [e]))\" }\n"
"func item(_ i: Item) -> String { \"\\(i.id)\\(i.name.prefix(2))\" }\n"
"func pair(_ p: Pair) -> String { \"\\(p.n)\\(p.ok ? \"y\" : \"n\")\" }\n"
"func wide(_ w: Wide) -> String { \"\\(w.a.prefix(3))\\(w.b.suffix(2))\\(w.c)\" }\n"
"func main() {\n"
"  let items = (0..<4).map { Item(id: $0, name: \"item \\($0) with a long name\") }\n"
"  let a = \"alpha is long enough for the heap\", b = \"beta is long enough for the heap\", c = \"gamma is long enough for the heap\"\n"
"  ra(\"Ring\", Ring(items: items), item); col(\"Fwd\", Fwd(start: 3, end: 7)) { $0.suffix(13) + \"\" }; bi(\"Bidi\", Bidi(n: 5)) { \"\\($0)\" }\n"
"  ra(\"Short\", Short(n: 5)) { \"\\($0)\" }; ra(\"Pairs\", Pairs(scale: 1.5, n: 4), pair); bi(\"Large\", Large(a: a, b: b, c: c), wide)\n"
"  col(\"Days\", Days(n: 3)) { \"\\($0.timeIntervalSinceReferenceDate)\" }; ra(\"Links\", Links(n: 3)) { $0.lastPathComponent }; ra(\"Maybe\", Maybe(n: 4)) { \"\\($0 ?? -1)\" }\n"
"  col(\"Loops\", Loops(text: [a, b, c])) { String($0.prefix(4)) }\n"
"  ra(\"Table\", Table(names: [a, b, c], on: true, off: false)) { \"\\($0.n)\\($0.tags[0].prefix(2))\\($0.on)\" }\n"
"  seq(\"Countdown\", Countdown(n: 4)) { \"\\($0)\" }; seq(\"Words\", Words(text: [a, b, c])) { String($0.prefix(5)) }\n"
"  seq(\"Wrap\", Wrap(items: items), item); seq(\"Ints\", Ints(items: [5, 1, 3])) { \"\\($0)\" }; seq(\"Feed\", Feed(n: 3), item)\n"
"  seq(\"Wides\", Wides(a: a, b: b, c: c), wide); seq(\"Pears\", Pears(n: 4), pair); seq(\"Floats\", Floats(x: 20)) { \"\\($0)\" }\n"
"  seq(\"Bools\", Bools(n: 3)) { \"\\($0)\" }; seq(\"Holes\", Holes(n: 4)) { ($0 ?? \"nil\").prefix(8) + \"\" }\n"
"  seq(\"Suits\", Suits(n: 0)) { \"\\($0)\" }; seq(\"Dates\", Dates(n: 3)) { \"\\($0.timeIntervalSinceReferenceDate)\" }\n"
"  print(find(Bidi(n: 6), 9), find(Short(n: 6), 1.5), find(Fwd(start: 0, end: 3), \"value number 2 on the heap\"), find(Links(n: 2), URL(string: \"x\")!), find(Loops(text: [a, b]), b))\n"
"  print(Bidi(n: 4).max() as Any, Short(n: 4).reduce(0, +), Countdown(n: 5).min() as Any, Set(Bidi(n: 4)).count, Dictionary(grouping: Ring(items: items)) { $0.id % 2 }.count)\n"
"  print(Bidi(n: 0).isEmpty, Bidi(n: 0).first as Any, Bidi(n: 0).last as Any, Array(Short(n: 0)), Countdown(n: 0).map { $0 })\n"
"  print((Ring(items: items) as Any) is any RandomAccessCollection, (Bidi(n: 1) as Any) is any RandomAccessCollection, (Bidi(n: 1) as Any) is any BidirectionalCollection, (Words(text: []) as Any) is any Collection)\n"
"  let any = AnyCollection(Ring(items: items)); print(any.count, any.first.map(item) as Any, AnySequence(Words(text: [a])).map { $0.count }, AnyBidirectionalCollection(Bidi(n: 3)).reversed().map { $0 })\n"
"  var list = [0]; list.append(contentsOf: Bidi(n: 4)); list.insert(contentsOf: Countdown(n: 2).map { $0 }, at: 0); list += Bidi(n: 3)[1...]; print(list, list.count)\n"
"  let e: [any Collection] = [Ring(items: items), Short(n: 2), Days(n: 2)]; print(e.map { $0.count })\n"
"}\nmain()\n";

static void emit_collections(CgModule *mod) {
#define F(s) "_$s4ColM" s
    static CgpStructDesc item = { .name = "Item", .nfields = 2, .fields = {
        { .name = "id", .kind = CGP_TY_INT }, { .name = "name", .kind = CGP_TY_STRING } } };
    static CgpStructDesc pair = { .name = "Pair", .nfields = 2, .fields = {
        { .name = "n", .kind = CGP_TY_INT32 }, { .name = "ok", .kind = CGP_TY_BOOL } } };
    static CgpStructDesc wide = { .name = "Wide", .nfields = 3, .fields = {
        { .name = "a", .kind = CGP_TY_STRING }, { .name = "b", .kind = CGP_TY_STRING }, { .name = "c", .kind = CGP_TY_DOUBLE } } };
    static CgpRawEnumDesc suit = { .name = "Suit", .ncases = 3 };
    cgp_codable_compute_layout(&item);
    cgp_codable_compute_layout(&pair);
    cgp_codable_compute_layout(&wide);
    cgp_raw_enum_compute_layout(&suit);
    strcpy(item.sym_mn, F("4ItemVMn"));
    strcpy(pair.sym_mn, F("4PairVMn"));
    strcpy(wide.sym_mn, F("4WideVMn"));
    strcpy(suit.sym_mn, F("4SuitOMn"));
#define ELEM(k) (&(const CgpField){ .name = "e", .kind = k })
#define STRUCT(d) (&(const CgpField){ .name = "e", .kind = CGP_TY_STRUCT, .nested_struct = d })
#define INDEXES(t, r) .start_index_fn = F(t "10startIndexSivg"), .end_index_fn = F(t "8endIndexSivg"), \
        .subscript_fn = F(t "y" r "icig")
#define AFTER(t) .index_after_fn = F(t "5index5afterS2i_tF")
#define BEFORE(t) .index_before_fn = F(t "5index6beforeS2i_tF")
    Known k, k2;
    const CgpValueAbi one = WORDS(8, 1, GP(0, 8));
    CgpSequenceDesc d;
#define CONFORM(name, kind, abi, ...) do { \
        d = (CgpSequenceDesc){ __VA_ARGS__ }; \
        CHECK(cgp_conform_sequence(mod, known(&k, "ColM", name, kind, abi), &d)); \
    } while (0)
    CONFORM("Ring", 'V', one, CGP_SEQ_RANDOM_ACCESS, STRUCT(&item),
            INDEXES("4RingV", "AA4ItemVS"), AFTER("4RingV"), BEFORE("4RingV"));
    CONFORM("Fwd", 'V', WORDS(16, 2, GP(0, 8), GP(8, 8)), CGP_SEQ_COLLECTION, ELEM(CGP_TY_STRING),
            INDEXES("3FwdV", "SSS"), AFTER("3FwdV"));
    CONFORM("Bidi", 'V', one, CGP_SEQ_BIDIRECTIONAL, ELEM(CGP_TY_INT),
            INDEXES("4BidiV", "S2"), AFTER("4BidiV"), BEFORE("4BidiV"));
    CONFORM("Short", 'V', one, CGP_SEQ_RANDOM_ACCESS, ELEM(CGP_TY_DOUBLE), INDEXES("5ShortV", "SdS"));
    CONFORM("Pairs", 'V', WORDS(8, 2, FP(0, 4), GP(4, 4)), CGP_SEQ_RANDOM_ACCESS, STRUCT(&pair),
            INDEXES("5PairsV", "AA4PairVS"));
    CONFORM("Large", 'V', BY_ADDRESS(48), CGP_SEQ_BIDIRECTIONAL, STRUCT(&wide),
            INDEXES("5LargeV", "AA4WideVS"), AFTER("5LargeV"), BEFORE("5LargeV"),
            .count_fn = F("5LargeV5countSivg"), .is_empty_fn = F("5LargeV7isEmptySbvg"));
    CONFORM("Days", 'C', one, CGP_SEQ_COLLECTION, ELEM(CGP_TY_DATE),
            INDEXES("4DaysC", "10Foundation4DateVS"), AFTER("4DaysC"));
    CONFORM("Links", 'V', one, CGP_SEQ_RANDOM_ACCESS, ELEM(CGP_TY_URL), INDEXES("5LinksV", "10Foundation3URLVS"));
    CONFORM("Maybe", 'V', one, CGP_SEQ_RANDOM_ACCESS, ELEM(CGP_TY_OPT_INT), INDEXES("5MaybeV", "SiSgS"));
    CONFORM("Countdown", 'V', one, CGP_SEQ_SEQUENCE, ELEM(CGP_TY_INT), .next_fn = F("9CountdownV4nextSiSgyF"));
    CONFORM("WordIter", 'V', WORDS(16, 2, GP(0, 8), GP(8, 8)), CGP_SEQ_ITERATOR, ELEM(CGP_TY_STRING),
            .next_fn = F("8WordIterV4nextSSSgyF"));
    const CgpNominal *words = known(&k2, "ColM", "WordIter", 'V', WORDS(16, 2, GP(0, 8), GP(8, 8)));
    CONFORM("Words", 'V', one, CGP_SEQ_SEQUENCE, ELEM(CGP_TY_STRING), .iterator = words,
            .make_iterator_fn = F("5WordsV12makeIteratorAA8WordIterVyF"));
    CONFORM("Loops", 'V', one, CGP_SEQ_COLLECTION, ELEM(CGP_TY_STRING), .iterator = words,
            .make_iterator_fn = F("5LoopsV12makeIteratorAA8WordIterVyF"),
            INDEXES("5LoopsV", "SSS"), AFTER("5LoopsV"));
    CONFORM("Wrap", 'V', one, CGP_SEQ_SEQUENCE, STRUCT(&item),
            .make_iterator_fn = F("4WrapV12makeIterators08IndexingD0VySayAA4ItemVGGyF"));
    CONFORM("Ints", 'V', one, CGP_SEQ_SEQUENCE, ELEM(CGP_TY_INT),
            .make_iterator_fn = F("4IntsV12makeIterators08IndexingD0VySaySiGGyF"));
    /* The iterator's own conformance may come later. */
    CONFORM("Feed", 'C', one, CGP_SEQ_SEQUENCE, STRUCT(&item), .iterator = known(&k2, "ColM", "Gen", 'C', one),
            .make_iterator_fn = F("4FeedC12makeIteratorAA3GenCyF"));
    CONFORM("Gen", 'C', one, CGP_SEQ_ITERATOR, STRUCT(&item), .next_fn = F("3GenC4nextAA4ItemVSgyF"));
    CONFORM("WideIter", 'V', BY_ADDRESS(56), CGP_SEQ_ITERATOR, STRUCT(&wide), .next_fn = F("8WideIterV4nextAA0B0VSgyF"));
    CONFORM("Wides", 'V', BY_ADDRESS(48), CGP_SEQ_SEQUENCE, STRUCT(&wide),
            .iterator = known(&k2, "ColM", "WideIter", 'V', BY_ADDRESS(56)),
            .make_iterator_fn = F("5WidesV12makeIteratorAA8WideIterVyF"));
    CONFORM("Pears", 'V', WORDS(4, 1, GP(0, 4)), CGP_SEQ_SEQUENCE, STRUCT(&pair), .next_fn = F("5PearsV4nextAA4PairVSgyF"));
    CONFORM("Floats", 'V', WORDS(4, 1, FP(0, 4)), CGP_SEQ_SEQUENCE, ELEM(CGP_TY_FLOAT), .next_fn = F("6FloatsV4nextSfSgyF"));
    CONFORM("Bools", 'V', WORDS(1, 1, GP(0, 1)), CGP_SEQ_SEQUENCE, ELEM(CGP_TY_BOOL), .next_fn = F("5BoolsV4nextSbSgyF"));
    CONFORM("Holes", 'V', one, CGP_SEQ_SEQUENCE, ELEM(CGP_TY_OPT_STRING), .next_fn = F("5HolesV4nextSSSgSgyF"));
    CONFORM("Suits", 'V', one, CGP_SEQ_SEQUENCE, (&(const CgpField){ .name = "e", .kind = CGP_TY_RAW_ENUM, .nested_enum = &suit }),
            .next_fn = F("5SuitsV4nextAA4SuitOSgyF"));
    CONFORM("Dates", 'V', one, CGP_SEQ_SEQUENCE, ELEM(CGP_TY_DATE), .next_fn = F("5DatesV4next10Foundation4DateVSgyF"));

    /* Both the collection and its element from our own struct emitter */
    static CgpStructDesc row, table;
    emit_struct(mod, &row, "Row", (CgpField[]){ { .name = "n", .kind = CGP_TY_INT32 },
        { .name = "tags", .kind = CGP_TY_ARRAY_STRING }, { .name = "on", .kind = CGP_TY_BOOL } }, 3, false);
    emit_struct(mod, &table, "Table", (CgpField[]){ { .name = "names", .kind = CGP_TY_ARRAY_STRING },
        { .name = "on", .kind = CGP_TY_BOOL }, { .name = "off", .kind = CGP_TY_BOOL } }, 3, false);
    CgpNominal tn;
    CHECK(cgp_nominal_from_struct(&table, &tn) && tn.abi.nwords == 2 && tn.abi.words[1].size == 2);
    d = (CgpSequenceDesc){ .level = CGP_SEQ_RANDOM_ACCESS, .element = STRUCT(&row), .start_index_fn = "_$s4ColM5TableV10startIndexSivg",
                           .end_index_fn = "_$s4ColM5TableV8endIndexSivg", .subscript_fn = "_$s4ColM5TableVyAA3RowVSicig" };
    CHECK(cgp_conform_sequence(mod, &tn, &d));
    size_t len = mod->me.secs[mod->secs.text].len;
    CHECK(cgp_conform_sequence(mod, &tn, &d) && mod->me.secs[mod->secs.text].len == len); /* no-op */
#undef F
}

static void check_concrete_refusals(void) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Bad");
    Known k;
    const CgpNominal *n = known(&k, "Bad", "T", 'V', WORDS(8, 1, GP(0, 8)));
    CgpNominal b = *n;
    CgpErrorDesc raw = { .int_raw_wl = "_x" };
    CHECK(!cgp_conform_custom_string(mod, n, true, NULL, NULL, 0));
    CHECK(!cgp_conform_custom_string(mod, NULL, true, "_f", NULL, 0));
    b.ma_sym = NULL; /* no way to get the metadata */
    CHECK(!cgp_conform_custom_string(mod, &b, true, "_f", NULL, 0) && !cgp_conform_error(mod, &b, NULL, NULL, 0));
    b = *n;
    b.kind = 'P';
    CHECK(!cgp_conform_error(mod, &b, NULL, NULL, 0));
    b.kind = 'O';
    CHECK(!cgp_conform_error(mod, &b, &raw, NULL, 0)); /* the raw type is String */
    raw = (CgpErrorDesc){ .int_raw_wl = "_x", .raw_kind = CGP_RAW_INT, .custom_ns = true };
    CHECK(!cgp_conform_error(mod, &b, &raw, NULL, 0));
    CgpStructDesc unnamed = { .name = "S" };
    const CgpField in = { .kind = CGP_TY_INT }, opt = { .kind = CGP_TY_OPT_INT }, st = { .kind = CGP_TY_STRUCT, .nested_struct = &unnamed };
    CgpSequenceDesc d = { .level = CGP_SEQ_SEQUENCE, .element = &in };
    CHECK(!cgp_conform_sequence(mod, n, NULL) && !cgp_conform_sequence(mod, n, &d)); /* neither next nor makeIterator */
    d.next_fn = "_n";
    d.element = NULL;
    CHECK(!cgp_conform_sequence(mod, n, &d));
    d.element = &opt; /* Int?? */
    CHECK(!cgp_conform_sequence(mod, n, &d));
    d.element = &st;
    CHECK(!cgp_conform_sequence(mod, n, &d));
    d = (CgpSequenceDesc){ .level = CGP_SEQ_COLLECTION, .element = &in, .start_index_fn = "_s", .end_index_fn = "_e", .subscript_fn = "_g" };
    CHECK(!cgp_conform_sequence(mod, n, &d)); /* no index(after:) */
    d.index_after_fn = "_a";
    d.level = CGP_SEQ_BIDIRECTIONAL;
    CHECK(!cgp_conform_sequence(mod, n, &d)); /* no index(before:) */
    d.level = CGP_SEQ_RANDOM_ACCESS;
    d.subscript_fn = NULL;
    CHECK(!cgp_conform_sequence(mod, n, &d));
    /* An initializer whose name does not fit in the mangler */
    CgpStructDesc *wide = calloc(1, sizeof(*wide));
    char names[60][40];
    CHECK(wide);
    wide->name = "Wide";
    wide->is_public = wide->emit_memberwise_init = true;
    wide->nfields = 60;
    for (int i = 0; i < 60; i++) {
        /* No word repeats, so that mangling cannot shorten the names. */
        snprintf(names[i], sizeof(names[i]), "%c%cxxxxxxxxxxxxxxxxxxxxxxxx", 'a' + i % 26, 'a' + i / 26);
        wide->fields[i] = (CgpField){ .name = names[i], .kind = CGP_TY_INT, .is_var = true };
    }
    CHECK(!cgp_emit_codable_struct(mod, wide));
    CHECK(!mod->header_emitted && mod->me.secs[mod->secs.text].len == 0);
    wide->nfields = 20;
    CHECK(cgp_emit_codable_struct(mod, wide));
    free(wide);
    cg_mod_free(mod);
    free(mod);
}

int main(int argc, char **argv) {
    char scratch[] = "/tmp/pareto-v2.XXXXXX";
    const char *keep = argc == 3 && !strcmp(argv[1], "--keep") ? argv[2] : NULL;
    if (keep) CHECK(mkdir(keep, 0755) == 0 && chdir(keep) == 0);
    else CHECK(mkdtemp(scratch) && chdir(scratch) == 0);
    setvbuf(stdout, NULL, _IOLBF, 0);

    check_generic_refusals();
    static const Case generic = {
        "GenM", "-enable-library-evolution", gen_module, NULL, NULL, gen_client, emit_generic };
    static const Case errors = { "ErrM", "", err_types, err_extra, err_bodies, err_client, emit_errors };
    static const Case collections = { "ColM", "", col_types, col_extra, col_bodies, col_client, emit_collections };
    check_concrete_refusals();
    run_case(&errors);
    run_case(&collections);
    run_case(&generic);

    if (!keep) {
        char cmd[64];
        CHECK(chdir("/") == 0);
        snprintf(cmd, sizeof(cmd), "rm -rf %s", scratch);
        CHECK(system(cmd) == 0);
    }
    printf("test_ext_pareto_v2: all passed, %d checks\n", g_checks);
    return 0;
}
