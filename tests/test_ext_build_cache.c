/* Link with tools/build_cache.c, compiler/{arena,lexer,ast,parser}.c and pthreads. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#include "../tools/build_cache.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "cache check failed at %d: %s\n", __LINE__, #c); exit(1); \
} } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static BCDigest hash(const char *s) { return bc_sha256(s, strlen(s)); }
static bool same(BCDigest a, BCDigest b) { return !memcmp(a.bytes, b.bytes, sizeof(a.bytes)); }

static void vector(BCDigest digest, const char *expected) {
    char hex[65];
    bc_hex(digest, hex);
    CHECK(!strcmp(hex, expected));
}

static void check_keys(void) {
    vector(bc_sha256(NULL, 0), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    vector(hash("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    vector(hash("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    char *million = malloc(1000000);
    CHECK(million);
    memset(million, 'a', 1000000);
    vector(bc_sha256(million, 1000000), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    free(million);

    BCDigest src = hash("f(x)"), cfg = hash("-O"), base, key;
    BCKeyInput inputs[] = {{"B", hash("beta")}, {"A", hash("alpha")}};
    BCKeyInput rev[] = {inputs[1], inputs[0]};
    CHECK(bc_make_key("Unit", src, cfg, inputs, 2, &base) == BC_OK);
    CHECK(!strcmp(inputs[0].name, "B"));
    CHECK(bc_make_key("Unit", src, cfg, rev, 2, &key) == BC_OK && same(key, base));
    CHECK(bc_make_key("Unit", src, cfg, NULL, 0, &key) == BC_OK && !same(key, base));
    CHECK(bc_make_key("Next", src, cfg, rev, 2, &key) == BC_OK && !same(key, base));
    CHECK(bc_make_key("Unit", hash("f(y)"), cfg, rev, 2, &key) == BC_OK && !same(key, base));
    CHECK(bc_make_key("Unit", src, hash("-g"), rev, 2, &key) == BC_OK && !same(key, base));
    rev[0].digest = hash("changed");
    CHECK(bc_make_key("Unit", src, cfg, rev, 2, &key) == BC_OK && !same(key, base));
    rev[0].name = rev[1].name;
    CHECK(bc_make_key("Unit", src, cfg, rev, 2, &key) == BC_INVALID);
    CHECK(bc_make_key("Unit", src, cfg, NULL, 1, &key) == BC_INVALID);
}

enum { PAYLOAD = 2048, LIMIT = 2 * (PAYLOAD + 160), WORKERS = 4, ROUNDS = 8 };

static BuildCache *open_cache(void) {
    BuildCache *cache = NULL;
    CHECK(bc_open(".", LIMIT, &cache) == BC_OK && cache);
    return cache;
}

/* Vary sizes and bytes across writers. The first byte identifies all three
 * components and their dependency digest, even if another writer won. */
static BCArtifacts packet(unsigned char *data, unsigned tag) {
    size_t size = PAYLOAD - 91 * (tag & 1u);
    for (size_t i = 0; i < size; ++i) data[i] = (unsigned char)(tag + 17 * i);
    BCArtifacts bundle = {
        .object = {data, size - 360}, .rapidmod = {data + size - 360, 256},
        .swiftinterface = {data + size - 104, 104}, .dependency_hash = bc_sha256(data, size)
    };
    return bundle;
}

static void put(BuildCache *cache, BCDigest key, unsigned tag) {
    unsigned char data[PAYLOAD];
    BCArtifacts record = packet(data, tag);
    CHECK(bc_put(cache, key, &record) == BC_OK);
}

static bool matches(BCBytes a, BCBytes b) {
    return a.data && a.size == b.size && !memcmp(a.data, b.data, a.size);
}

static void verify(BuildCache *cache, BCDigest key, unsigned expected) {
    BCArtifacts got = {0};
    CHECK(bc_get(cache, key, &got) == BC_OK && got.object.data && got.object.size);
    unsigned tag = *(const unsigned char *)got.object.data;
    CHECK(expected ? tag == expected : (tag > 0 && tag <= WORKERS * ROUNDS));
    unsigned char data[PAYLOAD];
    BCArtifacts want = packet(data, tag);
    CHECK(matches(got.object, want.object) && matches(got.rapidmod, want.rapidmod));
    CHECK(matches(got.swiftinterface, want.swiftinterface) && same(got.dependency_hash, want.dependency_hash));
    bc_artifacts_free(&got);
}

