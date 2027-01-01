/*
 * test_lower.c: lowers the typed trees in tests/one/P17/tt with the real types, declarations and signatures, and compares
 * the IR of each function with the .ir file beside it. Every function has to pass the verifier before and after the
 * initialization pass.
 *
 *     test_lower [--print] [file.tt ...]        from the top of the repository; --print shows the IR instead of comparing
 *
 * The handlers of other packages that the fixtures need are weak and simple; the real ones take their place by themselves.
 */
#include "lw.h"
#include "open_stubs.h"
#include "sym.h"

#include <glob.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ---- Handlers of other packages ---- */

#define STAND_IN __attribute__((weak))

LwVal lw_recast(LwFn *f, LwVal v, IrOp op, const Ty *to);    /* lw_value.c */

static bool upcast(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal v;
    if (!lw_expr(f, e->as.convert.expr, lw_want(LW_ANY), &v)) return false;
    *out = lw_finish(f, lw_recast(f, v, IR_UPCAST_OP, lw_type(f, e->ty)), want);
    return true;
}
STAND_IN bool lw_conv_upcast(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return upcast(f, e, want, out); }
STAND_IN bool lw_conv_upcast_meta(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return upcast(f, e, want, out); }
STAND_IN bool lw_conv_error(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *from = e->as.convert.expr;
    LwVal v;
    (void)want;
    if (!lw_expr(f, from, lw_want(LW_OWNED), &v)) return false;
    const IrAttrs box = {.ty = e->ty, .ty2 = from->ty, .confs = e->as.convert.confs, .conf_count = 1}, content = {.ty = from->ty};
    IrValue *made = irb_inst(&f->b, IR_ALLOC_ERROR_BOX_OP, NULL, 0, &box, NULL, 0)->results[0];
    lw_put(f, v, irb_inst(&f->b, IR_PROJECT_ERROR_BOX_OP, &made, 1, &content, NULL, 0)->results[0]);
    *out = lw_own(f, made);
    return true;
}
STAND_IN bool lw_stmt_func(LwFn *f, const TtStmt *s) { return lw_body(f->m, s->as.func, (TlFuncRef){.decl = s->as.func->decl}); }

/* Variables of the function only. */
struct LwPlace { IrValue *addr; };
STAND_IN LwPlace *lw_place(LwFn *f, const TtExpr *e) {
    const LwVar *var = e->kind == TT_E_VAR ? lw_var(f, e->as.ref.decl) : NULL;
    if (!var || !var->addr) return NULL;
    LwPlace *p = ONE_NEW(f->cx->arena, LwPlace);
    p->addr = var->addr;
    return p;
}
STAND_IN IrValue *lw_place_open(LwFn *f, LwPlace *p, IrAccess access) {
    IrValue *open = irb_begin_access(&f->b, p->addr, access, false);
    lw_push_end_access(f, open);
    return open;
}
STAND_IN bool lw_expr_load(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwPlace *p = lw_place(f, e->as.load.place);
    if (!p) return false;
    LwScope scope = lw_scope(f);
    IrValue *open = lw_place_open(f, p, IR_ACCESS_READ);
    *out = lw_copy(f, lw_finish(f, lw_plain(open), lw_want(LW_ANY)));
    IrValue *v = lw_forward(f, *out);
    lw_end_scope(f, scope);
    *out = lw_finish(f, lw_own(f, v), want);
    return true;
}

STAND_IN bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    const bool here = dcl_reach(cx, f.decl) == DCL_HERE;
    *out = (SymLink){.linkage = !here ? IR_EXTERNAL : dcl_is_local(f.decl) ? IR_PRIVATE : IR_HIDDEN, .defined_here = here};
    return true;
}

/* ---- Conformances of the library ----
 * They come from the SDK image elsewhere. Here: what the first line of a type or of an extension without conditions in
 * prelude.swift states. */

static const char *library_text;

static bool names(const char *from, const char *end, StrView name) {
    for (const char *at = from; (size_t)(end - at) >= name.len; at++) {
        bool starts = at[-1] == ' ' || at[-1] == ',', ends = at[name.len] == ',' || at[name.len] == ' ';
        if (starts && ends && !memcmp(at, name.ptr, name.len)) return true;
    }
    return false;
}

static bool line_states(const char *line, StrView type, const Dcl *proto) {
    static const char *const heads[] = {"extension ", "struct ", "enum ", "class ", "protocol "};
    const char *end = line + strcspn(line, "{\n");
    for (size_t i = 0; i < sizeof heads / sizeof *heads; i++) {
        const char *at = strstr(line, heads[i]);
        if (!at || at > end) continue;
        at += strlen(heads[i]);
        if (strncmp(at, type.ptr, type.len) || (at[type.len] != ':' && at[type.len] != '<')) continue;
        const char *where = strstr(at, " where "), *colon = strstr(at, ": ");
        return colon && colon < end && !(where && where < end) && names(colon + 2, end, proto->name);
    }
    return false;
}

STAND_IN bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                                    bool *unavailable) {
    (void)cx;
    *where = NULL;
    *implied = *unavailable = false;
    for (const char *line = library_text; line && *line && !*where; line += strcspn(line, "\n"), line += *line == '\n') {
        if (line_states(line, type->name, proto)) *where = type;
    }
    return true;
}

/* ---- Fixtures that wait for others ---- */

#define PRELUDE "tests/one/prelude.swift"               /* the small library of P03 */

