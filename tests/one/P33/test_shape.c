/*
 * test_shape.c: names and shapes of existentials with arguments, any P<Int>, against those of the stock compiler.
 *
 *     test_shape <SDK image> <folder>       shape_types/run.sh fills the folder and runs a program with what we leave there
 *
 * The types are those of the stored properties in the files of shape_types/. Every name and shape that the stock compiler
 * wrote for them has to be in our object, with the same contents.
 */
#include "dcl_image.h"
#include "dcl_in.h"
#include "sym_rt.h"
#include "../P01/check.h"
#include "../P01/open_stubs.h"
#include "../../rt_records.h"

typedef struct Ours { OneCx *cx; CgModule *mod; RtEmit e; ONE_VEC(const char *) functions; uint32_t written, refused; } Ours;

static char *slurp(Arena *arena, const char *path) {
    FILE *f = fopen(path, "rb");
    const long n = f && !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
    char *text = n < 0 ? NULL : arena_alloc_zero(arena, (size_t)n + 1u, 1);
    const bool whole = text && !fseek(f, 0, SEEK_SET) && fread(text, 1, (size_t)n, f) == (size_t)n;
    if (f) fclose(f);
    return whole ? text : NULL;
}

/* ---- Our side ---- */

/* The bytes of a name: behind 1 to 23 follow four that point to a record. */
static uint64_t length_of(const MeBuilder *me, const char *symbol) {
    const int s = me_find_sym((MeBuilder *)(uintptr_t)me, symbol);
    const MeSec *sec = &me->secs[me->syms[s].sec_idx];
    size_t start = (size_t)me->syms[s].sec_off, at = start;
    while (at < sec->len && sec->data[at]) at += sec->data[at] < 0x18 ? 5 : 1;
    return at - start;
}

/* The symbols of functions n01, n02 and so on, whose parameters are such types. */
static void name_functions(Ours *o) {
    static const char *const kLabels[] = {"(_:)", "(_:_:)", "(_:_:_:)"};
    for (uint32_t i = 1; i < 100; i++) {
        const Dcl *d = NULL;
        for (int k = 0; k < 3 && !d; k++) d = dcl_find(o->cx, "M", NULL, one_printf(o->cx->arena, "n%02u%s", i, kLabels[k]), NULL);
        if (!d) break;
        const char *symbol = sym_func(o->cx, (TlFuncRef){.decl = d});
        if (CHECK(symbol != NULL)) *ONE_PUSH(o->cx->arena, &o->functions) = one_printf(o->cx->arena, "_%s", symbol);
    }
}

/* A list of names with their lengths, for the program. */
static void list_names(Ours *o, const char *symbol, const char *const *names, uint32_t count) {
    MeBuilder *me = &o->mod->me;
    const int sec = o->mod->secs.data;
    me_align(me, sec, 3);
    me_def_here(me, symbol, sec, true, false, false);
    for (uint32_t i = 0; i < count; i++) {
        me_emit_ptr(me, sec, names[i]);
        me_emit_u64(me, sec, length_of(me, names[i]));
    }
    me_emit_u64(me, sec, 0);
}

/* What code gets that makes the metadata itself is the same shape and the same arguments. */
static void check_arguments(Ours *o, const Ty *t, const RtType *type, const GenSig *sig) {
    const RtShape *want = rt_shape(&o->e, type);
    SymShape got;
    if (!CHECK(want && sym_rt_shape(o->cx, &o->e, t, &got))) return;
    if (!CHECK(!strcmp(want->symbol, got.symbol) && want->shared == got.shared && want->nargs == got.count)) return;
    for (uint32_t i = 0; i < got.count; i++) {
        const char *a = rt_typeref(&o->e, want->args[i], NULL);
        const RtType *mine = sym_rt_type(o->cx, got.args[i], sig, NULL, 0);
        const char *b = mine ? rt_typeref(&o->e, mine, NULL) : NULL;
        CHECK(a && b && !strcmp(a, b));
    }
}

