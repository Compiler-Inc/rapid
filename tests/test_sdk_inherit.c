/* test_sdk_inherit.c: the inits that a header class gets from its superclass and its protocols (sdk/build_inherit.c).
 * What is expected was asked from the stock compiler for headers of the same form. Real headers: sdk_inherit_check.c.
 * Links with SDK_IMAGE_BUILD_SRCS without tools/sdk_image_build.c. */
#include "../sdk/sdk_build.h"

#include <stdlib.h>
#include <unistd.h>

static int checks, failures;

static bool check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) { failures++; printf("FAIL line %d: %s\n", line, what); }
    return ok;
}
#define CHECK(e) check((e), #e, __LINE__)

/* A type is `Name`, `Name : Base, Proto`; a member belongs to the last type. */
typedef struct Line {
    const char *type;            /* "class R : NSObject", "protocol P", "extension R" */
    const char *method;          /* "(im)initWithA:" */
    const char *swift;           /* "init(a: Swift.Int)"; NULL: Swift does not see it */
    uint32_t flags;              /* SdkForeignFlag of the facts */
    const char *result;          /* c_type; NULL: "id" */
} Line;

#define HIDES SDK_FOREIGN_HIDES
#define MARKED (SDK_FOREIGN_HIDES | SDK_FOREIGN_DESIGNATED)
#define FACTORY SDK_FOREIGN_FACTORY
#define NO_MORE "\t\t\t\t\t\t\t\t\t\t\t\t\t\n"      /* the 13 empty columns after c_type */

