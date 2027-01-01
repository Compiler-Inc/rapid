/* sdk_actor_check: which members of header classes and protocols are on the main actor, in an SDK image and for the
 * stock compiler?
 * usage: sdk_actor_check <image> <sdk> <toolchain bin> <module cache> <module>
 * Stock is asked about each member in a function that is on no actor. A method is given the type `Never`: the error
 * says its own type. A property is read: there is a diagnostic when it is on the main actor. A member that stock
 * refuses for another reason is counted. Status 1 when one differs.
 * Links with sdk/{sdk_image,sdk_image_ast,sdk_build,sdk_demangle}.c and compiler/{arena,ast}.c. */
#include "../sdk/sdk_build.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum Answer { NONE, ACTOR, FREE, REFUSED } Answer;
typedef struct Question { SdkDeclId id; Answer answer; } Question;
typedef struct Check { SdkImage *img; Question *items; uint32_t count, cap; } Check;

static void add(Check *c, SdkDeclId id) {
    if (c->count == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 1024;
        c->items = realloc(c->items, c->cap * sizeof(*c->items));
        if (!c->items) { fprintf(stderr, "sdk_actor_check: out of memory\n"); exit(2); }
    }
    c->items[c->count++] = (Question){ .id = id };
}

static void collect(Check *c, SdkModuleId module) {
    const uint32_t n = sdk_decl_count(c->img);
    for (SdkDeclId id = 1; id <= n; id++) {
        SdkDecl d, type;
        if (!sdk_decl(c->img, id, &d) || d.module != module || !d.nominal || !(d.flags & SDK_DECL_FROM_CLANG)) continue;
        if (d.kind != DECL_FUNC && d.kind != DECL_VAR && d.kind != DECL_LET) continue;
        if (d.flags & SDK_DECL_UNAVAILABLE || !sdk_decl(c->img, d.nominal, &type) || type.flags & SDK_DECL_UNAVAILABLE) continue;
        if (type.kind == DECL_CLASS || (type.kind == DECL_PROTOCOL && !(d.flags & SDK_DECL_STATIC))) add(c, id);
    }
}

static void write_type(const SdkImage *img, FILE *f, SdkDeclId id) {
    SdkDecl d;
    if (!sdk_decl(img, id, &d)) return;
    if (d.nominal) { write_type(img, f, d.nominal); fputc('.', f); }
    fprintf(f, "`%s`", d.name);
}

static void write_whole_type(SdkImage *img, FILE *f, SdkDeclId id) {
    SdkGenerics g;
    write_type(img, f, id);
    if (!sdk_generics(img, id, &g)) return;
    for (uint32_t i = 0; i < g.param_count; i++) fputs(i ? ", NSNumber" : "<NSNumber", f);
    if (g.param_count) fputc('>', f);
}

/* Line i + 3 has question i. */
static bool write_file(const Check *c, const char *module, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return false; }
    fprintf(f, "import %s\nimport Foundation\n", module);
    for (uint32_t i = 0; i < c->count; i++) {
        SdkDecl d, type;
        if (!sdk_decl(c->img, c->items[i].id, &d) || !sdk_decl(c->img, d.nominal, &type)) continue;
        const bool fixed = (d.flags & SDK_DECL_STATIC) != 0;
        fprintf(f, "func f%u(_ x: %s", i, type.kind == DECL_PROTOCOL ? "any " : "");
        write_whole_type(c->img, f, d.nominal);
        fprintf(f, ") { %s = ", d.kind == DECL_FUNC ? "let _: Never" : "_");
        if (fixed) write_whole_type(c->img, f, d.nominal);
        else fputc('x', f);
        const char *call = strstr(d.full_name, "()");   /* `x.run()` is a call, and `x.run` names it */
        if (d.kind == DECL_FUNC && !call) fprintf(f, ".%s }\n", d.full_name);
        else fprintf(f, ".`%s` }\n", d.name);
    }
    return fclose(f) == 0;
}

