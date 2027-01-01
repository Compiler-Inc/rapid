/* test_sdk_swift.c: the JSON reader, mangled types, and the loader of Swift interfaces.
 * usage: test_sdk_swift                 small inputs, made here
 *        test_sdk_swift --work <dir>    loads every interface of a work directory and counts
 * sources: this file, compiler/{arena,ast,lexer,parser}.c, sdk/{sdk_build,sdk_json,sdk_demangle,build_modules,
 *          build_swift,build_generics,extract_swift}.c */
#include "../sdk/sdk_build.h"
#include "../sdk/sdk_demangle.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int passed, failed;

static void check(bool ok, const char *what, const char *got) {
    if (ok) { passed++; return; }
    failed++;
    printf("FAIL %s: %s\n", what, got ? got : "(none)");
}

static void check_text(const char *what, const char *got, const char *want) {
    bool ok = got && want ? strcmp(got, want) == 0 : got == want;
    check(ok, what, got);
}

/* ---- JSON ---- */

static FILE *stream(const char *text, size_t n) {
    FILE *f = tmpfile();
    if (!f || fwrite(text, 1, n, f) != n) { perror("tmpfile"); exit(2); }
    rewind(f);
    return f;
}

/* One letter for each token: { } [ ] k s n t f 0, `.` at the end, `!` for an error */
static void tokens(const char *json, char *out, size_t cap) {
    FILE *f = stream(json, strlen(json));
    SdkJson *j = sdk_json_open(f);
    size_t n = 0;
    for (;;) {
        SdkJsonToken t = sdk_json_next(j);
        if (n + 2 < cap) out[n++] = ".{}[]ksntf0!"[t];
        if (t == SDK_JSON_END || t == SDK_JSON_ERROR) break;
    }
    out[n] = 0;
    sdk_json_close(j);
    fclose(f);
}

static void test_json(void) {
    static const char *const cases[][2] = {
        { "{\"a\":1,\"b\":[true,false,null,\"x\"]}", "{kn" "k[tf0s]}." }, { "[]", "[]." }, { "{}", "{}." }, { "-1.5e3", "n." },
        { "[1,]", "[n!" }, { "{\"a\" 1}", "{!" }, { "[1 2]", "[n!" }, { "{\"a\":}", "{k!" }, { "\"ab", "!" }, { "[1", "[n!" },
        { "", "!" }, { "[1] 2", "[n]!" }, { "tru", "!" }, { "{1:2}", "{!" },
    };
    char got[64];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        tokens(cases[i][0], got, sizeof(got));
        check(strcmp(got, cases[i][1]) == 0, cases[i][0], got);
    }
    static const char text[] = "[\"a\\n\\u00e9\\ud83d\\ude00\\\\\",{\"k\":[1,{\"z\":\"]\"}]},7]";
    FILE *f = stream(text, sizeof(text) - 1);
    SdkJson *j = sdk_json_open(f);
    sdk_json_next(j);
    sdk_json_next(j);
    check(sv_eq_cstr(sdk_json_text(j), "a\n\xc3\xa9\xf0\x9f\x98\x80\\"), "escapes", NULL);
    check(sdk_json_skip(j), "skip", NULL);
    check(sdk_json_next(j) == SDK_JSON_NUM && sv_eq_cstr(sdk_json_text(j), "7"), "value after skip", NULL);
    sdk_json_close(j);
    fclose(f);
}

/* A brace is missing after `"t":{}`, and what follows is written as the stock compiler does it. */
static void test_lost_brace(void) {
    static const char text[] = "{\"m\":[{\"a\":[{\"r\":[{\"f\":{\"t\":{},\"l\":1}],\"v\":[2]},\"\":{\"c\":2}],{\"p\":1},\"x\",\"\",true,[3]},"
                               "\"\":{\"z\":1}],7}";
    static const char want[] = "{k[{kSkSkS}{kn}]}.";      /* S: skipped */
    FILE *f = stream(text, sizeof(text) - 1);
    SdkJson *j = sdk_json_open(f);
    char got[64];
    size_t n = 0;
    for (SdkJsonToken t; n < 60;) {
        t = sdk_json_next(j);
        got[n++] = ".{}[]ksntf0!"[t];
        if (t == SDK_JSON_END || t == SDK_JSON_ERROR) break;
        StrView key = sdk_json_text(j);
        if (t != SDK_JSON_KEY || (!sv_eq_cstr(key, "a") && key.len)) continue;
        got[n++] = sdk_json_skip(j) ? 'S' : '!';
    }
    got[n] = 0;
    check_text("missing brace", got, want);
    sdk_json_close(j);
    fclose(f);
}

