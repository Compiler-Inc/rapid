/*
 * test_wave30_limits.c — sources that go past a fixed size inside the compiler.
 *
 * Every case is generated here and compiled in this process. A file past a limit must either be refused with
 * the expected reason, or (where the table grows) give a program that prints the right thing.
 */
#include "../compiler/sema.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    const char *name;
    void (*write)(FILE *a, FILE *b); /* b is a second file of the module; it is dropped when left empty */
    const char *refused;             /* part of the reason expected for the last file, or NULL */
    const char *prints;              /* output of the file as a script, or NULL when it is not run */
    bool library;                    /* not a script: the program prints the result of a public f() -> Int */
} Case;

/* Writes one line per i in [0, n); every %d of the format is i. */
static void lines(FILE *f, int n, const char *fmt) {
    for (int i = 0; i < n; i++) {
        for (const char *p = fmt; *p; p++) {
            if (p[0] == '%' && p[1] == 'd') { fprintf(f, "%d", i); p++; }
            else fputc(*p, f);
        }
        fputc('\n', f);
    }
}

static void repeat(FILE *f, int n, const char *text) {
    for (int i = 0; i < n; i++) fputs(text, f);
}

static void array_types(FILE *a, FILE *b) {
    (void)b;
    lines(a, 40, "struct S%d { var v: Int }");
    fputs("struct Two { var v: Int; var w: Int }\nfunc arrs() -> Int {\n"
          "    let first: [Two] = [Two(v: 40, w: 2), Two(v: 41, w: 3)]\n", a);
    lines(a, 40, "    let a%d: [S%d] = [S%d(v: %d)]");
    lines(a, 40, "    let b%d: [[S%d]] = [[S%d(v: %d)], []]");
    fputs("    var t = 0\n    for x in first { t += x.v * x.w }\n", a);
    lines(a, 40, "    t = t * 3 % 1000003 + a%d[0].v");
    lines(a, 40, "    t = t * 3 % 1000003 + b%d[0][0].v");
    fputs("    return t + first[1].w\n}\nprint(arrs())\n", a);
}

static void closure_types(FILE *a, FILE *b) {
    (void)b;
    lines(a, 40, "struct C%d { var v: Int }");
    fputs("func clos() -> String {\n    let first: ([C0]) -> String = { (c: [C0]) -> String in return \"first\" }\n", a);
    lines(a, 40, "    let f%d: ([C%d]) -> Int = { (c: [C%d]) -> Int in return c[0].v + 1 }");
    lines(a, 40, "    let g%d: ([C%d]) -> Bool = { (c: [C%d]) -> Bool in return c[0].v > 20 }");
    fputs("    var t = 0\n", a);
    lines(a, 40, "    t = t * 3 % 1000003 + f%d([C%d(v: %d)])");
    lines(a, 40, "    if g%d([C%d(v: %d)]) { t += 1 }");
    fputs("    return first([C0(v: 1)]) + \"\\(t)\"\n}\nprint(clos())\n", a);
}

static void specializations(FILE *a, FILE *b) {
    (void)b;
    fputs("func pick<T>(_ x: T, _ y: T, _ c: Bool) -> T { if c { return x }; return y }\n"
          "func other<T>(_ x: T, _ y: T, _ c: Bool) -> T { if c { return y }; return x }\n", a);
    lines(a, 40, "struct S%d { var v: Int }");
    for (int k = 0; k < 2; k++) {
        fprintf(a, "func use%d() -> Int {\n    var t = 0\n", k);
        lines(a, 40, "    t = t * 3 % 1000003 + pick(S%d(v: 1), S%d(v: %d), false).v");
        lines(a, 40, "    t = t * 3 % 1000003 + other(S%d(v: 1), S%d(v: %d), true).v");
        fputs("    return t\n}\n", a);
    }
    fputs("print(use0() == use1(), use1())\n", a);
}

