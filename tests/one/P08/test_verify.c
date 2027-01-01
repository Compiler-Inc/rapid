/*
 * test_verify.c: functions that are right, each in a form that the verifier must accept, and then broken in one way at
 * a time. Every break must be found, and for the reason that is written next to it.
 */
#include "world.h"

/* ---- Functions to call ---- */

static IrFunc *fn(World *w, const char *name, SigText s) { return declare(w, name, make_sig(w, &s), NULL); }

static IrFunc *f_make(World *w) { return fn(w, "make", (SigText){.rep = IR_REP_THIN, .results = {slot(w->Obj, IR_OUT_OWNED)}}); }
static IrFunc *f_use(World *w) { return fn(w, "use", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}}); }
static IrFunc *f_eat(World *w) { return fn(w, "eat", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_OWNED)}}); }
static IrFunc *f_cond(World *w) { return fn(w, "cond", (SigText){.rep = IR_REP_THIN, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}}); }
static IrFunc *f_peek(World *w) { return fn(w, "peek", (SigText){.rep = IR_REP_C, .results = {slot(w->Obj, IR_OUT_UNOWNED)}}); }
static IrFunc *f_choice(World *w) { return fn(w, "choice", (SigText){.rep = IR_REP_THIN, .results = {slot(w->Choice, IR_OUT_OWNED)}}); }
static IrFunc *f_try(World *w) {
    return fn(w, "try_make", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)},
                                       .error = slot(w->Error, IR_OUT_OWNED)});
}
static IrFunc *f_try_use(World *w) {
    return fn(w, "try_use", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}, .error = slot(w->Error, IR_OUT_OWNED)});
}
static IrFunc *f_wait(World *w) { return fn(w, "wait", (SigText){.rep = IR_REP_THIN, .async = true, .params = {slot(w->Obj, IR_IN_GUARANTEED)}}); }
static IrFunc *f_modify(World *w) {
    return fn(w, "modify", (SigText){.rep = IR_REP_METHOD, .coro = IR_CORO_YIELD_ONCE, .params = {slot(w->Root, IR_IN_GUARANTEED)},
                                     .yields = {slot(w->Obj, IR_INDIRECT_INOUT)}});
}
static IrFunc *f_body(World *w) {       /* of a closure: one parameter, two captures */
    return fn(w, "body", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Obj, IR_IN_GUARANTEED), slot(w->Obj, IR_IN_GUARANTEED)}});
}
static const IrSig *closure_sig(World *w, bool noescape) {
    return make_sig(w, &(SigText){.rep = IR_REP_THICK, .noescape = noescape, .params = {slot(w->Int64, IR_IN_TRIVIAL)}});
}

static IrValue *condition(World *w, IrB *b) { return CALL0(b, f_cond(w)); }
static IrValue *number(World *w, IrB *b) { return irb_int(b, w->Int64, 5); }

/* ---- Functions that are right ---- */

static IrB open(World *w, const char *name, SigText s) {
    static uint32_t serial;
    s.rep = IR_REP_THIN;
    IrB b = begin(w, one_printf(w->cx->arena, "%s_%u", name, serial++), make_sig(w, &s), NULL);
    b.f->stage = IR_CANONICAL;
    return b;
}

static IrFunc *plain(World *w) {
    IrB b = open(w, "plain", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)}});
    IrValue *x = CALL0(&b, f_make(w)), *y = irb_copy(&b, x), *z = irb_borrow(&b, x);
    CALL(&b, f_use(w), z);
    CALL(&b, f_use(w), param(&b, 0));
    irb_end_borrow(&b, z);
    CALL(&b, f_eat(w), y);
    irb_return(&b, x);
    return b.f;
}

/* An owner that goes along both edges, a loop that carries one, and one that ends on each path by itself. */
static IrFunc *paths(World *w) {
    IrB b = open(w, "paths", (SigText){.params = {slot(w->Obj, IR_IN_OWNED), slot(w->Int64, IR_IN_TRIVIAL)}, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}});
    IrBlock *yes = irb_block(&b), *no = irb_block(&b), *head = irb_block(&b), *body = irb_block(&b), *end = irb_block(&b);
    IrValue *in_yes = irb_param(&b, yes, w->Obj, false, IR_OWNED), *in_no = irb_param(&b, no, w->Obj, false, IR_OWNED);
    IrValue *turn = irb_param(&b, head, w->Obj, false, IR_OWNED), *result = irb_param(&b, end, w->Int64, false, IR_NONE);
    IrValue *own = CALL0(&b, f_make(w)), *test = condition(w, &b), *x = param(&b, 0);
    IrSucc both[2] = {{yes, 1, 1}, {no, 2, 1}};
    OP(&b, IR_COND_BR_OP, AT(.succs = both, .succ_count = 2), test, x, x);
    irb_at(&b, yes);
    irb_destroy(&b, own);
    irb_br(&b, head, &in_yes, 1);
    irb_at(&b, no);
    CALL(&b, f_eat(w), own);
    irb_br(&b, head, &in_no, 1);
    irb_at(&b, head);
    CALL(&b, f_use(w), turn);
    irb_cond_br(&b, condition(w, &b), body, end->id ? irb_block(&b) : end);
    IrBlock *out = b.f->blocks.items[b.f->blocks.count - 1];
    irb_at(&b, body);
    irb_destroy(&b, turn);
    IrValue *again = CALL0(&b, f_make(w));
    irb_br(&b, head, &again, 1);
    irb_at(&b, out);
    irb_destroy(&b, turn);
    irb_br(&b, end, (IrValue *[]){param(&b, 1)}, 1);
    irb_at(&b, end);
    irb_return(&b, result);
    return b.f;
}

