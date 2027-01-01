/*
 * test_library.c: lowers the typed trees in tests/one/P26/tt with the real types, places and signatures, then everything
 * that they ask for, and compares the IR with the .ir file beside each. Every function passes the verifier before and
 * after the initialization pass.
 *
 *     test_library [--print] [file.tt ...]      from the top of the repository; --print shows the IR
 *     test_library --big <functions> <depth>    time for that many bodies, each with a chain of Builtin calls so deep
 *
 * Only the checker and the tree builder are replaced: the body of a library function is the one that the .tt file has
 * for it. The library is prelude.swift with library.swift behind it.
 */
#include "lw.h"
#include "open_stubs.h"
#include "tq.h"

#include <glob.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const TtFile *trees;

const TqApi *tq_check_body(OneCx *cx, const Dcl *func) {
    static const TqApi api;
    for (uint32_t i = 0; trees && i < trees->bodies.count; i++) {
        if (trees->bodies.items[i]->decl == func) return &api;
    }
    one_refuse(cx, ONE_CHECK, ONE_WHY_TODO, ONE_CAP_BASE, one_no_loc(), "the test has no tree for it");
    return NULL;
}

TtBody *tt_build_body(OneCx *cx, const TqApi *tq, const Dcl *func) {
    (void)cx; (void)tq;
    for (uint32_t i = 0; i < trees->bodies.count; i++) {
        if (trees->bodies.items[i]->decl == func) return trees->bodies.items[i];
    }
    return NULL;
}

/* Until the real rules are on this branch: only bodies for clients are shared, and only these are made here. */
__attribute__((weak)) bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    const DclReach reach = dcl_reach(cx, f.decl);
    const bool here = reach == DCL_HERE || reach == DCL_CLIENT;
    *out = (SymLink){.linkage = reach == DCL_HERE ? IR_HIDDEN : here ? IR_SHARED : IR_EXTERNAL, .defined_here = here};
    return true;
}

/* ---- Files ---- */

static char *read_behind(Arena *arena, const char *path, const char *more) {
    ONE_VEC(char) bytes = {0};
    for (int k = 0; k < 2; k++) {
        const char *name = k ? more : path;
        FILE *file = name ? fopen(name, "rb") : NULL;
        if (name && !file) { perror(name); return NULL; }
        int c;
        while (file && (c = getc(file)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
        if (file) fclose(file);
    }
    *ONE_PUSH(arena, &bytes) = '\0';
    return bytes.items;
}

static bool add_library(OneCx *cx) {
    const char *why = NULL;
    char *text = read_behind(cx->module->arena, "tests/one/prelude.swift", "tests/one/P26/library.swift");
    if (text && dcl_add_prelude(cx, text, strlen(text), &why)) return true;
    fprintf(stderr, "the library: %s\n", why ? why : "a file is missing");
    return false;
}

static void print_refusals(const OneCx *cx, OneText *out) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        one_text(out, "// refused: %s, %s: %s\n", one_why_name(r->why), one_cap_name(r->cap), r->text ? r->text : "");
    }
}

/* ---- Lowering ---- */

static bool is_ours(OneCx *cx, const TtBody *body) { return dcl_reach(cx, body->decl) == DCL_HERE; }

static bool finish(IrModule *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration || f->refused) continue;
        if (ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f)) continue;
        fprintf(stderr, "wrong IR: %s\n", f->symbol ? f->symbol : "?");
        ok = false;
    }
    return ok;
}

/* False if the text is unusable or IR was made that is wrong. Refusals are part of the result. */
static bool lower_text(OneCx *cx, const char *path, const char *text, OneText *out) {
    const char *why = "a file is missing";
    TtFile *file = text && add_library(cx) ? tt_parse(cx, text, &why) : NULL;
    if (!file || !tt_verify_file(cx, file)) {
        OneText reasons = {.arena = cx->arena};
        print_refusals(cx, &reasons);
        fprintf(stderr, "%s: %s\n%s", path, file ? "the tree is wrong" : why, reasons.items ? reasons.items : "");
        return false;
    }
    trees = file;
    IrModule *m = ir_module_new(cx);
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const TtBody *body = file->bodies.items[i];
        if (is_ours(cx, body)) lw_body(m, body, (TlFuncRef){.decl = body->decl});
    }
    rq_run_ir(m);
    bool ok = finish(m);
    for (uint32_t i = 0; out && i < m->funcs.count; i++) {
        if (!m->funcs.items[i]->is_declaration && !m->funcs.items[i]->refused) ir_print_func(out, m->funcs.items[i]);
    }
    if (out) print_refusals(cx, out);
    trees = NULL;
    return ok;
}

