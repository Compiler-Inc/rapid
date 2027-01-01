/*
 * test_places.c: lowers the trees of this folder and compares the order of accesses, calls and writes in each function
 * with the .trace file beside the tree.
 *
 *     test_places                      all fixtures, from the root of the repository
 *     test_places [--ir] <file.tt>     prints the trace, or the IR before the initialization pass
 *
 * Each function is verified before and after the initialization pass. The trees come from the stock compiler's own dump of
 * places.swift; the traces were compared with its raw SIL, and README.txt lists the differences that are meant.
 */
#include "check.h"
#include "lw_place.h"

#include <glob.h>
#include <stdlib.h>

static const char *const prelude_paths[] = {"tests/one/prelude.swift", "tests/one/P01/prelude.swift"};

static char *read_whole(Arena *arena, const char *path, size_t *size) {
    FILE *in = fopen(path, "rb");
    if (!in) return NULL;
    char *text = NULL;
    if (!fseek(in, 0, SEEK_END)) {
        const long length = ftell(in);
        rewind(in);
        text = one_alloc(arena, (size_t)length + 1);
        *size = fread(text, 1, (size_t)length, in);
    }
    fclose(in);
    return text;
}

/* ---- What other packages will bring. Weak: theirs win as soon as they are linked. ---- */

static bool stand_in_link(const OneCx *cx, const Dcl *d, SymLink *out) {
    const Dcl *module = d;
    while (module->parent) module = module->parent;
    out->defined_here = !strcmp(cx->options->module_name, one_printf(cx->arena, "%.*s", (int)module->name.len, module->name.ptr));
    out->linkage = out->defined_here ? IR_HIDDEN : IR_EXTERNAL;
    return true;
}

__attribute__((weak)) bool sym_link(OneCx *cx, TlFuncRef ref, SymLink *out) { return stand_in_link(cx, ref.decl, out); }
__attribute__((weak)) bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out) {
    (void)conf;
    return stand_in_link(cx, d, out);
}

/* ---- The trace ---- */

static const char *accessor_word(DclAcc acc) {
    switch (acc) {
    case DCL_GET: return "getter";
    case DCL_SET: return "setter";
    case DCL_MODIFY: return "modify";
    case DCL_READ: return "read";
    default: return "other";
    }
}

static void put_member(OneText *out, const Dcl *d) {
    one_text(out, " #%.*s.%.*s", (int)d->parent->name.len, d->parent->name.ptr, (int)d->name.len, d->name.ptr);
}

static void put_callee(OneText *out, const IrValue *callee) {
    const IrInst *def = callee->def;
    if (!def) { one_text(out, " a value"); return; }
    if (def->op == IR_FUNCTION_REF_OP) { one_text(out, " %s", def->at.func->symbol); return; }
    const Dcl *d = def->at.decl;
    if (!d) { one_text(out, " %s", ir_op_info[def->op].name); return; }
    const Dcl *of = d->kind == DCL_ACCESSOR ? d->parent : d;
    put_member(out, of);
    if (d->kind == DCL_ACCESSOR) one_text(out, "!%s", accessor_word(d->acc));
}

static bool put_step(OneText *out, const IrInst *i) {
    static const char *const kinds[] = {"init", "read", "modify", "deinit"};
    switch (i->op) {
    case IR_BEGIN_ACCESS_OP:
        one_text(out, "    access %s%s", kinds[i->at.number], i->at.flags & IR_F_DYNAMIC ? " dynamic" : "");
        return true;
    case IR_END_ACCESS_OP: one_text(out, "    end"); return true;
    case IR_GLOBAL_INIT_ADDR_OP: one_text(out, "    addressor of"); put_member(out, i->at.global->decl); return true;
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: one_text(out, "    call"); break;
    case IR_BEGIN_APPLY_OP: one_text(out, "    begin"); break;
    case IR_END_APPLY_OP: one_text(out, "    finish"); return true;
    case IR_ABORT_APPLY_OP: one_text(out, "    abort"); return true;
    case IR_PARTIAL_APPLY_OP: one_text(out, "    closure"); return true;
    case IR_ASSIGN_OP: one_text(out, "    assign"); return true;
    case IR_ASSIGN_OR_INIT_OP: one_text(out, "    assign or init"); return true;
    case IR_STORE_REF_OP: one_text(out, "    store ref"); return true;
    case IR_LOAD_REF_OP: one_text(out, "    load ref"); return true;
    case IR_HOP_TO_EXECUTOR_OP: one_text(out, "    hop"); return true;
    case IR_YIELD_OP: one_text(out, "    yield"); return true;
    case IR_UNWIND_OP: one_text(out, "    unwind"); return true;
    case IR_THROW_OP: one_text(out, "    throw"); return true;
    case IR_COPY_ADDR_OP:
        if (i->at.flags & IR_F_INIT) return false;
        one_text(out, "    assign");
        return true;
    default: return false;
    }
    put_callee(out, i->operands[0]);
    return true;
}

