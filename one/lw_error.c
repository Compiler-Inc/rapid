/*
 * lw_error.c: throw, do and catch, try? and try!. The core knows where errors go; here are the places they go to.
 */
#include "lw_flow.h"

#include <string.h>

static const Ty *any_error(LwFn *f) {
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    if (error) return ty_exist(f->cx, &error, 1, NULL, false, NULL, 0);
    lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ERRORS, f->b.loc, "the protocol Error is not known");
    return NULL;
}

/* A place that errors of this type go to: its block takes the error, or it lies in memory, or with `unseen` it gets none. */
static bool catch_here(LwFn *f, const Ty *error_type, LwJump *out, IrValue **error, LwUnseen *unseen) {
    const Ty *ty = lw_type(f, error_type);
    TlClass c = lw_class(f, ty);
    if (!c.known) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_TYPED_THROWS, f->b.loc, "the type of a caught error is not known");
    }
    if (c.address_only) {
        *error = lw_temp(f, ty);
        *out = lw_jump_here(f);
        lw_push_error_memory(f, out, error_type, *error);
        return true;
    }
    *out = lw_jump_here(f);
    *error = NULL;
    if (unseen) {
        lw_push_unseen_error(f, out, error_type, unseen);
        return true;
    }
    *error = irb_param(&f->b, out->block, ty, false, c.trivial ? IR_NONE : IR_OWNED);
    lw_push_error_target(f, out, error_type);
    return true;
}

bool lw_stmt_throw(LwFn *f, const TtStmt *s) {
    LwVal error;
    if (!lw_expr(f, s->as.expr, lw_want(LW_OWNED), &error)) return false;
    lw_throw_new(f, error, s->as.expr->ty);
    return true;
}

/* `catch _` as the first clause: it takes every error and looks at none. */
static bool looks_away(const TtStmt *s) {
    const TtClause *c = s->as.do_.catches;
    return c->pat_count && c->pats[0]->kind == TT_P_ANY && !c->wheres[0];
}

/* A box or memory that the clause got ends behind its statements. */
static bool look_away(LwFn *f, const TtClause *c, IrValue *error, LwJump *end) {
    const LwScope clause = lw_scope(f);
    if (c->place.line) f->b.loc = c->place;
    if (error) lw_own(f, error);
    if (!lw_block(f, c->body, c->body_count, c->place)) return false;
    lw_go(f, end, NULL, 0);
    lw_end_scope(f, clause);
    return true;
}

bool lw_stmt_do(LwFn *f, const TtStmt *s) {
    LwJump end = lw_jump_here(f), caught;
    IrValue *error;
    bool catches = s->as.do_.catch_count && s->as.do_.thrown;
    const LwScope outside = lw_scope(f);
    const bool away = catches && looks_away(s);
    LwUnseen unseen = {.of_do = true};
    lw_push_target(f, s, &end, NULL);
    if (catches && !catch_here(f, s->as.do_.thrown, &caught, &error, away ? &unseen : NULL)) return false;
    if (!lw_block(f, s->as.do_.items, s->as.do_.count, s->end)) return false;
    lw_go(f, &end, NULL, 0);
    if (catches) {
        lw_pop_error_target(f);
        if (away && !error) error = lw_end_unseen(f, &unseen);
        lw_go_on(f, &caught);
        const LwChoice choice = {.clauses = s->as.do_.catches, .clause_count = s->as.do_.catch_count,
                                 .formal = s->as.do_.thrown, .error = error,
                                 .exhaustive = s->as.do_.exhaustive, .loc = s->loc, .place = s->as.do_.catches[0].place};
        const bool caught_any = irb_reachable(&f->b);
        if (caught_any && !(away ? look_away(f, s->as.do_.catches, error, &end) : lw_choose(f, &choice, &end))) return false;
        lw_end_scope(f, outside);                            /* the memory for the error; both ways have left it */
    }
    lw_pop_target(f);
    lw_go_on(f, &end);
    return true;
}

/* The Optional without a value, where the join wants it. */
static bool no_value(LwFn *f, LwJoin *join) {
    const Dcl *none = lw_optional_case(f, false);
    if (!none) return false;
    LwVal v = lw_plain(NULL);
    if (join->memory) irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &join->memory, 1, &(IrAttrs){.decl = none}, NULL, 0);
    else if (join->ty) v = lw_plain(irb_enum(&f->b, join->ty, none, NULL));
    if (join->memory) lw_go(f, &join->end, NULL, 0);
    else lw_join_value(f, join, v);
    return true;
}

bool lw_expr_try_opt(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *error_type = any_error(f);
    LwJoin join;
    LwJump failed;
    IrValue *error;
    LwUnseen unseen = {0};
    if (!error_type) return false;
    lw_join_begin(f, &join, e->ty, want);
    if (!catch_here(f, error_type, &failed, &error, &unseen) || !lw_join_expr(f, &join, e->as.unary)) return false;
    lw_pop_error_target(f);
    lw_end_unseen(f, &unseen);
    lw_go_on(f, &failed);
    if (irb_reachable(&f->b) && !no_value(f, &join)) return false;
    *out = lw_join_end(f, &join);
    return true;
}

/* "Module/file.swift", as messages of the library name a place. */
static StrView place_of(LwFn *f) {
    const char *path = f->cx->file < f->cx->module->file_count ? f->cx->module->files[f->cx->file].path : "";
    const char *slash = strrchr(path, '/');
    return sv_from_cstr(one_printf(f->cx->arena, "%s/%s", f->cx->options->module_name, slash ? slash + 1 : path));
}

static bool is_ascii(StrView s) {
    for (uint32_t i = 0; i < s.len; i++) if ((unsigned char)s.ptr[i] > 127) return false;
    return true;
}

static bool report_error(LwFn *f, IrValue *error, SrcLoc loc) {
    const Ty *word = ty_builtin(f->cx, "Word");
    StrView place = place_of(f);
    LwVal args[5] = {lw_own(f, error), lw_plain(irb_string(&f->b, place, IR_STR_UTF8)), lw_plain(irb_int(&f->b, word, place.len)),
                     lw_plain(irb_int(&f->b, ty_builtin(f->cx, "Int1"), is_ascii(place) ? -1 : 0)),
                     lw_plain(irb_int(&f->b, word, loc.line))};
    LwVal never;
    return lw_call_decl(f, dcl_known(f->cx, DCL_K_UNEXPECTED_ERROR), NULL, args, 5, lw_want(LW_IGNORE), &never);
}

bool lw_expr_try_force(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *error_type = any_error(f);
    LwJump failed;
    IrValue *error;
    if (!error_type || !catch_here(f, error_type, &failed, &error, NULL)) return false;
    if (!lw_expr(f, e->as.unary, want, out)) return false;
    lw_pop_error_target(f);
    if (!failed.used) return true;
    IrBlock *here = f->b.block;
    LwScope scope = lw_scope(f);
    irb_at(&f->b, failed.block);
    if (!report_error(f, error, e->loc)) return false;
    if (irb_reachable(&f->b)) irb_unreachable(&f->b);
    lw_end_scope(f, scope);
    irb_at(&f->b, here);
    return true;
}
