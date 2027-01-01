/*
 * test_types.c: everything that one/rec_type.c writes about the types in classes/ against what swiftc writes.
 * tools/obj_compare compares the records. Then our records take the place of those in swiftc's object, whose code runs on
 * them, and the program must print what it prints without us.
 *
 *     test_types [<SDK image> [shapes]]      from the top of the repository
 */
#include "em.h"
#include "lw.h"
#include "sym_rt.h"
#include "../P10/prelude_conf.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <time.h>
#include <unistd.h>

static char *slurp(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = arena_alloc(arena, (size_t)n + 1u, 8);
    text[*size = fread(text, 1, (size_t)n, f)] = '\0';
    fclose(f);
    return text;
}

/* What we define too becomes weak in the object at `path`, so that the linker takes ours. */
static int step_aside(Arena *arena, const char *path, const MeBuilder *ours) {
    size_t size;
    char *o = slurp(arena, path, &size);
    if (!o || size < sizeof(struct mach_header_64)) return -1;
    const struct mach_header_64 *head = (const void *)o;
    char *at = o + sizeof *head;
    int count = 0;
    for (uint32_t i = 0; i < head->ncmds; i++) {
        const struct load_command *c = (const void *)at;
        if (c->cmd == LC_SEGMENT_64) {                       /* the linker takes nothing in __common for weak */
            struct section_64 *s = (void *)(at + sizeof(struct segment_command_64));
            for (uint32_t k = 0; k < ((const struct segment_command_64 *)(const void *)at)->nsects; k++)
                if (!strcmp(s[k].sectname, "__common")) memcpy(s[k].sectname, "__zeroes", 9);
        }
        if (c->cmd == LC_SYMTAB) {
            const struct symtab_command *t = (const void *)at;
            struct nlist_64 *list = (void *)(o + t->symoff);
            for (uint32_t k = 0; k < t->nsyms; k++) {
                struct nlist_64 *s = &list[k];
                if ((s->n_type & (N_STAB | N_EXT)) != N_EXT || (s->n_type & N_TYPE) != N_SECT) continue;
                const int found = me_find_sym(ours, o + t->stroff + s->n_un.n_strx);
                if (found < 0 || ours->syms[found].sec_idx < 0) continue;
                s->n_desc |= N_WEAK_DEF;
                count++;
            }
        }
        at += c->cmdsize;
    }
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(o, 1, size, f) != size) return -1;
    return fclose(f) ? -1 : count;
}

static bool is_objc_thunk(const char *name) {
    const size_t n = strlen(name);
    return n > 4 && !strncmp(name, "_$s", 3) && !strcmp(name + n - 2, "To");
}

/* Private functions of swiftc's object, which only our records name, for a file of assembly that shows them. */
static void private_ones(FILE *f, const MeBuilder *ours) {
    for (size_t i = 0; i < ours->nsyms; i++) {
        const MeSym *s = &ours->syms[i];
        if (s->sec_idx < 0 && (strstr(s->name, "LLC") || is_objc_thunk(s->name))) fprintf(f, ".globl %s\n", s->name);
    }
}

static int types_in(EmModule *em, const DclList *list, int *failures) {
    int count = 0;
    for (uint32_t i = 0; i < list->count; i++) {
        const Dcl *d = list->items[i];
        DclList members;
        if (!dcl_is_type(d) || d->kind == DCL_PROTOCOL) continue;
        RqItem item = {.key = {.kind = RQ_METADATA, .decl = d}, .loc = d->loc};
        const uint32_t before = em->cx->refusals.count;
        count++;
        if (!em_write_metadata(em, &item)) {
            printf("FAIL %.*s\n", (int)d->name.len, d->name.ptr);
            for (uint32_t k = before; k < em->cx->refusals.count; k++) {
                const OneRefusal *r = &em->cx->refusals.items[k];
                printf("  line %u: %s [%s]\n", r->loc.line, r->text, r->place);
            }
            ++*failures;
        }
        if (dcl_members(em->cx, d, &members)) count += types_in(em, &members, failures);
    }
    return count;
}

bool lw_open_destroys(IrModule *m, IrFunc *f);      /* lw_ownership.c */

/* The functions that belong to the records, and what they ask for. */
static int functions(EmModule *em, IrModule *ir) {
    OneCx *cx = em->cx;
    const uint32_t before = cx->refusals.count;
    for (uint32_t i = 0; i < rq_count(cx->requests); i++) {
        RqItem *item = (RqItem *)(uintptr_t)rq_item(cx->requests, i);
        if (item->key.kind == RQ_VTABLE_THUNK) lw_make_vtable_thunk(ir, item);
    }
    for (uint32_t i = 0; i < ir->funcs.count; i++) {
        IrFunc *f = ir->funcs.items[i];
        if (f->is_declaration || !ir_verify_func(ir, f)) continue;
        if (f->stage == IR_RAW && !(ir_init_pass(ir, f) && lw_open_destroys(ir, f) && ir_verify_func(ir, f))) continue;
        em_function(em, f);
    }
    for (uint32_t i = 0; i < ir->globals.count; i++) em_global(em, ir->globals.items[i]);
    for (uint32_t i = 0; i < rq_count(cx->requests); i++) {
        RqItem *item = (RqItem *)(uintptr_t)rq_item(cx->requests, i);
        if (item->key.kind == RQ_METADATA_ACCESS) em_write_metadata_access(em, item);
    }
    for (uint32_t k = before; k < cx->refusals.count && k < before + 20; k++)
        printf("FAIL %s [%s]\n", cx->refusals.items[k].text, cx->refusals.items[k].place);
    return (int)(cx->refusals.count - before);
}

