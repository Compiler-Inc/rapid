/* test_sdk_actor.c: which members of header classes are on the main actor (sdk/build_resolve.c and build_clang.c).
 * What is expected is what the stock compiler says of such headers. Real headers: sdk_actor_check.c.
 * Links with SDK_IMAGE_BUILD_SRCS without tools/sdk_image_build.c. */
#include "../sdk/sdk_build.h"

#include <stdlib.h>
#include <unistd.h>

static int checks, failures;

static void check(bool ok, const char *class, const char *member) {
    checks++;
    if (!ok) { failures++; printf("FAIL %s.%s\n", class, member); }
}

static const char text[] =
    "open class Root {\n    open var owner: Kit.Root? { get }\n}\n"
    "public struct Note {\n    public struct Name {\n    }\n}\n"
    "@Swift.MainActor open class View : Kit.Root {\n    open func draw()\n    nonisolated open func size()\n}\n"
    "open class Control : Kit.View {\n}\n"
    "open class Button : Kit.Control {\n    open func press()\n    nonisolated open func title()\n    open var owner: Kit.Root? { get }\n"
    "    public class let key: Kit.Root\n    public class let didPress: Kit.NSNotification.Name\n"
    "    public class var tag: Swift.Int { get }\n    public class var last: Swift.Int { get }\n}\n"
    "public struct NSNotification {\n    public struct Name {\n    }\n}\n"
    "extension Kit.Button {\n    open func tap()\n}\n"
    "open class Panel : Kit.Root {\n    @IBAction open func add(_ sender: Any?)\n    open func close()\n}\n"
    "nonisolated open class Free : Kit.View {\n    open func go()\n}\n";

