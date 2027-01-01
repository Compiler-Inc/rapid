/*
 * test_foreign.c: the records of types from C against those of the stock compiler.
 *
 *     RAPIDC_SDK_IMAGE=<image> RAPIDC_FOREIGN_STOCK=<objects of tests/one/P33/foreign_types/, with : between them> test_foreign
 *     RAPIDC_FOREIGN_OUT=<object>     keeps ours; run.sh in the folder links it with a program of the stock compiler
 *
 * Every imported type that a stock object has a descriptor for is looked up in the image by its mangled name and written
 * by us, with all that it needs. What stands behind each symbol has to be the same. Types that we refuse are listed with
 * the reason, and RAPIDC_FOREIGN_REFUSED says how many there may be (default: 0).
 *
 * One number may differ: the header has values of an enum that are not for this platform, which the image leaves out.
 */
#include "dcl_image.h"
#include "dcl_in.h"
#include "sdk_image.h"
#include "sym_rt.h"
#include "../P01/check.h"
#include "../P01/open_stubs.h"
#include "../../rt_records.h"

#include <unistd.h>

typedef struct Todo { ONE_VEC(const RtDecl *) types; OneCx *cx; } Todo;
typedef struct Tally { uint32_t types, records, fewer; ONE_VEC(const char *) refused; } Tally;

static bool need(void *of, const RtDecl *d) {
    Todo *t = of;
    for (uint32_t i = 0; i < t->types.count; i++)
        if (t->types.items[i] == d) return true;
    *ONE_PUSH(t->cx->arena, &t->types) = d;
    return true;
}

static bool ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && !strcmp(s + n - k, with);
}

static bool from_c(const char *s) { return !strncmp(s, "_$sSo", 5) || !strncmp(s, "_$sSC", 5); }

/* ---- Reading ---- */

/* Where the relative field at `offset` of a record leads. */
static const RecSym *target(const RecObject *o, const RecSym *s, uint64_t offset) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    const uint64_t at = s->addr - sec->addr + offset;
    const struct relocation_info *r = (const struct relocation_info *)(void *)(o->data + sec->reloff);
    const uint32_t k = rec_reloc_at(o, sec, at);
    if (k + 1 >= sec->nreloc || (uint64_t)r[k].r_address != at || !r[k + 1].r_extern) return NULL;
    return rec_find(o, o->strings + o->all[r[k + 1].r_symbolnum].n_un.n_strx);
}

/* The name of a type with the parts behind it: "Name/NNSNotificationName/St". */
static void put_name(const RecObject *o, const RecSym *descriptor, RecText *out) {
    const RecSym *name = target(o, descriptor, 8);
    uint32_t flags;
    memcpy(&flags, o->data + o->sects[descriptor->sect - 1u].offset + descriptor->addr - o->sects[descriptor->sect - 1u].addr, 4);
    if (!name) {
        rec_put(out, "no name\n");
        return;
    }
    const struct section_64 *sec = &o->sects[name->sect - 1u];
    const char *text = (const char *)o->data + sec->offset + (name->addr - sec->addr);
    rec_put(out, "name %s", text);
    if (flags & 0x40000u)
        for (text += strlen(text) + 1; *text; text += strlen(text) + 1) rec_put(out, "/%s", text);
    rec_put(out, "\n");
}

static const char *linkage(const RecSym *s) {
    return !s->external ? "local" : s->weak ? "shared" : s->private_ext ? "hidden" : "public";
}

static void put_all(const RecObject *o, const RecSym *s, uint64_t size, RecText *out) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    rec_put(out, "%.16s %s\n", sec->sectname, linkage(s));
    if (!strncmp(sec->sectname, "__text", 7)) return;          /* the same work in other words */
    if (ends(s->name, "Mn")) put_name(o, s, out);
    rec_render(o, s->name, size, out);
}

/* ---- Comparing ---- */

static uint32_t word(const RecObject *o, const RecSym *s, uint32_t i) {
    const struct section_64 *sec = &o->sects[s->sect - 1u];
    uint32_t v;
    memcpy(&v, o->data + sec->offset + (s->addr - sec->addr) + 4u * i, 4);
    return v;
}

