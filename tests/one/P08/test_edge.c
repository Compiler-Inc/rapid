/*
 * test_edge.c: shapes that are seldom or large: ways that meet with different values open before the program ends, blocks
 * that nothing leads to, types and values without parts, very many blocks, elements and cases.
 */
#include "world.h"

#include <time.h>

static IrFunc *fn(World *w, const char *name, SigText s) { s.rep = IR_REP_THIN; return declare(w, name, make_sig(w, &s), NULL); }
static IrFunc *f_make(World *w) { return fn(w, "make", (SigText){.results = {slot(w->Obj, IR_OUT_OWNED)}}); }
static IrFunc *f_use(World *w) { return fn(w, "use", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}}); }
static IrValue *obj(World *w, IrB *b) { return CALL0(b, f_make(w)); }
static IrValue *condition(World *w, IrB *b) { return CALL0(b, fn(w, "cond", (SigText){.results = {slot(w->Int1, IR_OUT_TRIVIAL)}})); }
static void use(World *w, IrB *b, IrValue *x) { CALL(b, f_use(w), x); }

/* ---- Before the program ends ---- */

/* One way after the other opens something for good; the ways meet again each time. */
static void doomed_chain(World *w, IrB *b) {
    IrValue *x = obj(w, b);
    for (int n = 0; n < 40; n++) {
        IrBlock *yes = irb_block(b), *no = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), yes, no);
        irb_at(b, yes);
        obj(w, b);
        irb_br(b, on, NULL, 0);
        irb_at(b, no);
        irb_br(b, on, NULL, 0);
        irb_at(b, on);
        use(w, b, x);
    }
    irb_unreachable(b);
}

/* Many ways, each with something else open, into one end that has much to do. */
static void doomed_shared(World *w, IrB *b) {
    IrBlock *end = irb_block(b);
    IrValue *x = obj(w, b);
    for (int n = 0; n < 3000; n++) {
        IrBlock *stop = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), stop, on);
        irb_at(b, stop);
        obj(w, b);
        irb_br(b, end, NULL, 0);
        irb_at(b, on);
    }
    irb_destroy(b, x);
    irb_return(b, NULL);
    irb_at(b, end);
    for (int n = 0; n < 200; n++) irb_destroy(b, obj(w, b));
    irb_unreachable(b);
}

/* The same, and the end needs something that was there before. */
static void doomed_shared_use(World *w, IrB *b) {
    IrBlock *end = irb_block(b);
    IrValue *x = obj(w, b);
    for (int n = 0; n < 3000; n++) {
        IrBlock *stop = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), stop, on);
        irb_at(b, stop);
        obj(w, b);
        irb_br(b, end, NULL, 0);
        irb_at(b, on);
    }
    irb_destroy(b, x);
    irb_return(b, NULL);
    irb_at(b, end);
    for (int n = 0; n < 200; n++) use(w, b, x);
    irb_unreachable(b);
}

/* What the end gets is part of one thing on one way and of another on the other way. */
static void doomed_borrows(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b), *end = irb_block(b);
    IrValue *view = irb_param(b, end, w->Obj, false, IR_GUARANTEED);
    irb_cond_br(b, condition(w, b), yes, no);
    for (int n = 0; n < 2; n++) {
        irb_at(b, n ? no : yes);
        IrValue *mine = irb_borrow(b, obj(w, b));
        irb_br(b, end, &mine, 1);
    }
    irb_at(b, end);
    use(w, b, view);
    irb_unreachable(b);
}

/* Many ways, each with a borrow of its own for the end. */
static void doomed_many_borrows(World *w, IrB *b) {
    IrBlock *end = irb_block(b);
    IrValue *view = irb_param(b, end, w->Obj, false, IR_GUARANTEED);
    for (int n = 0; n < 3000; n++) {
        IrBlock *stop = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), stop, on);
        irb_at(b, stop);
        IrValue *mine = irb_borrow(b, obj(w, b));
        irb_br(b, end, &mine, 1);
        irb_at(b, on);
    }
    irb_return(b, NULL);
    irb_at(b, end);
    for (int n = 0; n < 2000; n++) use(w, b, view);
    irb_unreachable(b);
}

/* What the end gets may belong to either of two that are there on all ways, and one of them ends too early. */
static void doomed_owner_ends(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b), *end = irb_block(b);
    IrValue *view = irb_param(b, end, w->Obj, false, IR_GUARANTEED), *x[2];
    for (int n = 0; n < 2; n++) x[n] = irb_borrow(b, obj(w, b));
    irb_cond_br(b, condition(w, b), yes, no);
    for (int n = 0; n < 2; n++) {
        irb_at(b, n ? no : yes);
        irb_br(b, end, &x[n], 1);
    }
    irb_at(b, end);
    irb_end_borrow(b, x[1]);
    use(w, b, view);
    irb_unreachable(b);
}