static IrFunc *enums(World *w) {
    IrB b = open(w, "enums", (SigText){.params = {slot(w->Choice, IR_IN_GUARANTEED)}});
    IrBlock *one = irb_block(&b), *num = irb_block(&b), *none = irb_block(&b), *next = irb_block(&b), *seen = irb_block(&b), *rest = irb_block(&b);
    IrBlock *end = irb_block(&b);
    IrValue *a = irb_param(&b, one, w->Obj, false, IR_OWNED);
    irb_param(&b, num, w->Int64, false, IR_NONE);
    IrValue *view = irb_param(&b, seen, w->Obj, false, IR_GUARANTEED), *whole = irb_param(&b, rest, w->Choice, false, IR_GUARANTEED);
    IrValue *x = CALL0(&b, f_choice(w));
    IrCase cases[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.decl = w->case_none}};
    IrSucc to[3] = {{one, 1, 0}, {num, 1, 0}, {none, 1, 0}};
    OP(&b, IR_SWITCH_ENUM_OP, AT(.cases = cases, .case_count = 3, .succs = to, .succ_count = 3), x);
    irb_at(&b, one);
    IrValue *again = OP(&b, IR_ENUM_OP, AT(.ty = w->Choice, .decl = w->case_one), a);
    irb_destroy(&b, again);
    irb_br(&b, next, NULL, 0);
    irb_at(&b, num);
    irb_br(&b, next, NULL, 0);
    irb_at(&b, none);
    IrValue *empty = OP0(&b, IR_ENUM_OP, AT(.ty = w->Choice, .decl = w->case_none));
    irb_destroy(&b, empty);
    irb_br(&b, next, NULL, 0);
    irb_at(&b, next);
    IrCase two[2] = {{.decl = w->case_one}, {.is_default = true}};
    IrSucc there[2] = {{seen, 1, 0}, {rest, 1, 0}};
    OP(&b, IR_SWITCH_ENUM_OP, AT(.cases = two, .case_count = 2, .succs = there, .succ_count = 2), param(&b, 0));
    irb_at(&b, seen);
    CALL(&b, f_use(w), view);
    irb_br(&b, end, NULL, 0);
    irb_at(&b, rest);
    OP(&b, IR_FIX_LIFETIME_OP, AT(0), whole);
    irb_br(&b, end, NULL, 0);
    irb_at(&b, end);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *throwing(World *w) {
    IrB b = open(w, "throwing", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)}, .error = slot(w->Error, IR_OUT_OWNED)});
    IrValue *x = CALL0(&b, f_make(w));
    Tried t = try_call(&b, f_try(w), 1, &x);
    irb_destroy(&b, x);
    irb_return(&b, t.result);
    irb_at(&b, t.error);
    irb_destroy(&b, x);
    irb_throw(&b, t.thrown);
    return b.f;
}

static IrFunc *stacked(World *w) {
    IrB b = open(w, "stacked", (SigText){.params = {slot(w->Int64, IR_IN_TRIVIAL)}});
    IrValue *x = CALL0(&b, f_make(w)), *y = CALL0(&b, f_make(w));
    IrValue *outer = irb_alloc_stack(&b, w->Tuple, NULL), *inner = irb_alloc_stack(&b, w->Int64, NULL);
    irb_store(&b, number(w, &b), inner, IR_F_INIT);
    irb_store(&b, irb_tuple(&b, w->Tuple, (IrValue *[]){x, y}, 2), outer, IR_F_INIT);
    IrValue *first = OP(&b, IR_TUPLE_ELEMENT_ADDR_OP, AT(.index = 0), outer);
    IrValue *view = irb_load_borrow(&b, first);
    CALL(&b, f_use(w), view);
    irb_end_borrow(&b, view);
    IrValue *access = irb_begin_access(&b, first, IR_ACCESS_MODIFY, false);
    irb_store(&b, CALL0(&b, f_make(w)), access, IR_F_ASSIGN);
    irb_end_access(&b, access);
    irb_load(&b, inner, IR_F_COPY);
    IrValue *both = irb_load(&b, outer, IR_F_TAKE);
    irb_dealloc_stack(&b, inner);
    irb_dealloc_stack(&b, outer);
    IrInst *parts = irb_inst(&b, IR_DESTRUCTURE_TUPLE_OP, &both, 1, NULL, NULL, 0);
    irb_destroy(&b, parts->results[0]);
    irb_destroy(&b, parts->results[1]);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *closures(World *w) {
    IrB b = open(w, "closures", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}});
    IrValue *x = CALL0(&b, f_make(w)), *y = irb_copy(&b, x), *z = irb_copy(&b, param(&b, 0));
    IrValue *body = irb_func_ref(&b, f_body(w));
    IrValue *there = OP(&b, IR_PARTIAL_APPLY_OP, AT(.sig = closure_sig(w, true), .flags = IR_F_ON_STACK), body, x, param(&b, 0));
    OP(&b, IR_APPLY_OP, AT(0), there, number(w, &b));
    irb_dealloc_stack(&b, there);
    irb_destroy(&b, x);
    IrValue *heap = OP(&b, IR_PARTIAL_APPLY_OP, AT(.sig = closure_sig(w, false)), body, y, z);
    IrValue *view = OP(&b, IR_CONVERT_ESCAPE_OP, AT(.sig = closure_sig(w, true)), heap);
    OP(&b, IR_APPLY_OP, AT(0), view, number(w, &b));
    irb_destroy(&b, heap);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *coroutine(World *w) {
    IrB b = open(w, "coroutine", (SigText){.coro = IR_CORO_YIELD_ONCE, .params = {slot(w->Obj, IR_IN_OWNED)}, .yields = {slot(w->Obj, IR_IN_GUARANTEED)}});
    IrBlock *resume = irb_block(&b), *unwind = irb_block(&b);
    IrValue *x = param(&b, 0);
    IrSucc to[2] = {{resume, 1, 0}, {unwind, 1, 0}};
    OP(&b, IR_YIELD_OP, AT(.succs = to, .succ_count = 2), x);
    irb_at(&b, resume);
    irb_destroy(&b, x);
    irb_return(&b, NULL);
    irb_at(&b, unwind);
    irb_destroy(&b, x);
    OP0(&b, IR_UNWIND_OP, AT(0));
    return b.f;
}