/* A string over several blocks */
static void test_long_json(void) {
    size_t n = 700000;
    char *s = malloc(n + 4);
    if (!s) exit(2);
    s[0] = '[';
    s[1] = '"';
    memset(s + 2, 'x', n);
    s[n + 2] = '"';
    s[n + 3] = ']';
    FILE *f = stream(s, n + 4);
    SdkJson *j = sdk_json_open(f);
    sdk_json_next(j);
    check(sdk_json_next(j) == SDK_JSON_STR && sdk_json_text(j).len == n, "long string", NULL);
    check(sdk_json_next(j) == SDK_JSON_ARR_END && sdk_json_next(j) == SDK_JSON_END, "after a long string", NULL);
    sdk_json_close(j);
    fclose(f);
    free(s);
}

/* ---- Mangled types ---- */

static const char *param_name(const void *context, uint32_t depth, uint32_t index) {
    (void)context;
    static const char *const names[2][3] = { { "T", "U", "V" }, { "A", "B", "C" } };
    return depth < 2 && index < 3 ? names[depth][index] : NULL;
}

static void check_type(const char *mangled, const char *want) {
    Arena a;
    arena_init(&a, 4096);
    const SdkParamNames names = { .name = param_name, .context = NULL };
    const char *why = NULL;
    const AstType *t = sdk_demangle_type(&a, sv_from_cstr(mangled), &names, &why);
    char *text = NULL;
    size_t n = 0;
    FILE *f = open_memstream(&text, &n);
    if (!f) exit(2);
    if (t) sdk_print_type(f, t);
    else fputs("?", f);
    fclose(f);
    check(strcmp(text, want) == 0 && (t != NULL) == (why == NULL), mangled, text);
    free(text);
    arena_free(&a);
}

