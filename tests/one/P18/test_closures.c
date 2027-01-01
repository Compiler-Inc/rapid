/*
 * test_closures.c: lowers the fixtures of this folder, asks for the thunks that tables and method values need, verifies all
 * of it, and compares the names of closures and thunks with those of the stock compiler (<fixture>.names, by names.sh).
 *     test_closures                all fixtures, from the root of the repository
 *     test_closures <fixture>      one of them, and prints the functions
 */
#include "lw.h"
#include "rq.h"

#include <stdio.h>
#include <stdlib.h>

#define FOLDER "tests/one/P18/"

/* What waits for another package. `differs`: why some names are not right yet. `waits`: the reason that everything refused in
 * the file gives. Neither is an error once it is over. `refuses`: functions that must be refused, for `why`. `checks`: how often
 * all functions ask whether a closure escaped. */
typedef struct Fixture {
    const char *name;
    bool method_values;
    const char *differs, *waits, *why;
    uint32_t refuses, checks;
} Fixture;
static const Fixture fixtures[] = {
    {.name = "captures"},
    {.name = "local"},
    {.name = "convert"},
    {.name = "convert_generic", .waits = "a value does not fit the parameters or results"},
    {.name = "convert_tuple"},
    {.name = "convert_tuple_refused", .refuses = 6, .why = "makes one value of a tuple among others"},
    {.name = "void_generic"},
    {.name = "escapable", .checks = 12},
    {.name = "defer_closures", .waits = "two closures have the same symbol"},
    {.name = "convert_async", .differs = "sym_put_lowered does not write the letters of nonisolated(nonsending)"},
    {.name = "isolated", .differs = "a closure on an actor of its own is @Sendable in stock's name"},
    {.name = "witness"},
    {.name = "witness_more"},
    {.name = "witness_operator", .waits = "which member satisfies it is not known"},
    {.name = "witness_actor"},
    {.name = "override"},
    {.name = "override_wider", .differs = "tl_sig_of gives the table of an override the optional parameters of the override"},
    {.name = "inits"},
    {.name = "method_value", .method_values = true,
     .differs = "the stock compiler writes closures around methods instead of these thunks"},
};

typedef ONE_VEC(const char *) Names;

static char *read_whole(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    ONE_VEC(char) bytes = {0};
    for (int c; (c = getc(f)) != EOF;) *ONE_PUSH(arena, &bytes) = (char)c;
    fclose(f);
    *size = bytes.count;
    *ONE_PUSH(arena, &bytes) = '\0';
    return bytes.items;
}

/* ---- What the writers of tables ask for ---- */

static bool ask_witnesses(OneCx *cx, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t conf_count, count;
    if (!dcl_conformances(cx, type, &confs, &conf_count)) return false;
    for (uint32_t i = 0; i < conf_count; i++) {
        const DclReq *reqs;
        if (dcl_module_of(confs[i]->proto) != dcl_this_module(cx)) continue;
        if (!dcl_requirements(cx, confs[i]->proto, &reqs, &count)) return false;
        for (uint32_t k = 0; k < count; k++) {
            if (reqs[k].kind == DCL_REQ_FUNC && !rq_witness_thunk(cx, confs[i], reqs[k].decl, type->loc)) return false;
        }
    }
    return true;
}

static bool ask_overrides(OneCx *cx, const Dcl *type) {
    const DclSlot *slots;
    uint32_t count;
    if (type->kind != DCL_CLASS) return true;
    if (!dcl_vtable(cx, type, &slots, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (slots[i].new_slot || slots[i].removed || dcl_nominal(cx, slots[i].func) != type) continue;
        TlFuncRef own = {.decl = slots[i].func}, table = {.decl = slots[i].func, .base = slots[i].base, .entry = TL_ENTRY_VTABLE_THUNK};
        if (slots[i].func->kind == DCL_DEINIT) continue;
        if (slots[i].func->kind == DCL_INIT) own.entry = slots[i].allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
        const IrSig *a = tl_sig_of(cx, own), *b = tl_sig_of(cx, table);
        if (!a || !b) return false;
        if (!tl_same_abi(cx, a, b) && !rq_vtable_thunk(cx, slots[i].func, slots[i].base, type->loc)) return false;
    }
    return true;
}

static bool ask_method_values(OneCx *cx, const Dcl *type) {
    DclList members;
    if (!dcl_members(cx, type, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->kind != DCL_FUNC || (d->flags & DCL_F_MUTATING)) continue;
        if (!rq_curry_thunk(cx, d, d->loc)) return false;
    }
    return true;
}

static bool ask(OneCx *cx, const Fixture *x) {
    DclList top;
    bool ok = dcl_top_level(cx, cx->file, &top);
    for (uint32_t i = 0; ok && i < top.count; i++) {
        const Dcl *d = top.items[i];
        if (x->method_values && (dcl_is_type(d) || d->kind == DCL_PROTOCOL)) ok = ask_method_values(cx, d);
        else if (dcl_is_type(d)) ok = ask_witnesses(cx, d) && ask_overrides(cx, d);
    }
    return ok;
}

/* ---- One fixture ---- */

static IrModule *lower(OneCx *cx, const Fixture *x) {
    const char *why = "it cannot be read";
    size_t size = 0;
    const char *library = read_whole(cx->module->arena, FOLDER "prelude.swift", &size);
    TtFile *file = NULL;
    if (library && dcl_add_prelude(cx, library, size, &why)) {
        const char *text = read_whole(cx->arena, one_printf(cx->arena, FOLDER "%s.tt", x->name), &size);
        file = text ? tt_parse(cx, text, &why) : NULL;
    }
    if (!file) { fprintf(stderr, "%s: %s\n", x->name, why ? why : "it cannot be read"); return NULL; }
    IrModule *m = tt_verify_file(cx, file) ? ir_module_new(cx) : NULL;
    if (!m) return NULL;
    bool ok = lw_file(m, file);
    ok = ask(cx, x) && ok;
    ok = rq_run_ir(m) && ok && ir_verify(m);
    for (uint32_t i = 0; ok && i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->blocks.count && f->stage == IR_RAW) ok = ir_init_pass(m, f);
    }
    if (ok) ir_verify(m);
    return m;
}