static IrFunc *calls_coroutine(World *w) {
    IrB b = open(w, "calls_coroutine", (SigText){.params = {slot(w->Root, IR_IN_GUARANTEED)}});
    IrValue *all[2] = {irb_func_ref(&b, f_modify(w)), param(&b, 0)};
    IrInst *begun = irb_inst(&b, IR_BEGIN_APPLY_OP, all, 2, NULL, NULL, 0);
    IrBlock *yes = irb_block(&b), *no = irb_block(&b);
    irb_store(&b, CALL0(&b, f_make(w)), begun->results[0], IR_F_ASSIGN);
    irb_cond_br(&b, condition(w, &b), yes, no);
    irb_at(&b, yes);
    OP(&b, IR_END_APPLY_OP, AT(0), begun->results[1]);
    irb_return(&b, NULL);
    irb_at(&b, no);
    OP(&b, IR_ABORT_APPLY_OP, AT(0), begun->results[1]);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *waiting(World *w) {
    IrB b = open(w, "waiting", (SigText){.async = true, .params = {slot(w->Obj, IR_IN_GUARANTEED)}});
    IrValue *home = irb_alloc_stack(&b, w->Int64, NULL);
    IrBlock *resume = irb_block(&b);
    CALL(&b, f_wait(w), param(&b, 0));
    IrValue *k = OP(&b, IR_GET_CONTINUATION_OP, AT(.ty = w->Int64), home);
    condition(w, &b);
    IrSucc to = {resume, 1, 0};
    OP(&b, IR_AWAIT_CONTINUATION_OP, AT(.succs = &to, .succ_count = 1), k);
    irb_at(&b, resume);
    irb_dealloc_stack(&b, home);
    CALL(&b, f_wait(w), param(&b, 0));
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *opened(World *w) {
    IrB b = open(w, "opened", (SigText){.params = {slot(w->Exist, IR_INDIRECT_IN_GUARANTEED)}});
    const Ty *t = ty_opened(w->cx, irb_new_opened(&b), w->Exist);
    IrValue *x = OP(&b, IR_OPEN_EXISTENTIAL_ADDR_OP, AT(.ty = t), param(&b, 0));
    IrValue *copy = irb_alloc_stack(&b, t, NULL);
    irb_copy_addr(&b, x, copy, IR_F_INIT);
    irb_destroy_addr(&b, copy);
    irb_dealloc_stack(&b, copy);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *fields(World *w) {
    IrB b = open(w, "fields", (SigText){.params = {slot(w->Root, IR_IN_GUARANTEED), slot(w->Trio, IR_IN_GUARANTEED)}, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}});
    IrValue *a = irb_field(&b, param(&b, 0), w->root_fields[0]);
    IrValue *access = irb_begin_access(&b, a, IR_ACCESS_READ, true);
    IrValue *x = irb_load(&b, access, IR_F_COPY);
    irb_end_access(&b, access);
    IrValue *part = irb_field(&b, param(&b, 1), w->trio_fields[1]), *n = irb_field(&b, param(&b, 1), w->trio_fields[2]);
    CALL(&b, f_use(w), part);
    IrValue *pair = irb_struct(&b, w->Pair, (IrValue *[]){x, irb_copy(&b, part)}, 2);
    IrInst *parts = irb_inst(&b, IR_DESTRUCTURE_STRUCT_OP, &pair, 1, NULL, NULL, 0);
    irb_destroy(&b, parts->results[0]);
    irb_destroy(&b, parts->results[1]);
    irb_return(&b, n);
    return b.f;
}

static IrFunc *foreign(World *w) {
    IrB b = open(w, "foreign", (SigText){.results = {slot(w->Obj, IR_OUT_OWNED)}});
    IrValue *x = CALL0(&b, f_peek(w)), *y = irb_copy(&b, x);
    irb_return(&b, y);
    return b.f;
}

static IrFunc *casts(World *w) {
    IrB b = open(w, "casts", (SigText){.params = {slot(w->Root, IR_IN_OWNED)}});
    IrBlock *yes = irb_block(&b), *no = irb_block(&b);
    IrValue *is = irb_param(&b, yes, w->Derived, false, IR_OWNED), *other = irb_param(&b, no, w->Root, false, IR_OWNED);
    IrSucc to[2] = {{yes, 1, 0}, {no, 1, 0}};
    OP(&b, IR_CHECKED_CAST_BR_OP, AT(.ty = w->Root, .ty2 = w->Derived, .succs = to, .succ_count = 2), param(&b, 0));
    irb_at(&b, yes);
    irb_destroy(&b, OP(&b, IR_UPCAST_OP, AT(.ty = w->Root), is));
    irb_return(&b, NULL);
    irb_at(&b, no);
    irb_destroy(&b, other);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *raw(World *w) {
    IrB b = open(w, "raw", (SigText){0});
    b.f->stage = IR_RAW;
    IrValue *home = irb_alloc_stack(&b, w->Obj, NULL), *x = irb_mark_uninit(&b, home, IR_UNINIT_VAR, w->a_var);
    irb_assign(&b, CALL0(&b, f_make(w)), x);
    irb_destroy_addr(&b, x);
    irb_dealloc_stack(&b, home);
    irb_return(&b, NULL);
    return b.f;
}

static IrFunc *weak(World *w) {
    IrB b = open(w, "weak", (SigText){.params = {slot(w->OptObj, IR_IN_GUARANTEED)}});
    IrValue *home = irb_alloc_stack(&b, ty_ref(w->cx, TY_REF_WEAK, w->OptObj), NULL);
    OP(&b, IR_STORE_REF_OP, AT(.flags = IR_F_INIT), param(&b, 0), home);
    IrValue *x = OP(&b, IR_LOAD_REF_OP, AT(.flags = IR_F_COPY), home);
    irb_destroy(&b, x);
    irb_destroy_addr(&b, home);
    irb_dealloc_stack(&b, home);
    irb_return(&b, NULL);
    return b.f;
}

/* An object lent as memory, and a case looked at in place. */
static IrFunc *lent(World *w) {
    IrFunc *look = fn(w, "look", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Choice, IR_INDIRECT_IN_GUARANTEED)}});
    IrFunc *look_obj = fn(w, "look_obj", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_INDIRECT_IN_GUARANTEED)}});
    IrB b = open(w, "lent", (SigText){0});
    IrValue *x = CALL0(&b, f_choice(w)), *home = irb_alloc_stack(&b, w->Choice, NULL);
    IrValue *view = irb_borrow(&b, x), *address = OP(&b, IR_STORE_BORROW_OP, AT(0), view, home);
    CALL(&b, look, address);
    CALL(&b, look_obj, OP(&b, IR_ENUM_DATA_ADDR_OP, AT(.decl = w->case_one), address));
    irb_end_borrow(&b, address);
    irb_end_borrow(&b, view);
    irb_dealloc_stack(&b, home);
    OP(&b, IR_END_LIFETIME_OP, AT(0), x);
    irb_return(&b, NULL);
    return b.f;
}

