/*
 * pipe_text.c: the pipeline for tests and tools. Stops after a stage and prints its result, or starts from the text
 * form of a stage instead of from source.
 */
#include "pipe_run.h"

#include <stdio.h>
#include <string.h>

static void print_calls(OneCx *cx, OneText *out, const IrModule *m) {
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        const AbiCall *call = abi_call(cx, f->sig);
        one_text(out, "%s\n", f->symbol);
        if (call) abi_print(out, call);
        else one_text(out, "  not known\n");
    }
}

static void print_symbols(OneText *out, const MeBuilder *me) {
    for (size_t i = 0; i < me->nsyms; i++) {
        const MeSym *s = &me->syms[i];
        const char *scope = s->sec_idx < 0 ? "undefined" : !s->is_ext ? "local" : s->is_private_ext ? "hidden" : "exported";
        one_text(out, "%s%s %s\n", scope, s->is_weak_def ? " weak" : "", s->name);
    }
}

typedef enum Dump { DUMP_TREE = 0, DUMP_RAW, DUMP_IR, DUMP_ABI, DUMP_SYMBOLS, DUMP_COUNT } Dump;
static const struct { const char *name; PipeUntil until; } dumps[DUMP_COUNT] = {
    [DUMP_TREE] = {"tt", PIPE_UNTIL_TREE},      [DUMP_RAW] = {"ir-raw", PIPE_UNTIL_RAW},
    [DUMP_IR] = {"ir", PIPE_UNTIL_CANONICAL},   [DUMP_ABI] = {"abi", PIPE_UNTIL_RAW},
    [DUMP_SYMBOLS] = {"symbols", PIPE_UNTIL_CODE},
};

/* What a stage made is printed even if parts of it were refused; the reasons follow as comments. */
bool pipe_dump(OneModule *m, uint32_t file, const char *what, OneText *out) {
    uint32_t dump = 0;
    while (dump < DUMP_COUNT && strcmp(dumps[dump].name, what)) dump++;
    if (dump == DUMP_COUNT || file >= m->file_count) return false;
    PipeRun r;
    pipe_run_begin(&r, pipe_module(m), file);
    bool ok = pipe_run_source(&r, dumps[dump].until) && !r.cx.refusals.count;
    switch ((Dump)dump) {
    case DUMP_TREE: if (r.tree) tt_print_file(&r.cx, out, r.tree); break;
    case DUMP_RAW:
    case DUMP_IR: if (r.ir) ir_print(out, r.ir); break;
    case DUMP_ABI: if (r.ir) print_calls(&r.cx, out, r.ir); break;
    case DUMP_SYMBOLS: if (r.em) print_symbols(out, r.em->me); break;
    case DUMP_COUNT: break;
    }
    for (uint32_t i = 0; i < r.cx.refusals.count; i++) {
        const OneRefusal *f = &r.cx.refusals.items[i];
        one_text(out, "// %s, %s, %s at %u:%u: %s\n", one_stage_name(f->stage), one_why_name(f->why),
                 one_cap_name(f->cap), f->loc.line, f->loc.col, f->text ? f->text : "");
    }
    pipe_run_end(&r);
    return ok;
}

static bool run_text(PipeRun *r, const char *what, const char *text, const char **wrong) {
    if (r->cx.refusals.count) return false;
    if (!strcmp(what, "tt")) {
        r->tree = tt_parse(&r->cx, text, wrong);
        return r->tree && pipe_run_tree(r, PIPE_UNTIL_CODE);
    }
    r->cx.requests = rq_new(&r->cx);
    r->ir = ir_parse(&r->cx, text, wrong);
    return r->ir && pipe_run_ir(r, PIPE_UNTIL_CODE);
}

PipeResult pipe_from_text(const OneOptions *options, const char *what, const char *text, const char *out_path,
                          char *why, size_t why_size) {
    if (why && why_size) why[0] = '\0';
    if (strcmp(what, "tt") && strcmp(what, "ir")) {
        if (why && why_size) snprintf(why, why_size, "no text form is called %s", what);
        return PIPE_REFUSED;
    }
    const OneInput empty = {"text", "", 0};
    const char *wrong = NULL;
    OneModule *m = pipe_open(options, &empty, 1, &wrong);
    if (!m) {
        if (why && why_size) snprintf(why, why_size, "%s", wrong ? wrong : "the module could not be opened");
        return PIPE_REFUSED;
    }
    PipeRun r;
    pipe_run_begin(&r, pipe_module(m), 0);
    PipeResult result = PIPE_REFUSED;
    if (run_text(&r, what, text, &wrong)) result = pipe_run_write(&r, out_path);
    if (result == PIPE_REFUSED && wrong && why && why_size) snprintf(why, why_size, "%s", wrong);
    else if (result == PIPE_REFUSED) pipe_reasons(&r.cx.refusals, why, why_size);
    else if (result == PIPE_IO_ERROR && why && why_size) snprintf(why, why_size, "%s", r.io_why);
    pipe_run_end(&r);
    pipe_close(m);
    return result;
}