/* Two names that only differ after the 47 characters which a specialized name keeps. */
static void long_type_keys(FILE *a, FILE *b) {
    (void)b;
#define LONG_NAME "ATypeWithSuchALongNameThatItsEndIsNotPartOfTheKey"
    fputs("struct " LONG_NAME "One { var a: Int }\nstruct " LONG_NAME "Two { var a: Int; var b: Int }\n"
          "func pick<T>(_ x: T, _ y: T, _ c: Bool) -> T { if c { return x }; return y }\n"
          "func use() -> Int {\n"
          "    let p = pick(" LONG_NAME "One(a: 1), " LONG_NAME "One(a: 2), false)\n"
          "    let q = pick(" LONG_NAME "Two(a: 3, b: 4), " LONG_NAME "Two(a: 5, b: 6), false)\n"
          "    return p.a * 100 + q.b\n}\nprint(use())\n", a);
#undef LONG_NAME
}

static void class_slots(FILE *a, FILE *b) {
    (void)b;
    fputs("class A {\n", a);
    lines(a, 25, "    var a%d: Int = %d");
    lines(a, 22, "    func m%d() -> Int { return a%d }");
    fputs("}\nclass B: A {\n    override func m21() -> Int { return 77 }\n", a);
    lines(a, 10, "    var b%d: Int = %d");
    fputs("    func own() -> Int { return b9 + a24 }\n}\n"
          "func use(_ m: A) -> Int { return m.m21() * 100 + m.m20() }\n"
          "func all() -> Int { return use(A()) * 1000000 + use(B()) * 100 + B().own() }\nprint(all())\n", a);
}

static void class_fields(FILE *a, FILE *b) {
    (void)b;
    fputs("class A {\n", a);
    lines(a, 40, "    var a%d: Int = %d");
    fputs("}\nclass B: A {\n", a);
    lines(a, 30, "    var b%d: Int = %d");
    fputs("}\nfunc use() -> Int { let x = B(); return x.a3 }\n", a);
}

static void class_methods(FILE *a, FILE *b) {
    (void)b;
    fputs("class A {\n", a);
    lines(a, 33, "    func m%d() -> Int { return %d }");
    fputs("}\n", a);
}

static void class_chain(FILE *a, FILE *b) {
    (void)b;
    fputs("class K0 { var f0: Int = 1 }\n", a);
    for (int i = 1; i < 17; i++) fprintf(a, "class K%d: K%d { var f%d: Int = %d }\n", i, i - 1, i, i);
    fputs("func use() -> Int { let k = K16(); return k.f0 * 100 + k.f16 }\n", a);
}

/* The type checker has to find what the first of many classes declares. */
static void long_chain(FILE *a, FILE *b) {
    (void)b;
    fputs("class K0 { var f0: Int = 7 }\n", a);
    for (int i = 1; i < 15; i++) fprintf(a, "class K%d: K%d { var f%d: Int = %d }\n", i, i - 1, i, i);
    fputs("func use() -> Int { let k = K14(); return k.f0 * 100 + k.f14 }\nprint(use())\n", a);
}

/* The last file of a module is its main file, though not by its name. */
static void main_code(FILE *a, FILE *b) {
    fputs("func f() -> Int { return 3 }\n", a);
    fputs("func g() -> Int { return 4 }\nprint(f())\n", b);
}

static void main_type(FILE *a, FILE *b) {
    fputs("func f() -> Int { return 3 }\n", a);
    fputs("@main struct Go { static func main() async { print(f()) } }\n", b);
}

static void base_methods(FILE *a, FILE *b) {
    fputs("class A {\n    var v: Int = 5\n", a);
    lines(a, 33, "    func m%d() -> Int { return %d }");
    fputs("}\n", a);
    fputs("class B: A { func x() -> Int { return v + 1 } }\nfunc use() -> Int { let b = B(); return b.x() }\n", b);
}

static void base_signature(FILE *a, FILE *b) {
    fputs("protocol P { func p() -> Int }\nclass A {\n    var v: Int = 5\n"
          "    func odd(_ x: any P) -> Int { return x.p() }\n    func m() -> Int { return 3 }\n}\n", a);
    fputs("class B: A { func x() -> Int { return v + 1 } }\nfunc use() -> Int { let b = B(); return b.m() }\n", b);
}