/* Before the program ends, one way cleans up and the other does not. */
static IrFunc *doomed(World *w) {
    IrB b = open(w, "doomed", (SigText){0});
    IrBlock *yes = irb_block(&b), *no = irb_block(&b), *end = irb_block(&b);
    IrValue *x = CALL0(&b, f_make(w)), *y = CALL0(&b, f_make(w));
    irb_cond_br(&b, condition(w, &b), no, yes);
    irb_at(&b, yes);
    irb_destroy(&b, x);
    irb_br(&b, end, NULL, 0);
    irb_at(&b, no);
    CALL(&b, f_use(w), x);
    irb_br(&b, end, NULL, 0);
    irb_at(&b, end);
    CALL(&b, f_use(w), y);
    irb_unreachable(&b);
    return b.f;
}

/* Raw IR copies what cannot be copied. */
static IrFunc *alone(World *w) {
    IrB b = open(w, "alone", (SigText){.params = {slot(w->Lone, IR_IN_GUARANTEED)}});
    irb_destroy(&b, irb_copy(&b, param(&b, 0)));
    irb_return(&b, NULL);
    b.f->stage = IR_RAW;
    return b.f;
}

static IrFunc *conversions(World *w) {
    const Ty *weak = ty_ref(w->cx, TY_REF_UNOWNED, w->Obj);
    IrB b = open(w, "conversions", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)}});
    IrValue *u = OP(&b, IR_REF_TO_UNOWNED_OP, AT(.ty = weak), param(&b, 0)), *kept = irb_copy(&b, u);
    irb_destroy(&b, OP(&b, IR_COPY_UNOWNED_OP, AT(0), kept));
    irb_destroy(&b, kept);
    OP(&b, IR_RETAIN_VALUE_OP, AT(0), param(&b, 0));
    IrValue *mine = OP(&b, IR_UNCHECKED_OWNERSHIP_OP, AT(.number = IR_OWNED), param(&b, 0));
    irb_return(&b, OP(&b, IR_DROP_DEINIT_OP, AT(0), mine));
    return b.f;
}

typedef IrFunc *Maker(World *w);
static Maker *const makers[] = {plain, paths, enums, throwing, stacked, closures, coroutine, calls_coroutine, waiting, opened, fields, foreign,
                                casts, raw, weak, lent, conversions, alone, doomed};
const uint32_t right_count = sizeof makers / sizeof *makers;
IrFunc *right_function(World *w, uint32_t n) { return makers[n](w); }

/* ---- Tools for breaking ---- */

static const char *breaking = "";

static void wrong_test(const char *what, const IrFunc *f) {
    OneText t = {.arena = f->module->cx->arena};
    ir_print_func(&t, f);
    printf("FAIL the test itself: %s: %s\n%s\n", breaking, what, t.items);
    exit(1);
}

static IrInst *find(const IrFunc *f, IrOp o, uint32_t nth) {
    for (uint32_t n = 0; n < f->blocks.count; n++)
        for (IrInst *i = f->blocks.items[n]->first; i; i = i->next)
            if (i->op == o && nth-- == 0) return i;
    wrong_test(ir_op_info[o].name, f);
    return NULL;
}

static void set_operand(IrInst *i, uint32_t n, IrValue *x) {
    if (n >= i->operand_count || !x) wrong_test(ir_op_info[i->op].name, i->block->func);
    edit_operand(i, n, x);
}

static void fewer_operands(IrInst *i) { i->operands[--i->operand_count]->uses--; }
static IrBlock *block(const IrFunc *f, uint32_t n) { return f->blocks.items[n]; }

/* ---- The breaks ---- */

#define BREAK(name) static void name(World *w, IrFunc *f)
#define FIND(o, nth) find(f, IR_##o##_OP, (nth))
#define UNUSED (void)w; (void)f

BREAK(count_uses) { UNUSED; FIND(COPY_VALUE, 0)->results[0]->uses++; }
BREAK(unlink_prev) { UNUSED; FIND(COPY_VALUE, 0)->prev = NULL; }
BREAK(same_number) { UNUSED; FIND(COPY_VALUE, 0)->results[0]->id = 0; }
BREAK(foreign_def) { UNUSED; FIND(COPY_VALUE, 0)->results[0]->def = FIND(APPLY, 0); }
BREAK(no_end) { UNUSED; edit_drop(FIND(RETURN, 0)); }
BREAK(two_ends) { UNUSED; edit_again(FIND(UNWIND, 0), FIND(UNWIND, 0)); }
BREAK(to_entry) { UNUSED; FIND(BR, 0)->at.succs[0].block = block(f, 0); }
BREAK(to_nowhere) { UNUSED; FIND(BR, 0)->at.succs[0].block = NULL; }
BREAK(other_function) { UNUSED; IrFunc *g = plain(w); FIND(BR, 0)->at.succs[0].block = g->blocks.items[0]; }
BREAK(other_value) { UNUSED; IrFunc *g = plain(w); set_operand(FIND(COPY_VALUE, 0), 0, g->blocks.items[0]->params.items[0]); }
BREAK(empty_block) { UNUSED; block(f, 1)->first = block(f, 1)->last = NULL; }

