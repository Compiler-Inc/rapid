/*
 * test_wave29d.c — value types that other files use.
 *   1. The object check (sema_verify_object_types) accepts what swiftc emits for the same source, at -Onone and
 *      -O, so it asks for nothing that Swift does not provide.
 *   2. Files that used to be accepted with missing initializers, accessors, conformances or wrong enum layouts are
 *      either refused, or link with swiftc-built callers and print the same output at -Onone and -O.
 *   3. Multi-payload enums whose payloads share spare bits are refused.
 *   4. The class emitter takes one init parameter per field, and refuses symbols that it cannot spell out.
 */
#include "../src/codegen_type.h"
#include "../src/sema.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool sema_verify_object_types(const SemaContext *ctx, size_t file_idx, const char *obj_path,
                              char *reason, size_t rcap);

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char *name, const char *detail) {
    if (cond) {
        printf("PASS: %s\n", name);
        g_pass++;
    } else {
        printf("FAIL: %s (%s)\n", name, detail ? detail : "");
        g_fail++;
    }
}

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static int sh(const char *fmt, const char *a, const char *b) {
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), fmt, a, b);
    return system(cmd);
}

static void init_ctx(SemaContext *ctx, SemaOptions *opts) {
    memset(opts, 0, sizeof(*opts));
    opts->module_name = "M";
    opts->target = SEMA_TARGET_MACOS;
    opts->minos_ver = sema_encode_version("15.0");
    opts->sdk_ver = sema_encode_version("15.0");
    opts->enable_testing = true;
    sema_init(ctx, opts);
}

/* ---- 1. swiftc's own objects satisfy the check ---- */

static const char *const kReference[] = {
    "public struct A { public let a: String; public var b: Int?; var c = 4; private(set) var d = true }\n"
    "struct Z { var x = 1; var y = \"q\" }\n"
    "struct E0 {}\n"
    "struct P { private var h = 1; let v: Int }\n",
    "enum Mode: String, CaseIterable { case a, b }\n"
    "enum Plain { case x, y }\n"
    "enum One { case only }\n"
    "enum Space { static let k = 3; enum Inner { case q, r }; struct S: Equatable { let z: [Int] } }\n"
    "enum Num: Int, Codable { case a = 3, b }\n",
    "struct H: Hashable, Codable, Identifiable { let id: String; var n: Double; var o: [String: Int] }\n"
    "struct Q: Comparable { let v: Int; static func < (a: Q, b: Q) -> Bool { a.v < b.v } }\n"
    "enum Fail: Error, Equatable { case bad(String), worse(code: Int, Bool), none }\n"
    "struct D: CustomStringConvertible { let n: Int; var description: String { \"d\" } }\n",
    "protocol Named { var name: String { get } }\n"
    "protocol Both: Named, Sendable {}\n"
    "struct N: Both { let name: String }\n"
    "extension N: Equatable {}\n"
    "struct I2 { let a: Int; init(_ a: Int) { self.a = a }; init(_ a: String) { self.a = 0 }; init(b: Int) { a = b } }\n",
    "import Foundation\n"
    "struct F: Equatable { let id: UUID; var at: Date?; let u: URL; let s: Set<Int> }\n"
    "enum L: Hashable { case s(String), p(F2), l([Int]), n }\n"
    "struct F2: Hashable { let b: Bool; let i: Int32; let t: UInt8? }\n",
    "enum M1 { case a(Bool, Int), b(Int, String), c }\n"
    "enum M2 { case a(Int8), b(UInt8), c, d, e }\n"
    "enum M3 { case a(String?), b(Int) }\n"
    "enum T { case leaf(Int); indirect case node(T, T) }\n"
    "enum M4 { case idle, busy, failed(M5) }\n"
    "struct M5 { let k: Int; let a: String }\n",
};