static int by_text(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Names of closures and thunks: whatever has a body and no body in the tree. */
static bool is_made(const IrFunc *f) { return f->blocks.count && (f->is_thunk || f->linkage == IR_PRIVATE); }

static bool same_names(OneCx *cx, const IrModule *m, const Fixture *x) {
    size_t size = 0;
    char *text = read_whole(cx->arena, one_printf(cx->arena, FOLDER "%s.names", x->name), &size);
    Names ours = {0}, stock = {0};
    if (!text) { printf("%s: no names of the stock compiler\n", x->name); return false; }
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) if (*line != '#') *ONE_PUSH(cx->arena, &stock) = line;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (is_made(m->funcs.items[i])) *ONE_PUSH(cx->arena, &ours) = m->funcs.items[i]->symbol;
    }
    if (ours.count) qsort(ours.items, ours.count, sizeof *ours.items, by_text);
    if (stock.count) qsort(stock.items, stock.count, sizeof *stock.items, by_text);
    uint32_t i = 0, k = 0, equal = 0;
    while (i < ours.count || k < stock.count) {
        const int c = i == ours.count ? 1 : k == stock.count ? -1 : strcmp(ours.items[i], stock.items[k]);
        if (!x->differs && c) printf("%s: only %s has %s\n", x->name, c < 0 ? "ours" : "stock", c < 0 ? ours.items[i] : stock.items[k]);
        equal += !c;
        i += c <= 0;
        k += c >= 0;
    }
    const bool same = equal == ours.count && equal == stock.count;
    const char *note = !x->differs ? "" : same ? "; all of them, `differs` can go" : x->differs;
    printf("%s: %u functions, %u names equal%s%s\n", x->name, m->funcs.count, equal, x->differs && !same ? "; " : "", note);
    return same || x->differs;
}

/* Refused for the known reason and for no other. */
static bool waits(const OneCx *cx, const Fixture *x) {
    bool so = x->waits && cx->refusals.count;
    for (uint32_t i = 0; so && i < cx->refusals.count; i++) so = strstr(cx->refusals.items[i].text, x->waits) != NULL;
    if (so) printf("%s: waits: %s\n", x->name, x->waits);
    return so;
}

static bool refuses(const OneCx *cx, const Fixture *x) {
    bool so = cx->refusals.count == x->refuses;
    for (uint32_t i = 0; so && i < cx->refusals.count; i++) so = strstr(cx->refusals.items[i].text, x->why) != NULL;
    if (so) printf("%s: %u refused as they have to be\n", x->name, x->refuses);
    return so;
}

static bool enough_checks(const IrModule *m, const Fixture *x) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const IrFunc *f = m->funcs.items[i];
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *k = f->blocks.items[b]->first; k; k = k->next) n += k->op == IR_DESTROY_NOT_ESCAPED_OP;
        }
    }
    if (n != x->checks) printf("%s: %u checks for escaped closures, not %u\n", x->name, n, x->checks);
    return n == x->checks;
}

static bool run(const Fixture *x, bool print) {
    OneCx *cx = one_test_cx("M");
    IrModule *m = lower(cx, x);
    if (m && print) {
        OneText out = {.arena = cx->arena};
        ir_print(&out, m);
        if (out.items) fputs(out.items, stdout);
    }
    const bool waiting = x->refuses ? refuses(cx, x) : waits(cx, x);
    for (uint32_t i = 0; !waiting && i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        printf("%s: %s, %s, %s: %s [%s] in %s\n", x->name, one_stage_name(r->stage), one_why_name(r->why), one_cap_name(r->cap),
               r->text, r->place ? r->place : "", r->symbol ? r->symbol : "?");
    }
    const bool ok = waiting || (m && !x->refuses && !cx->refusals.count && same_names(cx, m, x) && (!x->checks || enough_checks(m, x)));
    one_test_cx_free(cx);
    return ok;
}

int main(int argc, char **argv) {
    bool ok = true, any = false;
    for (size_t i = 0; i < sizeof fixtures / sizeof *fixtures; i++) {
        if (argc > 1 && strcmp(argv[1], fixtures[i].name) != 0) continue;
        any = true;
        ok = run(&fixtures[i], argc > 1) && ok;
    }
    return ok && any ? 0 : 1;
}
