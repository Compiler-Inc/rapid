/*
 * test_wave30_decls.c — an object must hold code for every declaration of its file.
 *   1. swiftc's own objects pass, so the check asks for nothing that Swift does not provide.
 *   2. Without any one of the functions, initializers, accessors and default values in them, they are refused.
 *   3. In a module of one file only the public part is asked for: nothing else can be used from outside.
 * With arguments <object> <index> <source>...: check one object and print the reason if it is refused.
 */
#include "../compiler/sema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool sema_verify_object_types(const SemaContext *ctx, size_t file_idx, const char *obj_path,
                              char *reason, size_t rcap);

static int g_pass = 0, g_fail = 0;

static void check(bool cond, const char *name, const char *detail) {
    printf(cond ? "PASS: %s\n" : "FAIL: %s (%s)\n", name, detail);
    if (cond) g_pass++;
    else g_fail++;
}

static bool open_module(SemaContext *ctx, SemaOptions *opts, const char *const *src, size_t count) {
    memset(opts, 0, sizeof(*opts));
    opts->module_name = "Main";
    opts->target = SEMA_TARGET_MACOS;
    opts->minos_ver = sema_encode_version("15.0");
    opts->sdk_ver = sema_encode_version("15.0");
    opts->enable_testing = true;
    sema_init(ctx, opts);
    return sema_load_inputs(ctx, src, count) && sema_resolve(ctx);
}