/* The third way brings what the first two did not have open any more. */
static void doomed_gone(World *w, IrB *b) {
    IrBlock *end = irb_block(b);
    IrValue *x = obj(w, b), *y = obj(w, b);
    for (int n = 0; n < 3; n++) {
        IrBlock *stop = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), stop, on);
        irb_at(b, stop);
        if (n == 1) irb_destroy(b, x);
        irb_br(b, end, NULL, 0);
        irb_at(b, on);
    }
    irb_destroy(b, x);
    irb_destroy(b, y);
    irb_return(b, NULL);
    irb_at(b, end);
    use(w, b, y);
    use(w, b, x);
    irb_unreachable(b);
}

/* ---- Blocks that nothing leads to ---- */

static void dead_blocks(World *w, IrB *b) {
    IrBlock *dead = irb_block(b), *deader = irb_block(b);
    IrValue *home = irb_alloc_stack(b, w->Obj, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_VAR, w->a_var), *y = obj(w, b);
    irb_assign(b, obj(w, b), x);
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_destroy(b, y);
    irb_return(b, NULL);
    irb_at(b, dead);
    irb_assign(b, obj(w, b), x);
    use(w, b, y);
    irb_destroy_addr(b, x);
    irb_cond_br(b, condition(w, b), dead, deader);
    irb_at(b, deader);
    irb_destroy(b, irb_load(b, x, IR_F_COPY));
    irb_return(b, NULL);
}

static void dead_mark(World *w, IrB *b) {
    IrBlock *dead = irb_block(b);
    irb_return(b, NULL);
    irb_at(b, dead);
    IrValue *home = irb_alloc_stack(b, w->Obj, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_VAR, w->a_let);
    irb_assign(b, obj(w, b), x);
    irb_assign(b, obj(w, b), x);
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}

/* ---- Nothing in it ---- */

static void empty_tuple(World *w, IrB *b) {
    IrValue *home = irb_alloc_stack(b, w->Void, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_VAR, NULL);
    irb_assign(b, irb_tuple(b, w->Void, NULL, 0), x);
    irb_assign(b, irb_tuple(b, w->Void, NULL, 0), x);
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}

static void empty_struct(World *w, IrB *b) {
    const Ty *t = world_struct(w, "Empty", 0);
    IrValue *home = irb_alloc_stack(b, t, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_ROOT_SELF, NULL);
    irb_load(b, x, IR_F_COPY);
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}

/* ---- Much of it ---- */

/* A struct self with many properties, set on some ways only, then given up. */
static void many_fields(World *w, IrB *b) {
    enum { FIELDS = 700 };
    const Ty *t = world_struct(w, "Wide", FIELDS);
    IrValue *home = irb_alloc_stack(b, t, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_ROOT_SELF, NULL);
    DclList fields;
    dcl_fields(w->cx, ty_decl(t), &fields);
    for (uint32_t n = 0; n < FIELDS; n++) {
        IrBlock *yes = irb_block(b), *on = irb_block(b);
        irb_cond_br(b, condition(w, b), yes, on);
        irb_at(b, yes);
        irb_assign(b, obj(w, b), irb_field(b, x, fields.items[n]));
        irb_br(b, on, NULL, 0);
        irb_at(b, on);
    }
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}

/* ((((Obj, Obj), Obj), ..), Obj), all but the innermost one set. */
static void deep_tuple(World *w, IrB *b) {
    enum { DEPTH = 300 };
    const Ty *t = w->Tuple;
    for (int n = 0; n < DEPTH; n++) t = ty_tuple(w->cx, (TyElem[]){{.type = t}, {.type = w->Obj}}, 2);
    IrValue *home = irb_alloc_stack(b, t, NULL), *x = irb_mark_uninit(b, home, IR_UNINIT_VAR, NULL), *at = x;
    for (int n = 0; n < DEPTH; n++) {
        irb_assign(b, obj(w, b), irb_elem(b, at, 1));
        at = irb_elem(b, at, 0);
    }
    irb_destroy_addr(b, x);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}

static void many_cases(World *w, IrB *b) {
    enum { CASES = 5000 };
    IrCase *cases = ONE_NEW_N(w->cx->arena, IrCase, CASES + 1);
    IrSucc *to = ONE_NEW_N(w->cx->arena, IrSucc, CASES + 1);
    IrValue *x = obj(w, b), *n = irb_int(b, w->Int64, 3);
    for (uint32_t k = 0; k <= CASES; k++) { cases[k] = (IrCase){.number = k, .is_default = k == CASES}; to[k] = (IrSucc){irb_block(b), 1, 0}; }
    OP(b, IR_SWITCH_VALUE_OP, AT(.cases = cases, .case_count = CASES + 1, .succs = to, .succ_count = CASES + 1), n);
    IrBlock *end = irb_block(b);
    for (uint32_t k = 0; k <= CASES; k++) { irb_at(b, to[k].block); irb_br(b, end, NULL, 0); }
    irb_at(b, end);
    irb_destroy(b, x);
    irb_return(b, NULL);
}