static void test_types(void) {
    static const char *const cases[][2] = {
        { "$sSiD", "Swift.Int" }, { "$sSaySSGD", "[Swift.String]" }, { "$sSDySSSiGD", "[Swift.String : Swift.Int]" },
        { "$sSiSgD", "Swift.Int?" }, { "$sytD", "()" }, { "$sSi_SStD", "(Swift.Int, Swift.String)" },
        { "$sSi1a_SS1btD", "(a: Swift.Int, b: Swift.String)" }, { "$ss5Error_pD", "any Swift.Error" }, { "$sypD", "Any" },
        { "$sxD", "T" }, { "$sq_D", "U" }, { "$sq0_D", "V" }, { "$sqd__D", "A" }, { "$sqd_0_D", "B" }, { "$sqd_1_D", "C" },
        { "$s7ElementQzD", "T.Element" }, { "$s7ElementSTQzD", "T.Element" }, { "$s7ElementSTQy_D", "U.Element" },
        { "$sSiSScD", "(Swift.String) -> Swift.Int" }, { "$sSiSS_SbtcD", "(Swift.String, Swift.Bool) -> Swift.Int" },
        { "$s4Test1AVyxxQp_QPGD", "Test.A<repeat T>" }, { "$s4Test1AVySi_SSQPGD", "Test.A<Swift.Int, Swift.String>" },
        { "$sytycD", "() -> ()" }, { "$s1aSiSS_tcD", "(Swift.String) -> Swift.Int" }, { "$sytyYaKcD", "() async throws -> ()" },
        { "$s4Test1AVD", "Test.A" }, { "$s4Test1AV1BVD", "Test.A.B" }, { "$s4Test1AVyxGD", "Test.A<T>" },
        { "$s4Test1AV1BVyx_q_GD", "Test.A<T>.B<U>" }, { "$ss5Error_pXpD", "any Swift.Error.Type" },
        { "$ss5Error_pmD", "(any Swift.Error).Protocol" }, { "$sSimD", "Swift.Int.Type" },
        { "$sSo8NSObjectCD", "__C.NSObject" }, { "$sSQ_SHpD", "any Swift.Equatable & Swift.Hashable" },
        { "$syXlD", "Swift.AnyObject" }, { "$sSaySSG_SitD", "([Swift.String], Swift.Int)" }, { "$sSizD", "inout Swift.Int" },
        { "$sScA_pD", "any _Concurrency.Actor" }, { "$sSc9D", "?" }, { "$sq9_D", "?" }, { "$s", "?" }, { "Si", "?" }, { "$sA_D", "?" }, { "$sSaD", "Swift.Array" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) check_type(cases[i][0], cases[i][1]);
    Arena a;
    arena_init(&a, 4096);
    check(sv_eq_cstr(sdk_demangle_nominal(&a, sv_from_cstr("$s4Test1AVyxGD")), "$s4Test1AV"), "bound type", NULL);
    check(sv_eq_cstr(sdk_demangle_nominal(&a, sv_from_cstr("$s4Test1P_pD")), "$s4Test1PP"), "protocol", NULL);
    check(sv_eq_cstr(sdk_demangle_nominal(&a, sv_from_cstr("$sSiD")), "$sSi"), "standard type", NULL);
    check(sdk_demangle_nominal(&a, sv_from_cstr("$sytD")).len == 0, "tuple", NULL);
    arena_free(&a);
}

/* ---- Loading ---- */

static const char *const lines[] = {
    "// swift-interface-format-version: 1.0",
    "// swift-module-flags: -target arm64-apple-ios27.3-simulator -enable-library-evolution -language-mode 5 -module-name M -module-abi-name MA",
    "import Swift",
    "@available(iOS 17.0, macOS 14.0, *)",
    "public struct Box<T, U> where T : Swift.Equatable, U : ~Swift.Copyable {",
    "  public var a, b: Swift.Int",
    "  @available(iOS 18.0, *)",
    "  @inlinable public func f(_ x: T, to y: Swift.Int) { return }",
    "  @available(*, deprecated)",
    "  @backDeployed(before: iOS 18.2, macOS 15.2)",
    "  public init(x: Swift.Int) { }",
    "  #if compiler(>=5.3) && $Embedded",
    "  public func never()",
    "  #elseif os(iOS) && targetEnvironment(simulator)",
    "  public func always()",
    "  #endif",
    "}",
    "public enum E { case p(Swift.Int, q: Swift.String), r }",
    "public class K {",
    "  deinit",
    "  public static func == (a: M.K, b: M.K) -> Swift.Bool",
    "  public subscript(i: Swift.Int) -> Swift.Int { get }",
    "}",
    "extension M.Box where T == Swift.Int {",
    "  @_alwaysEmitIntoClient public static func only() { }",
    "}",
    "@available(iOS, unavailable)",
    "public func gone()",
};

typedef struct Row { const char *at, *kind, *name, *usr, *extended, *type, *flags, *generics, *params; } Row;

/* `at`: text where the declaration begins */
static const Row rows[] = {
    { "struct Box", "struct", "Box", "s:1M3BoxV", "", "$s1M3BoxVyxq_GmD", "",
      "$sxD $sq_D|conforms_to:$sxD:s:SQ conforms_to:$sxD:s:s8CopyableP conforms_to:$sq_D:s:s9EscapableP", "" },
    { "struct Box", "typealias", "Element", "s:1M3BoxV7Elementa", "", "$sSayxGmD", "implicit", "", "" },
    { "struct Box", "constructor", "init(z:)", "s:1M3BoxV1zi", "", "$sy1M3BoxVyxq_GxcADmcD", "implicit", "", "z:z:$sxD" },
    { "a, b", "var", "a", "s:1M3BoxV1aSivp", "", "$sSiD", "", "", "" },
    { "b: Swift.Int\n", "var", "b", "s:1M3BoxV1bSivp", "", "$sSiD", "", "", "" },
    { "func f(", "func", "f(_:to:)", "s:f", "", "", "", "", "" },
    { "init(x", "constructor", "init(x:)", "s:x", "", "", "", "", "" },
    { "func always", "func", "always()", "s:always", "", "", "", "", "" },
    { "enum E", "enum", "E", "s:1M1EO", "", "$s1M1EOmD", "", "", "" },
    { "p(Swift", "enum_element", "p(_:q:)", "s:p", "", "", "", "", "" },
    { "r }", "enum_element", "r", "s:r", "", "", "", "", "" },
    { "class K", "class", "K", "s:1M1KC", "", "$s1M1KCmD", "", "", "" },
    { "deinit", "destructor", "deinit", "s:d", "", "", "", "", "" },
    { "func ==", "func", "==(_:_:)", "s:eq", "", "", "static", "", "" },
    { "subscript", "subscript", "subscript(_:)", "s:sub", "", "", "", "", "" },
    { "extension M", "extension", "", "s:e:s:only", "s:1M3BoxV", "", "",
      "$sxD $sq_D|same_type:$sxD:$sSiD conforms_to:$sq_D:s:s8CopyableP conforms_to:$sq_D:s:s9EscapableP", "" },
    { "func only", "func", "only()", "s:only", "", "", "static", "", "" },
    { "func gone", "func", "gone()", "s:gone", "", "", "", "", "" },
};

static const char header[] = "#start\tend\tkind\tname\tusr\textended_usr\tinterface_type\tflags\taccess\tgeneric_signature\t"
                             "requirement_signature\tconformances\tparams\n";

static FILE *create(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    return f;
}

static void write_module(const char *dir) {
    char *text = NULL;
    size_t n = 0;
    FILE *m = open_memstream(&text, &n);
    if (!m) exit(2);
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) fprintf(m, "%s\n", lines[i]);
    fclose(m);
    FILE *f = create(dir, "M.swiftinterface");
    fwrite(text, 1, n, f);
    fclose(f);
    f = create(dir, "M.decls.tsv");
    fputs(header, f);
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const Row *r = &rows[i];
        const char *at = strstr(text, r->at);
        if (!at) { printf("no '%s'\n", r->at); exit(2); }
        fprintf(f, "%zu\t%zu\t%s\t%s\t%s\t%s\t%s\t%s\tpublic\t%s\t\t\t%s\n", (size_t)(at - text), (size_t)(at - text), r->kind,
                r->name, r->usr, r->extended, r->type, r->flags, r->generics, r->params);
    }
    fclose(f);
    free(text);
}