/* path, kind, static, usr, declaration, kind of foreign declaration, value */
typedef struct Line { const char *path, *kind, *fixed, *usr, *decl; int foreign, value; } Line;
static const Line lines[] = {
    { "Root", "class", "0", "c:objc(cs)Root", "class Root", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "Root.owner", "var", "0", "c:objc(cs)Root(py)owner", "var owner: Root? { get }", SDK_FOREIGN_OBJC_PROPERTY, 0 },
    { "Note", "struct", "0", "c:@S@Note", "struct Note", SDK_FOREIGN_STRUCT, 0 },
    { "Note.Name", "struct", "0", "c:@S@NoteName", "struct Name", SDK_FOREIGN_STRUCT, 0 },
    { "View", "class", "0", "c:objc(cs)View", "@MainActor class View", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "View.draw()", "func", "0", "c:objc(cs)View(im)draw", "func draw()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "View.size()", "func", "0", "c:objc(cs)View(im)size", "nonisolated func size()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Control", "class", "0", "c:objc(cs)Control", "class Control", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "Button", "class", "0", "c:objc(cs)Button", "class Button", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "Button.press()", "func", "0", "c:objc(cs)Button(im)press", "func press()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Button.title()", "func", "0", "c:objc(cs)Button(im)title", "nonisolated func title()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Button.owner", "var", "0", "c:objc(cs)Button(py)owner", "var owner: Root? { get }", SDK_FOREIGN_OBJC_PROPERTY, 0 },
    { "Button.key", "var", "1", "c:@ButtonKey", "class let key: Root", SDK_FOREIGN_GLOBAL, 0 },
    { "Button.didPress", "var", "1", "c:@ButtonDidPress", "class let didPress: NSNotification.Name", SDK_FOREIGN_GLOBAL, 0 },
    { "Button.tag", "var", "1", "c:@ButtonTag", "class var tag: Int { get }", SDK_FOREIGN_GLOBAL, 1 },
    { "Button.last", "var", "1", "c:@E@Button@last", "class var last: Int { get }", SDK_FOREIGN_CONSTANT, 1 },
    { "NSNotification", "struct", "0", "c:@S@NSNotification", "struct NSNotification", SDK_FOREIGN_STRUCT, 0 },
    { "NSNotification.Name", "struct", "0", "c:@T@Name", "struct Name", SDK_FOREIGN_NEWTYPE, 0 },
    { "Button.tap()", "func", "0", "c:objc(cs)Button(im)tap", "func tap()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Panel", "class", "0", "c:objc(cs)Panel", "class Panel", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "Panel.add(_:)", "func", "0", "c:objc(cs)Panel(im)add:", "@IBAction func add(_ sender: Any?)", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Panel.close()", "func", "0", "c:objc(cs)Panel(im)close", "func close()", SDK_FOREIGN_OBJC_METHOD, 0 },
    { "Free", "class", "0", "c:objc(cs)Free", "nonisolated class Free", SDK_FOREIGN_OBJC_CLASS, 0 },
    { "Free.go()", "func", "0", "c:objc(cs)Free(im)go", "func go()", SDK_FOREIGN_OBJC_METHOD, 0 },
};

#define EMPTY "\t\t\t\t\t\t\t\t\t\t\t\t\t\t"         /* the 14 columns after value_kind */

typedef struct Expect { const char *class, *member; bool actor; } Expect;
static const Expect expected[] = {
    { "View", "draw()", true }, { "View", "size()", false },
    { "Button", "press()", true },        /* through Control, which does not say it either */
    { "Button", "title()", false }, { "Button", "tap()", true },
    { "Button", "owner", false },         /* Root has it, on no actor */
    { "Button", "key", true }, { "Button", "didPress", false }, { "Button", "tag", false }, { "Button", "last", false },
    { "Panel", "add(_:)", true }, { "Panel", "close()", false }, { "Free", "go()", false }, { "Root", "owner", false },
};

static bool write_tables(const char *dir) {
    char path[256];
    snprintf(path, sizeof(path), "%s/Kit.clang.swift", dir);
    FILE *f = fopen(path, "w");
    if (!f || (fputs(text, f), fclose(f))) return false;
    snprintf(path, sizeof(path), "%s/Kit.clang.tsv", dir);
    FILE *rows = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/Kit.facts.tsv", dir);
    FILE *facts = fopen(path, "w");
    if (!rows || !facts) return false;
    fputs("#path\tkind\tstatic\tusr\tdeclaration\tmangled\torigin\tconformances\tgenerics\tmodule\tavailable\tinherits\t"
          "mode6\n", rows);
    fputs("#usr\tkind\tflags\tint_value\tvalue_kind\tc_name\tselector\tc_type\tsetter\tencoding\tsetter_encoding\tsize\talign\t"
          "offset\tbits\tfloat_value\tstr_value\terror_param\thandler_param\n", facts);
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        const Line *l = &lines[i];
        fprintf(rows, "%s\t%s\t%s\t%s\t%s\t\tclang\t\t\tKit\t\t\t\n", l->path, l->kind, l->fixed, l->usr, l->decl);
        fprintf(facts, "%s\t%d\t0\t%s\t%s" EMPTY "\n", l->usr, l->foreign, l->value ? "7" : "", l->value ? "1" : "");
    }
    return !(fclose(rows) | fclose(facts));
}

static const SdkBuildDecl *member(const SdkBuild *b, const char *class, const char *name) {
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        if (d->nominal && !strcmp(d->full_name, name) && !strcmp(b->decls[d->nominal].name, class)) return d;
    }
    return NULL;
}

static void test(const char *dir) {
    SdkBuild b;
    FILE *report = tmpfile();
    if (!report || !sdk_build_init(&b, dir, "arm64-apple-macos27.3", report)) { check(false, "build", "init"); return; }
    const SdkModuleId kit = sdk_build_add_module(&b, "Kit");
    b.modules[kit].info.flags = SDK_MOD_CLANG;
    const bool ok = sdk_load_clang(&b, kit) && sdk_bind_generics(&b) && sdk_resolve(&b);
    if (!ok) printf("%s\n", b.error);
    check(ok, "build", "load");
    for (size_t i = 0; ok && i < sizeof(expected) / sizeof(expected[0]); i++) {
        const SdkBuildDecl *d = member(&b, expected[i].class, expected[i].member);
        check(d && ((d->flags & SDK_DECL_MAIN_ACTOR) != 0) == expected[i].actor, expected[i].class, expected[i].member);
    }
    sdk_build_free(&b);
    fclose(report);
}

int main(void) {
    char dir[] = "/tmp/test_sdk_actor.XXXXXX", path[64];
    static const char *const ends[] = { ".clang.swift", ".clang.tsv", ".facts.tsv" };
    if (!mkdtemp(dir)) { perror(dir); return 1; }
    if (write_tables(dir)) test(dir);
    else check(false, "tables", "write");
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "%s/Kit%s", dir, ends[i]);
        unlink(path);
    }
    rmdir(dir);
    printf("test_sdk_actor: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
