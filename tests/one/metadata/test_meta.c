/*
 * test_meta.c: a function for each type of kinds.txt that returns its metadata, in one object.
 *
 *     test_meta <SDK image> <types.swift> <kinds.txt> <out.o>
 *
 * run.sh links it with a program of the stock compiler that asks for the same types and compares names and pointers.
 */
#include "em_internal.h"
#include "gate.h"
#include "pipe.h"
#include "sym.h"
#include "dcl_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_text(const char *path) {
    FILE *f = fopen(path, "rb");
    long size = f && !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
    char *text = size > 0 ? calloc(1, (size_t)size + 1) : NULL;
    bool whole = text && !fseek(f, 0, SEEK_SET) && fread(text, 1, (size_t)size, f) == (size_t)size;
    if (f) fclose(f);
    if (whole) return text;
    free(text);
    return NULL;
}

/* The next field of the line; both ends lose their spaces. */
static char *field(char **line) {
    char *start = *line, *end = strstr(start, " |");
    if (!end) end = start + strlen(start), *line = end;
    else *line = end + 2;
    while (start < end && *start == ' ') start++;
    while (end > start && end[-1] == ' ') end--;
    *end = 0;
    return start;
}

/* What `T: Hashable` asks for, in the text form. */
static const char *requirement(OneCx *cx, const char *param) {
    const char *colon = strchr(param, ':');
    return colon ? one_printf(cx->scratch, " where $0_0: Swift.%s", colon + 2) : "";
}

static char *program(OneCx *cx, char *kinds) {
    OneText out = {.arena = cx->module->arena};
    one_text(&out, "sil_stage canonical\n");
    for (char *line = strtok(kinds, "\n"); line; line = strtok(NULL, "\n")) {
        const char *name = field(&line), *param = field(&line);
        (void)field(&line);
        const char *type = field(&line);
        const bool generic = *param != 0;
        one_text(&out, "\nsil [ossa] @%s : $@convention(thin) ", name);
        if (generic) one_text(&out, "<$0_0%s> (@thick $0_0.Type)", requirement(cx, param));
        else one_text(&out, "()");
        one_text(&out, " -> @thick any Any.Type {\nbb0%s:\n", generic ? "(%0 : $@thick $0_0.Type)" : "");
        const int n = generic;
        one_text(&out, "  %%%d = metatype $@thick (%s).Type\n", n, type);
        one_text(&out, "  %%%d = init_existential_metatype %%%d, $@thick any Any.Type\n  return %%%d\n}\n", n + 1, n, n + 1);
    }
    return out.items;
}

static bool emit_all(IrModule *m, EmModule *em) {
    uint32_t next = 0, requests = 0;
    for (bool more = true; more || next < m->funcs.count || requests != rq_count(m->cx->requests);) {
        requests = rq_count(m->cx->requests);
        for (; next < m->funcs.count; ++next) {
            IrFunc *f = m->funcs.items[next];
            if (f->is_declaration) continue;
            m->cx->symbol = f->symbol;
            if (ir_verify_func(m, f)) em_function(em, f);
        }
        m->cx->symbol = NULL;
        more = false;
        if (!rq_run_write(em, &more) || !rq_run_ir(m)) return false;
        more = false;
    }
    return em_finish(em);
}

int main(int argc, char **argv) {
    char *types = argc == 5 ? read_text(argv[2]) : NULL, *kinds = types ? read_text(argv[3]) : NULL;
    if (argc == 1) { puts("run.sh compares the metadata with the stock compiler's: nothing is compared here"); return 0; }
    if (!kinds) {
        fprintf(stderr, "usage: test_meta <SDK image> <types.swift> <kinds.txt> <out.o>\n");
        return 2;
    }
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    o->sdk_image_path = argv[1];
    o->target = "arm64-apple-macosx26.0.0";
    o->platform = CG_PLAT_MACOS;
    o->min_os = 26u << 16;
    CgModule *cg = calloc(1, sizeof *cg);
    if (!cg) return 2;
    cg_mod_init(cg, "M");
    const char *why = NULL;
    bool known = dcl_open_images(cx) && dcl_add_prelude(cx, types, strlen(types), &why);
    char *text = known ? program(cx, kinds) : NULL;
    IrModule *m = known ? ir_parse(cx, text, &why) : NULL;
    if (!m) fprintf(stderr, "not read: %s\n%s\n", why ? why : "no reason", text && getenv("SHOW") ? text : "");
    EmModule *em = m ? em_module_new(cx, m, cg) : NULL;
    bool ok = em && emit_all(m, em) && !cx->refusals.count;
    for (uint32_t i = 0; i < cx->refusals.count; ++i) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: refused: %s (%s)\n", r->symbol ? r->symbol : "-", r->text ? r->text : "", r->place ? r->place : "");
    }
    ok = ok && cg_mod_write_obj(cg, argv[4], CG_PLAT_MACOS);
    if (!ok && !cx->refusals.count) fprintf(stderr, "no object: %s\n", cg->me.error ? cg->me.error : "no reason given");
    cg_mod_free(cg);
    free(cg);
    dcl_close_images(cx->module);
    one_test_cx_free(cx);
    free(types);
    free(kinds);
    return ok ? 0 : 1;
}