BREAK(result_type) { FIND(COPY_VALUE, 0)->results[0]->ty = w->Root; }
BREAK(unknown_type) { FIND(COPY_VALUE, 0)->results[0]->ty = ty_unknown(w->cx); }
BREAK(is_address) { UNUSED; FIND(COPY_VALUE, 0)->results[0]->is_addr = true; }
BREAK(owned_number) { UNUSED; FIND(INTEGER_LITERAL, 0)->results[0]->own = IR_OWNED; }
BREAK(owned_address) { UNUSED; FIND(ALLOC_STACK, 0)->results[0]->own = IR_OWNED; }
BREAK(copy_without_owner) { UNUSED; FIND(COPY_VALUE, 0)->results[0]->own = IR_GUARANTEED; }
BREAK(borrow_is_owned) { UNUSED; FIND(BEGIN_BORROW, 0)->results[0]->own = IR_OWNED; }
BREAK(formal_metatype) { FIND(INTEGER_LITERAL, 0)->results[0]->ty = ty_metatype(w->cx, w->Obj); }
BREAK(memory_only_value) { FIND(LOAD_REF, 0)->results[0]->ty = w->Exist; }
BREAK(entry_type) { block(f, 0)->params.items[0]->ty = w->Root; }
BREAK(entry_owner) { UNUSED; block(f, 0)->params.items[0]->own = IR_OWNED; }
BREAK(entry_missing) { UNUSED; block(f, 0)->params.count--; }
BREAK(open_later) { UNUSED; edit_move(FIND(ALLOC_STACK, 0), FIND(OPEN_EXISTENTIAL_ADDR, 0)); }
BREAK(opened_by_nobody) { UNUSED; f->opened_count = 0; }
BREAK(another_opened) { FIND(ALLOC_STACK, 0)->at.ty = ty_opened(w->cx, f->opened_count++, w->Exist); }

BREAK(no_type) { UNUSED; FIND(ALLOC_STACK, 0)->at.ty = NULL; }
BREAK(extra_attribute) { FIND(COPY_VALUE, 0)->at.ty = w->Obj; }
BREAK(no_function) { UNUSED; FIND(FUNCTION_REF, 0)->at.func = NULL; }
BREAK(no_operand) { UNUSED; fewer_operands(FIND(DESTROY_VALUE, 0)); }
BREAK(object_for_address) { UNUSED; set_operand(FIND(DESTROY_ADDR, 0), 0, block(f, 0)->params.items[0]); }
BREAK(address_for_object) { UNUSED; set_operand(FIND(DESTROY_VALUE, 0), 0, FIND(ALLOC_STACK, 0)->results[0]); }
BREAK(raw_too_late) { UNUSED; f->stage = IR_CANONICAL; }
BREAK(late_too_early) { UNUSED; IrInst *i = FIND(STORE, 0); i->op = IR_INIT_FLAG_SET_OP; i->at.flags = 0; f->stage = IR_RAW; }
BREAK(two_ways_to_load) { UNUSED; FIND(LOAD, 1)->at.flags |= IR_F_COPY; }
BREAK(no_way_to_store) { UNUSED; FIND(STORE, 1)->at.flags = 0; }
BREAK(trivial_store) { UNUSED; FIND(STORE, 1)->at.flags = IR_F_TRIVIAL; }
BREAK(number_not_trivial) { UNUSED; FIND(STORE, 0)->at.flags = IR_F_INIT; }
BREAK(wrong_flag) { UNUSED; FIND(STORE, 1)->at.flags |= IR_F_DYNAMIC; }
BREAK(store_other_type) { UNUSED; set_operand(FIND(STORE, 1), 1, FIND(ALLOC_STACK, 1)->results[0]); }
BREAK(foreign_field) { FIND(REF_ELEMENT_ADDR, 0)->at.decl = w->derived_fields[0]; }
BREAK(other_field) { FIND(STRUCT_EXTRACT, 0)->at.decl = w->trio_fields[2]; }
BREAK(part_missing) { UNUSED; fewer_operands(FIND(STRUCT, 0)); }
BREAK(no_such_element) { UNUSED; FIND(TUPLE_ELEMENT_ADDR, 0)->at.index = 7; }
BREAK(payload_missing) { FIND(ENUM, 1)->at.decl = w->case_one; }
BREAK(payload_extra) { FIND(ENUM, 0)->at.decl = w->case_none; }
BREAK(case_of_other) { FIND(ENUM, 1)->at.decl = w->nothing; }
BREAK(case_twice) { ((IrCase *)(uintptr_t)FIND(SWITCH_ENUM, 0)->at.cases)[1].decl = w->case_one; }
BREAK(cases_missing) {
    IrInst *i = FIND(SWITCH_ENUM, 1);
    ((IrCase *)(uintptr_t)i->at.cases)[1] = (IrCase){.decl = w->case_none};
}
BREAK(no_digits) { UNUSED; FIND(INTEGER_LITERAL, 0)->at.text = sv_empty(); }
BREAK(other_function_type) { FIND(FUNCTION_REF, 0)->at.func = f_use(w); }
BREAK(access_kind) { UNUSED; FIND(BEGIN_ACCESS, 0)->at.number = 9; }

BREAK(argument_missing) { UNUSED; fewer_operands(FIND(APPLY, 1)); }
BREAK(argument_type) { UNUSED; set_operand(FIND(APPLY, 1), 1, block(f, 0)->params.items[0]); }
BREAK(argument_borrowed) { UNUSED; set_operand(FIND(APPLY, 3), 1, block(f, 0)->params.items[0]); }
BREAK(call_of_number) { UNUSED; set_operand(FIND(APPLY, 0), 0, FIND(INTEGER_LITERAL, 0)->results[0]); }
BREAK(error_ignored) {
    IrInst *ref = FIND(FUNCTION_REF, 1);
    ref->at.func = f_try_use(w);
    ref->results[0]->ty = ty_lfunc(w->cx, ref->at.func->sig);
}
BREAK(nothing_to_throw) { UNUSED; FIND(APPLY, 0)->at.flags |= IR_F_NOTHROW; }
BREAK(await_forgotten) { UNUSED; FIND(APPLY, 0)->at.flags = 0; }
BREAK(await_for_nothing) { UNUSED; FIND(APPLY, 0)->at.flags = IR_F_AWAIT; }
BREAK(not_async) { SigText s = {.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}}; f->sig = make_sig(w, &s); }
BREAK(result_borrowed) { UNUSED; FIND(APPLY, 0)->results[0]->own = IR_GUARANTEED; }
BREAK(result_forgotten) { UNUSED; FIND(APPLY, 1)->results[0]->own = IR_NONE; }
BREAK(capture_borrowed) { UNUSED; set_operand(FIND(PARTIAL_APPLY, 1), 2, block(f, 0)->params.items[0]); }
BREAK(capture_missing) { UNUSED; fewer_operands(FIND(PARTIAL_APPLY, 0)); }
BREAK(closure_escapes) { UNUSED; FIND(PARTIAL_APPLY, 0)->at.flags = 0; }