static void base_deinit(FILE *a, FILE *b) {
    fputs("class D0 { var v: Int = 1; deinit { print(\"d0\") } }\n", a);
    for (int i = 1; i < 20; i++) fprintf(a, "class D%d: D%d { }\n", i, i - 1);
    fputs("class E: D19 { var w: Int = 2 }\nfunc use(_ e: E) -> Int { return e.w }\n", b);
}

static void requirements(FILE *a, FILE *b) {
    (void)b;
    fputs("protocol P {\n", a);
    lines(a, 33, "    func r%d() -> Int");
    fputs("}\nstruct S: P {\n    var v: Int\n", a);
    lines(a, 33, "    func r%d() -> Int { return v + %d }");
    fputs("}\n", a);
}

static void parameters(FILE *a, FILE *b) {
    (void)b;
    fputs("struct S { var v: Int }\nextension S { func f(p: Int", a);
    lines(a, 16, ", p%d: Int");
    fputs(") -> Int { return v } }\n", a);
}

static void long_name(FILE *a, FILE *b) {
    (void)b;
    fputs("struct T", a);
    repeat(a, 100, "x");
    fputs(" { var v: Int }\n", a);
}

static void long_attribute(FILE *a, FILE *b) {
    (void)b;
    fputs("// ", a);
    repeat(a, 200, "x");
    fputs("\nprint(\"", a);
    repeat(a, 101, "y");
    fputs("\".count)\n", a);
}

static void long_init(FILE *a, FILE *b) {
    (void)b;
    fputs("public struct S {\n", a);
    for (int i = 0; i < 8; i++) { /* the first letter differs, so that no part of a name is a repeat */
        fprintf(a, "    public var %c", 'a' + i);
        repeat(a, 40, "x");
        fputs(": Int\n", a);
    }
    fputs("}\n", a);
}

static void constraint(FILE *a, FILE *b) {
    (void)b;
    fputs("protocol Shape { func area() -> Int }\nstruct Box<T: Shape> { var v: T }\n", a);
}

#define JSON "{\"a\":\"1\",\"b\":\"2\",\"c\":\"3\",\"d\":\"a string that is longer than fifteen\",\"x\":4,\"y\":2}"
static void json_slot(FILE *a, FILE *b) {
    (void)b;
    fputs("import Foundation\nstruct M: Codable { var a: String; var b: String; var c: String; var d: String\n"
          "    var x: Int; var y: Int }\npublic func f() -> Int {\n    let raw = Data(#\"" JSON "\"#.utf8)\n"
          "    let m = try! JSONDecoder().decode(M.self, from: raw)\n    let q = 7\n    let z = 8\n"
          "    return q * 1000 + z * 100 + m.x * 10 + m.y\n}\n", a);
}

static char array_sum[32], closure_sum[32], special_sum[32];

static long fold(long t, int add) {
    for (int i = 0; i < 40; i++) t = t * 3 % 1000003 + i + add;
    return t;
}

static void expected_sums(void) {
    snprintf(array_sum, sizeof(array_sum), "%ld\n", fold(fold(40 * 2 + 41 * 3, 0), 0) + 3);
    snprintf(closure_sum, sizeof(closure_sum), "first%ld\n", fold(0, 1) + 19);
    snprintf(special_sum, sizeof(special_sum), "true %ld\n", fold(fold(0, 0), 0));
}

