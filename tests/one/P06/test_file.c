/* test_file: a module image gives back the trees it was made from, notices damage, and stays the same when only a body
 * changes. usage: test_file [source.swift ...]   With sources: also sizes and times. */
#include "module_image.h"

#include "desugar.h"
#include "parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failed, passed;

#define CHECK(cond, ...) do { \
        if (cond) { passed++; break; } \
        failed++; \
        printf("FAIL %s:%d ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        putchar('\n'); \
    } while (0)

static const char source_a[] =
    "@_exported import Swift\n"
    "infix operator <+> : Sum\n"
    "prefix operator ~~\n"
    "precedencegroup Sum { associativity: left higherThan: AdditionPrecedence }\n"
    "public struct Point<T: Equatable>: Equatable where T: Sendable {\n"
    "    public var x, y: T\n"
    "    private let secret = 7\n"
    "    var sum: Int { get { return 1 } set { print(newValue) } }\n"
    "    @inlinable public var twice: Int { return secret * 2 }\n"
    "    public init(x: T, y: T = 3, file: String = #file) { self.x = x; self.y = y }\n"
    "    @inlinable public func go(_ f: @escaping (Int, inout T) throws -> Void = { _, _ in }) rethrows {\n"
    "        func inner() -> Int { return 4 }\n"
    "        for i in 0..<3 where i > 1 { print(\"a\\(i)\", inner()) }\n"
    "    }\n"
    "    subscript(i: Int, row row: Int) -> T { x }\n"
    "    enum Kind: Int { case a = 1, b; case c }\n"
    "}\n"
    "open class Base { open func f() { print(1) }\n deinit { print(2) } }\n"
    "extension Point: CustomStringConvertible { public var description: String { \"p\" } }\n"
    "public func shape() -> some Equatable { return 3 }\n"
    "func empty() {}\n"
    "print(\"top\")\n";

static const SourceFile *parse(Arena *arena, const char *text, size_t length, const char *name) {
    ParseResult result;
    const SourceFile *file = parse_source_file(arena, text, (uint32_t)length, &result);
    CHECK(result.ok, "%s: line %u: %s", name, result.first_error.loc.line, result.first_error.msg);
    return file;
}

static const char *print(Arena *arena, const SourceFile *file) {
    const char *why = "";
    const char *text = ds_print_file(arena, file, NULL, &why);
    CHECK(text, "cannot be printed: %s", why);
    return text ? text : "";
}

static char *read_all(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *data = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        *size = (size_t)ftell(f);
        rewind(f);
        data = malloc(*size + 1);
        if (data && fread(data, 1, *size, f) != *size) *size = 0;
    }
    fclose(f);
    return data;
}

static void put_all(const char *path, const char *data, size_t size) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(data, 1, size, f) == size, "cannot write %s", path);
    if (f) fclose(f);
}

static const ModuleImageInfo info = {.name = "Lib", .abi_name = "Lib", .target = "arm64-apple-ios26.0-simulator",
                                     .language_mode = 6, .default_main_actor = true};
static const char *const symbols[] = {"$s3Lib1AVMa", "$s3Lib1AVN", "main", "$s3Lib1fyyF"};
static const uint32_t versions[] = {0, 27u << 16, 0, UINT32_MAX};
static const ModuleSymbols names = {symbols, 4, true, versions};

static bool save(Arena *arena, const char *path, const char *text) {
    const char *why = "";
    ModuleImageFile file = {.source = module_image_strip(NULL, arena, parse(arena, text, strlen(text), "text"), NULL)};
    bool ok = module_image_save(arena, path, &info, &file, 1, &names, &why);
    CHECK(ok, "not saved: %s", why);
    return ok;
}

/* Which function kept its statements? */
static const AstDecl *member(const SourceFile *file, uint32_t decl, uint32_t index) {
    return file->decls[decl]->as.type_decl.members[index];
}