static void test_reference_objects(const char *tmp) {
    for (size_t i = 0; i < sizeof(kReference) / sizeof(kReference[0]); i++) {
        char src[512], obj[512], other[512], name[128];
        snprintf(src, sizeof(src), "%s/ref%zu.swift", tmp, i);
        snprintf(other, sizeof(other), "%s/other.swift", tmp);
        write_text(src, kReference[i]);
        write_text(other, "let unused = 1\n");
        for (int o = 0; o < 2; o++) {
            snprintf(obj, sizeof(obj), "%s/r%d", tmp, o);
            char cmd[2048];
            snprintf(cmd, sizeof(cmd), "rm -rf '%s'; mkdir -p '%s' && cd '%s' && swiftc -c '%s' '%s' -module-name M "
                     "-swift-version 5 %s 2>err.txt", obj, obj, obj, src, other,
                     o ? "-O -no-whole-module-optimization" : "-Onone -enable-testing");
            int rc = system(cmd);
            snprintf(obj, sizeof(obj), "%s/r%d/ref%zu.o", tmp, o, i);
            SemaOptions opts;
            SemaContext ctx;
            char reason[256] = {0};
            init_ctx(&ctx, &opts);
            const char *inputs[1] = { src };
            bool ok = rc == 0 && sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
                      sema_verify_object_types(&ctx, 0, obj, reason, sizeof(reason));
            sema_free(&ctx);
            /* -O drops what is private and never called: P.h. The check asks for the code of every declaration. */
            const bool drops = o == 1 && i == 0;
            if (drops) ok = rc == 0 && !ok && strcmp(reason, "no code was written for the getter of 'h'") == 0;
            snprintf(name, sizeof(name), "swiftc object %zu %s the check at %s", i, drops ? "lacks only P.h in" : "passes", o ? "-O" : "-Onone");
            check(ok, name, rc ? "swiftc failed" : reason);
        }
    }
}

/* ---- 2. accepted files link with swiftc-built callers ---- */

typedef struct { const char *name, *src; } Subject;

static const Subject kSubjects[] = {
    { "s_pair", "public struct Pair { public let a: String; public let b: String\n"
                " public init(a: String, b: String) { self.a = a; self.b = b } }\n" },
    { "s_ctl", "public struct Ctl {\n    public enum Rel { case x, y, z }\n    public let rel: Rel\n"
               "    public let busy: Bool\n"
               "    public init(rel: Rel, busy: Bool) { self.rel = rel; self.busy = busy }\n}\n" },
    { "s_d1", "import Foundation\npublic struct D1 {\n    public var at: Date\n    public var n: Int\n"
              "    public init(at: Date, n: Int) { self.at = at; self.n = n }\n}\n" },
    { "s_dt", "import Foundation\npublic struct Dt {\n    public let id: UUID\n    public let at: Date\n"
              "    public let end: Date?\n"
              "    public init(id: UUID, at: Date, end: Date?) { self.id = id; self.at = at; self.end = end }\n}\n" },
    { "s_en", "public enum RS { case idle; case busy; case failed(Pair) }\n"
              "public enum RQ { case a(x: Int, y: String); case b(Bool, Int); case c }\n"
              "public enum RL { case s(String); case p(Pair); case l([Int]); case n }\n" },
    { "s_lst", "public struct Lst {\n    public let map: Pair\n    public let flags: [String]\n    public let items: [Pair]\n"
               "    public init(map: Pair, flags: [String], items: [Pair]) "
               "{ self.map = map; self.flags = flags; self.items = items }\n}\n" },
    { "s_opt", "public struct Opt {\n    public var answer: String\n    public var leave: String?\n    public var mins: Int?\n"
               "    public init(answer: String, leave: String?, mins: Int?) "
               "{ self.answer = answer; self.leave = leave; self.mins = mins }\n}\n" },
};

static const char kDriver[] =
    "import Foundation\n"
    "let u = UUID(uuidString: \"00112233-4455-6677-8899-AABBCCDDEEFF\")!\n"
    "func show(_ x: Any) { print(x); dump(x) }\n"
    "let long = String(repeating: \"long\", count: 9)\n"
    "var p = Pair(a: \"x\" + long, b: \"y\"); show(p); print(p.a, p.b)\n"
    "let d = Dt(id: u, at: Date(timeIntervalSince1970: 5), end: nil); print(d.id, d.at.timeIntervalSince1970, d.end as Any)\n"
    "let d2 = Dt(id: u, at: Date(timeIntervalSince1970: 5), end: Date(timeIntervalSince1970: 7))\n"
    "print(d2.end!.timeIntervalSince1970, [d, d2][1].id, MemoryLayout<Dt>.size)\n"
    "var e = D1(at: Date(timeIntervalSince1970: 1), n: 4); e.n += 1; e.at.addTimeInterval(3); print(e.at.timeIntervalSince1970, e.n)\n"
    "var o = Opt(answer: \"a\" + long, leave: nil, mins: 5); o.leave = \"z\" + long; o.mins = nil; show(o); o.leave?.append(\"q\"); show([o, o])\n"
    "let l = Lst(map: p, flags: [\"a\", long], items: [p, p]); show(l); print(l.flags, l.items.count, l.map.a)\n"
    "show([RS.idle, .busy, .failed(p)]); show([RQ.a(x: 1, y: long), .b(true, 3), .c]); show([RL.s(long), .p(p), .l([1, 2]), .n])\n"
    "show(Ctl(rel: .y, busy: true)); print(Ctl(rel: .z, busy: false).rel)\n";

