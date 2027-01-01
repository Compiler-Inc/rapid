/*
 * Objects from the lowered thunks and version checks, for run/check.sh, which runs them against the stock compiler's.
 *
 *     test_object <object> <version>       thunks for functions that the library has from that version on, as in 27.0
 *
 * Without arguments: that all of them can be emitted. Emission cannot say yet that a symbol may be missing at run time, so
 * the library's functions are plain external ones here, and check.sh links the whole library weakly.
 */
#include "check.h"

static unsigned since_major = 99, since_minor;
#define LIBRARY_HAS_IT_FROM (since_major << 16 | since_minor << 8)
#include "standins.h"

#include "codegen_abi.h"
#include "em.h"
#include "sym_rt.h"

static const char checks[] =
    "decls {\n"
    "  func newer() -> Bool\n  func older() -> Bool\n  func always() -> Bool\n  func never() -> Bool\n"
    "  func future() -> Bool\n  func past() -> Bool\n  func call(_ n: Int) -> Int\n"
    "}\n"
    "body @\"M.newer()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.1.2\")) }\n"
    "body @\"M.older()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.1.0\" negated)) }\n"
    "body @\"M.always()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"26.0.0\")) }\n"
    "body @\"M.never()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"18.4.0\" negated)) }\n"
    "body @\"M.future()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.3.1\")) }\n"
    "body @\"M.past()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"99.0.0\" negated)) }\n"
    "body @\"M.call(_:)\"#\"(Swift.Int) -> Swift.Int\" {\n"
    "  (return (call ty=\"Swift.Int\" ref=@\"Lib.plain(_:)\"#\"(Swift.Int) -> Swift.Int\" func=\"(Swift.Int) -> Swift.Int\"\n"
    "    (var ty=\"Swift.Int\" ref=@\"n\")))\n}\n";

/* `type` and member; those with a stock half in run/Lib.swift. Box.with needs metadata of Box<T>, which cannot be emitted yet. */
static const char *const functions[][2] = {
    {"", "plain(_:)"}, {"", "nothing()"}, {"", "same(_:_:)"}, {"", "pair(_:)"}, {"", "throwing(_:)"},
    {"Box", "init(late:)"}, {"Point", "move(_:)"}, {"Point", "make()"}, {"Thing", "me()"},
};

static bool emit(OneCx *cx, EmModule *em, IrModule *m, const char *symbol) {
    IrFunc *f = symbol ? ir_find_func(m, symbol) : NULL;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (m->funcs.items[i]->linkage == IR_EXTERNAL_WEAK) m->funcs.items[i]->linkage = IR_EXTERNAL;
    }
    const bool ok = f && ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f) && em_function(em, f);
    if (!CHECK(ok)) fprintf(stderr, "    %s\n", symbol ? symbol : "no symbol");
    arena_reset(cx->scratch);
    return ok;
}

static bool emit_thunk(OneCx *cx, EmModule *em, IrModule *m, const Dcl *func) {
    const char *symbol = func ? sym_back_deploy(cx, func) : NULL;
    return CHECK(symbol && lw_back_deploy_thunk(m, func, symbol, one_no_loc())) && emit(cx, em, m, symbol);
}

static bool emit_all(OneCx *cx, EmModule *em, IrModule *m) {
    const char *why = NULL;
    const TtFile *file = tt_parse(cx, checks, &why);
    if (!CHECK(file != NULL)) { fprintf(stderr, "    %s\n", why ? why : "no reason"); return false; }
    bool ok = true;
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const TlFuncRef ref = {.decl = file->bodies.items[i]->decl};
        ok = CHECK(lw_body(m, file->bodies.items[i], ref)) && emit(cx, em, m, sym_func(cx, ref)) && ok;
    }
    for (size_t i = 0; i < sizeof functions / sizeof *functions; i++) {
        ok = emit_thunk(cx, em, m, dcl_find(cx, "Lib", functions[i][0], functions[i][1], NULL)) && ok;
    }
    const Dcl *twice = dcl_find(cx, "Lib", "Point", "twice", NULL);
    return emit_thunk(cx, em, m, twice ? dcl_accessor(cx, twice, DCL_GET) : NULL) && ok;
}

int main(int argc, char **argv) {
    if (!can_run() || stub_is_open((void (*)(void))sym_rt_type)) {
        puts("SKIP object: waits for sym_link, sym_rt_type and the lists of dcl.h");
        return 0;
    }
    if (argc > 2 && sscanf(argv[2], "%u.%u", &since_major, &since_minor) != 2) return 2;
    OneCx *cx = one_test_cx("M");
    const char *why = NULL, *library = read_whole(cx->module->arena, "tests/one/P43/library.swift");
    if (!CHECK(dcl_add_prelude(cx, library, strlen(library), &why))) return check_done("object");
    CgModule *cg = calloc(1, sizeof *cg);
    if (!CHECK(cg != NULL)) return check_done("object");
    cg_mod_init(cg, "M");
    IrModule *m = ir_module_new(cx);
    EmModule *em = em_module_new(cx, m, cg);
    const bool ok = CHECK(em != NULL) && emit_all(cx, em, m) && CHECK(em_finish(em));
    if (!one_clean_since(cx, 0)) say_refusals(cx, 0);
    if (ok && argc > 2) CHECK(me_write_obj_plat(em->me, argv[1], cx->options->platform, cx->options->min_os, cx->options->sdk_version));
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return check_done("object");
}