static Answer read_answer(const char *text, bool function) {
    static const char convert[] = "error: cannot convert value of type '";
    const char *type = strstr(text, convert);
    if (type && function) return !strncmp(type + sizeof(convert) - 1, "@MainActor", 10) || strstr(type, "'(@MainActor") ? ACTOR : FREE;
    if (strstr(text, "main actor-isolated") && !function) return ACTOR;
    return strstr(text, "error: ") ? REFUSED : NONE;
}

static bool ask(Check *c, const char *sdk, const char *bin, const char *cache, const char *source) {
    char compiler[4096];
    if ((size_t)snprintf(compiler, sizeof(compiler), "%s/swift-frontend", bin) >= sizeof(compiler)) return false;
    char *argv[] = { "/bin/sh", "-c", "exec \"$0\" \"$@\" 2>&1", compiler, "-typecheck", "-parse-as-library", "-swift-version", "6",
        "-diagnostic-style", "llvm", "-target", (char *)(uintptr_t)sdk_image_target(c->img), "-sdk", (char *)(uintptr_t)sdk,
        "-module-cache-path", (char *)(uintptr_t)cache, "-module-name", "SdkClient", (char *)(uintptr_t)source, NULL };
    int pid;
    FILE *f = sdk_run(argv, &pid);
    if (!f) return false;
    char *line = NULL;
    size_t cap = 0;
    const size_t n = strlen(source);
    bool imported = true;
    while (getline(&line, &cap, f) > 0) {
        if (strncmp(line, source, n) != 0 || line[n] != ':') continue;
        const unsigned long at = strtoul(line + n + 1, NULL, 10);
        if (at < 3 && strstr(line, "error: ")) imported = false;
        if (at < 3 || at - 3 >= c->count) continue;
        Question *q = &c->items[at - 3];
        SdkDecl d;
        const Answer a = sdk_decl(c->img, q->id, &d) ? read_answer(line, d.kind == DECL_FUNC) : NONE;
        if (q->answer == NONE || a == ACTOR) q->answer = a;
    }
    free(line);
    sdk_run_end(f, pid);
    return imported;
}

static uint32_t report(const Check *c, const char *module) {
    uint32_t refused = 0, actor = 0, wrong = 0;
    for (uint32_t i = 0; i < c->count; i++) {
        SdkDecl d;
        if (!sdk_decl(c->img, c->items[i].id, &d)) continue;
        const bool ours = (d.flags & SDK_DECL_MAIN_ACTOR) != 0, theirs = c->items[i].answer == ACTOR;
        refused += c->items[i].answer == REFUSED;
        actor += theirs;
        if (c->items[i].answer == REFUSED || ours == theirs) continue;
        wrong++;
        SdkDecl type;
        printf("%s only\t%s\t%s.%s\n", ours ? "image" : "stock", module,
               sdk_decl(c->img, d.nominal, &type) ? type.name : "?", d.full_name);
    }
    printf("total\t%s\t%u asked\t%u refused\t%u on the main actor\t%u differ\n", module, c->count, refused, actor, wrong);
    return wrong;
}

int main(int argc, char **argv) {
    if (argc != 6) { fprintf(stderr, "usage: %s <image> <sdk> <toolchain bin> <module cache> <module>\n", argv[0]); return 2; }
    char err[256], source[] = "/tmp/sdk_actor_check.XXXXXX.swift";
    Check c = { .img = sdk_image_open(argv[1], err, sizeof(err)) };
    if (!c.img) { fprintf(stderr, "%s\n", err); return 2; }
    const SdkModuleId module = sdk_find_module(c.img, sv_from_cstr(argv[5]));
    const int fd = module ? mkstemps(source, 6) : -1;
    if (fd < 0) { fprintf(stderr, "%s: no such module, or no file for the questions\n", argv[5]); return 2; }
    close(fd);
    collect(&c, module);
    int status = 0;
    if (!c.count) printf("total\t%s\t0 asked\n", argv[5]);
    else if (!write_file(&c, argv[5], source)) status = 2;
    else if (!ask(&c, argv[2], argv[3], argv[4], source)) printf("total\t%s\tcannot be imported\n", argv[5]);
    else status = report(&c, argv[5]) != 0;
    unlink(source);
    free(c.items);
    sdk_image_close(c.img);
    return status;
}