static void test_subjects_link(const char *tmp) {
    enum { N = sizeof(kSubjects) / sizeof(kSubjects[0]) };
    char dir[512], path[1024], cmd[4096], files[N][1024];
    const char *inputs[N];
    snprintf(dir, sizeof(dir), "%s/link", tmp);
    sh("mkdir -p '%s/o0' '%s/o1'", dir, dir);
    for (size_t i = 0; i < N; i++) {
        snprintf(files[i], sizeof(files[i]), "%s/%s.swift", dir, kSubjects[i].name);
        write_text(files[i], kSubjects[i].src);
        inputs[i] = files[i];
    }
    snprintf(path, sizeof(path), "%s/main.swift", dir);
    write_text(path, kDriver);
    int rc = sh("cd '%s/o0' && swiftc -c ../*.swift -module-name M -swift-version 5 -Onone 2>err.txt && "
                "swiftc *.o -o ref && ./ref > ref.txt 2>&1 && test -d '%s'", dir, dir);
    rc |= sh("cd '%s/o1' && swiftc -c ../*.swift -module-name M -swift-version 5 -O -no-whole-module-optimization "
             "2>err.txt && test -d '%s'", dir, dir);
    check(rc == 0, "reference build of the subjects", "swiftc failed");
    if (rc != 0) return;

    SemaOptions opts;
    SemaContext ctx;
    init_ctx(&ctx, &opts);
    bool loaded = sema_load_inputs(&ctx, inputs, N) && sema_resolve(&ctx);
    check(loaded, "subjects load", "sema");
    for (size_t i = 0; loaded && i < N; i++) {
        char obj[1100], reason[256] = {0}, name[160];
        snprintf(obj, sizeof(obj), "%s/%s.o", dir, kSubjects[i].name);
        if (!sema_emit_file(&ctx, i, obj, reason, sizeof(reason))) {
            snprintf(name, sizeof(name), "%s falls back with a reason", kSubjects[i].name);
            check(reason[0] != '\0' && access(obj, F_OK) != 0, name, reason);
            continue;
        }
        for (int o = 0; o < 2; o++) {
            snprintf(cmd, sizeof(cmd), "cd '%s/o%d' && swiftc $(ls *.o | grep -v '^%s.o$') '%s' -o t 2>link.txt && "
                     "perl -e 'alarm 20; exec @ARGV' ./t > t.txt 2>&1 && cmp -s t.txt ../o0/ref.txt",
                     dir, o, kSubjects[i].name, obj);
            snprintf(name, sizeof(name), "%s works with swiftc callers at %s", kSubjects[i].name, o ? "-O" : "-Onone");
            check(system(cmd) == 0, name, "link or output");
        }
    }
    sema_free(&ctx);
}

/* ---- 3. enum layouts ---- */

static void check_enum(const char *tmp, const char *label, const char *src, bool refused) {
    char p[512], obj[512], reason[256] = {0};
    snprintf(p, sizeof(p), "%s/enum.swift", tmp);
    snprintf(obj, sizeof(obj), "%s/enum.o", tmp);
    write_text(p, src);
    SemaOptions opts;
    SemaContext ctx;
    init_ctx(&ctx, &opts);
    const char *inputs[1] = { p };
    bool ok = sema_load_inputs(&ctx, inputs, 1) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, 0, obj, reason, sizeof(reason));
    sema_free(&ctx);
    check(ok == !refused, label, reason);
}

static void test_enum_layouts(const char *tmp) {
    check_enum(tmp, "object payloads share spare bits", "final class C {}\nenum E { case a(C), b(C) }\n", true);
    check_enum(tmp, "Bool payloads share spare bits", "enum E { case a(Bool), b(Bool) }\n", true);
    check_enum(tmp, "a struct of a refused enum is refused",
               "enum E { case a(Bool), b(Bool) }\nstruct S { let e: E; let n: Int }\n", true);
    check_enum(tmp, "padding counts as spare",
               "struct BI { let b: Bool; let i: Int }\nenum E { case a(BI), b(BI) }\n", true);
    check_enum(tmp, "string and integer payloads use a tag byte", "enum E { case a(String), b(Int), c }\n", false);
}

