/*
 * test_wave29c.c - initializers of structs and classes called from objects built by the stock compiler.
 * Every case is a two-file module. File A holds the types and is emitted by this compiler, file B holds the calls and
 * is built by the stock compiler at -Onone and -O. The output must equal the one of an all-stock build.
 * '@' in a source is replaced by "public " or by nothing, so each case runs with public and internal types.
 */
#include "../src/sema.h"

#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    P0_MAY_REFUSE = 1,  /* a refusal of the public variant is accepted, wrong output is not */
    P0_PUBLIC_ONLY = 2, /* metadata of internal classes is still local to its object */
};

typedef struct {
    const char *name;
    const char *a;
    const char *b;
    int flags;
} P0Case;

static const P0Case p0_cases[] = {
    { "ints beyond x7",
      "@struct S { @var a: Int; @var b: Int; @var c: Int; @var d: Int; @var e: Int; @var f: Int; @var g: Int;\n"
      " @var h: Int; @var i: Int; @var j: Int; @var k: Int? }\n",
      "func run() { let s = S(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8, i: 9, j: 10, k: 11)\n"
      " print(s.a, s.b, s.c, s.d, s.e, s.f, s.g, s.h, s.i, s.j, s.k as Any) }\n", 0 },
    { "doubles beyond d7",
      "@struct S { @var a: Double; @var b: Double; @var c: Double; @var d: Double; @var e: Double; @var f: Double;\n"
      " @var g: CGRect; @var h: CGPoint; @var i: CGFloat; @var j: Double? }\n",
      "func run() { let s = S(a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: CGRect(x: 7, y: 8, width: 9, height: 10),\n"
      " h: CGPoint(x: 11, y: 12), i: 13, j: 14.5); print(s.a, s.b, s.c, s.d, s.e, s.f, s.g, s.h, s.i, s.j as Any) }\n", 0 },
    { "both register files full, narrow stack arguments",
      "@struct S { @var a: Int; @var b: Double; @var c: String; @var d: Bool; @var e: CGSize; @var f: Int?;\n"
      " @var g: CGRect; @var h: String; @var i: Bool; @var j: Bool; @var k: Bool?; @var l: Double; @var m: Bool;\n"
      " @var n: Double?; @var o: Bool; @var p: String?; @var q: CGPoint; @var r: Bool; @var s: Int }\n",
      "func run() { let s = S(a: 1, b: 2.5, c: \"three\", d: true, e: CGSize(width: 4, height: 5), f: nil,\n"
      " g: CGRect(x: 6, y: 7, width: 8, height: 9), h: \"a string that is stored on the heap\", i: true, j: false, k: nil,\n"
      " l: 10.25, m: true, n: 11, o: false, p: \"p\", q: CGPoint(x: 12, y: 13), r: true, s: 14)\n"
      " print(s.a, s.b, s.c, s.d, s.e, s.f as Any, s.g, s.h, s.i, s.j, s.k as Any, s.l, s.m, s.n as Any, s.o, s.p as Any,\n"
      "  s.q, s.r, s.s) }\n", 0 },
    { "value split between x7 and the stack",
      "@struct S { @var a: Int; @var b: String; @var c: String; @var d: Int; @var e: Int; @var f: String; @var g: Int? }\n",
      "func run() { let s = S(a: 1, b: \"b\", c: \"c\", d: 4, e: 5, f: \"a string split over x7 and the stack\", g: 6)\n"
      " print(s.a, s.b, s.c, s.d, s.e, s.f, s.g as Any); let t = s; print(t.f) }\n", 0 },
    { "small fields packed in the returned register",
      "@struct S { @var a: Bool; @var b: Bool?; @var c: Bool; @var d: Bool?; @var e: Bool; @var f: Bool }\n"
      "@struct U { @var a: Int?; @var b: Bool; @var c: Bool?; @var d: Double }\n",
      "func run() { let s = S(a: true, b: nil, c: false, d: true, e: true, f: false), u = U(a: 7, b: true, c: false, d: 1.5)\n"
      " print(s.a, s.b as Any, s.c, s.d as Any, s.e, s.f, u.a as Any, u.b, u.c as Any, u.d) }\n", 0 },
    { "struct arguments, direct and by pointer",
      "@struct P { @var a: Bool; @var b: Bool; @var c: Double; @var d: Int? }\n"
      "@struct Q { @var a: Int; @var b: String; @var c: String; @var d: Bool }\n"
      "@struct S { @var a: Int?; @var p: P; @var q: Q; @var r: P; @var s: Bool; @var t: P }\n",
      "func run() { let p = P(a: true, b: false, c: 2.5, d: 3), q = Q(a: 4, b: \"five\", c: \"six\", d: true)\n"
      " let s = S(a: 1, p: p, q: q, r: P(a: false, b: true, c: 7.5, d: nil), s: true, t: p)\n"
      " print(s.a as Any, s.p, s.q, s.r, s.s, s.t) }\n", P0_MAY_REFUSE },
    { "default values",
      "@struct S { @var a: Int = -5; @var b: String = \"a default string that is long\"; @var c: String? = \"x\";\n"
      " @var d: Double = 2.5; @var e: Double? = 1; @var f: Bool = true; @var g: Bool? = false; @var h: Int?; @let i: Int = 9 }\n",
      "func run() { print(S()); print(S(b: \"b\", e: nil, h: 4)); print(S(a: 1, c: nil, d: 3, f: false, g: nil).i) }\n", 0 },
    { "strings and arrays copied and destroyed by the caller",
      "@struct S { @var a: String; @var b: [Int]; @var c: String?; @var d: [String]; @var e: Bool; @var f: [Int] }\n",
      "func make(_ n: Int) -> S { S(a: \"a string on the heap, number \\(n)\", b: Array(0..<n),\n"
      " c: n > 2 ? nil : \"optional text, \\(n)\",\n"
      " d: (0..<n).map { \"element of the array \\($0)\" }, e: n == 2, f: []) }\n"
      "func run() { var all = (0..<5).map(make); let old = all[3]; all[3].a += \"!\"; all[3].b.append(7)\n"
      " all[3].c = \"now set to text\"\n"
      " all[1] = all[4]; all.remove(at: 0); for s in all { print(s.a, s.b, s.c as Any, s.d, s.e, s.f) }\n"
      " print(old.a, old.b, old.c as Any); var o: S? = old; print(o!.d.count); o = nil; all = []; print(o == nil, all.count) }\n", 0 },
    { "class references released by the caller",
      "public final class C { public var n: Int; public init(n: Int) { self.n = n } }\n"
      "@struct S { @var a: C; @var b: C?; @var c: String; @var d: C?; @var e: Int }\n",
      "final class W { weak var c: C?; init(_ c: C) { self.c = c } }\n"
      "func show(_ u: S) { print(u.a.n, u.b?.n as Any, u.c, u.d?.n as Any, u.e) }\n"
      "func use() -> [W] { let x = C(n: 1), y = C(n: 2), z = C(n: 3)\n"
      " var s = S(a: x, b: y, c: \"a string on the heap here\", d: nil, e: 4); let t = s\n"
      " s.a = z; s.b = nil; s.d = t.a; s.a.n += 10; show(s); show(t); return [W(x), W(y), W(z)] }\n"
      "func run() { for w in use() { print(w.c == nil) } }\n", 0 },
    { "structs without stored properties",
      "@struct E { @static let low = 5; @static func twice(_ x: Int) -> Int { return x * 2 }\n"
      " @func next(_ x: Int) -> Int { return x + 1 } }\n"
      "@struct S { @var a: Int; @var e: E; @var b: Double }\n"
      "@func between(_ a: Int, _ e: E, _ b: Int) -> Int { return a * 10 + b }\n"
      "@func made(_ yes: Bool) -> E? { return yes ? E() : nil }\n",
      "func same<T>(_ x: T) -> T { x }\n"
      "func run() { let e = E(); print(e, E.low, E.twice(4), e.next(1), MemoryLayout<E>.size, MemoryLayout<E>.stride)\n"
      " var s = S(a: 1, e: e, b: 2.5); s.e = E(); s.a += 6; print(s, [s, s], between(3, e, 4))\n"
      " var o: E? = E(); print(o as Any, made(true) as Any, made(false) as Any); o = nil; print(o == nil)\n"
      " var all = [E()]; all.append(same(e)); print(all, [\"k\": e], same(e)); let any: Any = e; print(any is E) }\n", 0 },
    { "class with default values of every kind",
      "@final class R { @var v: Int; @init(v: Int) { self.v = v } }\n"
      "@struct P { @var a: Bool; @var b: Bool; @var c: String }\n"
      "@class X { @var a: Int = 7; @var b: String = \"a default string that is long\"; @var c: Double = 1.5;\n"
      " @var d: Double = 2.5; @var e: Bool = true; @var f: Bool = false; @var g: Int? = 3; @var h: String?; @var i: [Int] = []\n"
      " @var j: P; @var k: R; @var l: CGPoint; @let m: Bool? = true\n"
      " @init(j: P, k: R, l: CGPoint) { self.j = j; self.k = k; self.l = l } }\n",
      "func run() { let x = X(j: P(a: true, b: false, c: \"a string that is on the heap\"), k: R(v: 4), l: CGPoint(x: 5, y: 6))\n"
      " print(x.a, x.b, x.c, x.d, x.e, x.f, x.g as Any, x.h as Any, x.i, x.j, x.k.v, x.l, x.m as Any)\n"
      " x.j = P(a: false, b: true, c: \"another string on the heap\"); x.d = 8; x.f = true; print(x.c, x.d, x.e, x.f, x.j) }\n",
      P0_PUBLIC_ONLY },
    { "class initializer with stack arguments",
      "@final class X { @var a: Int; @var b: String; @var c: String; @var d: String; @var e: String; @var f: Bool; @var g: Int?\n"
      " @init(a: Int, b: String, c: String, d: String, e: String, f: Bool, g: Int?) {\n"
      " self.a = a; self.b = b; self.c = c; self.d = d; self.e = e; self.f = f; self.g = g } }\n",
      "func run() { let x = X(a: 1, b: \"b\", c: \"c\", d: \"d\", e: \"a string that is stored on the heap\", f: true, g: 9)\n"
      " print(x.a, x.b, x.c, x.d, x.e, x.f, x.g as Any) }\n",
      P0_PUBLIC_ONLY },
    { "init() of a class with a string default",
      "@final class X { @var a: String? = \"a default string that is long\"; @var b: Int? = 5; @init() {} }\n",
      "func run() { let x = X(); print(x.a as Any, x.b as Any) }\n",
      P0_PUBLIC_ONLY | P0_MAY_REFUSE },
    { "class initializer that changes its parameter",
      "@final class X { @var a: Int; @var b: Int; @init(a: Int, b: Int) { self.a = b * 2; self.b = a } }\n",
      "func run() { let x = X(a: 1, b: 2); print(x.a, x.b) }\n",
      P0_PUBLIC_ONLY | P0_MAY_REFUSE },
};