static const SdkBuildDecl *find(const SdkBuild *b, const char *full_name) {
    for (uint32_t i = 1; i < b->decl_count; i++) if (strcmp(b->decls[i].full_name, full_name) == 0) return &b->decls[i];
    static const SdkBuildDecl none = { .name = "", .full_name = "" };
    check(false, "declaration missing", full_name);
    return &none;
}

static void check_requirement(const SdkBuildDecl *d, uint32_t i, SdkRequirementKind kind, const char *want) {
    char *text = NULL;
    size_t n = 0;
    if (!d->generics || i >= d->generics->requirement_count) { check(false, want, "no such requirement"); return; }
    const SdkRequirement *r = &d->generics->requirements[i];
    FILE *f = open_memstream(&text, &n);
    if (!f) exit(2);
    sdk_print_type(f, r->subject);
    if (r->other) { fputs(", ", f); sdk_print_type(f, r->other); }
    fclose(f);
    check(r->kind == kind && strcmp(text, want) == 0, want, text);
    free(text);
}

static void check_loaded(const SdkBuild *b, SdkModuleId module) {
    const SdkBuildModule *m = &b->modules[module];
    check(m->rows == 16 && m->joined == 16 && m->implicit == 2, "rows joined", NULL);
    check_text("name in symbols", m->info.abi_name, "MA");
    check((m->info.flags & SDK_MOD_RESILIENT) != 0, "library evolution", NULL);
    check((m->info.flags & (SDK_MOD_MODE_5 | SDK_MOD_MODE_6)) == SDK_MOD_MODE_5, "language mode", NULL);
    const SdkBuildDecl *box = find(b, "Box"), *f = find(b, "f(_:to:)"), *init = find(b, "init(x:)");
    check(box->introduced == 17u << 16 && f->introduced == 18u << 16, "introduced", NULL);
    check(find(b, "a")->introduced == 17u << 16 && find(b, "b")->element == 1, "variables", NULL);
    check((f->flags & SDK_DECL_INLINABLE) && f->has_body, "inlinable", NULL);
    check((init->flags & SDK_DECL_DEPRECATED) && init->back_deployed_before == (18u << 16 | 2u << 8), "back deployed", NULL);
    check((find(b, "only()")->flags & SDK_DECL_CLIENT_EMITTED) != 0, "emitted into clients", NULL);
    check((find(b, "gone()")->flags & SDK_DECL_UNAVAILABLE) != 0, "unavailable", NULL);
    check(find(b, "p(_:q:)")->element == 0 && find(b, "r")->element == 1, "cases", NULL);
    for (uint32_t i = 1; i < b->decl_count; i++) check(strcmp(b->decls[i].name, "never") != 0, "inactive declaration", NULL);
    check(box->generics && box->generics->param_count == 2 && box->generics->requirement_count == 2, "signature", NULL);
    check_requirement(box, 0, SDK_REQ_CONFORMS, "T, Swift.Equatable");
    check_requirement(box, 1, SDK_REQ_NOT_COPYABLE, "U");
    const SdkBuildDecl *ext = find(b, "");
    check(ext->generics && ext->generics->requirement_count == 1, "signature of an extension", NULL);
    check_requirement(ext, 0, SDK_REQ_SAME_TYPE, "T, Swift.Int");
    const SdkBuildDecl *alias = find(b, "Element"), *made = find(b, "init(z:)");
    check(alias->ast && alias->ast->as.alias_decl.aliased_type && alias->ast->as.alias_decl.aliased_type->kind == TYPE_ARRAY,
          "implicit type alias", NULL);
    check(made->ast && made->ast->as.func_decl.param_count == 1 && (made->flags & SDK_DECL_IMPLICIT), "implicit initializer", NULL);
}