static BCStats stats(BuildCache *cache) {
    BCStats s = {0};
    CHECK(bc_stats(cache, &s) == BC_OK && s.bytes <= LIMIT);
    return s;
}

static void check_storage(void) {
    BuildCache *cache = open_cache();
    BCDigest a = hash("A"), b = hash("B"), c = hash("C");
    BCArtifacts out = {0};
    CHECK(!stats(cache).entries && bc_get(cache, a, &out) == BC_MISS);
    put(cache, a, 2);
    BCStats first = stats(cache);
    CHECK(first.entries == 1 && first.misses == 1 && first.writes == 1);
    CHECK(first.bytes > PAYLOAD && first.bytes <= PAYLOAD + 160);
    put(cache, a, 2);
    CHECK(stats(cache).entries == 1 && stats(cache).bytes == first.bytes);
    put(cache, b, 4);
    verify(cache, a, 2);
    bc_close(cache);

    cache = open_cache();
    put(cache, c, 6);
    CHECK(bc_get(cache, b, &out) == BC_MISS);
    verify(cache, a, 2);
    verify(cache, c, 6);
    BCStats s = stats(cache);
    CHECK(s.entries == 2 && s.bytes == 2 * first.bytes && s.evictions == 1);
    CHECK(s.hits == 2 && s.misses == 1 && s.writes == 1 && !s.corruptions);
    put(cache, c, 7);
    CHECK(stats(cache).entries == 2 && stats(cache).bytes == s.bytes - 91);
    unsigned char large[LIMIT] = {0};
    BCArtifacts huge = {.object = {large, sizeof(large)}};
    CHECK(bc_put(cache, c, &huge) == BC_TOO_LARGE);
    verify(cache, c, 7);
    verify(cache, a, 2);
    CHECK(bc_remove(cache, a) == BC_OK && bc_remove(cache, a) == BC_MISS);
    CHECK(bc_remove(cache, c) == BC_OK && !stats(cache).bytes);

    char name[68];
    bc_hex(a, name);
    memcpy(name + 64, ".bc", 4);
    for (int i = 0; i < 3; ++i) {
        put(cache, a, 2);
        struct stat st;
        CHECK(!stat(name, &st) && (uint64_t)st.st_size == first.bytes);
        if (i < 2) {
            CHECK(!truncate(name, i ? st.st_size - 1 : 7));
        } else {
            FILE *f = fopen(name, "r+b");
            CHECK(f && !fseek(f, -1, SEEK_END));
            int byte = fgetc(f);
            CHECK(byte != EOF && !fseek(f, -1, SEEK_END) && fputc(byte ^ 1, f) != EOF);
            CHECK(!fclose(f));
        }
        CHECK(bc_get(cache, a, &out) == BC_CORRUPT && !out.storage);
        CHECK(bc_get(cache, a, &out) == BC_MISS && !out.storage);
    }
    s = stats(cache);
    CHECK(!s.entries && !s.bytes && s.corruptions == 3);
    /* Replacing a damaged record must not double-count the old payload. */
    put(cache, a, 2);
    CHECK(!truncate(name, 12));
    put(cache, a, 4);
    CHECK(stats(cache).entries == 1 && stats(cache).bytes == first.bytes);
    bc_close(cache);
    /* Interrupted publication leaves the previous record and a torn index. */
    FILE *pending = fopen(".bc.pending", "wb");
    CHECK(pending && fputs("partial", pending) >= 0 && !fclose(pending));
    CHECK(!truncate(".bc.lock", 7));
    cache = open_cache();
    CHECK(access(".bc.pending", F_OK) && errno == ENOENT);
    verify(cache, a, 4);
    CHECK(stats(cache).entries == 1 && stats(cache).bytes == first.bytes);
    CHECK(bc_remove(cache, a) == BC_OK);
    bc_close(cache);
}

extern char **environ;
static char test_program[PATH_MAX];
typedef struct { BuildCache *shared; int gate; } Worker;

