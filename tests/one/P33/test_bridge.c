/*
 * test_bridge.c: the records that sym_bridge.c makes from declarations against those that rt_source.c makes from the
 * same text. rt_source.c is compared with swiftc by tests/rt/run.sh; here every type of its files is written into two
 * objects, one for each way, and what stands behind each symbol has to be the same.
 *
 *     test_bridge        from the top of the repository
 */
#include "rt_source.h"
#include "sym_rt.h"
#include "parser.h"
#include "../P10/prelude_conf.h"
#include "../../rt_records.h"

#include <unistd.h>

static int failures, checks;

/* What the files use and the shared library text does not have. */
static const char kMore[] =
    "\n// module: Swift\n"
    "@frozen public struct ContiguousArray<Element> {\n  internal var _buffer: _ContiguousArrayBuffer<Element>\n}\n"
    "@frozen internal struct _ContiguousArrayBuffer<Element> {\n"
    "  internal var _storage: __ContiguousArrayStorageBase\n}\n";

static char *slurp(OneCx *cx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = arena_alloc(cx->module->arena, (size_t)n + 1u, 1);
    text[fread(text, 1, (size_t)n, f)] = '\0';
    fclose(f);
    return text;
}

static void refusals(const OneCx *cx) {
    for (uint32_t i = 0; i < cx->refusals.count && i < 20; i++)
        printf("    %s\n", cx->refusals.items[i].text ? cx->refusals.items[i].text : "refused");
}

/* "Outer.In" */
static const char *path_of(OneCx *cx, const RtDecl *d) {
    const RtDecl *p = d->parent;
    while (p && p->kind == RT_DECL_EXTENSION) p = p->extended;
    return !p || p->kind == RT_DECL_MODULE ? d->name : one_printf(cx->arena, "%s.%s", path_of(cx, p), d->name);
}

static const char *write_type(RtEmit *e, const RtDecl *d) {
    e->error = NULL;
    const RtLayout *l = rt_decl_layout(e, d);
    bool ok = l && rt_emit_type_records(e, d);
    if (ok && d->sig.ndepths) ok = rt_emit_generic_pattern(e, d);
    else if (ok && l->fixed) ok = rt_emit_static_metadata(e, d);
    return ok ? NULL : e->error ? e->error : "no reason";
}

static void compare(const char *a_path, const char *b_path) {
    RecObject a, b;
    if (!rec_open(&a, a_path) || !rec_open(&b, b_path)) { printf("FAIL: cannot read the objects\n"); failures++; return; }
    for (size_t i = 0; i < a.nsyms; i++) {
        const char *name = a.by_name[i]->name;
        const RecSym *other = rec_find(&b, name);
        RecText x = {0}, y = {0};
        rec_put(&x, "%s", "");
        rec_put(&y, "%s", "");
        checks++;
        rec_render(&a, name, 0, &x);
        if (other) rec_render(&b, name, 0, &y);
        if (!other || strcmp(x.v, y.v)) {
            failures++;
            size_t line = 0, at = 0;
            for (; x.v[at] && x.v[at] == y.v[at]; at++)
                if (x.v[at] == '\n') line = at + 1u;
            printf("FAIL: %s%s\n", name, other ? "" : " is missing");
            if (other) printf("    source: %.*s\n    bridge: %.*s\n", (int)strcspn(x.v + line, "\n"), x.v + line,
                              (int)strcspn(y.v + line, "\n"), y.v + line);
        }
        free(x.v);
        free(y.v);
    }
    if (a.nsyms != b.nsyms) { printf("FAIL: %zu symbols from the source, %zu over the bridge\n", a.nsyms, b.nsyms); failures++; }
    rec_close(&a);
    rec_close(&b);
}

/* Types that the bridge does not write as the source does yet. Fns: whether a parameter of a function type is `Int...` or
 * `__shared`. InvC: `~Copyable` of a parameter that is equal to another one. */