/* ---- Wrong ones ---- */

static void number_twice(World *w, IrB *b) {
    IrBlock *end = irb_block(b), *one = irb_block(b), *two = irb_block(b);
    IrCase cases[3] = {{.number = 4}, {.number = 4}, {.is_default = true}};
    IrSucc to[3] = {{one, 1, 0}, {two, 1, 0}, {end, 1, 0}};
    OP(b, IR_SWITCH_VALUE_OP, AT(.cases = cases, .case_count = 3, .succs = to, .succ_count = 3), irb_int(b, w->Int64, 3));
    irb_at(b, one); irb_br(b, end, NULL, 0);
    irb_at(b, two); irb_br(b, end, NULL, 0);
    irb_at(b, end);
    irb_return(b, NULL);
}

typedef struct Lent { IrValue *home, *view; } Lent;
static Lent lend(World *w, IrB *b, const Ty *ty) {
    IrValue *home = irb_alloc_stack(b, ty, NULL);
    irb_store(b, CALL0(b, fn(w, one_printf(w->cx->arena, "make_%u", ty->id), (SigText){.results = {slot(ty, IR_OUT_OWNED)}})), home, IR_F_INIT);
    return (Lent){home, irb_load_borrow(b, home)};
}

static void cast_takes_lent(World *w, IrB *b) {
    IrValue *to = irb_alloc_stack(b, w->Derived, NULL);
    Lent x = lend(w, b, w->Root);
    OP(b, IR_UNCONDITIONAL_CAST_OP, AT(.ty = w->Root, .ty2 = w->Derived), x.home, to);
    irb_end_borrow(b, x.view);
    irb_dealloc_stack(b, x.home);
    irb_destroy_addr(b, to);
    irb_dealloc_stack(b, to);
    irb_return(b, NULL);
}

static void branch_takes_lent(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    IrValue *to = irb_alloc_stack(b, w->Derived, NULL);
    Lent x = lend(w, b, w->Root);
    IrSucc way[2] = {{yes, 2, 0}, {no, 2, 0}};
    OP(b, IR_CHECKED_CAST_ADDR_BR_OP, AT(.ty = w->Root, .ty2 = w->Derived, .number = IR_CAST_TAKE_ALWAYS, .succs = way, .succ_count = 2), x.home, to);
    for (int n = 0; n < 2; n++) {
        irb_at(b, n ? no : yes);
        irb_end_borrow(b, x.view);
        irb_dealloc_stack(b, x.home);
        if (!n) irb_destroy_addr(b, to);
        irb_dealloc_stack(b, to);
        irb_return(b, NULL);
    }
}

static void closure_takes_lent(World *w, IrB *b) {
    IrFunc *body = fn(w, "body_in", (SigText){.params = {slot(w->Obj, IR_INDIRECT_IN_GUARANTEED)}});
    Lent x = lend(w, b, w->Obj);
    IrValue *c = OP(b, IR_PARTIAL_APPLY_OP, AT(.sig = make_sig(w, &(SigText){.rep = IR_REP_THICK})), irb_func_ref(b, body), x.home);
    irb_end_borrow(b, x.view);
    irb_destroy(b, c);
    irb_dealloc_stack(b, x.home);
    irb_return(b, NULL);
}

/* Two accesses to one variable, and two ways to one field, make addresses of their own for the same memory. */
static void access_changes_lent(World *w, IrB *b) {
    Lent x = {irb_alloc_stack(b, w->Obj, NULL), NULL};
    irb_store(b, obj(w, b), x.home, IR_F_INIT);
    IrValue *looks = irb_begin_access(b, x.home, IR_ACCESS_READ, false);
    x.view = irb_load_borrow(b, looks);
    IrValue *changes = irb_begin_access(b, x.home, IR_ACCESS_MODIFY, false);
    irb_store(b, obj(w, b), changes, IR_F_ASSIGN);
    irb_end_access(b, changes);
    irb_end_borrow(b, x.view);
    irb_end_access(b, looks);
    irb_destroy_addr(b, x.home);
    irb_dealloc_stack(b, x.home);
    irb_return(b, NULL);
}

