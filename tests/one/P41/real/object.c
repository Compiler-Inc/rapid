/*
 * object.c: the inline functions of a header on the way that a Swift file takes: read by the importer (dcl_headers.c),
 * typed by tl_sig_of, named by sym.h, lowered, verified, emitted and written as an object. The library comes from
 * tests/one/prelude.swift, as nobody has written dcl_open_images yet. Not part of test_all, which has stand-ins for
 * these; run.sh builds it and compares the object with what the C compiler makes of the header.
 * usage: object <header> <out.o> <sdk>
 */
#include "cbody.h"
#include "dcl_in.h"
#include "pipe_run.h"
#include "sdk_image.h"

#include <mach-o/loader.h>
#include <stdio.h>
#include <string.h>

typedef ONE_VEC(const Dcl *) Funcs;

static bool read_prelude(OneCx *cx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    OneText text = {.arena = cx->module->arena};
    char line[4096];
    while (fgets(line, sizeof line, f)) one_text(&text, "%s", line);
    fclose(f);
    const char *why = NULL;
    if (dcl_add_prelude(cx, text.items, text.count, &why)) return true;
    fprintf(stderr, "%s: %s\n", path, why ? why : "cannot be read");
    return false;
}

bool dcl_open_images(OneCx *cx) { return read_prelude(cx, "tests/one/prelude.swift"); }

static void print_reasons(const PipeRun *r, const char *name, uint32_t from) {
    for (uint32_t i = from; i < r->cx.refusals.count; i++) {
        const OneRefusal *f = &r->cx.refusals.items[i];
        printf("  %s: %s, %s: %s\n", name, one_stage_name(f->stage), one_why_name(f->why), f->text ? f->text : "");
    }
}

static bool compile(PipeRun *r, const Funcs *funcs, const char *name, const char *out) {
    r->cx.requests = rq_new(&r->cx);
    r->ir = ir_module_new(&r->cx);
    bool ok = r->cx.requests && r->ir;
    for (uint32_t i = 0; ok && i < funcs->count; i++) ok = rq_inline_c(&r->cx, funcs->items[i], one_no_loc()) != NULL;
    ok = ok && pipe_run_ir(r, PIPE_UNTIL_CODE) && pipe_run_write(r, out) == PIPE_WRITTEN;
    if (!ok) print_reasons(r, name, 0);
    return ok;
}

/* The functions that pass when they are alone. */
static Funcs passing(PipeModule *p, PipeRun *all, uint32_t *refused) {
    Funcs good = {0};
    OneCx *cx = &all->cx;
    const Dcl *header = dcl_module(cx, sv_from_cstr("__ObjC"));
    const DclMod *mod = header ? dcl_rec(header)->mod : NULL;
    for (uint32_t f = 0; mod && f < mod->files.count; f++) {
        for (uint32_t i = 0; i < mod->files.items[f]->top.count; i++) {
            const Dcl *d = mod->files.items[f]->top.items[i];
            if (d->kind != DCL_FUNC || dcl_reach(cx, d) != DCL_INLINE_C) continue;
            PipeRun one;
            pipe_run_begin(&one, p, 0);
            Funcs alone = {0};
            *ONE_PUSH(cx->arena, &alone) = d;
            const char *name = dcl_foreign(cx, d)->c_name;
            const bool ok = compile(&one, &alone, name, NULL);
            if (ok) *ONE_PUSH(cx->arena, &good) = d;
            else ++*refused;
            printf("%s %s\n", ok ? "+" : "-", name);
            pipe_run_end(&one);
        }
    }
    return good;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    static const char *const all[] = {"all"};
    const OneOptions options = {
        .module_name = "App", .target = "arm64-apple-macosx14.0", .platform = PLATFORM_MACOS, .min_os = 14u << 16,
        .sdk_version = 14u << 16, .sdk_path = argv[3], .bridging_header = argv[1], .language_mode = 6,
        .parse_as_library = true, .open_caps = all, .open_cap_count = 1,
    };
    const OneInput empty = {"App.swift", "", 0};
    const char *why = NULL;
    OneModule *m = pipe_open(&options, &empty, 1, &why);
    if (!m) return fprintf(stderr, "%s\n", why ? why : "not opened"), 1;
    PipeRun r;
    pipe_run_begin(&r, pipe_module(m), 0);
    print_reasons(&r, "opening", 0);
    uint32_t refused = 0;
    const Funcs good = passing(pipe_module(m), &r, &refused);
    const bool ok = good.count && compile(&r, &good, "all", argv[2]);
    printf("%u functions compiled, %u refused%s\n", good.count, refused, ok ? "" : ", no object");
    pipe_run_end(&r);
    pipe_close(m);
    return ok ? 0 : 1;
}
