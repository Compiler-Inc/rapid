/*
 * lw_regex.c: regex literals. The pattern stays text, with its slashes; the library parses it when it runs.
 */
#include "lw.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); this line goes when it is there. */
bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out);

/* The version of the syntax that this compiler writes. */
static const char syntax_version[] = "1";

static bool refuse(LwFn *f, OneWhy why, const char *what) {
    return lw_refuse(f, why, ONE_CAP_REGEX, f->b.loc, "%s", what);
}

bool lw_expr_regex(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtRef *init = &e->as.lit.init;
    const Ty *type = init->decl ? dcl_type(f->cx, init->decl) : NULL;
    if (!type) return refuse(f, ONE_WHY_TODO, "a regex literal whose tree does not name its init");
    if (!ty_is(type, TY_FUNC) || type->as.func.param_count != 2) {
        return refuse(f, ONE_WHY_UNKNOWN, "the init of a regex literal takes other values than its text and a version");
    }
    LwVal args[2];
    return lw_library_literal(f, TT_E_STRING, e->as.lit.text, DCL_K_STRING, lw_want(LW_OWNED), &args[0]) &&
           lw_library_literal(f, TT_E_INT, sv_from_cstr(syntax_version), DCL_K_INT, lw_want(LW_OWNED), &args[1]) &&
           lw_call_decl(f, init->decl, init->subs, args, 2, want, out);
}