static void test_round_trip(Arena *arena, const char *dir) {
    const char *path = one_printf(arena, "%s/a.module", dir), *again = one_printf(arena, "%s/b.module", dir), *why = "";
    ModuleDecls originals = {0}, numbered = {0};
    const SourceFile *source = parse(arena, source_a, strlen(source_a), "a");
    const SourceFile *stripped = module_image_strip(NULL, arena, source, &originals);
    static const ModuleAnswer answers[] = {{MODULE_ANSWER_TYPE, 6, 0, 0, "Swift.Int"}, {MODULE_ANSWER_OPAQUE, 21, 0, 1, NULL}};
    ModuleImageFile file = {.source = stripped, .discriminator = "_0123", .answers = answers, .answer_count = 2};
    ModuleImageFile files[2] = {file, {.source = parse(arena, "", 0, "nothing"), .open = "a reason"}}, out;
    CHECK(module_image_save(arena, path, &info, files, 2, &names, &why), "%s", why);
    ModuleImage *image = module_image_open(arena, path, &why);
    CHECK(image, "not opened: %s", why);
    if (!image) return;
    const ModuleImageInfo *got = module_image_info(image);
    CHECK(!strcmp(got->name, "Lib") && !got->package_name && got->default_main_actor && !got->evolution &&
              got->language_mode == 6, "facts of the module");
    uint32_t since = 0;
    for (uint32_t i = 0; i < names.count; i++)
        CHECK(module_image_defines(image, symbols[i], &since) && since == versions[i], "%s is not there, or not since then", symbols[i]);
    CHECK(!module_image_defines(image, "$s3Lib1AVMn", &since) && !module_image_defines(image, "", &since) && module_image_knows_symbols(image),
          "a symbol that was not promised");
    CHECK(module_image_file(image, arena, 0, &out), "the file is damaged");
    CHECK(!strcmp(print(arena, out.source), print(arena, stripped)), "the trees differ:\n%s", print(arena, out.source));
    CHECK(!strcmp(out.discriminator, "_0123") && !out.open, "facts of the file");
    CHECK(out.answer_count == 2 && !strcmp(out.answers[0].text, "Swift.Int") && out.answers[1].index == 1 &&
              !out.answers[1].text && out.answers[1].decl == 21, "answers");
    module_image_decls(arena, out.source, &numbered);
    CHECK(numbered.count == originals.count, "%u declarations, not %u", numbered.count, originals.count);
    for (uint32_t i = 0; i < numbered.count && i < originals.count; i++) {
        CHECK(numbered.items[i]->kind == originals.items[i]->kind, "declaration %u", i);
    }
    const AstDecl *twice = member(out.source, 4, 3), *go = member(out.source, 4, 5), *init = member(out.source, 4, 4);
    CHECK(twice->as.var_decl.bindings[0].accessors[0].body_count == 1, "the body of an inlinable property");
    CHECK(go->as.func_decl.body_count == 2, "the body of an inlinable function");
    CHECK(init->as.func_decl.has_body && !init->as.func_decl.body, "a body that is left out");
    CHECK(source->decls[4]->as.type_decl.members[4]->as.func_decl.body_count == 2, "the source has changed");
    ModuleImageFile second = {0};
    CHECK(module_image_file(image, arena, 1, &second) && second.source->decl_count == 0 &&
              !strcmp(second.open, "a reason"), "the second file");
    CHECK(!module_image_file(image, arena, 2, &second), "a file that is not there");
    ModuleImageFile copy[2] = {out, {.source = parse(arena, "", 0, "nothing"), .open = "a reason"}};
    CHECK(module_image_save(arena, again, &info, copy, 2, &names, &why), "%s", why);
    size_t n1 = 0, n2 = 0;
    char *one = read_all(path, &n1), *two = read_all(again, &n2);
    CHECK(one && two && n1 == n2 && !memcmp(one, two, n1), "the image of an image differs");
    free(one);
    free(two);
    ParseResult result;
    StrView ops = module_image_operators(image);
    (void)parse_source_file_with(arena, "let a = 1 <+> 2 <+> 3 + 4", 25, parse_operator_table(arena, &ops, 1), &result);
    CHECK(result.ok && ops.len, "operators: %s", ops.ptr);
    const SourceFile *with = parse_source_file_with(arena, "let a = 1 <+> 2 <+> 3 + 4", 25,
                                                    parse_operator_table(arena, &ops, 1), &result);
    const AstExpr *e = with->decls[0]->as.var_decl.bindings[0].init;
    CHECK(e->kind == EXPR_BINARY && !e->fold_error && sv_eq_cstr(e->as.op_expr.op, "+"), "an imported operator");
    module_image_close(image);
}