static void *race(void *arg) {
    Worker *w = arg;
    unsigned char id;
    CHECK(read(w->gate, &id, 1) == 1 && id < WORKERS);
    BuildCache *cache = w->shared ? w->shared : open_cache();
    BCDigest key = hash("contended");
    for (unsigned round = 1; round <= ROUNDS; ++round) {
        put(cache, key, id * ROUNDS + round);
        verify(cache, key, 0);
    }
    if (!w->shared) bc_close(cache);
    return NULL;
}

/* Processes open independent handles. Threads share a single handle. */
static void check_race(bool threads) {
    int gate[2];
    CHECK(!pipe(gate));
    BuildCache *cache = threads ? open_cache() : NULL;
    pid_t pids[WORKERS];
    pthread_t ids[WORKERS];
    Worker work = {cache, gate[0]};
    unsigned char tokens[WORKERS];
    posix_spawn_file_actions_t actions;
    if (!threads) {
        CHECK(!posix_spawn_file_actions_init(&actions));
        CHECK(!posix_spawn_file_actions_adddup2(&actions, gate[0], STDIN_FILENO));
        CHECK(!posix_spawn_file_actions_addclose(&actions, gate[1]));
    }
    for (unsigned i = 0; i < WORKERS; ++i) {
        tokens[i] = (unsigned char)i;
        if (threads) {
            CHECK(!pthread_create(&ids[i], NULL, race, &work));
        } else {
            char *args[] = {test_program, "--writer", NULL};
            CHECK(!posix_spawn(&pids[i], test_program, &actions, NULL, args, environ));
        }
    }
    if (!threads) CHECK(!posix_spawn_file_actions_destroy(&actions));
    CHECK(write(gate[1], tokens, sizeof(tokens)) == (ssize_t)sizeof(tokens) && !close(gate[1]));
    for (unsigned i = 0; i < WORKERS; ++i) {
        if (threads) {
            CHECK(!pthread_join(ids[i], NULL));
        } else {
            int status;
            pid_t child;
            do child = waitpid(pids[i], &status, 0); while (child < 0 && errno == EINTR);
            CHECK(child == pids[i] && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
    }
    CHECK(!close(gate[0]));
    if (!cache) cache = open_cache();
    BCStats s = stats(cache);
    CHECK(s.entries == 1 && !s.misses && !s.corruptions && !s.evictions);
    CHECK(s.hits == (threads ? WORKERS * ROUNDS : 0) && s.writes == s.hits);
    verify(cache, hash("contended"), 0);
    CHECK(bc_remove(cache, hash("contended")) == BC_OK);
    bc_close(cache);
}

static BCFingerprint fingerprint(const char *src) {
    BCFingerprint f = {0};
    CHECK(bc_swift_fingerprint(src, strlen(src), &f) == BC_OK);
    CHECK(same(f.source, hash(src)) && !f.conservative && f.count && f.declarations);
    for (size_t i = 1; i < f.count; ++i)
        CHECK(strcmp(f.declarations[i-1].name, f.declarations[i].name) < 0);
    return f;
}

static BCDigest lookup(const BCFingerprint *f, const char *name) {
    for (size_t i = 0; i < f->count; ++i)
        if (!strcmp(f->declarations[i].name, name)) return f->declarations[i].digest;
    fprintf(stderr, "missing declaration %s\n", name);
    exit(1);
}

static void edit(const char *name, const char *before, const char *after, bool exported) {
    BCFingerprint a = fingerprint(before), b = fingerprint(after);
    CHECK(!same(a.implementation, b.implementation));
    CHECK(same(a.surface, b.surface) == !exported);
    CHECK(same(lookup(&a, name), lookup(&b, name)) == !exported);
    bc_fingerprint_free(&a);
    bc_fingerprint_free(&b);
}

static void check_fingerprints(void) {
    edit("pick", "public func pick(_ n: Int) -> Int { n }\n",
         "public func pick(_ n: Int) -> Int { n }\npublic func pick(_ s: String) -> String { s }\n", true);
    edit("inc", "@inlinable public func inc(_ x: Int) -> Int { x + 1 }\n",
         "@inlinable public func inc(_ x: Int) -> Int { x + 2 }\n", true);
    edit("inc", "public func inc(_ x: Int = 1) -> Int { x + 1 }\n",
         "public func inc(_ x: Int = 2) -> Int { x + 1 }\n", true);
    edit("map", "public func map(_ f: (Int) -> Int = { $0 + 1 }) -> Int { f(1) }\n",
         "public func map(_ f: (Int) -> Int = { $0 + 2 }) -> Int { f(1) }\n", true);
    edit("run", "public func run() -> Int { let f = { 1 }; return f() }\n",
         "public func run() -> Int { let f = { 2 }; return f() }\n", false);
    edit("Box", "public struct Box { private struct S { let a: Int }; private let s: S }\n",
         "public struct Box { private struct S { let a: Bool }; private let s: S }\n", true);
    edit("Box.tail", "private typealias Word = Int\nstruct Box { private let head: Word; let tail: Int }\n",
         "private typealias Word = (Int, Int)\nstruct Box { private let head: Word; let tail: Int }\n", true);
    BCFingerprint hidden = fingerprint("fileprivate struct Word { var bits: Int }\n"
                                       "struct Box { private let head: Word; let tail: Int }\n");
    CHECK(hidden.count == 2 && !strcmp(hidden.declarations[0].name, "Box") &&
          !strcmp(hidden.declarations[1].name, "Box.tail"));
    bc_fingerprint_free(&hidden);
    edit("report", "@inlinable public func report() -> Int { return #line }\n",
         "\n@inlinable public func report() -> Int { return #line }\n", true);
    edit("limit", "#if FLAG\npublic let limit = 42\n#endif\n",
         "#if OTHER\npublic let limit = 42\n#endif\n", true);
    edit("Box.load", "public struct Box { public func load() async throws -> Int { 1 } }\n",
         "public struct Box { public func load() async throws -> Int { 2 } }\n", false);
    BCFingerprint a = fingerprint("public func f(_ i: Int) -> Int { i + 1 }\n");
    BCFingerprint b = fingerprint("public /* comment */ func f(_ i:Int)->Int{i+1}\n");
    CHECK(same(a.surface, b.surface) && same(a.implementation, b.implementation));
    bc_fingerprint_free(&a);
    bc_fingerprint_free(&b);
    const char broken[] = "public struct Broken {\n";
    BCFingerprint f = {0};
    CHECK(bc_swift_fingerprint(broken, sizeof(broken) - 1, &f) == BC_OK && f.conservative);
    CHECK(same(f.source, hash(broken)) && same(f.implementation, f.source) && same(f.surface, f.source));
    bc_fingerprint_free(&f);
}

enum { LEAF, TAIL, RELAY, OTHER, WHOLE, MEMBER, ADD, ROOT, UNITS };

static void expect_plan(const BCUnit *old, size_t nold, const BCUnit *now, size_t n,
                        bool exact, const unsigned *want, int line) {
    unsigned reasons[UNITS];
    BCBuildKey a[UNITS], b[UNITS];
    memset(reasons, 0xff, sizeof(reasons));
    CHECK(bc_plan(old, nold, now, n, exact, reasons) == BC_OK);
    CHECK(bc_compute_keys(old, nold, exact, a) == BC_OK);
    CHECK(bc_compute_keys(now, n, exact, b) == BC_OK);
    for (size_t i = 0; i < n; ++i) {
        if (reasons[i] != want[i]) {
            fprintf(stderr, "plan at %d for %s: expected %u, got %u\n", line, now[i].name, want[i], reasons[i]);
            exit(1);
        }
        for (size_t j = 0; j < nold; ++j) {
            if (strcmp(old[j].name, now[i].name)) continue;
            CHECK(same(a[j].key, b[i].key) == (want[i] == BC_UNCHANGED));
            CHECK(same(a[j].dependency_hash, b[i].dependency_hash) == !(want[i] & BC_DEPENDENCY));
        }
    }
}

#define API(label, delta, target, hidden) \
    "public func add(" label " x: Int) -> Int { x + " delta " }\n" \
    "public func keep() -> Int { 7 }\n" \
    "public struct Point { public func move(" target " x: Int) -> Int { x } }\n" \
    "private func helper() -> Int { " hidden " }\n"
#define BASE API("_", "1", "_", "8")
#define EXPECT(exact, ...) expect_plan(old, UNITS, now, UNITS, exact, (unsigned[UNITS]){__VA_ARGS__}, __LINE__)

#define CASCADE [ADD] = BC_DEPENDENCY, [RELAY] = BC_DEPENDENCY, [TAIL] = BC_DEPENDENCY, [LEAF] = BC_DEPENDENCY
#define ALL_USERS CASCADE, [OTHER] = BC_DEPENDENCY, [MEMBER] = BC_DEPENDENCY, [WHOLE] = BC_DEPENDENCY

static void check_planner(void) {
    BCFingerprint base = fingerprint(BASE);
    BCFingerprint spaces = fingerprint(BASE "  \t\n");
    BCFingerprint comment = fingerprint("/* only a comment */\n" BASE);
    BCFingerprint private_edit = fingerprint(API("_", "1", "_", "9"));
    BCFingerprint body = fingerprint(API("_", "5", "_", "8"));
    BCFingerprint label = fingerprint(API("value", "1", "_", "8"));
    BCFingerprint move = fingerprint(API("_", "1", "to", "8"));
    CHECK(!same(lookup(&base, "add"), lookup(&label, "add")));
    CHECK(!same(lookup(&base, "Point.move"), lookup(&move, "Point.move")));
    CHECK(same(lookup(&base, "keep"), lookup(&label, "keep")));

    /* Add -> Tail -> Relay -> Add is a cycle. Leaf is downstream of it. */
    BCDigest cfg = hash("debug");
    const BCDependency via[] = {{"Core", "add"}, {"Tail", NULL}};
    const BCDependency reordered[] = {via[1], via[0], via[1]};
    const BCDependency changed[] = {{"Core", "keep"}, via[1]};
    const BCDependency edges[] = {
        {"Tail", NULL}, {"Relay", NULL}, {"Add", NULL},
        {"Core", "keep"}, {"Core", NULL}, {"Core", "Point.move"}
    };
    BCUnit now[UNITS] = {
        [LEAF] = {"Leaf", &base, cfg, edges + LEAF, 1},
        [TAIL] = {"Tail", &base, cfg, edges + TAIL, 1},
        [RELAY] = {"Relay", &base, cfg, edges + RELAY, 1},
        [OTHER] = {"Other", &base, cfg, edges + OTHER, 1},
        [WHOLE] = {"Whole", &base, cfg, edges + WHOLE, 1},
        [MEMBER] = {"Member", &base, cfg, edges + MEMBER, 1},
        [ADD] = {"Add", &base, cfg, via, COUNT(via)},
        [ROOT] = {"Core", &base, cfg, NULL, 0}
    };
    BCUnit old[UNITS];
    for (size_t i = 0; i < UNITS; ++i) old[UNITS - 1 - i] = now[i];
    now[ADD].dependencies = reordered;
    now[ADD].dependency_count = COUNT(reordered);
    EXPECT(false, 0);
    now[ROOT].fingerprint = &spaces;
    EXPECT(false, 0);
    EXPECT(true, [ROOT] = BC_IMPLEMENTATION);
    now[ROOT].fingerprint = &comment;
    EXPECT(false, 0);
    EXPECT(true, [ROOT] = BC_IMPLEMENTATION);
    now[ROOT].fingerprint = &private_edit;
    EXPECT(false, [ROOT] = BC_IMPLEMENTATION);
    now[ROOT].fingerprint = &body;
    EXPECT(false, [ROOT] = BC_IMPLEMENTATION);
    now[ROOT].fingerprint = &label;
    EXPECT(false, [ROOT] = BC_INTERFACE, [WHOLE] = BC_DEPENDENCY, CASCADE);
    now[ROOT].fingerprint = &move;
    EXPECT(false, [ROOT] = BC_INTERFACE, [WHOLE] = BC_DEPENDENCY, [MEMBER] = BC_DEPENDENCY);
    now[ROOT].configuration = hash("release");
    EXPECT(false, [ROOT] = BC_INTERFACE | BC_CONFIGURATION, ALL_USERS);
    now[ROOT].fingerprint = &base;
    EXPECT(false, [ROOT] = BC_CONFIGURATION, ALL_USERS);
    now[ROOT].configuration = cfg;
    now[ADD].dependencies = changed;
    now[ADD].dependency_count = COUNT(changed);
    EXPECT(false, CASCADE);
    now[ADD].dependencies = via;
    expect_plan(old, UNITS, now, UNITS - 1, false, (unsigned[UNITS]){ALL_USERS}, __LINE__);
    expect_plan(old + 1, UNITS - 1, now, UNITS, false,
                (unsigned[UNITS]){[ROOT] = BC_ADDED, ALL_USERS}, __LINE__);
    now[ROOT].name = "Tail";
    BCBuildKey keys[UNITS];
    unsigned reasons[UNITS];
    CHECK(bc_compute_keys(now, UNITS, false, keys) == BC_INVALID);
    CHECK(bc_plan(old, UNITS, now, UNITS, false, reasons) == BC_INVALID);

    BCFingerprint *all[] = {&base, &spaces, &comment, &private_edit, &body, &label, &move};
    for (size_t i = 0; i < COUNT(all); ++i) bc_fingerprint_free(all[i]);
}

static BCBytes source_bytes(const char *s) { return (BCBytes){s, strlen(s)}; }

/* The driver infers these edges from the source. A caller can depend on a
 * declaration it cannot name, either directly or through another file. */
static void check_inferred(int line, const char *before, const char *after,
                           const char *middle, const char *reader, bool invalidate) {
    const char *names[] = {"Input.swift", "Middle.swift", "Reader.swift", "Independent.swift"};
    BCBytes sources[] = {{0}, source_bytes(middle), source_bytes(reader),
                         source_bytes("func independent() -> Int { 123 }\n")};
    BCBuildKey old[COUNT(names)], now[COUNT(names)];
    for (int exact = 0; exact <= 1; ++exact) {
        sources[0] = source_bytes(before);
        CHECK(bc_swift_units(names, sources, COUNT(names), hash("debug"), exact, old) == BC_OK);
        sources[0] = source_bytes(after);
        CHECK(bc_swift_units(names, sources, COUNT(names), hash("debug"), exact, now) == BC_OK);
        CHECK(!same(old[0].key, now[0].key));
        if (same(old[2].key, now[2].key) == invalidate ||
            same(old[2].dependency_hash, now[2].dependency_hash) == invalidate) {
            fprintf(stderr, "inferred dependency at %d: expected reader %s\n",
                    line, invalidate ? "rebuild" : "reuse");
            exit(1);
        }
        CHECK(same(old[3].key, now[3].key));
    }
}

#define FIELD "struct Packet { private var head: Width; var tail: Int }\n"
#define READ "func readTail(_ value: Packet) -> Int { value.tail }\n"
#define INFERRED "struct Packet { private var head = size(); var tail = 1 }\n"
static void check_inferred_dependencies(void) {
    check_inferred(__LINE__, "private struct Width { var first: Int }\n" FIELD,
                   "private struct Width { var first: Int; var second: Int }\n" FIELD, "", READ, true);
    check_inferred(__LINE__, "fileprivate struct Width { var first = 1 }\n"
                   "struct Packet { fileprivate var head = Width(); var tail = 1 }\n",
                   "fileprivate struct Width { var first = 1; var second = 2 }\n"
                   "struct Packet { fileprivate var head = Width(); var tail = 1 }\n", "", READ, true);
    check_inferred(__LINE__, "private enum Width { case one(Int) }\n" FIELD,
                   "private enum Width { case one(Int, Int) }\n" FIELD, "", READ, true);
    check_inferred(__LINE__, "private typealias Width = Int\n" FIELD,
                   "private typealias Width = (Int, Int)\n" FIELD, "", READ, true);
    check_inferred(__LINE__, "private func size() -> Int { 0 }\n" INFERRED,
                   "private func size() -> (Int, Int) { (0, 0) }\n" INFERRED, "", READ, true);
    check_inferred(__LINE__, "private struct Factory { static func size() -> Int { 0 } }\nlet seed = Factory.size()\n",
                   "private struct Factory { static func size() -> Double { 0 } }\nlet seed = Factory.size()\n",
                   "", "func use() { print(seed) }\n", true);
    check_inferred(__LINE__, "private let seed = 1\nlet value = seed\n",
                   "private let seed = 1.5\nlet value = seed\n", "", "func use() { print(value) }\n", true);
    check_inferred(__LINE__, "struct Width { var first: Int }\n" FIELD,
                   "struct Width { var first: Int; var second: Int }\n" FIELD, "", READ, true);
    check_inferred(__LINE__, "struct Storage { var first: Int }\n",
                   "struct Storage { var first: Int; var second: Int }\n",
                   "private typealias Width = Storage\n" FIELD, READ, true);
    check_inferred(__LINE__, "private func size() -> Int { first() }\n" INFERRED,
                   "private func size() -> Int { second() }\n" INFERRED,
                   "func first() -> Int { 1 }\nfunc second() -> Int { 2 }\n", READ, false);
    check_inferred(__LINE__, "private var size: Int { first() }\nlet seed = size\n",
                   "private var size: Int { second() }\nlet seed = size\n",
                   "func first() -> Int { 1 }\nfunc second() -> Int { 2 }\n",
                   "func use() { print(seed) }\n", false);
    check_inferred(__LINE__, "private var size: Int { get { first() } }\nlet seed = size\n",
                   "private var size: Int { get { second() } }\nlet seed = size\n",
                   "func first() -> Int { 1 }\nfunc second() -> Int { 2 }\n",
                   "func use() { print(seed) }\n", false);
}

/* Deep graphs exercise the iterative component walk and stable input order. */
static void check_chain(void) {
    enum { N = 10000 };
    BCUnit *a = calloc(N, sizeof(*a)), *b = calloc(N, sizeof(*b));
    BCDependency *links = calloc(N, sizeof(*links));
    char (*names)[16] = calloc(N, sizeof(*names));
    unsigned *changes = calloc(N, sizeof(*changes));
    CHECK(a && b && links && names && changes);
    BCFingerprint base = fingerprint("public func run() -> Int { 1 }\n");
    BCFingerprint body = fingerprint("public func run() -> Int { 2 }\n");
    BCFingerprint api = fingerprint("public func run() -> Bool { true }\n");
    for (size_t i = 0; i < N; ++i) {
        snprintf(names[i], sizeof(names[i]), "u%05zu", i);
        links[i] = (BCDependency){names[i ? i-1 : N-1], "run"};
        a[i] = (BCUnit){.name = names[i], .fingerprint = &base,
                        .dependencies = &links[i], .dependency_count = i != 0};
        b[N-1-i] = a[i];
    }
    b[N-1].fingerprint = &body;
    CHECK(bc_plan(a, N, b, N, false, changes) == BC_OK);
    CHECK(changes[N-1] == BC_IMPLEMENTATION);
    for (size_t i = 0; i < N-1; ++i) CHECK(changes[i] == BC_UNCHANGED);
    b[N-1].fingerprint = &api;
    CHECK(bc_plan(a, N, b, N, false, changes) == BC_OK);
    CHECK(changes[N-1] == BC_INTERFACE);
    for (size_t i = 0; i < N-1; ++i) CHECK(changes[i] == BC_DEPENDENCY);
    a[0].dependency_count = b[N-1].dependency_count = 1;
    CHECK(bc_plan(a, N, b, N, false, changes) == BC_OK);
    for (size_t i = 0; i < N; ++i) CHECK(changes[i] & BC_DEPENDENCY);
    bc_fingerprint_free(&base);
    bc_fingerprint_free(&body);
    bc_fingerprint_free(&api);
    free(a);
    free(b);
    free(links);
    free(names);
    free(changes);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--writer")) {
        Worker w = {NULL, STDIN_FILENO};
        race(&w);
        return 0;
    }
    CHECK(argc == 1 && realpath(argv[0], test_program));
    char dir[] = "/tmp/build-cache.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    check_keys();
    check_storage();
    check_race(false);
    check_race(true);
    check_fingerprints();
    check_planner();
    check_inferred_dependencies();
    check_chain();
    CHECK(!unlink(".bc.lock") || errno == ENOENT);
    CHECK(!chdir("/") && !rmdir(dir));
    puts("Verified cache keys, storage, concurrent reads and writes, and incremental Swift rebuilds");
    return 0;
}