static const char *const kFiles[] = {
    /* functions, labels, default values, operators, globals */
    "func plain() {}\nfunc over(_ a: Int) -> Int { a }\nfunc over(_ a: String) -> Int { 1 }\nfunc over(a: Int) -> Int { a }\n"
    "func over() -> Int { 0 }\nfunc defaults(_ a: Int = 1, b: String = \"x\", c c2: [Int] = []) -> Int { a }\n"
    "func generic<T: Equatable>(_ a: T, other: T) -> Bool { a == other }\nfunc fails() throws -> Int { 1 }\n"
    "func waits() async throws -> Int { 1 }\nfunc many(_ a: Int...) {}\nfunc change(_ a: inout Int) {}\n"
    "func outer() -> Int { func inner() -> Int { 1 }; return inner() }\n"
    "func opaque() -> some Equatable { 1 }\nprivate func hidden(_ a: Int) -> Int { a }\nfunc uses() -> Int { hidden(1) }\n"
    "infix operator <+>\nfunc <+> (a: Int, b: Int) -> Int { a + b }\nprefix operator ^^\nprefix func ^^ (a: Int) -> Int { a }\n"
    "let global = 4\nvar text = \"abc\"\nvar computed: Int { 3 }\nvar both: Int { get { 1 } set {} }\n"
    "private var own = [1]\nlet (left, right) = (1, \"b\")\npublic func shown() {}\n",
    /* value types */
    "struct Point: Equatable { var x = 1.0; let y: Double; private var z = 0; private(set) var w = 1\n"
    "  init(y: Double) { self.y = y }\n  init?(text: String) { return nil }\n  init() { y = 0 }\n  init(_ a: Int, _ b: Int) { y = 0 }\n"
    "  static func + (a: Point, b: Point) -> Point { a }\n  static prefix func - (a: Point) -> Point { a }\n"
    "  func length(of n: Int = 2) -> Double { x }\n  mutating func move(by n: Double) { x += n }\n  static func make() -> Point { Point() }\n"
    "  static let zero = Point()\n  static var shared = 3\n  static var both: Int { get { 1 } set {} }\n"
    "  var sum: Double { x + y }\n  var twice: Double { get { x } set { x = newValue } }\n"
    "  var watched = 1 { didSet { print(oldValue) } }\n"
    "  struct Inner { var a: Int; func f() {}\n    enum Deep { case p, q; var name: String { \"n\" } } }\n"
    "  private func own() -> Int { 1 }\n  func callsOwn() -> Int { own() } }\n"
    "extension Point { func more() {}\n  init(more: Int) { y = 1 }\n  var extra: Int { 1 }\n  static func * (a: Point, b: Double) -> Point { a } }\n"
    "enum Shape { case circle(Double), none\n  func area() -> Double { 1 }\n  var isNone: Bool { true }\n  static let all = 2\n"
    "  mutating func reset() { self = .none }\n  init(r: Double) { self = .circle(r) } }\n"
    "struct Box<T> { var value: T; func get() -> T { value }\n  init(value: T) { self.value = value }\n  func map<U>(_ f: (T) -> U) -> Box<U> { Box<U>(value: f(value)) } }\n",
    /* generic types: their conformances, and extensions with conditions */
    "protocol Own { func f() }\nprotocol BoxOwner {}\nstruct Box<T> { var v: T }\n"
    "extension Box: Equatable where T: Equatable { static func == (a: Box<T>, b: Box<T>) -> Bool { a.v == b.v }\n"
    "  func same(_ o: Box<T>) -> Bool { self == o } }\nextension Box: Own where T: Own { func f() { v.f() } }\n"
    "extension Box: BoxOwner {}\nextension Box where T == Int { var twice: Int { v * 2 }\n  func same(_ o: Int) -> Bool { v == o } }\n"
    "extension Own where Self: Equatable { func both() {} }\n"
    "struct Gen<A: Own, B>: Own, Sendable where B: Sendable, A: Sendable { let a: A; let b: B; func f() {} }\n"
    "enum Res<T>: Error { case ok(T), bad }\nclass Base<T> { init() {} }\n"
    "final class Ref<T>: Base<T>, Own, Hashable { override init() { super.init() }\n  func f() {}\n"
    "  static func == (a: Ref, b: Ref) -> Bool { true }\n  func hash(into h: inout Hasher) {} }\n"
    "struct Wrap<T: Codable>: Codable { var t: T }\n"
    "struct It<T>: IteratorProtocol { mutating func next() -> T? { nil } }\n"
    "struct Keep<T> { let a = 1; var b = 2, e: T; private(set) var f: [T]; var d: Int { 1 }\n  static var s: Int { 2 }\n"
    "  var w = 3 { didSet {} } }\nstruct In<T> { var n: T; var o: T?; var p = 1, q = 2; let boxOwner: Int }\nstruct Priv<T> { private var c: T?; var g: Int }\n"
    "struct Shut<T> { fileprivate var c: T; var g: Int }\n"
    "struct Two<A: Hashable, B>: Hashable where B: Hashable { var a: A; var b: B }\n",
    /* classes, actors, protocols and types of other modules */
    "class Animal { var name: String; let legs: Int; private var age = 1\n  static var count = 0\n"
    "  init(name: String, legs: Int = 4) { self.name = name; self.legs = legs }\n  convenience init() { self.init(name: \"a\") }\n"
    "  func speak() -> String { name }\n  class func kind() -> Int { 1 }\n  var loud: String { get { name } set { name = newValue } }\n"
    "  weak var friend: Animal?\n  deinit { print(name) } }\n"
    "final class Dog: Animal { override func speak() -> String { \"w\" }\n  override var name: String { didSet { print(oldValue) } }\n  var tricks = [Int]() }\n"
    "import Foundation\nclass Obj: NSObject { var n = 1; func f() {} }\nclass Puppy: Dog2 {}\nclass Dog2: Plain { let z = 1 }\n"
    "class Plain { var x = 1 }\nactor Counter { var n = 0\n  func add() { n += 1 }\n  nonisolated func id() -> Int { 1 } }\n"
    "protocol Holder { associatedtype Item\n  func take() -> Item }\nprotocol Same: Equatable { func one() -> Int }\n"
    "struct Bag: Holder { func take() -> Int { 1 } }\nstruct Twin: Same { func one() -> Int { 1 } }\n"
    "protocol Empty {}\nprotocol Send: Sendable {}\nprotocol Mark: AnyObject, Sendable { typealias N = Int }\nprotocol Bound: AnyObject {}\nprotocol Child: Named {}\nstruct None: Empty {}\n"
    "struct Card: Named { let title: String }\n"
    "protocol Named { var title: String { get }\n  func greet() }\n"
    "extension Named { func greet() { print(title) }\n  var short: Int { 1 }\n  static func build() {} }\n"
    "extension Int { func plus(_ n: Int) -> Int { self + n }\n  var half: Int { self / 2 }\n  static let big = 9\n  init(words w: String) { self = 1 } }\n"
    "extension String { func shout(_ n: Int = 1) -> String { self } }\nextension UInt8 { var bit: Bool { true } }\n"
    "private struct Secret { var s = 1; func f() -> Int { s } }\nfunc reveal() -> Int { Secret().f() }\n",
};