BREAK(edge_missing) { UNUSED; IrInst *i = FIND(BR, 0); fewer_operands(i); i->at.succs[0].count = 0; }
BREAK(edge_type) { UNUSED; IrInst *i = FIND(BR, 0); set_operand(i, 0, block(f, 0)->params.items[1]); }
BREAK(edge_borrowed) { UNUSED; block(f, 1)->params.items[0]->own = IR_GUARANTEED; }
BREAK(edge_shifted) { UNUSED; FIND(COND_BR, 0)->at.succs[1].first = 1; }
BREAK(edge_lost) { UNUSED; IrInst *i = FIND(BR, 0); i->at.succs[0].first = 1; i->at.succs[0].count = 0; }
BREAK(one_successor) { UNUSED; FIND(COND_BR, 1)->at.succ_count = 1; }
BREAK(payload_dropped) { UNUSED; block(f, 2)->params.count = 0; }
BREAK(cast_param_type) { block(f, 1)->params.items[0]->ty = w->Root; }
BREAK(condition_is_number) { FIND(COND_BR, 0)->operands[0]->ty = w->Int64; }
BREAK(return_nothing) { UNUSED; fewer_operands(FIND(RETURN, 0)); }
BREAK(return_other) { SigText s = {.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Root, IR_OUT_OWNED)}}; f->sig = make_sig(w, &s); }
BREAK(return_borrowed) { UNUSED; set_operand(FIND(RETURN, 0), 0, block(f, 0)->params.items[0]); }
BREAK(cannot_throw) { SigText s = {.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_OUT_OWNED)}}; f->sig = make_sig(w, &s); }
BREAK(cannot_yield) { SigText s = {.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_OWNED)}}; f->sig = make_sig(w, &s); }

BREAK(use_before_made) { UNUSED; edit_move(FIND(COPY_VALUE, 0), FIND(FUNCTION_REF, 0)); }
BREAK(made_elsewhere) { UNUSED; set_operand(FIND(APPLY, 3), 0, FIND(FUNCTION_REF, 2)->results[0]); }

BREAK(destroyed_twice) { UNUSED; edit_again(FIND(DESTROY_VALUE, 0), FIND(DESTROY_VALUE, 0)); }
BREAK(leaked) { UNUSED; edit_drop(FIND(DESTROY_VALUE, 1)); }
BREAK(leaked_on_one_path) { UNUSED; edit_drop(FIND(DESTROY_VALUE, 0)); }
BREAK(used_after_end) { UNUSED; IrInst *i = FIND(APPLY, 1); set_operand(i, 1, FIND(COPY_VALUE, 0)->results[0]); edit_move(i, FIND(RETURN, 0)); }
BREAK(eaten_twice) { UNUSED; edit_again(FIND(APPLY, 3), FIND(RETURN, 0)); }
BREAK(eaten_in_loop) { UNUSED; set_operand(FIND(DESTROY_VALUE, 1), 0, FIND(APPLY, 0)->results[0]); }
BREAK(loop_loses) { UNUSED; edit_drop(FIND(DESTROY_VALUE, 1)); }
BREAK(borrow_not_ended) { UNUSED; edit_drop(FIND(END_BORROW, 0)); }
BREAK(borrow_ended_twice) { UNUSED; edit_again(FIND(END_BORROW, 0), FIND(END_BORROW, 0)); }
BREAK(borrow_used_after_end) { UNUSED; edit_move(FIND(END_BORROW, 0), FIND(APPLY, 1)); }
BREAK(end_of_parameter) { UNUSED; set_operand(FIND(END_BORROW, 0), 0, block(f, 0)->params.items[0]); }
BREAK(destroyed_while_borrowed) { UNUSED; IrInst *i = FIND(APPLY, 3); set_operand(i, 1, FIND(APPLY, 0)->results[0]); edit_move(FIND(END_BORROW, 0), FIND(RETURN, 0)); }
BREAK(captured_destroyed) { UNUSED; edit_move(FIND(DESTROY_VALUE, 0), FIND(DEALLOC_STACK, 0)); }
BREAK(escaped_destroyed) { UNUSED; edit_move(FIND(DESTROY_VALUE, 1), FIND(APPLY, 2)); }
BREAK(unowned_late) { UNUSED; IrInst *copy = FIND(COPY_VALUE, 0); IrValue *f0 = FIND(FUNCTION_REF, 0)->results[0];
                      ir_insert_before(copy, IR_APPLY_OP, &f0, 1, NULL, NULL, 0); }
BREAK(owner_for_view) { UNUSED; set_operand(FIND(SWITCH_ENUM, 1), 0, FIND(APPLY, 0)->results[0]); }
BREAK(part_after_whole) { UNUSED; edit_move(FIND(DESTROY_VALUE, 0), FIND(RETURN, 0)); set_operand(FIND(RETURN, 0), 0, FIND(DESTROY_VALUE, 0)->operands[0]); }

