/* A construct whose handler nobody has written is refused: as TODO, with the capability of its node, at its place. */
#include "check.h"
#include "open_stubs.h"

#include "em.h"
#include "lw.h"

static bool refused_right(const OneCx *cx, uint32_t mark, OneStage stage, OneCap cap, const char *handler) {
    if (one_mark(cx) != mark + 1) return false;
    const OneRefusal *r = &cx->refusals.items[mark];
    return r->why == ONE_WHY_TODO && r->stage == stage && r->cap == cap && r->loc.line == 12 &&
           !strncmp(r->text, handler, strlen(handler));
}

static void lowering(OneCx *cx) {
    LwFn f = {.cx = cx};
    LwVal out = {0};
    const SrcLoc loc = {.line = 12, .col = 5};
#define TT_EXPR(ID, name, capability) \
    if (stub_is_open((void (*)(void))lw_expr_##name)) { \
        TtExpr e = {.loc = loc}; \
        uint32_t mark = one_mark(cx); \
        CHECK(!lw_expr_##name(&f, &e, (LwWant){0}, &out)); \
        CHECK(refused_right(cx, mark, ONE_LOWER, ONE_CAP_##capability, "lw_expr_" #name)); \
    }
#define TT_STMT(ID, name, capability) \
    if (stub_is_open((void (*)(void))lw_stmt_##name)) { \
        TtStmt s = {.loc = loc}; \
        uint32_t mark = one_mark(cx); \
        CHECK(!lw_stmt_##name(&f, &s)); \
        CHECK(refused_right(cx, mark, ONE_LOWER, ONE_CAP_##capability, "lw_stmt_" #name)); \
    }
#define TT_CONV(ID, name) \
    if (stub_is_open((void (*)(void))lw_conv_##name)) { \
        TtExpr e = {.loc = loc}; \
        uint32_t mark = one_mark(cx); \
        CHECK(!lw_conv_##name(&f, &e, (LwWant){0}, &out)); \
        CHECK(refused_right(cx, mark, ONE_LOWER, ONE_CAP_BASE, "lw_conv_" #name)); \
    }
#include "tt_nodes.def"
}

static void emission(OneCx *cx) {
    EmFn e = {.cx = cx};
    IrInst i = {.loc = {.line = 12, .col = 5}};
#define IR_OP(ID, name, operands, results, attributes, flags) \
    if (stub_is_open((void (*)(void))em_op_##name)) { \
        uint32_t mark = one_mark(cx); \
        CHECK(!em_op_##name(&e, &i)); \
        CHECK(refused_right(cx, mark, ONE_EMIT, ONE_CAP_BASE, "em_op_" #name)); \
    }
#include "ir_ops.def"
}

/* A stub is found as such, and a function that is written is not. */
static void the_list(void) {
    size_t count = 0;
    const OneStub *list = stub_list(&count);
    CHECK(count > 500);
    for (size_t i = 0; i < count; i++) CHECK(list[i].name && list[i].func);
    CHECK(!stub_is_open((void (*)(void))one_refuse_at));
    CHECK(!stub_is_open((void (*)(void))rq_need));
}

int main(void) {
    OneCx *cx = one_test_cx("M");
    the_list();
    lowering(cx);
    emission(cx);
    one_test_cx_free(cx);
    return check_done("stubs");
}
