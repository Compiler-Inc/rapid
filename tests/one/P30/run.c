/*
 * run.c: IR text in, object for the Mac out, to be linked with a caller that swiftc compiled.
 *
 *     run closures.ir closures.o prelude.swift
 *
 * Needs shared.patch (what other packages are asked to change); without it most of the programs are refused.
 * Unlike the pipeline it needs no SDK image. Every function that emission adds is verified before it is emitted.
 * standins.c has what other packages have not delivered yet.
 */
#include "gate.h"
#include "one_abi.h"
#include "pipe.h"
#include "tl.h"
#include "em.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool standins_open(OneCx *cx);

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

static bool emit_all(IrModule *m, EmModule *em) {
    uint32_t next = 0, requests = 0;
    for (bool more = true; more || next < m->funcs.count || requests != rq_count(m->cx->requests);) {
        requests = rq_count(m->cx->requests);
        for (; next < m->funcs.count; ++next) {
            IrFunc *f = m->funcs.items[next];
            if (f->is_declaration) continue;
            m->cx->symbol = f->symbol;
            if (!ir_verify_func(m, f) || !em_function(em, f)) return false;
        }
        m->cx->symbol = NULL;
        more = false;
        if (!rq_run_write(em, &more) || !rq_run_ir(m)) return false;
        more = false;
    }
    return em_finish(em);
}

int main(int argc, char **argv) {
    char *text = argc == 4 ? read_text(argv[1]) : NULL;
    if (!text) {
        fprintf(stderr, "usage: run <file.ir> <file.o> <prelude.swift>\n");
        return 2;
    }
    OneCx *cx = one_test_cx("P30");
    CgModule *cg = calloc(1, sizeof *cg);
    if (!cg) return 2;
    cg_mod_init(cg, "P30");
    const char *why = NULL;
    char *prelude = read_text(argv[3]);
    bool known = prelude && dcl_add_prelude(cx, prelude, strlen(prelude), &why);
    IrModule *m = known ? ir_parse(cx, text, &why) : NULL;
    if (!m) fprintf(stderr, "%s:%s\n", argv[1], why ? why : "cannot be read");
    if (m && !standins_open(cx)) m = NULL;
    EmModule *em = m ? em_module_new(cx, m, cg) : NULL;
    bool ok = em && emit_all(m, em) && !cx->refusals.count;
    ok = ok && cg_mod_write_obj(cg, argv[2], CG_PLAT_MACOS);
    for (uint32_t i = 0; i < cx->refusals.count; ++i) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: refused: %s (%s)\n", r->symbol ? r->symbol : "-", r->text ? r->text : "", r->place ? r->place : "");
    }
    if (!ok && !cx->refusals.count) fprintf(stderr, "no object: %s\n", cg->me.error ? cg->me.error : "no reason given");
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    free(prelude);
    free(text);
    return ok ? 0 : 1;
}