/* Is the number of values of an enum the only difference, and ours smaller? */
static bool fewer_values(const RecObject *stock, const RecSym *s, const RecObject *ours, const RecSym *o) {
    enum { AS_ENUM = 18, VALUES = 6 };
    if (!ends(s->name, "Mn") || (word(stock, s, 0) & 31u) != AS_ENUM || word(ours, o, VALUES) >= word(stock, s, VALUES)) return false;
    RecText x = {0}, y = {0};
    put_all(stock, s, 4 * VALUES, &x);
    put_all(ours, o, 4 * VALUES, &y);
    const bool same = !strcmp(x.v, y.v);
    free(x.v);
    free(y.v);
    return same && !word(stock, s, VALUES + 1) && !word(ours, o, VALUES + 1);
}

static void first_difference(const char *want, const char *got) {
    size_t line = 0;
    for (size_t i = 0; want[i] && want[i] == got[i]; i++)
        if (want[i] == '\n') line = i + 1u;
    printf("    stock: %.*s\n    ours:  %.*s\n", (int)strcspn(want + line, "\n"), want + line,
           (int)strcspn(got + line, "\n"), got + line);
}

/* Part of a type that we refused: "_$sSo3FooVMf", "_symbolic _____ So3FooV" or a type inside. */
static bool is_refused(const Tally *n, const char *s) {
    for (uint32_t i = 0; i < n->refused.count; i++)
        if (strstr(s, n->refused.items[i])) return true;
    return strstr(s, "___Anonymous_field") || strstr(s, "V02__");   /* the stock compiler has no table for those */
}

static bool is_record(const char *s) {
    static const char *const kinds[] = {"Mn", "MF", "MB", "Mf", "ML", "Ma", "Mr", "WV", "MXM", "Hn", "wCP", "wet", "wst"};
    const char *name = s[0] == 'l' ? s + 1 : s;
    if (!from_c(name) && strncmp(s, "_symbolic", 9)) return false;
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (ends(s, kinds[i])) return name[strlen(name) - strlen(kinds[i]) - 1u] != 'C';    /* no class of Objective-C */
    return !strncmp(s, "_symbolic _____ So", 18);
}

static void compare(const RecObject *stock, const RecObject *ours, Tally *n) {
    for (size_t i = 0; i < stock->nsyms; i++) {
        const RecSym *s = stock->by_name[i];
        if (!is_record(s->name) || is_refused(n, s->name)) continue;
        const RecSym *o = rec_find(ours, s->name);
        n->records++;
        if (!CHECK(o != NULL)) {
            printf("    %s is missing\n", s->name);
            continue;
        }
        RecText x = {0}, y = {0};
        put_all(stock, s, 0, &x);
        put_all(ours, o, 0, &y);
        if (strcmp(x.v, y.v) != 0 && fewer_values(stock, s, ours, o)) {
            n->fewer++;
        } else if (!CHECK(!strcmp(x.v, y.v))) {
            printf("%s\n", s->name);
            first_difference(x.v, y.v);
        }
        free(x.v);
        free(y.v);
    }
}

/* ---- Writing ---- */

static CgPlatform platform_of(const RecObject *o) {
    const struct mach_header_64 *h = (const void *)o->data;
    size_t at = sizeof *h;
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *c = (const void *)(o->data + at);
        if (c->cmd == LC_BUILD_VERSION) return ((const struct build_version_command *)(const void *)c)->platform == PLATFORM_MACOS ? CG_PLAT_MACOS : CG_PLAT_IOS_SIM;
        at += c->cmdsize;
    }
    return CG_PLAT_IOS_SIM;
}

static uint32_t refused_types;