static void change_field(World *w, IrB *b, uint32_t field) {
    const TyElem pair[2] = {{.type = w->Obj}, {.type = w->Obj}};
    IrValue *home = irb_alloc_stack(b, ty_tuple(w->cx, pair, 2), NULL);
    for (uint32_t n = 0; n < 2; n++) irb_store(b, obj(w, b), irb_elem(b, home, n), IR_F_INIT);
    IrValue *view = irb_load_borrow(b, irb_elem(b, home, 0));
    irb_store(b, obj(w, b), irb_elem(b, home, field), IR_F_ASSIGN);
    irb_end_borrow(b, view);
    irb_destroy_addr(b, home);
    irb_dealloc_stack(b, home);
    irb_return(b, NULL);
}
static void field_changes_lent(World *w, IrB *b) { change_field(w, b, 0); }
static void other_field_changes(World *w, IrB *b) { change_field(w, b, 1); }

static void call_changes_closure(World *w, IrB *b, bool result) {
    SigText body = {.params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)}, .error = slot(w->Error, IR_OUT_OWNED)};
    SigText made = {.rep = IR_REP_THICK, .results = {slot(result ? w->Root : w->Obj, IR_OUT_OWNED)}};
    if (result) made.error = body.error;
    irb_destroy(b, OP(b, IR_PARTIAL_APPLY_OP, AT(.sig = make_sig(w, &made)), irb_func_ref(b, fn(w, "body_out", body)), obj(w, b)));
    irb_return(b, NULL);
}
static void closure_result(World *w, IrB *b) { call_changes_closure(w, b, true); }
static void closure_error(World *w, IrB *b) { call_changes_closure(w, b, false); }

static void convert_result(World *w, IrB *b) {
    IrValue *f = irb_func_ref(b, f_make(w));
    OP(b, IR_THIN_TO_THICK_OP, AT(.sig = make_sig(w, &(SigText){.rep = IR_REP_THICK})), f);
    irb_return(b, NULL);
}

/* ---- Running them ---- */

typedef struct Case { const char *name; void (*build)(World *w, IrB *b); const char *refused; } Case;
static const Case cases[] = {
    {"doomed_chain", doomed_chain, NULL}, {"doomed_shared", doomed_shared, NULL}, {"doomed_shared_use", doomed_shared_use, NULL},
    {"doomed_borrows", doomed_borrows, NULL}, {"doomed_many_borrows", doomed_many_borrows, NULL},
    {"doomed_owner_ends", doomed_owner_ends, "value"}, {"doomed_gone", doomed_gone, "after its end"},
    {"dead_blocks", dead_blocks, NULL}, {"dead_mark", dead_mark, NULL}, {"empty_tuple", empty_tuple, NULL}, {"empty_struct", empty_struct, NULL},
    {"many_fields", many_fields, NULL}, {"deep_tuple", deep_tuple, NULL}, {"many_cases", many_cases, NULL},
    {"number_twice", number_twice, "twice"}, {"cast_takes_lent", cast_takes_lent, "memory changes"},
    {"branch_takes_lent", branch_takes_lent, "memory changes"}, {"closure_takes_lent", closure_takes_lent, "memory changes"},
    {"access_changes_lent", access_changes_lent, "memory changes"}, {"field_changes_lent", field_changes_lent, "memory changes"},
    {"other_field_changes", other_field_changes, NULL},
    {"closure_result", closure_result, "result"}, {"closure_error", closure_error, "error"}, {"convert_result", convert_result, "results"},
};

static int check_case(const Case *c) {
    World *w = world_new();
    IrB b = begin(w, c->name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
    uint32_t from = one_mark(w->cx);
    int bad = 1;
    c->build(w, &b);
    if (!one_clean_since(w->cx, from)) {
        printf("FAIL %s cannot be built\n", c->name);
    } else {
        clock_t start = clock();
        bool ok = ir_verify_func(w->m, b.f);
        const char *text = w->cx->refusals.count > from ? w->cx->refusals.items[from].text : "";
        const char *when = "by the verifier";
        if (ok && !c->refused && !ir_init_pass(w->m, b.f)) { ok = false; when = "by the pass"; }
        if (ok && !c->refused && !ir_verify_func(w->m, b.f)) { ok = false; when = "after the pass"; }
        double ms = (double)(clock() - start) * 1e3 / CLOCKS_PER_SEC;
        if (c->refused) bad = ok || !strstr(text, c->refused);
        else bad = !ok;
        if (bad) printf("FAIL %s was %s %s\n", c->name, ok ? "accepted" : "refused", ok ? "" : when);
        if (ms > 1000) { printf("FAIL %s took %.0f ms\n", c->name, ms); bad = 1; }
    }
    if (bad) print_refusals(w, from);
    world_free(w);
    return bad;
}

int test_edge(void) {
    int bad = 0;
    uint32_t count = sizeof cases / sizeof *cases;
    for (uint32_t n = 0; n < count; n++) bad += check_case(&cases[n]);
    printf("edge: %u functions, %d failures\n", count, bad);
    return bad;
}