BREAK(slot_not_freed) { UNUSED; edit_drop(FIND(DEALLOC_STACK, 1)); }
BREAK(slot_freed_twice) { UNUSED; edit_again(FIND(DEALLOC_STACK, 0), FIND(DEALLOC_STACK, 0)); }
BREAK(slots_out_of_order) { UNUSED; edit_move(FIND(DEALLOC_STACK, 1), FIND(DEALLOC_STACK, 0)); }
BREAK(slot_used_after) { UNUSED; edit_move(FIND(DEALLOC_STACK, 0), FIND(LOAD, 0)); }
BREAK(free_a_part) { UNUSED; set_operand(FIND(DEALLOC_STACK, 1), 0, FIND(TUPLE_ELEMENT_ADDR, 0)->results[0]); }
BREAK(access_not_ended) { UNUSED; edit_drop(FIND(END_ACCESS, 0)); }
BREAK(access_used_after) { UNUSED; edit_move(FIND(END_ACCESS, 0), FIND(STORE, 2)); }
BREAK(written_while_lent) { UNUSED; edit_move(FIND(END_BORROW, 0), FIND(LOAD, 1)); }
BREAK(taken_while_lent) { UNUSED; edit_move(FIND(END_BORROW, 0), FIND(DESTRUCTURE_TUPLE, 0)); }
BREAK(token_not_ended) { UNUSED; edit_drop(FIND(END_APPLY, 0)); }
BREAK(token_ended_twice) { UNUSED; edit_again(FIND(END_APPLY, 0), FIND(END_APPLY, 0)); }
BREAK(yielded_used_after) { UNUSED; edit_move(FIND(END_APPLY, 0), FIND(STORE, 0)); }
BREAK(token_is_address) { UNUSED; set_operand(FIND(END_APPLY, 0), 0, FIND(BEGIN_APPLY, 0)->results[0]); }
BREAK(no_yield) {
    UNUSED;
    IrInst *i = FIND(YIELD, 0);
    fewer_operands(i);
    i->op = IR_BR_OP;
    i->at.succ_count = 1;
    i->at.succs[0].first = 0;
}
BREAK(two_yields) {
    IrInst *end = FIND(RETURN, 0);
    IrBlock *resume = block(f, 1);
    edit_drop(FIND(DESTROY_VALUE, 0));
    edit_drop(end);
    edit_again(FIND(YIELD, 0), end);
    resume->first = resume->last = end->prev;
    resume->first->next = resume->first->prev = NULL;
    resume->last->at.succs = ONE_NEW_N(w->cx->arena, IrSucc, 2);
    resume->last->at.succs[0] = (IrSucc){block(f, 2), 1, 0};
    resume->last->at.succs[1] = (IrSucc){block(f, 2), 1, 0};
}
BREAK(suspended_too_early) { UNUSED; edit_move(FIND(APPLY, 0), FIND(GET_CONTINUATION, 0)->next); }
BREAK(never_awaited) { UNUSED; edit_drop(FIND(AWAIT_CONTINUATION, 0)); IrB b = {.m = f->module, .f = f, .block = block(f, 0)}; irb_br(&b, block(f, 1), NULL, 0); }
BREAK(continuation_memory_gone) { UNUSED; edit_move(FIND(DEALLOC_STACK, 0), FIND(AWAIT_CONTINUATION, 0)); }

BREAK(loan_not_ended) { UNUSED; edit_drop(FIND(END_BORROW, 0)); }
BREAK(loan_used_after) { UNUSED; edit_move(FIND(END_BORROW, 0), FIND(APPLY, 1)); }
BREAK(lender_gone) { UNUSED; edit_move(FIND(END_BORROW, 1), FIND(END_BORROW, 0)); }
BREAK(loan_elsewhere) { UNUSED; set_operand(FIND(STORE_BORROW, 0), 1, FIND(STORE_BORROW, 0)->operands[0]); }
BREAK(lifetime_ends_twice) { UNUSED; edit_again(FIND(END_LIFETIME, 0), FIND(END_LIFETIME, 0)); }
BREAK(converted_wrongly) { UNUSED; FIND(UNCHECKED_OWNERSHIP, 0)->at.number = IR_GUARANTEED; }
BREAK(unknown_conversion) { UNUSED; FIND(UNCHECKED_OWNERSHIP, 0)->at.number = 7; }
BREAK(no_unowned_type) { FIND(REF_TO_UNOWNED, 0)->at.ty = w->Obj; }
BREAK(lone_value_copied) { UNUSED; f->stage = IR_CANONICAL; }
BREAK(doomed_but_used) { UNUSED; set_operand(FIND(APPLY, 4), 1, FIND(APPLY, 0)->results[0]); }
BREAK(doomed_returns) { UNUSED; block(f, 3)->last->op = IR_RETURN_OP; }
BREAK(noted_too_late) { UNUSED; FIND(DROP_DEINIT, 0)->op = IR_CHECK_NONCOPYABLE_OP; }

typedef struct Break {
    const char *name;
    Maker *make;
    void (*change)(World *w, IrFunc *f);
    const char *text;            /* part of the message */
} Break;