/* An interface that imports its own headers, in an SDK without them. */
static void test_not_importable(const char *dir) {
    FILE *f = create(dir, "N.swiftinterface"), *report = tmpfile();
    fputs("// swift-interface-format-version: 1.0\n// swift-module-flags: -module-name N\n@_exported import N\nimport Swift\npublic struct S {\n}\n", f);
    fclose(f);
    SdkBuild b;
    check(sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report), "init", b.error);
    SdkModuleId m = sdk_build_add_module(&b, "N");
    b.modules[m].info.flags |= SDK_MOD_SWIFT;
    check(sdk_load_swift(&b, m) && b.decl_count == 1 && !(b.modules[m].info.flags & SDK_MOD_SWIFT), "module that cannot be imported", b.error);
    char line[1024] = "";
    rewind(report);
    check(fgets(line, sizeof(line), report) && !strncmp(line, "N\tnot importable\tN\t", 19), "its report", line);
    sdk_build_free(&b);
    fclose(report);
    char path[1024];
    snprintf(path, sizeof(path), "%s/N.swiftinterface", dir);
    unlink(path);
}

/* ---- The extractor, with a script in place of the stock compiler ---- */

#define HEAD "// swift-interface-format-version: 1.0\n// swift-module-flags: -target x -enable-library-evolution -package-name \"a b\" -module-name X\n"
static const char plain[] = HEAD "import Swift\npublic struct A<T> {\n}\n@available(iOS 17, *)\n"
    "extension X.A : Swift.Equatable where T : Swift.Equatable {\n  public static func == (a: X.A<T>, b: X.A<T>) -> Swift.Bool\n}\n"
    "extension X.A {\n}\n";
static const char marked[] = HEAD "import Swift\npublic struct A<T> {\n}\n"
    "@available(*, unavailable) extension X.A where T : Swift.Equatable  { typealias __signature_0 = () }\n@available(iOS 17, *)\n"
    "extension X.A : Swift.Equatable where T : Swift.Equatable {\n  public static func == (a: X.A<T>, b: X.A<T>) -> Swift.Bool\n}\n"
    "@available(*, unavailable) extension X.A  { typealias __signature_1 = () }\nextension X.A {\n}\n";

static const char script[] = "#!/bin/sh\nd=$(dirname \"$0\")\nfor a; do last=$a; done\ncp \"$last\" \"$d/seen\"\nprintf '%s\n' \"$@\" > \"$d/args\"\n"
    "cat \"$d/dump.json\"\n[ ! -f \"$d/fail\" ]\n";

static void put_text(const char *dir, const char *name, const char *text) {
    FILE *f = create(dir, name);
    fputs(text, f);
    fclose(f);
}

static char *get_text(const char *dir, const char *name) {
    static char text[8192];
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(text, 1, sizeof(text) - 1, f) : 0;
    text[n] = 0;
    if (f) fclose(f);
    return text;
}

static size_t place(const char *text, const char *what) { return (size_t)(strstr(text, what) - text); }