#define P0_NCASES ((int)(sizeof(p0_cases) / sizeof(p0_cases[0])))

static bool p0_write(const char *path, const char *text, const char *access) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs("import CoreGraphics\n", f);
    for (const char *c = text; *c; c++) {
        if (*c == '@' && strncmp(c, "@main", 5) != 0) fputs(access, f);
        else fputc(*c, f);
    }
    return fclose(f) == 0;
}

static bool p0_emit(const char *module, const char *src, const char *obj, char *reason, size_t cap) {
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = module;
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    SemaContext ctx;
    sema_init(&ctx, &opts);
    const char *inputs[1] = { src };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx);
    if (!ok) snprintf(reason, cap, "load or resolve failed");
    else ok = sema_emit_file(&ctx, 0, obj, reason, cap);
    sema_free(&ctx);
    return ok;
}

static size_t p0_read(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(out, 1, cap - 1, f) : 0;
    if (f) fclose(f);
    out[n] = '\0';
    return n;
}

static void p0_remove_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        char path[512];
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

/* Returns the number of failures. */
static int p0_run_all(void) {
    char dir[] = "/tmp/rapidc_init_XXXXXX";
    if (!mkdtemp(dir)) { fprintf(stderr, "FAIL: init interop: mkdtemp\n"); return 1; }
    int fails = 0;
    char path[512], obj[512], reason[256];
    snprintf(path, sizeof(path), "%s/build.sh", dir);
    FILE *sh = fopen(path, "w");
    if (!sh) { p0_remove_dir(dir); return 1; }
    fprintf(sh, "cd '%s' || exit 1\n"
                "SDK=$(xcrun --show-sdk-path); T='-target arm64-apple-macos15.0'\n"
                "one() {\n"
                "  F=\"-frontend -c -parse-as-library -swift-version 6 -module-name M$1 $T -sdk $SDK\"\n"
                "  swiftc $F -primary-file a$1.swift b$1.swift -o s$1.o &&\n"
                "  swiftc $F -primary-file b$1.swift a$1.swift -o n$1.o &&\n"
                "  swiftc $F -O -primary-file b$1.swift a$1.swift -o o$1.o || return\n"
                "  clang $T -isysroot $SDK -L$SDK/usr/lib/swift s$1.o n$1.o -o ref$1 && perl -e 'alarm 20; exec @ARGV' ./ref$1 > ref$1.txt\n"
                "  clang $T -isysroot $SDK -L$SDK/usr/lib/swift r$1.o n$1.o -o dbg$1 && perl -e 'alarm 20; exec @ARGV' ./dbg$1 > dbg$1.txt\n"
                "  clang $T -isysroot $SDK -L$SDK/usr/lib/swift r$1.o o$1.o -o opt$1 && perl -e 'alarm 20; exec @ARGV' ./opt$1 > opt$1.txt\n"
                "}\n", dir);
    bool emitted[2 * P0_NCASES];
    for (int i = 0; i < 2 * P0_NCASES; i++) {
        const P0Case *c = &p0_cases[i / 2];
        const char *access = (i & 1) ? "public " : "";
        emitted[i] = false;
        if (!(i & 1) && (c->flags & P0_PUBLIC_ONLY)) continue;
        char module[16];
        snprintf(module, sizeof(module), "M%d", i);
        snprintf(path, sizeof(path), "%s/b%d.swift", dir, i);
        char main_src[4096];
        snprintf(main_src, sizeof(main_src), "%s@main struct Main { static func main() { run() } }\n", c->b);
        bool ok = p0_write(path, main_src, "");
        snprintf(path, sizeof(path), "%s/a%d.swift", dir, i);
        snprintf(obj, sizeof(obj), "%s/r%d.o", dir, i);
        ok = ok && p0_write(path, c->a, access);
        reason[0] = '\0';
        emitted[i] = ok && p0_emit(module, path, obj, reason, sizeof(reason));
        if (!emitted[i]) {
            if (ok && (i & 1) && (c->flags & P0_MAY_REFUSE)) continue;
            fails++;
            fprintf(stderr, "FAIL: init interop: %s (%s): not emitted: %s\n", c->name, *access ? "public" : "internal", reason);
            continue;
        }
        fprintf(sh, "one %d 2> err%d.txt &\n", i, i);
        if (i % 6 == 5) fputs("wait\n", sh);
    }
    fputs("wait\n", sh);
    fclose(sh);
    snprintf(path, sizeof(path), "/bin/bash '%s/build.sh'", dir);
    if (system(path) != 0) { fails++; fprintf(stderr, "FAIL: init interop: build script\n"); }
    for (int i = 0; i < 2 * P0_NCASES; i++) {
        if (!emitted[i]) continue;
        static const char *const kinds[2] = { "dbg", "opt" };
        char want[4096], got[4096], err[600];
        snprintf(path, sizeof(path), "%s/ref%d.txt", dir, i);
        size_t n = p0_read(path, want, sizeof(want));
        for (int k = 0; k < 2; k++) {
            snprintf(path, sizeof(path), "%s/%s%d.txt", dir, kinds[k], i);
            p0_read(path, got, sizeof(got));
            if (n > 0 && strcmp(want, got) == 0) continue;
            fails++;
            snprintf(path, sizeof(path), "%s/err%d.txt", dir, i);
            p0_read(path, err, sizeof(err));
            fprintf(stderr, "FAIL: init interop: %s (%s, caller %s)\n  want %s  got  %s\n%s\n", p0_cases[i / 2].name,
                    (i & 1) ? "public" : "internal", k ? "-O" : "-Onone", want, got, err);
        }
    }
    p0_remove_dir(dir);
    return fails;
}

int main(void) {
    unsetenv("MallocStackLogging"); /* set by `leaks`; it would print into the output of the test programs */
    int fails = p0_run_all();
    printf("SUMMARY: %d cases, public and internal, -Onone and -O callers: %d failed\n", P0_NCASES, fails);
    return fails == 0 ? 0 : 1;
}
