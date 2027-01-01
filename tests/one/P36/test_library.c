/*
 * test_library.c: what gate_library.c says about symbols of libraries. RAPIDC_SDK_IMAGE names an image of the SDK for
 * the simulator or macOS; without one only the answer for that is tested. RAPIDC_IMPORTED names a file of what stock objects import, a row for each symbol:
 * the imported modules of the source, separated by commas, a tab, the symbol with its underscore. Rows with the same
 * modules stand together. Each symbol must be there, and must not be when a byte of it is changed.
 * RAPIDC_SHOW: how many of the others are printed. RAPIDC_NEWER: those are printed too that the oldest
 * system lacks.
 */
#include "check.h"
#include "dcl_image.h"
#include "dcl_in.h"
#include "module_image.h"
#include "sym.h"
#include "gate_expected.h"
#include "gate_internal.h"

#include <mach-o/loader.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

static bool is_mac(OneCx *cx) { return strstr(sdk_image_target(dcl_sdk_image(cx)), "-macos") != NULL; }

static OneCx *importing(const char *image, const char *modules) {
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    o->sdk_image_path = image;
    cx->module->opening = NULL;
    if (!CHECK(dcl_open_images(cx))) {
        fprintf(stderr, "    %s\n", cx->refusals.count ? cx->refusals.items[0].text : "no reason");
        exit(1);
    }
    o->platform = is_mac(cx) ? PLATFORM_MACOS : PLATFORM_IOSSIMULATOR;
    OneText text = {.arena = cx->arena};
    for (const char *m = modules; *m; m += strcspn(m, ","), m += *m == ',')
        one_text(&text, "import %.*s\n", (int)strcspn(m, ","), m);
    const char *why = NULL;
    SourceFile *file = one_parse_decls(cx, sv_make(text.items ? text.items : "", text.count), &why);
    const bool added = file && dcl_add_source(cx, file, 0);
    if (!CHECK(added == !strstr(modules, "NotAModule")))
        fprintf(stderr, "    %s: %s\n", modules, why ? why : cx->refusals.count ? cx->refusals.items[0].text : "");
    return cx;
}

static void done(OneCx *cx) {
    dcl_close_images(cx->module);
    one_test_cx_free(cx);
}

static GateExport ask(OneCx *cx, const char *symbol, uint32_t *introduced) {
    *introduced = 0;
    return gate_library_symbol(cx, symbol, introduced);
}

/* A symbol also exported by an unlinked library must use the version and weakness of the module we import. */
static void test_local_provider(OneCx *cx, const char *name) {
    uint32_t since;
    CHECK(ask(cx, name, &since) == GATE_EXPORT_UNKNOWN);
    char path[] = "/tmp/local-symbol-XXXXXX";
    const int fd = mkstemp(path);
    if (!CHECK(fd >= 0)) return;
    close(fd);
    const char *why = NULL;
    const ModuleImageInfo info = {.name = "Local", .abi_name = "Local", .target = sdk_image_target(dcl_sdk_image(cx)), .language_mode = 6};
    const uint32_t version = 16u << 16;
    const ModuleSymbols defs = {.names = &name, .count = 1, .all = true, .since = &version};
    ModuleImage *image = NULL;
    if (CHECK(module_image_save(cx->arena, path, &info, NULL, 0, &defs, &why)))
        image = module_image_open(cx->arena, path, &why);
    unlink(path);
    if (!CHECK(image != NULL)) return;
    DclMod *mod = dcl_mod_named(cx, sv_from_cstr(info.name), true);
    mod->symbols = image;
    CHECK(ask(cx, name, &since) == GATE_EXPORT_YES && since == version);
    mod->weakly_imported = true;
    CHECK(ask(cx, name, &since) == GATE_EXPORT_YES && since == SYM_MAY_BE_MISSING);
    mod->symbols = NULL;
    module_image_close(image);
    CHECK(ask(cx, name, &since) == GATE_EXPORT_UNKNOWN);
}