static void test_same(Arena *arena, const char *dir) {
    const char *path = one_printf(arena, "%s/same.module", dir);
    struct stat before, after;
    if (!save(arena, path, "public func f() -> Int { 1 }")) return;
    CHECK(stat(path, &before) == 0, "no file");
    save(arena, path, "\n\npublic func f() -> Int { let a = 2; return a }");
    CHECK(stat(path, &after) == 0 && before.st_ino == after.st_ino, "written again after a change inside of a body");
    save(arena, path, "public func f() -> UInt { 1 }");
    CHECK(stat(path, &after) == 0 && before.st_ino != after.st_ino, "not written after a change of a type");
}

/* Every byte changed, every length: refused, never a crash. */
static void test_damage(Arena *arena, const char *dir) {
    const char *path = one_printf(arena, "%s/same.module", dir), *bad = one_printf(arena, "%s/bad.module", dir), *why;
    size_t size = 0;
    char *data = read_all(path, &size);
    uint32_t opened = 0;
    for (size_t i = 0; data && i < size * 2; i++) {
        size_t at = i / 2;
        if (i % 2) data[at] ^= 0x15;
        put_all(bad, data, i % 2 ? size : at);
        why = NULL;
        ModuleImage *image = module_image_open(arena, bad, &why);
        if (image) opened++;
        else if (!why) opened++;
        if (i % 2) data[at] ^= 0x15;
    }
    CHECK(data && size && opened == 0, "%u damaged files were opened", opened);
    why = NULL;
    CHECK(!module_image_open(arena, one_printf(arena, "%s/none.module", dir), &why) && why, "a missing file");
    CHECK(!module_image_save(arena, one_printf(arena, "%s/none/x.module", dir), &info, NULL, 0, &names, &why), "no folder");
    free(data);
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void measure(Arena *arena, const char *dir, char **paths, uint32_t count) {
    const char *path = one_printf(arena, "%s/big.module", dir), *why = "";
    ModuleImageFile *files = ONE_NEW_N(arena, ModuleImageFile, count);
    size_t bytes = 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < count; i++) {
        size_t size = 0;
        const char *text = read_all(paths[i], &size);
        ParseResult result;
        const SourceFile *source = text ? parse_source_file(arena, text, (uint32_t)size, &result) : NULL;
        if (!source || !result.ok) continue;
        files[used++] = (ModuleImageFile){.source = source};
        bytes += size;
    }
    double t0 = now_ms();
    for (uint32_t i = 0; i < used; i++) files[i].source = module_image_strip(NULL, arena, files[i].source, NULL);
    CHECK(module_image_save(arena, path, &info, files, used, &names, &why), "%s", why);
    double t1 = now_ms();
    ModuleImage *image = module_image_open(arena, path, &why);
    CHECK(image, "%s", why);
    if (!image) return;
    double t2 = now_ms();
    uint32_t decls = 0, bad = 0;
    for (uint32_t i = 0; i < used; i++) {
        ModuleImageFile out;
        CHECK(module_image_file(image, arena, i, &out), "file %u", i);
        if (out.source) decls += out.source->decl_count;
        files[i].discriminator = NULL;
    }
    double t3 = now_ms();
    for (uint32_t i = 0; i < used; i++) {
        ModuleImageFile out;
        const char *w = NULL;
        if (!module_image_file(image, arena, i, &out)) continue;
        const char *a = ds_print_file(arena, files[i].source, NULL, &w), *b = ds_print_file(arena, out.source, NULL, &w);
        if (!!a != !!b || (a && strcmp(a, b) != 0)) {
            bad++;
            const char *x = a ? a : "", *y = b ? b : "", *line = x;
            for (; *x && *x == *y; x++, y++) if (*x == '\n') line = x + 1;
            printf("file %u: %.*s\n", i, (int)strcspn(line, "\n"), line);
        }
    }
    CHECK(bad == 0, "%u files differ", bad);
    struct stat st;
    if (stat(path, &st) != 0) st.st_size = 0;
    printf("%u of %u files, %zu bytes of source, %lld bytes of image, %u declarations at top level; write %.2f ms, "
           "open %.2f ms, read %.2f ms\n", used, count, bytes, (long long)st.st_size, decls, t1 - t0, t2 - t1, t3 - t2);
    module_image_close(image);
}

int main(int argc, char **argv) {
    char dir[] = "/tmp/p06_file_XXXXXX";
    if (!mkdtemp(dir)) return 2;
    Arena arena;
    arena_init(&arena, 1u << 20);
    test_round_trip(&arena, dir);
    test_same(&arena, dir);
    test_damage(&arena, dir);
    if (argc > 1) measure(&arena, dir, argv + 1, (uint32_t)(argc - 1));
    arena_free(&arena);
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
