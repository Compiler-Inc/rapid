/* emit.c <cases.ir> <object> [<prelude>]: reads, verifies and emits IR text; the prelude has the library's declarations. */
#include "em.h"

#include <stdio.h>
#include <stdlib.h>

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) exit(2);
    long size = ftell(f);
    rewind(f);
    char *text = calloc(1, (size_t)size + 1);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) exit(2);
    fclose(f);
    return text;
}

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    OneCx *cx = one_test_cx("Q");
    char *text = read_file(argv[1]), *prelude = argc == 4 ? read_file(argv[3]) : NULL;
    const char *why = NULL;
    if (prelude && !dcl_add_prelude(cx, prelude, strlen(prelude), &why)) { printf("prelude: %s\n", why ? why : "no reason"); return 1; }
    IrModule *ir = ir_parse(cx, text, &why);
    if (!ir) { printf("not read: %s\n", why ? why : "no reason"); return 1; }
    ir_verify(ir);
    CgModule *cg = calloc(1, sizeof *cg);
    if (!cg) return 2;
    cg_mod_init(cg, "Q");
    EmModule *em = em_module_new(cx, ir, cg);
    for (uint32_t k = 0; em && k < ir->funcs.count; k++)
        if (!em_function(em, ir->funcs.items[k])) printf("refused: %s\n", ir->funcs.items[k]->symbol);
    bool ok = em && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t k = 0; k < cx->refusals.count; k++) printf("%s %s\n", cx->refusals.items[k].place, cx->refusals.items[k].text);
    cg_mod_free(cg);
    free(cg);
    free(text);
    free(prelude);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