static const Case CASES[] = {
    { "array types", array_types, NULL, array_sum, false },
    { "closure types", closure_types, NULL, closure_sum, false },
    { "specializations", specializations, NULL, special_sum, false },
    { "long type keys", long_type_keys, NULL, "206\n", false },
    { "class slots", class_slots, NULL, "2120772033\n", false },
    { "class fields", class_fields, "too many stored properties", NULL, false },
    { "class methods", class_methods, "more than 32 methods", NULL, false },
    { "class chain", class_chain, "class init arg mismatch", NULL, false },
    { "long class chain", long_chain, NULL, "714\n", false },
    { "main file of a module", main_code, "top-level code", NULL, false },
    { "async main type of a module", main_type, "main", NULL, false },
    { "base class methods", base_methods, "too many methods", NULL, false },
    { "base class signature", base_signature, "unsupported signature", NULL, false },
    { "base class deinit", base_deinit, "custom deinit", NULL, false },
    { "protocol requirements", requirements, "the conformance of 'S' to 'P'", NULL, false },
    { "parameters", parameters, "more than 16 parameters", NULL, false },
    { "long name", long_name, "identifier longer than 100", NULL, false },
    { "long text is no name", long_attribute, NULL, "101\n", false },
    { "long initializer symbol", long_init, "unemitted initializer", NULL, false },
    { "generic constraint", constraint, "unsupported generic constraint", NULL, false },
    { "JSON value slot", json_slot, NULL, "7842\n", true },
};
enum { NCASES = sizeof(CASES) / sizeof(CASES[0]) };

static int fail(const char *name, const char *what, const char *detail) {
    printf("FAIL: %s: %s: %s\n", name, what, detail);
    return 1;
}

static void options(SemaOptions *opts, const char *module, SemaTarget target) {
    memset(opts, 0, sizeof(*opts));
    opts->module_name = module;
    opts->target = target;
    opts->minos_ver = sema_encode_version(target == SEMA_TARGET_MACOS ? "15.0" : "18.0");
    opts->sdk_ver = opts->minos_ver;
    opts->enable_testing = true;
}

static int run_program(const Case *c, const char *obj, const char *dir) {
    const char *name = c->name, *want = c->prints;
    char cmd[2048], out[4096];
    snprintf(cmd, sizeof(cmd), "cd '%s' && %s swiftc -module-name Host -target arm64-apple-macos15.0 -lswiftCore "
             "-framework Foundation %s '%s' -o prog 2>&1 && perl -e 'alarm 20; exec @ARGV' ./prog", dir,
             c->library ? "echo '@_silgen_name(\"$s4Main1fSiyF\") func f() -> Int; print(f())' > host.swift &&" : "",
             c->library ? "host.swift" : "", obj);
    FILE *p = popen(cmd, "r");
    if (!p) return fail(name, "cannot run", cmd);
    out[fread(out, 1, sizeof(out) - 1, p)] = '\0';
    int st = pclose(p);
    if (st != 0 || strcmp(out, want) != 0) return fail(name, "wrong output", out);
    return 0;
}

static int run_case(const Case *c, const char *dir) {
    char a[600], b[600], obj[600], why[256] = "";
    snprintf(a, sizeof(a), "%s/%s.swift", dir, c->prints && !c->library ? "main" : "a");
    snprintf(b, sizeof(b), "%s/b.swift", dir);
    snprintf(obj, sizeof(obj), "%s/out.o", dir);
    FILE *fa = fopen(a, "w"), *fb = fopen(b, "w");
    if (!fa || !fb) return fail(c->name, "cannot write", dir);
    c->write(fa, fb);
    size_t n = ftell(fb) > 0 ? 2 : 1;
    fclose(fa);
    fclose(fb);
    const char *inputs[] = { a, b };
    SemaOptions opts;
    options(&opts, "Main", SEMA_TARGET_MACOS);
    opts.enable_testing = !c->prints; /* a type that nothing outside can see needs no metadata */
    opts.script_mode = c->prints && !c->library;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    bool ok = sema_load_inputs(&ctx, inputs, n) && sema_resolve(&ctx) &&
              sema_emit_file(&ctx, n - 1, obj, why, sizeof(why));
    sema_free(&ctx);
    if (c->refused) {
        if (ok) return fail(c->name, "not refused", c->refused);
        return strstr(why, c->refused) ? 0 : fail(c->name, "other reason", why);
    }
    if (!ok) return fail(c->name, "refused", why);
    return run_program(c, obj, dir);
}

static bool file_contains(const char *path, const char *text) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    static char buf[1 << 20];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    return memmem(buf, n, text, strlen(text)) != NULL;
}