static void ask(OneCx *cx, const SdkImage *sdk, const RecObject *stock, Todo *todo, Tally *n) {
    for (size_t i = 0; i < stock->nsyms; i++) {
        const char *name = stock->by_name[i]->name;
        if (!from_c(name) || !ends(name, "Mn") || is_refused(&(Tally){0}, name)) continue;
        StrView mangled = {name + 1, (uint32_t)strlen(name) - 3u};
        const SdkDeclId id = sdk_decl_by_mangled(sdk, mangled);
        const Dcl *d = id ? dcl_image_decl(cx, id) : NULL;
        const RtDecl *r = d ? sym_rt_decl(cx, d) : NULL;
        if (r) {
            need(todo, r);
            continue;
        }
        *ONE_PUSH(cx->arena, &n->refused) = one_printf(cx->arena, "%.*s", (int)strlen(name) - 5, name + 3);
        printf("not written: %s: %s\n", name, !id ? "not in the image" : !d ? "no declaration" : sym_rt_why(cx));
    }
}

static bool write_all(Todo *todo, RtEmit *e, Tally *n) {
    for (uint32_t i = 0; i < todo->types.count; i++, n->types++) {
        const Dcl *d = sym_rt_source(todo->cx, todo->types.items[i]);
        const RtDecl *r = d ? sym_rt_decl(todo->cx, d) : NULL;
        if (!CHECK(r && rt_emit_foreign(e, r)))
            printf("    %s: %s\n", todo->types.items[i]->name, e->error ? e->error : r ? "no reason" : sym_rt_why(todo->cx));
        e->error = NULL;
    }
    return me_ok(&e->mod->me);
}

static void one_stock(OneCx *cx, const SdkImage *sdk, const char *path, const char *out) {
    RecObject stock, ours;
    if (!CHECK(rec_open(&stock, path))) return;
    CgModule *mod = calloc(1, sizeof *mod);
    Todo todo = {.cx = cx};
    Tally n = {0};
    RtDecl self = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "K"};
    RtEmit e = {.mod = mod, .arena = cx->module->arena, .module = &self, .foreign = need, .foreign_cx = &todo};
    cg_mod_init(mod, "K");
    ask(cx, sdk, &stock, &todo, &n);
    if (CHECK(write_all(&todo, &e, &n) && cg_mod_write_obj(mod, out, platform_of(&stock))) && CHECK(rec_open(&ours, out))) {
        compare(&stock, &ours, &n);
        rec_close(&ours);
    } else if (me_error(&mod->me)) printf("    %s\n", me_error(&mod->me));
    printf("%s: %u types written, %u refused, %u records compared, %u enums with fewer values\n", path, n.types, n.refused.count,
           n.records, n.fewer);
    refused_types += n.refused.count;
    rec_close(&stock);
    cg_mod_free(mod);
    free(mod);
}

int main(int argc, char **argv) {
    (void)argc;
    const char *image = getenv("RAPIDC_SDK_IMAGE"), *stock = getenv("RAPIDC_FOREIGN_STOCK"), *keep = getenv("RAPIDC_FOREIGN_OUT");
    if (!image || !stock) {
        puts("no RAPIDC_SDK_IMAGE or RAPIDC_FOREIGN_STOCK: nothing is compared");
        return 0;
    }
    char err[256] = "";
    OneCx *cx = one_test_cx("K");
    SdkImage *sdk = sdk_image_open(image, err, sizeof err);
    ((OneOptions *)(uintptr_t)cx->options)->sdk_image_path = image;
    if (CHECK(sdk && dcl_open_images(cx))) {
        char *list = arena_copy_cstr(cx->arena, stock);
        uint32_t number = 0;
        for (char *path = strtok(list, ":"); path; path = strtok(NULL, ":"), number++) {
            const char *out = one_printf(cx->arena, "%s.%u.o", keep ? keep : argv[0], number);
            one_stock(cx, sdk, path, out);
            if (!keep) unlink(out);
        }
    } else printf("%s: %s\n", image, err);
    const char *may = getenv("RAPIDC_FOREIGN_REFUSED");
    CHECK(refused_types <= (may ? strtoul(may, NULL, 10) : 0));
    if (sdk) sdk_image_close(sdk);
    dcl_close_images(cx->module);
    one_test_cx_free(cx);
    return check_done("types from C");
}
