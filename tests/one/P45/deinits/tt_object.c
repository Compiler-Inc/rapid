/* A typed tree to an object, with the small library: tt_object in.tt out.o types.swift main.swift: bodies from the tree, declarations from the first file. Links beside tests/one/spine/rt.c. */
#include "dcl.h"
#include "gate.h"
#include "pipe_run.h"
#include "spine.h"
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
static char *whole(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    char *t = calloc(1, 1 << 20);
    size_t n = fread(t, 1, (1 << 20) - 1, f);
    fclose(f);
    t[n] = 0;
    return t;
}
bool dcl_add_headers(OneCx *cx) { (void)cx; return true; }
bool dcl_open_images(OneCx *cx) {
    const char *why = NULL, *text = one_printf(cx->module->arena, "%s", whole("tests/one/prelude.swift"));
    if (dcl_add_prelude(cx, text, strlen(text), &why)) return true;
    return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "%s", why ? why : "the library is wrong");
}
/* Functions only: the completeness of a file is not asked for here. */
bool gate_check(EmModule *em) { (void)em; return true; }
bool gate_check_object(OneCx *cx, const EmModule *em, const uint8_t *bytes, size_t size) {
    (void)cx; (void)em; (void)bytes; (void)size;
    return true;
}
int main(int argc, char **argv) {
    static const char *const all[] = {"all"};
    const OneOptions o = {.module_name = "M", .target = "arm64-apple-macosx26.0", .platform = PLATFORM_MACOS, .min_os = 26u << 16,
                          .sdk_version = 26u << 16, .language_mode = 6, .open_caps = all, .open_cap_count = 1};
    char why[8192] = "";
    if (argc != 5) return 2;
    OneInput files[2] = {{argv[3], whole(argv[3]), 0}, {argv[4], whole(argv[4]), 0}};
    for (int i = 0; i < 2; i++) files[i].length = strlen(files[i].text);
    const char *wrong = NULL;
    OneModule *m = pipe_open(&o, files, 2, &wrong);
    if (!m) { fprintf(stderr, "%s\n", wrong ? wrong : "not opened"); return 1; }
    PipeRun r;
    pipe_run_begin(&r, pipe_module(m), 0);
    r.tree = tt_parse(&r.cx, whole(argv[1]), &wrong);
    bool ok = r.tree && spine_layouts(m) && pipe_run_tree(&r, PIPE_UNTIL_CODE) && pipe_run_write(&r, argv[2]) == PIPE_WRITTEN;
    if (r.ir && getenv("SHOW")) { OneText out = {.arena = r.cx.arena}; ir_print(&out, r.ir); if (out.count) fwrite(out.items, 1, out.count, stdout); }
    if (!ok) { pipe_reasons(&r.cx.refusals, why, sizeof why); fprintf(stderr, "%s %s\n", wrong ? wrong : "", why); }
    return !ok;
}