static void write_struct(Ours *o, const char *module, const char *type) {
    const Dcl *d = dcl_find_type(o->cx, module, type);
    const RtDecl *r = d ? sym_rt_decl(o->cx, d) : NULL;
    DclList fields;
    if (!d || !CHECK(dcl_fields(o->cx, d, &fields))) return;
    const char **names = ONE_NEW_N(o->cx->arena, const char *, fields.count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < fields.count; i++) {
        const GenSig *sig = NULL;
        const Ty *t = dcl_type(o->cx, fields.items[i]);
        const RtType *type = dcl_sig(o->cx, d, &sig) && ty_known(t) ? sym_rt_type(o->cx, t, sig, NULL, 0) : NULL;
        const char *name = type ? rt_typeref(&o->e, type, r ? &r->sig : NULL) : NULL;
        if (name && sym_has_shape(t)) check_arguments(o, t, type, sig);
        if (name) names[count++] = name;
        else {
            o->refused++;
            printf("refused: %.*s: %s\n", (int)fields.items[i]->name.len, fields.items[i]->name.ptr,
                   !ty_known(t) ? "the type is not known" : !type ? sym_rt_why(o->cx) : o->e.error ? o->e.error : "no reason");
        }
        o->e.error = o->mod->me.error = NULL;       /* the next one has a reason of its own */
    }
    o->written += count;
    list_names(o, one_printf(o->cx->arena, "_names_%s", type), names, count);
}

typedef struct Run {
    const char *source, *stock, *out;
    bool as_library;                /* the types are those of another module, L */
    bool testable;
    bool old;                       /* for a system without shapes */
    uint32_t refused;
} Run;

static Ours write_file(const char *image, const char *path, const Run *run, const char *out) {
    Ours o = {.cx = one_test_cx("M"), .mod = calloc(1, sizeof(CgModule))};
    OneCx *cx = o.cx;
    const char *why = NULL, *module = run->as_library ? "L" : "M";
    char *text = slurp(cx->module->arena, path);
    ((OneOptions *)(uintptr_t)cx->options)->sdk_image_path = image;
    cx->module->files[0].path = path;        /* it is in the names of private things */
    bool ok = CHECK(text && dcl_open_images(cx));
    if (ok && run->as_library) {
        const char *library = one_printf(cx->module->arena, "// module: L\nimport Swift\n%s", text);
        ok = CHECK(dcl_add_prelude(cx, library, strlen(library), &why));
    } else if (ok) {
        SourceFile *file = one_parse_decls(cx, sv_from_cstr(text), &why);
        ok = CHECK(file && dcl_add_source(cx, file, 0));
    }
    if (why) printf("%s: %s\n", path, why);
    static const RtDecl kSelf = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M"};
    o.e = (RtEmit){.mod = o.mod, .arena = cx->module->arena, .module = &kSelf, .exported = run->testable, .shapes = !run->old};
    cg_mod_init(o.mod, "M");
    if (ok) {
        write_struct(&o, module, "Cases");
        write_struct(&o, module, "Open");
        name_functions(&o);
        if (!CHECK(cg_mod_write_obj(o.mod, out, CG_PLAT_MACOS))) printf("%s: %s\n", path, me_error(&o.mod->me));
    }
    for (uint32_t i = 0; i < cx->refusals.count && i < 20; i++)
        printf("    %s\n", cx->refusals.items[i].text ? cx->refusals.items[i].text : "refused");
    return o;
}

static void close_ours(Ours *o) {
    cg_mod_free(o->mod);
    free(o->mod);
    dcl_close_images(o->cx->module);
    one_test_cx_free(o->cx);
}

/* ---- The comparison ---- */

static bool ends(const char *s, const char *with) {
    const size_t n = strlen(s), k = strlen(with);
    return n >= k && !strcmp(s + n - k, with);
}

static bool is_shape(const char *s) { return !strncmp(s, "_$s", 3) && (ends(s, "XGMq") || ends(s, "XG")); }

static bool is_about_shapes(const char *s) {
    if (!strncmp(s, "_flat unique ", 13)) return true;
    if (!strncmp(s, "_symbolic ", 10)) return strstr(s, "Xj") || !strcmp(s + 10, "x") || !strncmp(s + 10, "q", 1);
    return is_shape(s);
}

static const char *linkage(const RecSym *s) {
    return !s->external ? "local" : s->weak ? "shared" : s->private_ext ? "hidden" : "public";
}

/* Text with references in it: behind a byte below 24 follows a distance. */
static void put_text(const RecObject *o, const RecSym *s, RecText *t) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + sec->reloff);
    const uint8_t *text = o->data + sec->offset;
    for (uint64_t at = s->addr - sec->addr; at < sec->size && text[at]; at++) {
        if (text[at] >= 0x18) {
            rec_put(t, "%c", text[at]);
            continue;
        }
        const uint32_t k = rec_reloc_at(o, sec, at + 1u);
        const bool known = k + 1u < sec->nreloc && (uint64_t)r[k].r_address == at + 1u && r[k + 1u].r_extern;
        rec_put(t, "\n<%d ", text[at]);
        if (known) rec_target(o, t, o->strings + o->all[r[k + 1u].r_symbolnum].n_un.n_strx);
        rec_put(t, ">\n");
        at += 4;
    }
    rec_put(t, "\n");
}