#define SIGNATURE "\"generic_signature\":{\"_kind\":\"generic_signature\",\"generic_params\":[\"$sxD\"],\"generic_reqs\":[" \
    "{\"_kind\":\"requirement\",\"first_type\":\"$sxD\",\"kind\":\"conforms_to\",\"protocol\":\"%s\"}]}"

static void put_dump(const char *dir, const char *stray) {
    size_t a = place(marked, "struct A"), e = place(marked, "extension X.A : "), f = place(marked, "func =="), last = place(marked, "extension X.A {\n");
    FILE *o = create(dir, "dump.json");
    fprintf(o, "{\"_kind\":\"source_file\",\"items\":[{\"_kind\":\"import_decl\",\"range\":{\"start\":1,\"end\":2}},"
            "{\"_kind\":\"struct_decl\",\"usr\":\"s:1X1AV\",\"range\":{\"start\":%zu,\"end\":%zu},\"name\":{\"_kind\":\"decl_name\",\"base_name\":"
            "{\"_kind\":\"base_name\",\"name\":\"A\"}},\"interface_type\":\"$s1X1AVyxGmD\",\"access\":\"public\"}", a, a + 11);
    static const char *const protocols[] = { "s:SQ", "s:s8CopyableP" };
    for (int i = 0; i < 2; i++) {
        size_t at = i ? last : e;
        fprintf(o, ",{\"_kind\":\"extension_decl\",\"range\":{\"start\":%zu,\"end\":%zu},\"extended_type\":\"$s1X1AVD\",\"members\":["
                "{\"_kind\":\"typealias\",\"name\":{\"_kind\":\"decl_name\",\"base_name\":{\"_kind\":\"base_name\",\"name\":\"__signature_%d\"}}," SIGNATURE "}]}",
                at - 60, at - 2, i, protocols[i]);
        fprintf(o, ",{\"_kind\":\"extension_decl\",\"usr\":\"s:e:%d\",\"range\":{\"start\":%zu,\"end\":%zu},\"extended_type\":\"$s1X1AVD\",\"members\":[", i, at, at + 9);
        if (!i) fprintf(o, "{\"_kind\":\"func_decl\",\"usr\":\"s:eq\",\"range\":{\"start\":%zu,\"end\":%zu},\"static\":true,\"access\":\"public\","
                        "\"name\":{\"_kind\":\"decl_name\",\"base_name\":{\"_kind\":\"base_name\",\"name\":\"==\"},\"args\":[\"\",\"\"]}}", f, f + 4);
        fputs("]}", o);
    }
    fprintf(o, "%s]}\n", stray);
    fclose(o);
}

static void check_rows(const char *dir) {
    char want[2048];
    size_t a = place(plain, "struct A"), e = place(plain, "extension X.A : "), f = place(plain, "func =="), last = place(plain, "extension X.A {\n");
    const char *text = get_text(dir, "X.decls.tsv");
    check(!strncmp(text, header, strlen(header)), "header of the table", text);
    snprintf(want, sizeof(want), "%zu\t%zu\tstruct\tA\ts:1X1AV\t\t$s1X1AVyxGmD\t\tpublic\t", a, a + 11);
    check(strstr(text, want) != NULL, "row of a type", text);
    snprintf(want, sizeof(want), "\n%zu\t%zu\textension\t\ts:e:0\ts:1X1AV\t\t\t\t$sxD|conforms_to:$sxD:s:SQ\t", e, e + 9);
    check(strstr(text, want) != NULL, "row of an extension, with the signature of its mark", text);
    snprintf(want, sizeof(want), "\n%zu\t%zu\tfunc\t==(_:_:)\ts:eq\t\t\tstatic\tpublic\t", f, f + 4);
    check(strstr(text, want) != NULL, "row of a member", text);
    snprintf(want, sizeof(want), "\n%zu\t%zu\textension\t\ts:e:1\ts:1X1AV\t\t\t\t$sxD|conforms_to:$sxD:s:s8CopyableP\t", last, last + 9);
    check(strstr(text, want) != NULL, "row after two marks", text);
    check(!strstr(text, "__signature_"), "no mark in the table", text);
}

static void remove_in(const char *dir, const char *const *names, size_t n) {
    char path[1024];
    for (size_t i = 0; i < n; i++) { snprintf(path, sizeof(path), "%s/%s", dir, names[i]); remove(path); }
}