static void put_trace(OneText *out, const IrModule *m) {
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        if (!f->blocks.count) continue;
        one_text(out, "%s%s\n", f->symbol, f->refused ? " refused" : "");
        if (f->refused) continue;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            const IrBlock *block = f->blocks.items[b];
            const uint32_t before = out->count;
            if (b) one_text(out, "  block\n");
            const uint32_t empty = out->count;
            for (const IrInst *inst = block->first; inst; inst = inst->next) if (put_step(out, inst)) one_text(out, "\n");
            if (out->count == empty) { out->count = before; if (out->items) out->items[before] = 0; }
        }
    }
}

/* ---- One tree ---- */

static void put_refusals(const OneCx *cx, const char *path) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s:%u: %s: %s (%s)\n", path, r->loc.line, r->symbol ? r->symbol : "-", r->text, r->place);
    }
}

static bool add_library(OneCx *cx) {
    for (size_t i = 0; i < sizeof prelude_paths / sizeof *prelude_paths; i++) {
        size_t size = 0;
        const char *why = NULL, *text = read_whole(cx->module->arena, prelude_paths[i], &size);
        if (!text) continue;
        if (dcl_add_prelude(cx, text, size, &why)) return true;
        fprintf(stderr, "%s: %s\n", prelude_paths[i], why ? why : "cannot be read");
        return false;
    }
    return true;
}

/* The accessors that the driver of a file would ask for, once per property that the tree's types declare. */
static bool lower_implicit(IrModule *m) {
    DclList top, members;
    bool ok = dcl_top_level(m->cx, 0, &top);
    for (uint32_t i = 0; ok && i < top.count; i++) {
        const Dcl *type = top.items[i];
        if (type->kind != DCL_EXTENSION && (!dcl_is_type(type) || type->kind == DCL_PROTOCOL)) {
            if (type->kind == DCL_VAR) ok = lw_accessors(m, type) && ok;
            continue;
        }
        if (!dcl_members(m->cx, type, &members)) return false;
        for (uint32_t k = 0; k < members.count; k++) {
            const Dcl *d = members.items[k];
            if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) ok = lw_accessors(m, d) && ok;
        }
    }
    return ok;
}

static bool finish(IrModule *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->blocks.count && !f->refused) ok = ir_init_pass(m, f) && ir_verify_func(m, f) && ok;
    }
    return ok;
}

static bool lower(OneCx *cx, const char *path, bool as_ir, OneText *out) {
    size_t size = 0;
    const char *why = NULL, *text = read_whole(cx->arena, path, &size);
    TtFile *file = text && add_library(cx) ? tt_parse(cx, text, &why) : NULL;
    if (!file) { fprintf(stderr, "%s: %s\n", path, why ? why : "cannot be read"); return false; }
    if (!tt_verify_file(cx, file)) return false;
    IrModule *m = ir_module_new(cx);
    bool ok = true;
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const TtBody *body = file->bodies.items[i];
        if (body->refused) continue;
        const Dcl *d = body->decl;
        if (d->kind == DCL_INIT) ok = lw_init(m, body, d) && ok;
        else if (d->kind == DCL_ACCESSOR && d->acc == DCL_INIT_ACC) ok = lw_init_accessor(m, body) && ok;
        else ok = lw_body(m, body, (TlFuncRef){.decl = d}) && ok;
    }
    ok = lower_implicit(m) && ok;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->blocks.count && !f->refused) ok = ir_verify_func(m, f) && ok;
    }
    if (as_ir) ir_print(out, m);
    else put_trace(out, m);
    return finish(m) && ok;
}

static bool run(const char *path, bool as_ir, OneCx **cx, OneText *out) {
    *cx = one_test_cx("M");
    OneOptions *options = ONE_NEW((*cx)->module->arena, OneOptions);
    *options = *(*cx)->options;
    options->parse_as_library = true;
    (*cx)->options = (*cx)->module->options = options;
    *out = (OneText){.arena = (*cx)->arena};
    const bool ok = lower(*cx, path, as_ir, out) && !(*cx)->refusals.count;
    put_refusals(*cx, path);
    return ok;
}

static void check_fixture(const char *path) {
    OneCx *cx;
    OneText got;
    CHECK(run(path, false, &cx, &got));
    size_t size = 0;
    const char *want = read_whole(cx->arena, one_printf(cx->arena, "%.*s.trace", (int)(strlen(path) - 3), path), &size);
    CHECK_STR(got.items, want);
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    if (argc > 1) {
        const bool as_ir = !strcmp(argv[1], "--ir");
        OneCx *cx;
        OneText out;
        const bool ok = argc > (as_ir ? 2 : 1) && run(argv[as_ir ? 2 : 1], as_ir, &cx, &out);
        if (argc > (as_ir ? 2 : 1)) {
            if (out.items) fputs(out.items, stdout);
            one_test_cx_free(cx);
        }
        return !ok;
    }
    glob_t found;
    const bool has_fixtures = !glob("tests/one/P19/*.tt", 0, NULL, &found);
    CHECK(has_fixtures);                                     /* the test runs from the root of the repository */
    if (has_fixtures) {
        for (size_t i = 0; i < found.gl_pathc; i++) check_fixture(found.gl_pathv[i]);
        globfree(&found);
    }
    return check_done("places");
}