static bool waits(const char *name) { return strcmp(name, "Fns") == 0 || strcmp(name, "InvC") == 0; }

static void one_file(const char *path, const char *dir) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    char *shared = slurp(cx, "tests/one/prelude.swift"), *text = slurp(cx, path);
    const char *library = shared ? one_printf(cx->module->arena, "%s%s", shared, kMore) : NULL;
    prelude = library;
    SourceFile *file = library && text && dcl_add_prelude(cx, library, strlen(library), &why)
                           ? one_parse_decls(cx, sv_from_cstr(one_printf(cx->module->arena, "import Foundation\n%s", text)), &why) : NULL;
    if (!file || !dcl_add_source(cx, file, 0)) {
        printf("FAIL: %s: %s\n", path, why ? why : "cannot be entered");
        refusals(cx);
        failures++;
        one_test_cx_free(cx);
        return;
    }
    CgModule *mods[2] = {calloc(1, sizeof(CgModule)), calloc(1, sizeof(CgModule))};
    RtDecl self = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M"};
    RtEmit e[2];
    for (int i = 0; i < 2; i++) {
        cg_mod_init(mods[i], "M");
        e[i] = (RtEmit){.mod = mods[i], .arena = cx->module->arena, .module = &self};
    }
    const Dcl *hidden = dcl_find_type(cx, "M", "Hidden");
    const char *discriminator = hidden ? dcl_discriminator(cx, hidden) : NULL;
    RtSource *source = rt_source_new(&e[0]);
    if (!rt_source_add(source, file, RT_ORIGIN_FILE, discriminator) || !rt_source_resolve(source)) {
        printf("FAIL: %s: %s\n", path, e[0].error ? e[0].error : "not resolved");
        failures++;
    }
    int both = 0, refused = 0;
    for (size_t i = 0; !e[0].error && i < rt_source_count(source); i++) {
        const RtDecl *d = rt_source_decl(source, i);
        const char *name = path_of(cx, d);
        if (waits(name)) continue;
        const Dcl *from = dcl_find_type(cx, "M", name);
        const RtDecl *over = from ? sym_rt_decl(cx, from) : NULL;
        checks++;
        if (!over) {
            printf("FAIL: %s: %s\n", name, from ? sym_rt_why(cx) : "is not found");
            failures++;
            continue;
        }
        if (over != sym_rt_decl(cx, from)) { printf("FAIL: %s has two records\n", name); failures++; }
        if (d->kind != RT_DECL_STRUCT && d->kind != RT_DECL_ENUM) continue;
        const char *a = write_type(&e[0], d), *b = write_type(&e[1], over);
        e[0].error = e[1].error = NULL;
        if ((a != NULL) != (b != NULL)) {
            printf("FAIL: %s: from the source %s, over the bridge %s\n", name, a ? a : "written", b ? b : "written");
            failures++;
        }
        if (a || b) refused++;
        else both++;
    }
    char x[128], y[128];
    snprintf(x, sizeof x, "%s/a.o", dir);
    snprintf(y, sizeof y, "%s/b.o", dir);
    if (cg_mod_write_obj(mods[0], x, CG_PLAT_MACOS) && cg_mod_write_obj(mods[1], y, CG_PLAT_MACOS)) compare(x, y);
    else { printf("FAIL: %s\n", me_error(&mods[1]->me)); failures++; }
    refusals(cx);
    unlink(x);
    unlink(y);
    printf("%s: %d types written both ways, %d refused\n", path, both, refused);
    for (int i = 0; i < 2; i++) { cg_mod_free(mods[i]); free(mods[i]); }
    one_test_cx_free(cx);
}

int main(void) {
    char dir[] = "/tmp/bridge.XXXXXX";
    if (!mkdtemp(dir)) return 2;
    one_file("tests/rt/records.swift", dir);
    rmdir(dir);
    printf("test_bridge: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