static void test_extractor(const char *dir) {
    static const char *const made[] = { "usr", "usr/lib", "usr/lib/swift", "usr/lib/swift/X.swiftmodule" };
    static const char *const left[] = { "usr/lib/swift/X.swiftmodule/arm64-apple-ios-simulator.swiftinterface", "usr/lib/swift/X.swiftmodule",
        "usr/lib/swift", "usr/lib", "usr", "swift-frontend", "dump.json", "seen", "args", "fail", "X.swiftinterface", "X.decls.tsv" };
    char path[1024], err[1024] = "";
    for (size_t i = 0; i < sizeof(made) / sizeof(*made); i++) { snprintf(path, sizeof(path), "%s/%s", dir, made[i]); mkdir(path, 0700); }
    put_text(dir, left[0], plain);
    put_text(dir, "swift-frontend", script);
    snprintf(path, sizeof(path), "%s/swift-frontend", dir);
    chmod(path, 0700);
    put_dump(dir, "");
    SdkExtract x = { .sdk = dir, .target = "arm64-apple-ios27.3-simulator", .toolchain_bin = dir, .cache = dir, .out = dir };
    check(sdk_extract_swift(&x, "X", err, sizeof(err)), "extractor", err);
    check_text("text with marks", get_text(dir, "seen"), marked);
    check_text("copy of the interface", get_text(dir, "X.swiftinterface"), plain);
    check(strstr(get_text(dir, "args"), "\n-enable-library-evolution\n-package-name\na b\n") && !strstr(get_text(dir, "args"), "\nx\n"),
          "flags of the interface", get_text(dir, "args"));
    check_rows(dir);
    put_dump(dir, ",{\"_kind\":\"new_decl\"}");
    check(!sdk_extract_swift(&x, "X", err, sizeof(err)) && strstr(err, "unknown kind of declaration: new"), "unknown declaration", err);
    put_dump(dir, ",{\"_kind\":\"extension_decl\",\"usr\":\"s:e:2\"}");
    check(!sdk_extract_swift(&x, "X", err, sizeof(err)) && strstr(err, "extension without a mark"), "extension without a mark", err);
    put_text(dir, "dump.json", "{\"_kind\":\"source_file\",\"items\":[");
    check(!sdk_extract_swift(&x, "X", err, sizeof(err)), "half a dump", err);
    put_dump(dir, "");
    put_text(dir, "fail", "");
    check(!sdk_extract_swift(&x, "X", err, sizeof(err)) && strstr(err, "swift-frontend failed"), "compiler that fails", err);
    check(!sdk_extract_swift(&x, "Y", err, sizeof(err)) && strstr(err, "in the SDK"), "module without an interface", err);
    remove_in(dir, left, sizeof(left) / sizeof(*left));
}

static void test_loader(void) {
    const char *tmp = getenv("TMPDIR");
    char dir[900];
    snprintf(dir, sizeof(dir), "%s/sdkswiftXXXXXX", tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror(dir); exit(2); }
    write_module(dir);
    SdkBuild b;
    FILE *report = tmpfile();
    check(sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report), "init", b.error);
    SdkModuleId m = sdk_build_add_module(&b, "M");
    b.modules[m].info.flags |= SDK_MOD_SWIFT;
    bool ok = sdk_load_swift(&b, m);
    check(ok, "load", b.error);
    if (ok) { check(sdk_bind_generics(&b), "generics", b.error); check_loaded(&b, m); }
    rewind(report);
    for (char line[1024]; fgets(line, sizeof(line), report);)
        check(strstr(line, "no such module") != NULL, "report", line);
    sdk_build_free(&b);
    fclose(report);
    const char *const files[] = { "M.swiftinterface", "M.decls.tsv" };
    for (size_t i = 0; i < 2; i++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        unlink(path);
    }
    test_not_importable(dir);
    test_extractor(dir);
    check(rmdir(dir) == 0, "nothing is left behind", dir);
}