static bool as_expected(OneCx *cx, const char *path, const char *got) {
    const char *name = one_printf(cx->arena, "%.*s.ir", (int)(strlen(path) - 3), path);
    const char *wanted = read_behind(cx->arena, name, NULL);
    if (wanted && !strcmp(wanted, got)) return true;
    uint32_t line = 1;
    for (const char *a = wanted, *b = got; a && *a && *a == *b; a++, b++) line += *a == '\n';
    fprintf(stderr, "%s: %s, line %u\n", name, wanted ? "the IR is another one" : "missing", line);
    return false;
}

static bool one_file(const char *path, bool print) {
    OneCx *cx = one_test_cx("M");
    OneText out = {.arena = cx->arena};
    bool ok = lower_text(cx, path, read_behind(cx->arena, path, NULL), &out);
    const char *got = out.items ? out.items : "";
    if (print) fputs(got, stdout);
    else ok = as_expected(cx, path, got) && ok;
    if (!ok) fprintf(stderr, "%s: failed\n", path);
    one_test_cx_free(cx);
    return ok;
}

/* ---- Size ---- */

static bool big(unsigned functions, unsigned depth) {
    OneCx *cx = one_test_cx("M");
    OneText text = {.arena = cx->arena};
#define RAW "Builtin.RawPointer"
    one_text(&text, "decls {\n");
    for (unsigned i = 0; i < functions; i++) one_text(&text, "func f%u(_ p: " RAW ", _ n: Builtin.Word) -> " RAW "\n", i);
    one_text(&text, "}\n");
    for (unsigned i = 0; i < functions; i++) {
        one_text(&text, "body @\"M.f%u(_:_:)\"#\"(" RAW ", Builtin.Word) -> " RAW "\" { (return ", i);
        for (unsigned k = 0; k < depth; k++) one_text(&text, "(builtin ty=\"" RAW "\" name=\"gep_Word\" subs=\"<Swift.Int>\" ");
        one_text(&text, "(var ty=\"" RAW "\" ref=@\"p\")");
        for (unsigned k = 0; k < depth; k++) one_text(&text, " (var ty=\"Builtin.Word\" ref=@\"n\"))");
        one_text(&text, ") }\n");
    }
    *ONE_PUSH(cx->arena, &text) = '\0';
    const char *why = NULL;
    TtFile *file = add_library(cx) ? tt_parse(cx, text.items, &why) : NULL;
    if (!file) { fprintf(stderr, "%s\n", why ? why : "no library"); return false; }
    IrModule *m = ir_module_new(cx);
    const clock_t start = clock();
    bool ok = true;
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        ok = lw_body(m, file->bodies.items[i], (TlFuncRef){.decl = file->bodies.items[i]->decl}) && ok;
    }
    const double ms = (double)(clock() - start) * 1000.0 / CLOCKS_PER_SEC;
    printf("%u functions, %u calls deep: %.1f ms, %.0f ns a call\n", functions, depth, ms, ms * 1e6 / functions / depth);
    one_test_cx_free(cx);
    return ok;
}

int main(int argc, char **argv) {
    unsigned functions, depth;
    if (argc == 4 && !strcmp(argv[1], "--big") && sscanf(argv[2], "%u", &functions) == 1 &&
        sscanf(argv[3], "%u", &depth) == 1 && functions && depth) return big(functions, depth) ? 0 : 1;
    bool print = argc > 1 && !strcmp(argv[1], "--print"), ok = true;
    const int first = print ? 2 : 1;
    glob_t found = {0};
    if (argc == first && glob("tests/one/P26/tt/*.tt", 0, NULL, &found)) return 1;
    char **paths = argc == first ? found.gl_pathv : argv + first;
    const size_t count = argc == first ? found.gl_pathc : (size_t)(argc - first);
    for (size_t i = 0; i < count; i++) ok = one_file(paths[i], print) && ok;
    globfree(&found);
    if (ok && !print) printf("P26: %zu files of trees lower to the IR that is expected\n", count);
    return ok ? 0 : 1;
}