static bool build(const char *dir, size_t i) {
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s' && cd '%s' && printf 'let unused = 1\\n' > other.swift && swiftc -c f%zu.swift other.swift "
             "-module-name Main -swift-version 5 -Onone -enable-testing 2>err%zu.txt", dir, dir, i, i);
    return system(cmd) == 0;
}

/* Symbols that carry the code of a declaration, unless it is local to a body or made for the runtime. */
static bool is_asked_for(const char *s) {
    static const char *const kEnds[] = { "F", "FZ", "fC", "fc", "vg", "vs", "vgZ", "vsZ", "vau", "fA_", "fA0_", "fA1_", "fA2_", "fA3_", "Mn", "Ma", "fD", "Mc", "WP", "Mp", "TL" };
    const size_t len = strlen(s);
    if (strncmp(s, "_$s", 3) != 0 || !strstr(s, "4Main") || (len > 2 && strcmp(s + len - 2, "MF") == 0) || strstr(s, "LLVADycfC") /* a private struct */ || strstr(s, "L_") || strstr(s, "CodingKeys") || strstr(s, "__derived") || strstr(s, "hashValue")) return false;
    size_t n = strlen(s);
    for (size_t i = 0; i < sizeof(kEnds) / sizeof(kEnds[0]); i++) {
        size_t e = strlen(kEnds[i]);
        if (n > e && strcmp(s + n - e, kEnds[i]) == 0) return true;
    }
    return false;
}

static uint32_t u32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void remove_each(const SemaContext *ctx, const char *obj, const char *cut, size_t i) {
    FILE *f = fopen(obj, "rb");
    uint8_t *b = calloc(1, 1u << 22);
    size_t n = f && b ? fread(b, 1, 1u << 22, f) : 0, off = 32, tried = 0, kept = 0;
    if (f) fclose(f);
    char name[128], last[256] = "nothing was removed";
    for (uint32_t c = 0; n > 32 && c < u32(b + 16); c++, off += u32(b + off + 4)) {
        if (u32(b + off) != 2) continue;
        const uint32_t sym = u32(b + off + 8), count = u32(b + off + 12), str = u32(b + off + 16);
        for (uint32_t k = 0; k < count; k++) {
            uint8_t *e = b + sym + 16u * k, type = e[4];
            const char *s = (const char *)b + str + u32(e);
            if ((type & 0xE0) || (type & 0x0E) != 0x0E || !is_asked_for(s)) continue;
            e[4] = 1; /* undefined */
            f = fopen(cut, "wb");
            if (f) { fwrite(b, 1, n, f); fclose(f); }
            e[4] = type;
            char reason[256];
            tried++;
            if (sema_verify_object_types(ctx, 0, cut, reason, sizeof(reason))) {
                kept++;
                snprintf(last, sizeof(last), "still accepted without %s", s);
                printf("  %s\n", last);
            }
        }
    }
    free(b);
    snprintf(name, sizeof(name), "object %zu is refused without any one of its %zu symbols", i, tried);
    check(tried > 0 && kept == 0, name, last);
}

