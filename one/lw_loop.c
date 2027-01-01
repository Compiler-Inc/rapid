/*
 * lw_loop.c: while, repeat and for. Each round has a scope of its own.
 */
#include "lw_flow.h"

bool lw_for_pack(LwFn *f, const TtStmt *s);                  /* of lw_pack.c */

/* The way back to the start of a loop, which ends the scope of the round. */
static void next_round(LwFn *f, LwJump *again) {
    lw_go(f, again, NULL, 0);
    lw_end_scope(f, again->scope);
}

static LwJump begin_loop(LwFn *f) {
    LwJump again = lw_jump_here(f);
    lw_go(f, &again, NULL, 0);
    lw_go_on(f, &again);
    return again;
}

bool lw_stmt_while(LwFn *f, const TtStmt *s) {
    LwJump end = lw_jump_here(f), again = begin_loop(f);
    lw_push_target(f, s, &end, &again);
    if (!lw_cond(f, s->as.loop.conds, s->as.loop.cond_count, &end) ||
        !lw_block(f, s->as.loop.items, s->as.loop.count, s->end)) return false;
    lw_pop_target(f);
    next_round(f, &again);
    lw_go_on(f, &end);
    return true;
}

bool lw_stmt_repeat(LwFn *f, const TtStmt *s) {
    LwJump end = lw_jump_here(f), again = begin_loop(f), test = lw_jump_here(f);
    lw_push_target(f, s, &end, &test);
    if (!lw_block(f, s->as.loop.items, s->as.loop.count, s->end)) return false;
    lw_pop_target(f);
    lw_go(f, &test, NULL, 0);
    lw_go_on(f, &test);
    if (!lw_cond(f, s->as.loop.conds, s->as.loop.cond_count, &end)) return false;
    next_round(f, &again);
    lw_go_on(f, &end);
    return true;
}

/* An iterator lives in memory that `next` changes, if it is not one that is held by value. */
static bool make_iterator(LwFn *f, const TtExpr *e, uint32_t hole, bool by_value) {
    LwVal v;
    if (by_value) {
        if (!lw_make(f, e, &v)) return false;
        lw_bind_hole(f, hole, v);
        return true;
    }
    IrValue *memory = lw_temp(f, lw_type(f, e->ty));
    LwScope temporaries = lw_scope(f);
    const LwLent lent = lw_lent(f);
    if (!lw_expr(f, e, lw_into(memory), &v)) return false;
    lw_end_making(f, temporaries, lent, e->ty);
    lw_push_destroy_addr(f, memory);
    lw_bind_hole(f, hole, lw_plain(memory));
    return true;
}

/* The element is a value of its own until the round ends, and a pattern gets copies of its parts. Only one that is a single
 * constant can be the element itself, since nobody can tell the two apart. */
static bool takes_element(LwFn *f, const TtPat *pat, LwVal element) {
    return (pat->kind == TT_P_VAR && (pat->decl->flags & DCL_F_LET)) || !lw_can_copy(f, element.v->ty);
}

static LwVal look_at(LwFn *f, LwVal element) {
    if (!element.cleanup.index || element.v->is_addr) return lw_plain(element.v);
    IrValue *borrow = irb_borrow(&f->b, element.v);
    lw_push_end_borrow(f, borrow);
    return lw_plain(borrow);
}

/* An element that the pattern or `where` does not want goes on to the next one. */
bool lw_stmt_for_in(LwFn *f, const TtStmt *s) {
    if (s->as.for_in.make_iterator->kind == TT_E_PACK_EXPAND) return lw_for_pack(f, s);
    if (!make_iterator(f, s->as.for_in.make_iterator, s->as.for_in.hole, s->as.for_in.by_value)) return false;
    LwJump end = lw_jump_here(f);
    const Dcl *some = lw_optional_case(f, true);
    LwJump again = begin_loop(f);
    LwVal next, element;
    LwCase c;
    lw_push_target(f, s, &end, &again);
    if (!some || !lw_make(f, s->as.for_in.next, &next)) return false;
    if (irb_reachable(&f->b)) {
        const TtPat *pat = s->as.for_in.pat;
        if (!lw_case(f, next.v->ty, some, &c) || !lw_open_case(f, next, some, &end, &element) ||
            !lw_exact_part(f, element, pat->ty, &c, 0, &element)) return false;
        if (!lw_match(f, pat, takes_element(f, pat, element) ? element : look_at(f, element), &again)) return false;
    }
    if (irb_reachable(&f->b) && s->as.for_in.where && !lw_test(f, s->as.for_in.where, &again)) return false;
    if (!lw_block(f, s->as.for_in.items, s->as.for_in.count, s->end)) return false;
    lw_pop_target(f);
    next_round(f, &again);
    lw_go_on(f, &end);
    return true;
}