static const char *const kFiles[] = {"shapes", "generic", "sized", "boxes", "library", "moving", "linked", "above"};
enum { FILES = sizeof kFiles / sizeof *kFiles };

/* Our records of the types in file `mine` of the module against swiftc's. */
static int check_file(const char *image, uint32_t mine) {
    OneCx *cx = one_test_cx("M");
    Arena *arena = cx->module->arena;
    const char *why = NULL, *folder = "tests/one/P33/classes", *name = kFiles[mine];
    size_t size;
    DclList top;
    OneFile files[FILES];                               /* private names carry the name of the file */
    OneOptions *options = (OneOptions *)(uintptr_t)cx->options;
    options->sdk_image_path = image;
    options->platform = 1;                              /* macOS 15.0, as the commands below say */
    options->min_os = 15u << 16;
    cx->module->files = files;
    cx->module->file_count = FILES;
    bool ok = dcl_open_images(cx);
    for (uint32_t i = 0; i < FILES && ok; i++) {
        const char *path = one_printf(arena, "%s/%s.swift", folder, kFiles[i]);
        char *text = slurp(arena, path, &size);
        files[i] = (OneFile){.path = path, .source = text ? one_parse_decls(cx, sv_from_cstr(text), &why) : NULL};
        ok = files[i].source && dcl_add_source(cx, files[i].source, i);
    }
    cx->file = mine;
    if (!ok || !dcl_infer_all(cx) || !dcl_top_level(cx, mine, &top)) {
        printf("FAIL: %s\n", why ? why : cx->refusals.count ? cx->refusals.items[0].text : "cannot be entered");
        return 1;
    }
    char dir[] = "/tmp/types.XXXXXX", command[3000];
    if (!mkdtemp(dir)) return 2;
    CgModule *mod = calloc(1, sizeof *mod);
    cg_mod_init(mod, "M");
    IrModule *ir = ir_module_new(cx);
    EmModule *em = em_module_new(cx, ir, mod);
    int failures = !em;
    clock_t before = clock();
    const int count = em ? types_in(em, &top, &failures) : 0;
    if (em) failures += functions(em, ir);
    printf("%s: %d types in %.2f ms\n", name, count, (double)(clock() - before) * 1000.0 / CLOCKS_PER_SEC);
    if (!cg_mod_write_obj(mod, one_printf(arena, "%s/ours.o", dir), CG_PLAT_MACOS)) {
        printf("FAIL: %s\n", me_error(&mod->me));
        failures++;
    }
    FILE *shown = fopen(one_printf(arena, "%s/shown.s", dir), "w");
    if (!shown) return 2;
    private_ones(shown, &mod->me);
    fclose(shown);
    fflush(stdout);
    /* Functions are not ours to write here. We ask for the metadata of a stored property where swiftc knows its functions. */
#define SWIFTC "xcrun swiftc -swift-version 5 -suppress-warnings -Onone -module-name M -target arm64-apple-macosx15.0 "
    snprintf(command, sizeof command,
             "cc -std=c23 -O1 -D_DARWIN_C_SOURCE -Icompiler -Ione -Isdk -Ilinker tools/obj_compare.c one/gate_read.c one/gate_reloc.c "
             "one/gate_record.c one/gate_code.c compiler/arena.c -o %s/cmp && cp %s/*.swift %s && cd %s && " SWIFTC "-c *.swift && "
             "xcrun swiftc -target arm64-apple-macosx15.0 $(ls *.o | grep -v ours) -o stock && ./stock > stock.txt; "
             "./cmp ours.o %s.o | grep -v '^missing\\|^import\\|^extra\t_got\\.\\|^extra-local\t_objc_text\\.\\|^extra\t.*M[aL]\tmodule, many\\| differences, ' | cut -c1-300 | head -60 > diff.txt; cat diff.txt; "
             "xcrun swiftc -frontend -swift-version 5 -suppress-warnings -Onone -module-name M -target arm64-apple-macosx15.0 "
             "-sdk $(xcrun --sdk macosx --show-sdk-path) -S -primary-file %s.swift $(ls *.swift | grep -v ^%s) -o mine.s && "
             "cat mine.s shown.s > all.s && xcrun clang -target arm64-apple-macosx15.0 -c all.s -o %s.o; ! test -s diff.txt",
             dir, folder, dir, dir, name, name, name, name);
    if (system(command) != 0) failures++;
    printf("%d symbols of swiftc step aside\n", step_aside(arena, one_printf(arena, "%s/%s.o", dir, name), &mod->me));
    fflush(stdout);
    snprintf(command, sizeof command,
             "cd %s && xcrun swiftc -target arm64-apple-macosx15.0 *.o -o mixed 2>&1 | grep -A6 'error\\|Undefined\\|dupl' | head -30; "
             "perl -e 'alarm 20; exec @ARGV' ./mixed > mixed.txt; echo exit $?; test -s stock.txt && diff stock.txt mixed.txt && tail -8 mixed.txt", dir);
    if (system(command) != 0) failures++;
    if (getenv("KEEP")) printf("%s\n", dir);
    else { snprintf(command, sizeof command, "rm -rf %s", dir); system(command); }
    cg_mod_free(mod);
    free(mod);
    one_test_cx_free(cx);
    return failures;
}

int main(int argc, char **argv) {
    const char *image = argc > 1 ? argv[1] : getenv("RAPIDC_SDK_IMAGE");
    if (!image) { puts("no RAPIDC_SDK_IMAGE: nothing is compared"); return 0; }
    int failures = 0;
    for (uint32_t i = 0; i < FILES; i++) if (argc < 3 || !strcmp(argv[2], kFiles[i])) failures += check_file(image, i);
    printf("test_types: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