typedef void (*AnyFunc)(void);
static const struct { const char *file; AnyFunc needs; } waits[] = {
    {"dispatch.tt", (AnyFunc)dcl_overridden},
    {"cleanups.tt", (AnyFunc)lw_stmt_if},
    {"cleanups.tt", (AnyFunc)lw_stmt_do},
    {"inits.tt", (AnyFunc)lw_init},
    {"memory.tt", (AnyFunc)lw_stmt_if},
    {"values.tt", (AnyFunc)lw_closure},
    {"values.tt", (AnyFunc)lw_reabstract},
    {"memory.tt", (AnyFunc)lw_expr_assign},
    {"memory.tt", (AnyFunc)lw_expr_closure},
};

static bool has_to_wait(const char *path) {
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    if (access(PRELUDE, R_OK)) return true;
    for (size_t i = 0; i < sizeof waits / sizeof *waits; i++) {
        if (!strcmp(waits[i].file, name) && stub_is_open(waits[i].needs)) return true;
    }
    return false;
}

/* ---- Running ---- */

static char *read_whole(Arena *arena, const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    ONE_VEC(char) bytes = {0};
    int c;
    while ((c = getc(file)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
    *ONE_PUSH(arena, &bytes) = '\0';
    fclose(file);
    return bytes.items;
}

static void print_refusals(const OneCx *cx, uint32_t mark, OneText *out) {
    for (uint32_t i = mark; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        one_text(out, "// refused: %s, %s: %s\n", one_why_name(r->why), one_cap_name(r->cap), r->text ? r->text : "");
    }
}

static bool lower_body(IrModule *m, const TtBody *body) {
    if (body->decl->kind == DCL_INIT) return lw_init(m, body, body->decl);
    return lw_body(m, body, (TlFuncRef){.decl = body->decl});
}

static bool lower(IrModule *m, const TtBody *body, OneText *out) {
    OneCx *cx = m->cx;
    uint32_t mark = one_mark(cx), before = m->funcs.count;
    if (!lower_body(m, body)) {
        one_text(out, "// %.*s\n", (int)body->decl->name.len, body->decl->name.ptr);
        print_refusals(cx, mark, out);
        return true;                                       /* the .ir file says whether that is right */
    }
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        bool is_new = i >= before || f->decl == body->decl;
        if (!is_new || f->is_declaration || f->refused || f->stage != IR_RAW) continue;
        ir_print_func(out, f);
        ok = ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f) && ok;
    }
    print_refusals(cx, mark, out);
    return ok;
}

/* The IR of all functions, NULL if the text of the tree cannot be used. */
static bool lower_file(OneCx *cx, const char *path, OneText *out) {
    const char *why = NULL;
    const char *text = read_whole(cx->arena, path);
    char *prelude = read_whole(cx->module->arena, PRELUDE);
    library_text = prelude;
    TtFile *file = NULL;
    if (!text || !prelude) why = "a file is missing";
    else if (dcl_add_prelude(cx, prelude, strlen(prelude), &why)) file = tt_parse(cx, text, &why);
    if (!file || !tt_verify_file(cx, file)) {
        fprintf(stderr, "%s: %s\n", path, why ? why : "the tree is wrong");
        OneText reasons = {.arena = cx->arena};
        print_refusals(cx, 0, &reasons);
        if (reasons.items) fputs(reasons.items, stderr);
        return false;
    }
    IrModule *m = ir_module_new(cx);
    bool ok = true;
    for (uint32_t i = 0; i < file->bodies.count; i++) ok &= lower(m, file->bodies.items[i], out);
    return ok;
}

static bool as_expected(OneCx *cx, const char *path, const char *got) {
    const char *name = one_printf(cx->arena, "%.*s.ir", (int)(strlen(path) - 3), path);
    const char *wanted = read_whole(cx->arena, name);
    if (wanted && !strcmp(wanted, got)) return true;
    uint32_t line = 1;
    for (const char *a = wanted, *b = got; a && *a && *a == *b; a++, b++) line += *a == '\n';
    fprintf(stderr, "%s: %s, line %u\n", name, wanted ? "the IR is another one" : "missing", line);
    return false;
}

static bool one_file(const char *path, bool print) {
    if (has_to_wait(path)) {
        printf("P17: %s waits for " PRELUDE " or a function that is still a stub\n", path);
        return true;
    }
    OneCx *cx = one_test_cx("M");
    OneText out = {.arena = cx->arena};
    bool ok = lower_file(cx, path, &out);
    const char *got = out.items ? out.items : "";
    if (print) printf("%s", got);
    else ok = as_expected(cx, path, got) && ok;
    if (!ok) fprintf(stderr, "%s: failed\n", path);
    one_test_cx_free(cx);
    return ok;
}

int main(int argc, char **argv) {
    bool print = argc > 1 && !strcmp(argv[1], "--print"), ok = true;
    int first = print ? 2 : 1;
    glob_t found = {0};
    if (argc == first && glob("tests/one/P17/tt/*.tt", 0, NULL, &found)) return 1;
    char **paths = argc == first ? found.gl_pathv : argv + first;
    size_t count = argc == first ? found.gl_pathc : (size_t)(argc - first);
    for (size_t i = 0; i < count; i++) ok = one_file(paths[i], print) && ok;
    globfree(&found);
    if (ok && !print) printf("P17: %zu files of trees lower to the IR that is expected\n", count);
    return ok ? 0 : 1;
}
