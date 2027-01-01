/*
 * lw_available.c: `#available` and `#unavailable`.
 *
 * Members marked unavailable need nothing here: the stock compiler lowers them like any other, slots included.
 */
#include "lw.h"

/* Proposed for lw.h, dcl.h and sym.h; declared here until they are there. */
IrValue *lw_os_at_least(LwFn *f, uint32_t version);
uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func);
const char *sym_back_deploy_copy(OneCx *cx, const Dcl *func);

/* `@backDeployed(before: iOS 18.4)`: the version from which the library has the symbol, for an accessor that of its property;
 * and the symbol of the copied body. Until dcl_*.c and sym_*.c have them: not known, so that every call of such a function
 * is refused. */
__attribute__((weak)) uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func) { (void)cx; (void)func; return 0; }
__attribute__((weak)) const char *sym_back_deploy_copy(OneCx *cx, const Dcl *func) { (void)cx; (void)func; return NULL; }

/* Asks whether the system that runs us has at least this version: a Builtin.Int1. NULL after a refusal. */
IrValue *lw_os_at_least(LwFn *f, uint32_t version) {
    const uint32_t parts[3] = {version >> 16, version >> 8 & 255u, version & 255u};
    const Dcl *question = dcl_known(f->cx, DCL_K_IS_OS_AT_LEAST);
    if (!question) {
        lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_AVAILABILITY, f->b.loc, "the library's version check is not there");
        return NULL;
    }
    const Ty *word = ty_builtin(f->cx, "Word");
    LwVal args[3], answer;
    for (uint32_t i = 0; i < 3; i++) args[i] = lw_plain(irb_int(&f->b, word, parts[i]));
    return lw_call_decl(f, question, NULL, args, 3, lw_want(LW_ANY), &answer) ? answer.v : NULL;
}

/* No question if every system that this file is made for has the version. That holds for version 0 too, which stands for a
 * text that leaves our platform to the `*`. */
bool lw_expr_available(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    const uint32_t version = e->as.available.version;
    const bool negated = e->as.available.negated;
    const Ty *bit = ty_builtin(f->cx, "Int1");
    IrValue *holds;
    if (version <= f->cx->options->min_os) {
        holds = irb_int(&f->b, bit, negated ? 0 : -1);
    } else {
        holds = lw_os_at_least(f, version);
        if (!holds) return false;
        if (negated) {
            IrValue *const both[2] = {holds, irb_int(&f->b, bit, -1)};
            holds = irb_builtin(&f->b, "xor_Int1", NULL, bit, both, 2);
        }
    }
    *out = lw_plain(irb_struct(&f->b, lw_type(f, e->ty), &holds, 1));
    return true;
}