static void test_answers(const char *image) {
    uint32_t since;
    OneCx *cx = importing(image, "Foundation");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    CHECK(ask(cx, "$sSiN", &since) == GATE_EXPORT_YES && since <= o->min_os);
    CHECK(ask(cx, "$sSiSQsMc", &since) == GATE_EXPORT_YES && since <= o->min_os);
    CHECK(ask(cx, "$s10Foundation3URLVMa", &since) == GATE_EXPORT_YES && since <= o->min_os);
    CHECK(ask(cx, "$s10Foundation3URLVMb", &since) == GATE_EXPORT_NO);
    CHECK(ask(cx, "$s10Foundation3URLVM", &since) == GATE_EXPORT_NO && ask(cx, "", &since) == GATE_EXPORT_NO);
    test_local_provider(cx, "$s7SwiftUI4TextVMa");
    const uint32_t platform = o->platform;
    o->platform = is_mac(cx) ? PLATFORM_IOSSIMULATOR : PLATFORM_MACOS;
    CHECK(ask(cx, "$sSiN", &since) == GATE_EXPORT_UNKNOWN && ask(cx, "$sSiQ", &since) == GATE_EXPORT_UNKNOWN);
    o->platform = platform;
    o->bridging_header = "a.h";                                               /* the program can have more symbols */
    CHECK(ask(cx, "$sSiN", &since) == GATE_EXPORT_YES && ask(cx, "_mine", &since) == GATE_EXPORT_UNKNOWN);
    done(cx);
    cx = importing(image, "Foundation,NotAModule");
    CHECK(ask(cx, "$sSiN", &since) == GATE_EXPORT_YES && ask(cx, "_mine", &since) == GATE_EXPORT_UNKNOWN);
    done(cx);
    cx = importing(image, "SwiftUI");
    CHECK(ask(cx, "$s7SwiftUI4TextVMa", &since) == GATE_EXPORT_YES);
    done(cx);
}

typedef struct Counts { uint32_t rows, runtime, answers[3], newest, damaged[3], shown, show; } Counts;

static void check_row(Counts *n, OneCx *cx, const char *modules, const char *symbol) {
    static const char *const words[] = {"not known", "no", "yes"};
    uint32_t since;
    if (gate_is_runtime(symbol, &since)) { n->runtime++; return; }           /* the gate asks this first */
    const GateExport answer = ask(cx, symbol, &since);
    n->rows++;
    const bool newer = answer == GATE_EXPORT_YES && since > cx->options->min_os;
    if (newer && getenv("RAPIDC_NEWER")) printf("newer\t%u.%u\t%s\n", since >> 16, since >> 8 & 255, symbol);
    n->answers[answer]++;
    n->newest += newer;
    if (answer != GATE_EXPORT_YES && n->shown++ < n->show) printf("%s\t%s\t%s\n", words[answer], modules, symbol);
    char *other = arena_copy_cstr(cx->scratch, symbol);
    const size_t at = strlen(other) / 2;
    other[at] = other[at] == '~' ? '^' : '~';
    n->damaged[ask(cx, other, &since)]++;
}

static void test_imported(const char *image, const char *path) {
    const char *show = getenv("RAPIDC_SHOW");
    Counts n = {.show = show ? (uint32_t)atoi(show) : 20};
    FILE *f = fopen(path, "r");
    if (!CHECK(f != NULL)) return;
    char *line = NULL, *modules = NULL;
    size_t cap = 0;
    OneCx *cx = NULL;
    for (ssize_t len; (len = getline(&line, &cap, f)) > 0;) {
        if (line[len - 1] == '\n') line[len - 1] = 0;
        char *tab = strchr(line, '\t');
        if (!CHECK(tab && tab[1] == '_')) continue;
        *tab = 0;
        if (!modules || strcmp(modules, line) != 0) {
            if (cx) done(cx);
            free(modules);
            modules = strdup(line);
            cx = importing(image, modules ? modules : "");
        }
        check_row(&n, cx, line, tab + 2);
    }
    if (cx) done(cx);
    free(modules);
    free(line);
    fclose(f);
    printf("%u of the runtime's own list; ", n.runtime);
    printf("imported by stock objects: %u symbols, %u there, %u not known, %u said to be missing; %u of them newer\n", n.rows,
           n.answers[GATE_EXPORT_YES], n.answers[GATE_EXPORT_UNKNOWN], n.answers[GATE_EXPORT_NO], n.newest);
    printf("the same with one byte changed: %u there, %u not known, %u missing\n", n.damaged[GATE_EXPORT_YES],
           n.damaged[GATE_EXPORT_UNKNOWN], n.damaged[GATE_EXPORT_NO]);
    CHECK(n.rows && n.answers[GATE_EXPORT_YES] == n.rows && n.damaged[GATE_EXPORT_YES] == 0);
}

static void test_no_image(void) {
    uint32_t since;
    OneCx *cx = one_test_cx("M");
    CHECK(ask(cx, "$sSiN", &since) == GATE_EXPORT_UNKNOWN);
    one_test_cx_free(cx);
}

int main(void) {
    const char *image = getenv("RAPIDC_SDK_IMAGE"), *imported = getenv("RAPIDC_IMPORTED");
    test_no_image();
    if (image) {
        test_answers(image);
        if (imported) test_imported(image, imported);
    } else puts("no RAPIDC_SDK_IMAGE: only the answer without one is tested");
    return check_done("library symbols");
}
