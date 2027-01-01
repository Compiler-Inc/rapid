/*
 * test_names.c: the names of the types and functions of names.swift against those of the stock compiler, names.txt
 * (get_names.sh). A type is named twice, by sym_mangle.c and over the bridge by rt_mangle.c, and both have to be right.
 * The context that a type belongs to has to be the same as well.
 *
 *     test_names         from the top of the repository; RAPIDC_SDK_IMAGE: with the real library, and names_library.swift
 */
#include "check.h"
#include "dcl_image.h"
#include "gate.h"
#include "rt_source.h"
#include "sym_priv.h"
#include "sym_rt.h"
#include "../P10/prelude_conf.h"

#include <stdlib.h>

typedef struct Name { char *text, *context; int by_type, by_record; } Name;
static Name *names;
static size_t name_count;
/* Names of stock that we do not give, with the reason. A test that gives one of them has to take it out here. */
static const char *const kMissing[] = {
    "$s1M1GVAASHRzlE4ConEO4hash4intoys6HasherVz_tF",      /* a member that is made, not written */
};

static bool may_miss(const char *text) {
    for (size_t i = 0; i < sizeof kMissing / sizeof *kMissing; i++)
        if (!strcmp(kMissing[i], text)) return true;
    return false;
}

static uint32_t types, records, contexts, funcs, refused_types, refused_records, refused_funcs;

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = calloc((size_t)n + 1u, 1);
    if (text) text[fread(text, 1, (size_t)n, f)] = '\0';
    fclose(f);
    return text;
}

static bool read_names(char *text) {
    names = calloc(strlen(text) / 2u + 1u, sizeof *names);
    for (char *line = names ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char *space = strchr(line, ' ');
        if (space) *space = 0;
        names[name_count++] = (Name){.text = line, .context = space ? space + 1 : NULL};
    }
    return name_count > 0;
}

static Name *find(const char *text) {
    for (size_t i = 0; i < name_count; i++)
        if (!strcmp(names[i].text, text)) return &names[i];
    return NULL;
}

static Name *check_name(const char *who, const char *text, bool record) {
    Name *n = find(text);
    if (n) ++*(record ? &n->by_record : &n->by_type);
    if (!CHECK(n != NULL)) printf("WRONG %s: %s\n", who, text);
    return n;
}

static void check_type(OneCx *cx, RtEmit *e, const Dcl *d) {
    SymM *m = sym_begin(cx);
    sym_put_nominal(m, d);
    sym_put(m, "Mn");
    const char *a = sym_end(m);
    types++;
    if (a) check_name("sym_mangle", a, false);
    else { refused_types++; printf("refused: sym_mangle: %.*s\n", (int)d->name.len, d->name.ptr); }
    const RtDecl *r = sym_rt_decl(cx, d);
    e->error = NULL;
    const char *b = r ? rt_symbol(e, r, RT_SYM_DESCRIPTOR) : NULL;
    records++;
    if (b) {
        const Name *n = check_name("rt_mangle", b + 1, true);
        const char *up = rt_emit_context(e, r->parent);
        if (n && !up) printf("no context: %s: %s\n", b + 1, e->error ? e->error : "no reason");
        if (n && up) { contexts++; CHECK_STR(up + 1, n->context); }
    } else {
        refused_records++;
        printf("refused: rt_mangle: %.*s, %s: %s\n", (int)d->name.len, d->name.ptr, a ? a : "",
               e->error ? e->error : r ? "no reason" : sym_rt_why(cx));
    }
}

static void check_func(OneCx *cx, const Dcl *d) {
    const char *a = sym_func(cx, (TlFuncRef){.decl = d});
    funcs++;
    if (a) check_name("function", a, false);
    else { refused_funcs++; printf("refused: function %.*s\n", (int)d->name.len, d->name.ptr); }
}

static void walk(OneCx *cx, RtEmit *e, const DclList *list) {
    for (uint32_t i = 0; i < list->count; i++) {
        const Dcl *d = list->items[i];
        if (d->kind == DCL_FUNC) check_func(cx, d);
        const bool type = dcl_is_type(d) && d->kind != DCL_TYPEALIAS && d->kind != DCL_ASSOC;
        if (type) check_type(cx, e, d);
        DclList in = {0};
        if ((type || d->kind == DCL_EXTENSION) && CHECK(dcl_members(cx, d, &in))) walk(cx, e, &in);
    }
}

static void one_file(const char *name) {
    char path[2][80];
    snprintf(path[0], sizeof path[0], "tests/one/P33/%s.txt", name);
    snprintf(path[1], sizeof path[1], "tests/one/P33/%s.swift", name);
    char *list = slurp(path[0]), *text = slurp(path[1]);
    name_count = 0;
    char *library = slurp("tests/one/prelude.swift");
    if (!list || !text || !library || !read_names(list)) {
        CHECK(!"the files are there");
        return;
    }
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    const char *why = NULL;
    prelude = library;
    o->sdk_image_path = getenv("RAPIDC_SDK_IMAGE");
    o->target = "arm64-apple-macosx26.0.0";
    o->platform = CG_PLAT_MACOS;
    bool ok = o->sdk_image_path ? dcl_open_images(cx) : dcl_add_prelude(cx, library, strlen(library), &why);
    SourceFile *file = ok ? one_parse_decls(cx, sv_from_cstr(text), &why) : NULL;
    DclList top = {0};
    CgModule *cg = calloc(1, sizeof *cg);
    if (!CHECK(cg && file && dcl_add_source(cx, file, 0) && dcl_top_level(cx, 0, &top))) printf("%s\n", why ? why : "no reason");
    else {
        cg_mod_init(cg, "M");
        RtDecl self = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M"};
        RtEmit e = {.mod = cg, .arena = cx->module->arena, .module = &self};
        walk(cx, &e, &top);
        for (size_t i = 0; i < name_count; i++) {
            const size_t n = strlen(names[i].text);
            const bool type = !strcmp(names[i].text + n - 2u, "Mn");
            const int want = !may_miss(names[i].text);
            if (!CHECK(names[i].by_type == want && names[i].by_record == (type ? want : 0)))
                printf("stock has %s, sym_mangle %d times, rt_mangle %d times\n", names[i].text, names[i].by_type, names[i].by_record);
        }
        cg_mod_free(cg);
    }
    for (uint32_t i = 0; i < cx->refusals.count && i < 30; i++) printf("    %s\n", cx->refusals.items[i].text ? cx->refusals.items[i].text : "refused");
    printf("%s: names of stock %zu; types %u, refused %u; records %u, refused %u, contexts %u; functions %u, refused %u\n", name, name_count, types,
           refused_types, records, refused_records, contexts, funcs, refused_funcs);
    free(cg);
    if (o->sdk_image_path) dcl_close_images(cx->module);
    one_test_cx_free(cx);
    free(names);
    free(list);
    free(text);
    free(library);
}

int main(void) {
    one_file("names");
    if (getenv("RAPIDC_SDK_IMAGE")) one_file("names_library");
    else puts("no RAPIDC_SDK_IMAGE: names of types from C are not compared");
    return check_done("names");
}