/* In source order, each once, submodules as their module, without the module itself. */
static void test_imports(void) {
    static const char text[] =
        "// swift-interface-format-version: 1.0\n// swift-module-flags: -module-name M\n"
        "import C.Sub\nimport A.One\n@_exported import M\n@preconcurrency public import B\n"
        "import A.Two\nimport struct D.T\nimport Missing\nimport A\npublic func f()\n";
    const char *tmp = getenv("TMPDIR");
    char dir[900], path[1024];
    snprintf(dir, sizeof(dir), "%s/sdkswiftXXXXXX", tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror(dir); exit(2); }
    snprintf(path, sizeof(path), "%s/M.swiftinterface", dir);
    FILE *f = fopen(path, "w"), *report = tmpfile();
    if (!f || !report || fputs(text, f) < 0 || fclose(f) != 0) { perror(path); exit(2); }
    SdkBuild b;
    check(sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report), "init", b.error);
    static const char *const names[] = { "A", "B", "C", "D" };
    uint32_t id[4];
    for (size_t i = 0; i < 4; i++) id[i] = sdk_build_add_module(&b, names[i]);
    SdkModuleId m = sdk_build_add_module(&b, "M");
    b.modules[m].info.flags |= SDK_MOD_SWIFT | SDK_MOD_CLANG; /* `import M` is its headers */
    b.allow_missing = true; /* there is no M.decls.tsv */
    check(sdk_load_swift(&b, m), "load", b.error);
    const SdkBuildModule *bm = &b.modules[m];
    check(bm->swift_import_count == 4 && bm->swift_imports[0] == id[2] && bm->swift_imports[1] == id[0] &&
          bm->swift_imports[2] == id[1] && bm->swift_imports[3] == id[3], "imports", NULL);
    bool missing = false;
    rewind(report);
    for (char line[1024]; fgets(line, sizeof(line), report);) missing |= strstr(line, "Missing") != NULL;
    check(missing, "an import that the SDK does not have is reported", NULL);
    sdk_build_free(&b);
    fclose(report);
    unlink(path);
    rmdir(dir);
}

/* ---- Real data ---- */

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int run_work(const char *dir) {
    SdkBuild b;
    if (!sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", stdout)) { printf("%s\n", b.error); return 2; }
    if (!sdk_load_modules(&b)) { printf("%s\n", b.error); return 2; }
    b.allow_missing = true;
    double start = now();
    uint32_t bad = 0;
    uint64_t row_count = 0, joined = 0, implicit = 0;
    for (SdkModuleId m = 1; m < b.module_count; m++) {
        if (!(b.modules[m].info.flags & SDK_MOD_SWIFT)) continue;
        if (!sdk_load_swift(&b, m)) { bad++; printf("FAIL %s\n", b.error); continue; }
        row_count += b.modules[m].rows;
        joined += b.modules[m].joined;
        implicit += b.modules[m].implicit;
    }
    double loaded = now();
    sdk_bind_generics(&b);
    uint32_t generic = 0, unknown = 0, with_usr = 0;
    uint32_t *by_module = calloc(b.module_count, sizeof(*by_module));
    if (!by_module) return 2;
    for (uint32_t i = 1; i < b.decl_count; i++) {
        by_module[b.decls[i].module] += (b.decls[i].flags & SDK_DECL_GENERICS_UNKNOWN) != 0;
        generic += b.decls[i].generics != NULL;
        unknown += (b.decls[i].flags & SDK_DECL_GENERICS_UNKNOWN) != 0;
        with_usr += b.decls[i].usr != NULL;
    }
    for (SdkModuleId m = 1; m < b.module_count; m++)
        printf("module\t%s\t%u rows\t%u joined\t%u implicit\t%u signatures not known\n", b.modules[m].info.name, b.modules[m].rows,
               b.modules[m].joined, b.modules[m].implicit, by_module[m]);
    free(by_module);
    printf("%u modules, %u not loaded; %u declarations, %u with a USR, %llu implicit; %llu of %llu rows joined; "
           "%u signatures, %u not known; load %.2f s, signatures %.2f s\n", b.module_count - 1, bad, b.decl_count - 1, with_usr,
           (unsigned long long)implicit, (unsigned long long)joined, (unsigned long long)row_count, generic, unknown,
           loaded - start, now() - loaded);
    /* Every row has a declaration and every declaration a row. Signatures of extensions of header types
     * are not known here, because this loads no headers. */
    bool ok = !bad && joined == row_count && b.decl_count - 1 - implicit == row_count;
    sdk_build_free(&b);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--work") == 0) return run_work(argv[2]);
    if (argc != 1) { fprintf(stderr, "usage: %s [--work <dir>]\n", argv[0]); return 2; }
    test_json();
    test_long_json();
    test_lost_brace();
    test_types();
    test_loader();
    test_imports();
    printf("test_sdk_swift: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