static char *contents(const RecObject *o, const RecSym *s) {
    RecText t = {0};
    rec_put(&t, "%.16s %s\n", o->sects[s->sect - 1u].sectname, linkage(s));
    if (!strncmp(o->sects[s->sect - 1u].sectname, "__swift5_typeref", 16)) put_text(o, s, &t);
    else rec_render(o, s->name, 0, &t);
    return t.v;
}

/* The first field of a shape leads to an empty pointer, which has a name of its own in each object. */
static bool is_cache(const RecObject *o, char *line) {
    char *name = strstr(line, "-> "), *end = name ? strchr(name, '\n') : NULL;
    if (!end) return false;
    *end = 0;
    const RecSym *s = rec_find(o, name + 3);
    *end = '\n';
    RecText t = {0};
    if (s) rec_render(o, s->name, 8, &t);
    const bool good = s && !s->external && !(s->addr & 7u) && t.v && !strcmp(t.v, "zero 8\n");
    free(t.v);
    return good;
}

static void first_difference(const char *want, const char *got) {
    size_t line = 0;
    for (size_t i = 0; want[i] && want[i] == got[i]; i++)
        if (want[i] == '\n') line = i + 1u;
    printf("    stock: %.*s\n    ours:  %.*s\n", (int)strcspn(want + line, "\n"), want + line,
           (int)strcspn(got + line, "\n"), got + line);
}

static void compare(const char *stock_path, const char *ours_path, const Ours *names) {
    RecObject stock, ours;
    uint32_t records = 0, shapes = 0;
    if (!CHECK(rec_open(&stock, stock_path)) || !CHECK(rec_open(&ours, ours_path))) return;
    for (size_t i = 0; i < stock.nsyms; i++) {
        const RecSym *s = stock.by_name[i], *o = is_about_shapes(s->name) ? rec_find(&ours, s->name) : NULL;
        if (!is_about_shapes(s->name)) continue;
        records++;
        shapes += is_shape(s->name);
        if (!CHECK(o != NULL)) {
            printf("    %s is missing\n", s->name);
            continue;
        }
        char *x = contents(&stock, s), *y = contents(&ours, o);
        char *a = x, *b = y;
        if (is_shape(s->name) && ends(s->name, "Mq")) {
            a = strchr(x, '\n') + 1;
            b = strchr(y, '\n') + 1;
            if (!CHECK(!strncmp(x, y, (size_t)(a - x)) && is_cache(&stock, a) && is_cache(&ours, b))) printf("%s: another cache\n", s->name);
            a = strchr(a, '\n') + 1;
            b = strchr(b, '\n') + 1;
        }
        if (!CHECK(!strcmp(a, b))) {
            printf("%s\n", s->name);
            first_difference(a, b);
        }
        free(x);
        free(y);
    }
    for (uint32_t i = 0; i < names->functions.count; i++)
        if (!CHECK(rec_find(&stock, names->functions.items[i]))) printf("    no function %s\n", names->functions.items[i]);
    printf("%s: %u names and records compared, %u of them shapes; %u functions\n", stock_path, records, shapes,
           names->functions.count);
    CHECK(shapes > 0);
    rec_close(&stock);
    rec_close(&ours);
}

/* ---- Main ---- */

int main(int argc, char **argv) {
    static const Run kRuns[] = {
        {"shapes.swift", "shapes.o", "ours_shapes.o", false, false, false, 0},
        {"shapes.swift", NULL, "ours_library.o", true, false, false, 0},
        {"hidden.swift", "hidden.o", "ours_hidden.o", false, false, false, 0},
        {"hidden.swift", "testing.o", "ours_testing.o", false, true, false, 0},
        {"refused.swift", NULL, "ours_refused.o", false, false, false, 7},
        {"hidden.swift", NULL, "ours_old.o", false, false, true, 11},
    };
    if (argc != 3) {
        puts("no SDK image and folder: nothing is compared");
        return 0;
    }
    Arena paths;
    arena_init(&paths, 4096);
    for (size_t i = 0; i < sizeof kRuns / sizeof *kRuns; i++) {
        const Run *r = &kRuns[i];
        const char *out = one_printf(&paths, "%s/%s", argv[2], r->out);
        Ours o = write_file(argv[1], one_printf(&paths, "%s/%s", argv[2], r->source), r, out);
        printf("%s: %u types written, %u refused\n", r->out, o.written, o.refused);
        CHECK(o.refused == r->refused);
        if (r->stock) compare(one_printf(&paths, "%s/%s", argv[2], r->stock), out, &o);
        close_ours(&o);
    }
    arena_free(&paths);
    return check_done("shapes of types");
}