static const Line base[] = {
    { "protocol PI", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithP:", "init(p: Swift.Int)", 0, NULL },
    { "class Root", NULL, NULL, 0, NULL },
    { NULL, "(im)init", "init()", HIDES, NULL },
    { "class R : Base.Root", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithA:", "init(a: Swift.Int)", HIDES, NULL },
    { NULL, "(im)initWithB:", "init(b: Swift.Int)", HIDES, NULL },
    { NULL, "(cm)rWithF:", "convenience init(f: Swift.Int)", FACTORY, NULL },
    { NULL, "(cm)rWithN:", "convenience init(n: Swift.Int)", FACTORY, "R *" },
    { "extension R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithC:", "init(c: Swift.Int)", 0, NULL },
    { "class Plain : Base.R", NULL, NULL, 0, NULL },
    { "class Marked : Base.R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithD:", "init(d: Swift.Int)", MARKED, NULL },
    { "class Below : Base.Marked", NULL, NULL, 0, NULL },
    { "class Hides : Base.R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithA:", NULL, HIDES, NULL },
    { "class BelowHides : Base.Hides", NULL, NULL, 0, NULL },
    { "class InCategory : Base.R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithA:", NULL, 0, NULL },
    { "class Again : Base.R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithA:", "convenience init(a: Swift.Int)", HIDES, NULL },
    { "class States : Base.Root, Base.PI", NULL, NULL, 0, NULL },
    { "class BelowStates : Base.States", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithD:", "init(d: Swift.Int)", MARKED, NULL },
    { "class Writes : Base.Root, Base.PI", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithD:", "init(d: Swift.Int)", MARKED, NULL },
    { NULL, "(im)initWithP:", "convenience init(p: Swift.Int)", HIDES, NULL },
    { "class BelowWrites : Base.Writes", NULL, NULL, 0, NULL },
    { "class Generic<T> : Base.Root where T : AnyObject", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithItem:", "init(item: T)", HIDES, NULL },
    { "class OfRoot : Base.Generic<Base.Root>", NULL, NULL, 0, NULL },
};

static const Line more[] = {
    { "extension Base.R", NULL, NULL, 0, NULL },
    { NULL, "(im)initWithE:", "init(e: Swift.Int)", 0, NULL },
    { "class Own : Base.R", NULL, NULL, 0, NULL },
};

/* ---- The tables ---- */

typedef struct Tables { FILE *text, *rows, *facts; } Tables;

static FILE *open_table(const char *dir, const char *module, const char *end) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s%s", dir, module, end);
    return fopen(path, "w");
}

/* "R" of "extension Base.R", "Generic" of "class Generic<T> : ..." */
static StrView type_name(const char *type) {
    const char *at = strchr(type, ' ') + 1;
    size_t n = strcspn(at, " <");
    if (!strncmp(at, "Base.", 5)) { at += 5; n -= 5; }
    return sv_make(at, (uint32_t)n);
}

static void write_type(const Tables *t, const char *module, const char *type) {
    const StrView n = type_name(type);
    const bool is_protocol = !strncmp(type, "protocol", 8);
    fprintf(t->text, "%s%s {\n", strncmp(type, "class", 5) ? "public " : "open ", type);
    if (!strncmp(type, "extension", 9)) return;
    fprintf(t->rows, "%.*s\t%s\t0\tc:objc(%s)%.*s\t%.*s %.*s\t$sSo%u%.*s%c\tclang\t\t\t%s\t\t\t\n", (int)n.len, n.ptr,
            is_protocol ? "protocol" : "class", is_protocol ? "pl" : "cs", (int)n.len, n.ptr, is_protocol ? 8 : 5, type,
            (int)n.len, n.ptr, n.len, (int)n.len, n.ptr, is_protocol ? 'P' : 'C', module);
    fprintf(t->facts, "c:objc(%s)%.*s\t%d\t0\t%.*s\t\t" NO_MORE, is_protocol ? "pl" : "cs", (int)n.len, n.ptr,
            is_protocol ? SDK_FOREIGN_OBJC_PROTOCOL : SDK_FOREIGN_OBJC_CLASS, (int)n.len, n.ptr);
}

static void write_member(const Tables *t, const char *module, const char *type, const Line *m) {
    const StrView n = type_name(type);
    const bool is_protocol = !strncmp(type, "protocol", 8);
    char usr[128];
    snprintf(usr, sizeof(usr), "c:objc(%s)%.*s%s", is_protocol ? "pl" : "cs", (int)n.len, n.ptr, m->method);
    fprintf(t->facts, "%s\t%d\t%u\t\t%s\t%s" NO_MORE, usr, SDK_FOREIGN_OBJC_METHOD, m->flags, m->method + 4,
            m->result ? m->result : "id");
    if (!m->swift) return;
    fprintf(t->text, "    %s%s\n", is_protocol ? "" : "public ", m->swift);
    const char *init = strstr(m->swift, "init("), *colon = strchr(init, ':');
    const int label = colon ? (int)(colon + 1 - init) : 5;
    fprintf(t->rows, "%.*s.%.*s)\tinit\t0\t%s\t%.*s%s)\t\tclang\t\t\t%s\t\t\t\n", (int)n.len, n.ptr, label, init, usr,
            (int)(init - m->swift) + label, m->swift, !colon ? "" : strstr(init, ": T") ? " T" : " Int", module);
}

static bool write_tables(const char *dir, const char *module, const Line *lines, size_t count) {
    Tables t = { open_table(dir, module, ".clang.swift"), open_table(dir, module, ".clang.tsv"),
                 open_table(dir, module, ".facts.tsv") };
    if (!t.text || !t.rows || !t.facts) return false;
    fputs("#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\tavailable\tinherits\t"
          "mode6\n", t.rows);
    fputs("#usr\tkind\tflags\tc_name\tselector\tc_type\tsetter\tencoding\tsetter_encoding\tsize\talign\toffset\tbits\tint_value\t"
          "float_value\tstr_value\tvalue_kind\terror_param\thandler_param\n", t.facts);
    const char *type = NULL;
    for (size_t i = 0; i < count; i++) {
        if (lines[i].type) {
            if (type) fputs("}\n", t.text);
            write_type(&t, module, type = lines[i].type);
        } else write_member(&t, module, type, &lines[i]);
    }
    fputs("}\n", t.text);
    return !(fclose(t.text) | fclose(t.rows) | fclose(t.facts));
}

/* ---- What came out ---- */

typedef struct Expect { const char *class, *inits; } Expect;

/* `!` designated, `?` convenience, `r` required, `+` a copy, `@` of another module than the class. */
static const Expect expected[] = {
    { "R", "init(a:)! init(b:)! init(f:)? init(n:)? init(c:)! init(e:)!@ init()!+ " },
    { "Plain", "init(a:)!+ init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+@ init()!+ " },
    { "Marked", "init(d:)! init(a:)?+ init(b:)?+ init(f:)?+ init(c:)?+ init(e:)?+@ init()?+ " },
    { "Below", "init(d:)!+ init(a:)?+ init(b:)?+ init(f:)?+ init(c:)?+ init(e:)?+@ init()?+ " },
    { "Hides", "init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+@ init()!+ " },
    { "BelowHides", "init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+@ init()!+ " },
    { "InCategory", "init(a:)!+ init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+@ init()!+ " },
    { "Again", "init(a:)? init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+@ init()!+ " },
    { "States", "init()!+ init(p:)!r+ " },
    { "BelowStates", "init(d:)! init()?+ init(p:)!r+ " },
    { "Writes", "init(d:)! init(p:)?r init()?+ " },
    { "BelowWrites", "init(d:)!+ init(p:)!r+ init()?+ " },
    { "OfRoot", "init(item:)!+ init()!+ " },
    { "Own", "init(a:)!+ init(b:)!+ init(f:)?+ init(c:)!+ init(e:)!+ init()!+ " },
};

static SdkDeclId class_named(const SdkBuild *b, const char *name) {
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].kind == DECL_CLASS && !strcmp(b->decls[i].name, name)) return i;
    return SDK_NONE;
}

static void list_inits(const SdkBuild *b, SdkDeclId class, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (uint32_t i = 1; i < b->decl_count && n < cap; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->kind != DECL_INIT || d->nominal != class || !d->foreign) continue;
        const bool designated = (d->foreign->flags & SDK_FOREIGN_DESIGNATED) != 0;
        CHECK(designated == !(d->mods & MOD_CONVENIENCE) && !(d->foreign->flags & SDK_FOREIGN_HIDES));
        n += (size_t)snprintf(out + n, cap - n, "%s%s%s%s%s ", d->full_name, designated ? "!" : "?",
                              d->mods & MOD_REQUIRED ? "r" : "", d->flags & SDK_DECL_IMPLICIT ? "+" : "",
                              d->module != b->decls[class].module ? "@" : "");
    }
}

static void check_copy(const SdkBuild *b) {
    const SdkDeclId class = class_named(b, "OfRoot");
    const SdkBuildDecl *c = &b->decls[class];
    for (uint32_t i = 0; i < c->member_count; i++) {
        const SdkBuildDecl *d = &b->decls[c->members[i]];
        CHECK(d->parent == class && d->nominal == class && !d->mangled && d->signature->result.nominal == class);
        if (strcmp(d->full_name, "init(item:)") != 0) continue;
        CHECK(!strcmp(d->usr, "c:objc(cs)Generic(im)initWithItem:"));
        CHECK(d->signature->params[0].nominal == class_named(b, "Root") && !(d->signature->params[0].flags & SDK_PARAM_GENERIC));
        CHECK(sdk_build_type(b, d->ast->as.func_decl.params[0].type) == class_named(b, "Root"));
    }
    CHECK(c->member_count == 2);
}

static bool load(SdkBuild *b) {
    const SdkModuleId swift = sdk_build_add_module(b, "Swift"), one = sdk_build_add_module(b, "Base");
    const SdkModuleId two = sdk_build_add_module(b, "More");
    b->modules[one].info.flags = b->modules[two].info.flags = SDK_MOD_CLANG;
    SdkModuleId *sees = calloc(2, sizeof(*sees));       /* the build frees it */
    if (!sees) return false;
    sees[0] = one;
    sees[1] = swift;
    b->modules[two].imports = sees;
    b->modules[two].import_count = 2;
    return sdk_load_clang(b, one) && sdk_load_clang(b, two) && sdk_bind_generics(b) && sdk_resolve(b) && sdk_inherit_inits(b);
}

static void test(const char *dir) {
    SdkBuild b;
    FILE *report = tmpfile();
    sdk_build_init(&b, dir, "arm64-apple-ios27.3-simulator", report);
    if (CHECK(load(&b))) {
        for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
            char text[1024];
            const SdkDeclId class = class_named(&b, expected[i].class);
            list_inits(&b, class, text, sizeof(text));
            if (!CHECK(class && !strcmp(text, expected[i].inits))) printf("  %s: %s\n", expected[i].class, text);
        }
        check_copy(&b);
    } else printf("  %s\n", b.error);
    sdk_build_free(&b);
    if (report) fclose(report);
}

int main(void) {
    char dir[] = "/tmp/test_sdk_inherit.XXXXXX";
    static const char *const names[] = { "Base", "More" }, *const ends[] = { ".clang.swift", ".clang.tsv", ".facts.tsv" };
    if (!mkdtemp(dir)) { perror(dir); return 2; }
    if (CHECK(write_tables(dir, "Base", base, sizeof(base) / sizeof(base[0])) &&
              write_tables(dir, "More", more, sizeof(more) / sizeof(more[0])))) test(dir);
    for (int i = 0; i < 6; i++) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s%s", dir, names[i / 3], ends[i % 3]);
        unlink(path);
    }
    rmdir(dir);
    printf("test_sdk_inherit: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