#define B(maker, change, text) {#change, maker, change, text}
static const Break breaks[] = {
    /* links */
    B(plain, count_uses, "uses but counts"), B(plain, unlink_prev, "not linked"), B(plain, same_number, "not the only one"),
    B(plain, foreign_def, "does not know where"), B(plain, no_end, "does not end"), B(coroutine, two_ends, "follows the end"),
    B(paths, to_entry, "entry block"), B(paths, to_nowhere, "no block"), B(paths, other_function, "no block"),
    B(plain, other_value, "no value of the function"), B(paths, empty_block, "empty"),
    /* types */
    B(plain, result_type, "types differ"), B(plain, unknown_type, "not known"), B(plain, is_address, "ownership"),
    B(stacked, owned_number, "trivial value"), B(stacked, owned_address, "cannot have ownership"),
    B(plain, copy_without_owner, "wrong ownership"), B(plain, borrow_is_owned, "wrong ownership"),
    B(stacked, formal_metatype, "formal type"), B(weak, memory_only_value, "only in memory"),
    B(plain, entry_type, "signature"), B(plain, entry_owner, "wrong ownership"), B(plain, entry_missing, ""),
    B(opened, open_later, "not valid here"), B(opened, opened_by_nobody, "never given out"), B(opened, another_opened, "nothing opens"),
    /* the table */
    B(stacked, no_type, "type is missing"), B(plain, extra_attribute, "does not belong"), B(plain, no_function, "function is missing"),
    B(stacked, no_operand, "do not fit"), B(weak, object_for_address, "must be an address"), B(stacked, address_for_object, "must be an object"),
    B(raw, raw_too_late, "before the initialization"), B(stacked, late_too_early, "after the initialization"),
    B(stacked, two_ways_to_load, "exactly one way"), B(stacked, no_way_to_store, "exactly one way"),
    B(stacked, trivial_store, "flag for trivial"), B(stacked, number_not_trivial, "flag for trivial"), B(stacked, wrong_flag, "no meaning"),
    B(stacked, store_other_type, "types differ"), B(fields, foreign_field, "another class"), B(fields, other_field, "does not fit"),
    B(fields, part_missing, "parts for"), B(stacked, no_such_element, "no such element"), B(enums, payload_missing, "payload"),
    B(enums, payload_extra, "payload"), B(enums, case_of_other, "another type"), B(enums, case_twice, "twice"),
    B(enums, cases_missing, "cases are missing"), B(stacked, no_digits, "digits"), B(plain, other_function_type, "not that of the function"),
    B(stacked, access_kind, "kind of access"),
    /* calls */
    B(plain, argument_missing, "arguments for"), B(closures, argument_type, ""), B(plain, argument_borrowed, "must be owned"),
    B(stacked, call_of_number, "no function"), B(plain, error_ignored, "error of the call"), B(plain, nothing_to_throw, "nothing to be thrown"),
    B(waiting, await_forgotten, "await"), B(plain, await_for_nothing, ""), B(waiting, not_async, "async function"),
    B(plain, result_borrowed, "wrong ownership"), B(stacked, result_forgotten, "wrong ownership"),
    B(closures, capture_borrowed, "must be owned"), B(closures, capture_missing, "do not add up"), B(closures, closure_escapes, "cannot escape"),
    /* edges and ways out */
    B(paths, edge_missing, "do not fill"), B(paths, edge_type, "another type"), B(paths, edge_borrowed, "another ownership"),
    B(paths, edge_shifted, "do not follow"), B(paths, edge_lost, ""), B(paths, one_successor, "successors instead"),
    B(enums, payload_dropped, "do not fill"), B(casts, cast_param_type, "another type"), B(paths, condition_is_number, ""),
    B(plain, return_nothing, "values for"), B(plain, return_other, "another type"), B(plain, return_borrowed, "must be owned"),
    B(throwing, cannot_throw, "does not throw"), B(coroutine, cannot_yield, "only a coroutine"),
    /* order */
    B(plain, use_before_made, "every path"), B(paths, made_elsewhere, "every path"),
    /* owners */
    B(stacked, destroyed_twice, "ends twice"), B(stacked, leaked, "never ended"), B(paths, leaked_on_one_path, "never ended"),
    B(plain, used_after_end, "after its end"), B(plain, eaten_twice, "ends twice"), B(paths, eaten_in_loop, ""),
    B(paths, loop_loses, "on this way"), B(plain, borrow_not_ended, "while it is borrowed"), B(plain, borrow_ended_twice, "ends twice"),
    B(plain, borrow_used_after_end, "after its end"), B(plain, end_of_parameter, "no borrow of its own"),
    B(plain, destroyed_while_borrowed, "while it is borrowed"), B(closures, captured_destroyed, "while it is borrowed"),
    B(closures, escaped_destroyed, "after its end"), B(foreign, unowned_late, "may be gone"), B(enums, owner_for_view, "wrong ownership"),
    B(fields, part_after_whole, ""),
    /* memory, tokens, coroutines, continuations */
    B(stacked, slot_not_freed, "still on the stack"), B(stacked, slot_freed_twice, "ends twice"), B(stacked, slots_out_of_order, "not the last one"),
    B(stacked, slot_used_after, "after its end"), B(stacked, free_a_part, "not on the stack"), B(stacked, access_not_ended, "while it is borrowed"),
    B(stacked, access_used_after, "after its end"), B(stacked, written_while_lent, "memory changes"), B(stacked, taken_while_lent, "memory changes"),
    B(calls_coroutine, token_not_ended, "still on the stack"), B(calls_coroutine, token_ended_twice, "ends twice"),
    B(calls_coroutine, yielded_used_after, "after its end"), B(calls_coroutine, token_is_address, "no token"),
    B(coroutine, no_yield, "without a yield"), B(coroutine, two_yields, "yields twice"),
    B(waiting, suspended_too_early, "before it awaits"), B(waiting, never_awaited, "while it is borrowed"),
    B(waiting, continuation_memory_gone, "while it is borrowed"),
    B(lent, loan_not_ended, "while it is borrowed"), B(lent, loan_used_after, "after its end"), B(lent, lender_gone, "while it is borrowed"),
    B(lent, loan_elsewhere, "must be an address"), B(lent, lifetime_ends_twice, "ends twice"),
    B(conversions, converted_wrongly, "wrong ownership"), B(conversions, unknown_conversion, "unknown kind"),
    B(alone, lone_value_copied, "cannot be copied"),
    B(doomed, doomed_but_used, "after its end"), B(doomed, doomed_returns, "never ended"),
    B(conversions, no_unowned_type, "types differ"), B(conversions, noted_too_late, "before the initialization"),
};

static int check_right(World *w, Maker *make) {
    uint32_t from = one_mark(w->cx);
    IrFunc *f = make(w);
    if (one_clean_since(w->cx, from) && ir_verify_func(w->m, f)) return 0;
    OneText t = {.arena = w->cx->arena};
    printf("FAIL a false alarm\n");
    print_refusals(w, from);
    ir_print_func(&t, f);
    printf("%s\n", t.items ? t.items : "");
    return 1;
}

static int check_break(World *w, const Break *b) {
    IrFunc *f = b->make(w);
    breaking = b->name;
    b->change(w, f);
    uint32_t from = one_mark(w->cx);
    bool ok = ir_verify_func(w->m, f);
    if (ok) { printf("FAIL %s was not found\n", b->name); return 1; }
    const char *text = w->cx->refusals.count > from ? w->cx->refusals.items[from].text : "";
    if (refused_with(w, from, ONE_WHY_BUG) && strstr(text, b->text)) return 0;
    printf("FAIL %s was found for another reason: %s\n", b->name, text);
    return 1;
}

int test_verify(void) {
    int bad = 0;
    uint32_t right = sizeof makers / sizeof *makers, wrong = sizeof breaks / sizeof *breaks;
    World *w = world_new();
    for (uint32_t n = 0; n < right; n++) bad += check_right(w, makers[n]);
    for (uint32_t n = 0; n < wrong; n++) bad += check_break(w, &breaks[n]);
    world_free(w);
    printf("verify: %u functions that are right, %u ways to break one, %d failures\n", right, wrong, bad);
    return bad;
}