/* An object with nothing in it, for sources that have or do not have something for other modules. */
static void one_file_module(const char *dir) {
    static const struct { const char *name, *src; bool accepted; } kCases[] = {
        { "internal function", "func f() {}\n", true },
        { "public function", "public func f() {}\n", false },
        { "internal type", "struct S { public func f() {} }\n", true },
        { "member of a public extension", "public extension Int { func f() {} }\n", false },
        { "internal member of a public extension", "public extension Int { internal func f() {} }\n", true },
        { "function that inlined code can call", "@usableFromInline func f() {}\n", false },
        { "program", "public func f() {}\nf()\n", true },
    };
    char src[512], obj[512], cmd[1200], reason[256];
    snprintf(src, sizeof(src), "%s/one.swift", dir);
    snprintf(obj, sizeof(obj), "%s/one.o", dir);
    snprintf(cmd, sizeof(cmd), "printf 'static int x; int *_unused(void) { return &x; }' > '%s/e.c' && cc -c '%s/e.c' -o '%s'", dir, dir, obj);
    if (system(cmd) != 0) { check(false, "one-file modules", "cc failed"); return; }
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
        FILE *f = fopen(src, "wb");
        if (!f) return;
        fputs(kCases[i].src, f);
        fclose(f);
        SemaContext ctx;
        SemaOptions opts;
        const char *inputs[] = { src };
        const bool opened = open_module(&ctx, &opts, inputs, 1);
        ctx.opts.enable_testing = false;
        ctx.opts.script_mode = strcmp(kCases[i].name, "program") == 0;
        reason[0] = '\0';
        const bool ok = opened && sema_verify_object_types(&ctx, 0, obj, reason, sizeof(reason));
        char name[128];
        snprintf(name, sizeof(name), "one-file module: %s is %s", kCases[i].name, kCases[i].accepted ? "not needed" : "needed");
        check(opened && ok == kCases[i].accepted, name, opened ? reason : "not loaded");
        sema_free(&ctx);
    }
}

int main(int argc, char **argv) {
    SemaContext ctx;
    SemaOptions opts;
    char reason[256] = {0};
    if (argc > 3) {
        bool ok = open_module(&ctx, &opts, (const char *const *)argv + 3, (size_t)argc - 3) &&
                  sema_verify_object_types(&ctx, strtoul(argv[2], NULL, 10), argv[1], reason, sizeof(reason));
        printf("%s %s\n", ok ? "OK" : "REFUSED", reason);
        sema_free(&ctx);
        return !ok;
    }
    char dir[] = "/tmp/wave30_decls.XXXXXX", src[512], obj[512], cut[512], name[128];
    if (!mkdtemp(dir)) return 1;
    snprintf(cut, sizeof(cut), "%s/cut.o", dir);
    for (size_t i = 0; i < sizeof(kFiles) / sizeof(kFiles[0]); i++) {
        snprintf(src, sizeof(src), "%s/f%zu.swift", dir, i);
        snprintf(obj, sizeof(obj), "%s/f%zu.o", dir, i);
        FILE *f = fopen(src, "wb");
        if (!f) return 1;
        fputs(kFiles[i], f);
        fclose(f);
        const char *inputs[] = { src };
        const bool built = build(dir, i), opened = open_module(&ctx, &opts, inputs, 1);
        reason[0] = '\0';
        const bool ok = built && opened && sema_verify_object_types(&ctx, 0, obj, reason, sizeof(reason));
        snprintf(name, sizeof(name), "swiftc object %zu is complete", i);
        check(ok, name, !built ? "swiftc failed" : !opened ? "not loaded" : reason);
        if (ok) remove_each(&ctx, obj, cut, i);
        sema_free(&ctx);
    }
    one_file_module(dir);
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd) != 0) return 1;
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