/* ---- 4. Limits of the class emitter ---- */

/* Write wide.o: `public final class Wide` with n Int properties and an init that takes them all. */
static bool emit_wide_class(const char *tmp, int n, int pad, const char **error) {
    static char names[CGT_MAX_FIELDS][80];
    static CgModule mod;
    static CgtRegistry reg;
    static CgtClassDesc c;
    static char err[128];
    memset(&c, 0, sizeof(c));
    cg_mod_init(&mod, "M");
    cgt_init(&reg, &mod);
    c.name = "Wide";
    c.is_final = c.is_public = true;
    c.nfields = c.ninit_params = n;
    for (int i = 0; i < n; i++) {
        /* the padding differs per name, so that no word of one name abbreviates another */
        int at = snprintf(names[i], sizeof(names[i]), "f%d", i);
        for (int k = 0; k < pad; k++) names[i][at + k] = (char)('a' + (i * 7 + k * (i + 1)) % 26);
        names[i][at + pad] = '\0';
        c.fields[i].name = names[i];
        c.fields[i].type = cgt_ty_int();
        c.init_field_indices[i] = i;
    }
    int idx = cgt_add_class(&reg, &c);
    bool ok = idx >= 0 && cgt_emit_class(&reg, idx);
    const char *me = me_error(&mod.me);
    snprintf(err, sizeof(err), "%s", me ? me : "");
    *error = me ? err : NULL;
    char path[512];
    snprintf(path, sizeof(path), "%s/wide.o", tmp);
    if (ok && !me) ok = cg_mod_write_obj(&mod, path, CG_PLAT_MACOS);
    cg_mod_free(&mod);
    return ok && !me;
}

static void test_class_limits(const char *tmp) {
    const char *err = NULL;
    /* 20 parameters: 8 in registers, 12 on the stack */
    bool ok = emit_wide_class(tmp, 20, 0, &err);
    check(ok, "a class init may take more than 16 parameters", err);
    if (ok) {
        char src[8192] = "public final class Wide {\n", part[256];
        for (int i = 0; i < 20; i++) {
            snprintf(part, sizeof(part), "  public let f%d: Int\n", i);
            strcat(src, part);
        }
        strcat(src, "  public init(");
        for (int i = 0; i < 20; i++) {
            snprintf(part, sizeof(part), "%sf%d: Int", i ? ", " : "", i);
            strcat(src, part);
        }
        strcat(src, ") { fatalError() }\n}\n");
        char path[512];
        snprintf(path, sizeof(path), "%s/wide.swift", tmp);
        write_text(path, src);
        strcpy(src, "let w = Wide(");
        for (int i = 0; i < 20; i++) {
            snprintf(part, sizeof(part), "%sf%d: %d", i ? ", " : "", i, i * i + 1);
            strcat(src, part);
        }
        strcat(src, ")\nprecondition([");
        for (int i = 0; i < 20; i++) {
            snprintf(part, sizeof(part), "%sw.f%d", i ? ", " : "", i);
            strcat(src, part);
        }
        strcat(src, "] == (0..<20).map { $0 * $0 + 1 })\nprint(\"ok\")\n");
        snprintf(path, sizeof(path), "%s/main.swift", tmp);
        write_text(path, src);
        int rc = sh("cd '%s' && mv wide.o ours.o && xcrun swiftc -target arm64-apple-macos15.0 -module-name M -c wide.swift "
                    "main.swift && xcrun swiftc -target arm64-apple-macos15.0 main.o ours.o -o wide && "
                    "perl -e 'alarm 20; exec @ARGV' ./wide%s", tmp, " > /dev/null");
        check(rc == 0, "a class init with 20 parameters works with swiftc callers", "link or output");
    }
    ok = emit_wide_class(tmp, CGT_MAX_FIELDS, 70, &err);
    check(!ok && err != NULL, "a symbol that does not fit makes the object fail", "it was cut");
}

int main(void) {
    char tmp[] = "/tmp/w29d_test_XXXXXX";
    assert(mkdtemp(tmp) != NULL);
    unsetenv("MallocStackLogging"); /* set by `leaks`; it would print into the output of the test programs */

    test_reference_objects(tmp);
    test_subjects_link(tmp);
    test_enum_layouts(tmp);
    test_class_limits(tmp);

    sh("rm -rf '%s' '%s'", tmp, tmp);
    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