/* A view calls the last of many imported free functions: it must not be taken for one of its own module.
 * A refusal is right too. */
static int run_view(const char *dir) {
    char lib[600], view[600], rapidmod[600], obj[600], why[256] = "";
    int rc = 0;
    snprintf(lib, sizeof(lib), "%s/Lib.swift", dir);
    snprintf(view, sizeof(view), "%s/View.swift", dir);
    snprintf(rapidmod, sizeof(rapidmod), "%s/Lib.rapidmod", dir);
    snprintf(obj, sizeof(obj), "%s/View.o", dir);
    FILE *f = fopen(lib, "w");
    if (!f) return fail("view", "cannot write", lib);
    lines(f, 40, "public func title%d() -> String { return \"t%d\" }");
    fclose(f);
    const char *lib_in[] = { lib }, *view_in[] = { view }, *imports[] = { rapidmod };
    SemaOptions opts;
    options(&opts, "Lib", SEMA_TARGET_IOS_SIM);
    opts.emit_rapidmod_path = rapidmod;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    if (!sema_load_inputs(&ctx, lib_in, 1) || !sema_resolve(&ctx) || !sema_write_rapidmod(&ctx, rapidmod)) {
        rc = fail("view", "cannot build", "Lib");
    }
    sema_free(&ctx);
    for (int all = 0; all < 2 && rc == 0; all++) {
        f = fopen(view, "w");
        if (!f) return fail("view", "cannot write", view);
        fputs("import SwiftUI\nimport Lib\n", f);
        if (all) lines(f, 40, "// title%d");
        fputs("struct V: View {\n    var body: some View { Text(title39()) }\n}\n", f);
        fclose(f);
        options(&opts, "Main", SEMA_TARGET_IOS_SIM);
        opts.import_rapidmods = imports;
        opts.import_count = 1;
        sema_init(&ctx, &opts);
        bool ok = sema_load_inputs(&ctx, view_in, 1) && sema_resolve(&ctx) &&
                  sema_emit_file(&ctx, 0, obj, why, sizeof(why));
        sema_free(&ctx);
        if (all && ok) rc = fail("view", "not refused", "40 functions");
        if (!all && ok && !file_contains(obj, "_$s3Lib7title39SSyF")) rc = fail("view", "wrong module for", "title39");
    }
    return rc;
}

int main(int argc, char **argv) {
    char tmp[] = "/tmp/w30_limits_XXXXXX";
    int bad = 0;
    expected_sums();
    if (!mkdtemp(tmp)) return fail("setup", "cannot make a directory", tmp);
    fflush(stdout);
    /* --one-process: for tools that look at the memory of this process */
    const int workers = argc > 1 && strcmp(argv[1], "--one-process") == 0 ? 1 : 4;
    if (workers == 1) { /* the settings of such a tool must not reach the programs started here */
        unsetenv("MallocStackLogging");
        unsetenv("MallocStackLoggingNoCompact");
    }
    pid_t kids[4];
    for (int w = 0; w < workers; w++) {
        kids[w] = workers == 1 ? 0 : fork();
        if (kids[w] != 0) continue;
        int wrong = 0;
        for (int i = w; i <= NCASES; i += workers) {
            char dir[512];
            snprintf(dir, sizeof(dir), "%s/%d", tmp, i);
            if (mkdir(dir, 0755) != 0) { wrong++; continue; }
            wrong += i < NCASES ? run_case(&CASES[i], dir) : run_view(dir);
        }
        fflush(stdout);
        if (workers > 1) _exit(wrong);
        bad = wrong;
    }
    for (int w = 0; w < workers && workers > 1; w++) {
        int st = 0;
        if (kids[w] < 0 || waitpid(kids[w], &st, 0) < 0 || !WIFEXITED(st)) bad++;
        else bad += WEXITSTATUS(st);
    }
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmp);
    if (system(cmd) != 0) bad++;
    printf("%s: %d cases, %d wrong\n", bad ? "FAIL" : "PASS", NCASES + 1, bad);
    return bad != 0;
}
