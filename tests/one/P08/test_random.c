/*
 * test_random.c: programs made at random, with branches, loops, throws and initializations in any order. Each is run as
 * RAW IR on many paths, goes through the initialization pass and is run again:
 *   accepted: no path of the RAW program did anything wrong, and every path still does the same;
 *   refused:  some path of the RAW program does something wrong.
 */
#include "world.h"

typedef enum Kind {
    K_VAR = 0, K_LET, K_VAR_TUPLE, K_BOX, K_OUT, K_STRUCT, K_STRUCT_DELEGATING, K_ROOT, K_DERIVED, K_DELEGATING, K_ACCESSOR, K_COUNT
} Kind;

typedef struct Thing { Kind kind; const Ty *ty; IrValue *home, *mark; bool box; } Thing;   /* home: what is given back at the end */

typedef struct Gen {
    World *w;
    IrB b;
    uint64_t random;
    Thing things[2];
    uint32_t thing_count, left;
    Kind kind;
} Gen;

static uint32_t pick(Gen *g, uint32_t n) {
    g->random = g->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(g->random >> 33) % n;
}

/* ---- Functions to call ---- */

static IrFunc *fn(World *w, const char *name, SigText s) { return declare(w, name, make_sig(w, &s), NULL); }
static IrFunc *fn_make(Gen *g, bool throws) {
    World *w = g->w;
    if (throws) return fn(w, "try_make", (SigText){.rep = IR_REP_THIN, .results = {slot(w->Obj, IR_OUT_OWNED)}, .error = slot(w->Obj, IR_OUT_OWNED)});
    return fn(w, "make", (SigText){.rep = IR_REP_THIN, .results = {slot(w->Obj, IR_OUT_OWNED)}});
}
static IrFunc *fn_number(Gen *g) { return fn(g->w, "number", (SigText){.rep = IR_REP_THIN, .results = {slot(g->w->Int64, IR_OUT_TRIVIAL)}}); }
static IrFunc *fn_cond(Gen *g) { return fn(g->w, "cond", (SigText){.rep = IR_REP_THIN, .results = {slot(g->w->Int1, IR_OUT_TRIVIAL)}}); }
static IrFunc *fn_use(Gen *g) { return fn(g->w, "use", (SigText){.rep = IR_REP_THIN, .params = {slot(g->w->Obj, IR_IN_GUARANTEED)}}); }
static IrFunc *fn_address(Gen *g, const char *name, const Ty *ty, IrConv conv) {
    SigText s = {.rep = IR_REP_THIN};
    if (conv == IR_INDIRECT_OUT) s.results[0] = slot(ty, conv); else s.params[0] = slot(ty, conv);
    return fn(g->w, one_printf(g->w->cx->arena, "%s_%u", name, ty->id), s);
}

/* ---- Pieces of memory ---- */

typedef struct Place { IrValue *address, *borrow; const Ty *ty; } Place;

static bool is_class_kind(Kind k) { return k == K_ROOT || k == K_DERIVED || k == K_DELEGATING; }
static bool is_self_var(Kind k) { return k == K_DERIVED || k == K_DELEGATING; }

static IrValue *borrow_self(Gen *g, const Thing *t) {
    return t->kind == K_ROOT ? irb_borrow(&g->b, t->mark) : irb_load_borrow(&g->b, t->mark);
}

static Place part(Gen *g, Place p, uint32_t n) {
    World *w = g->w;
    if (ty_is(p.ty, TY_TUPLE)) {
        p.ty = p.ty->as.tuple.elems[n % p.ty->as.tuple.count].type;
        p.address = op(&g->b, IR_TUPLE_ELEMENT_ADDR_OP, (IrAttrs){.index = n % 2}, 1, &p.address);
        return p;
    }
    DclList fields;
    if (!ty_decl(p.ty) || ty_decl(p.ty)->kind != DCL_STRUCT || !dcl_fields(w->cx, ty_decl(p.ty), &fields)) return p;
    const Dcl *f = fields.items[n % fields.count];
    p.ty = dcl_type(w->cx, f);
    p.address = op(&g->b, IR_STRUCT_ELEMENT_ADDR_OP, (IrAttrs){.decl = f}, 1, &p.address);
    return p;
}

/* All of it or some part of it. */
static Place some_place(Gen *g, const Thing *t) {
    Place p = {.address = t->mark, .ty = t->ty};
    if (is_class_kind(t->kind)) {
        DclList fields;
        dcl_fields(g->w->cx, ty_decl(t->ty), &fields);
        const Dcl *f = fields.items[pick(g, fields.count)];
        p.borrow = borrow_self(g, t);
        p.address = op(&g->b, IR_REF_ELEMENT_ADDR_OP, (IrAttrs){.decl = f}, 1, &p.borrow);
        p.ty = dcl_type(g->w->cx, f);
        if (!pick(g, 2)) return p;
    }
    for (uint32_t depth = pick(g, 3); depth; depth--) p = part(g, p, pick(g, 8));
    return p;
}

static void done(Gen *g, Place p) { if (p.borrow) irb_end_borrow(&g->b, p.borrow); }

static IrValue *new_value(Gen *g, const Ty *ty) {
    if (ty == g->w->Obj) return CALL0(&g->b, fn_make(g, false));
    if (ty == g->w->Int64) return CALL0(&g->b, fn_number(g));
    IrValue *parts[8];
    if (ty_is(ty, TY_TUPLE)) {
        for (uint32_t n = 0; n < ty->as.tuple.count; n++) parts[n] = new_value(g, ty->as.tuple.elems[n].type);
        return irb_tuple(&g->b, ty, parts, ty->as.tuple.count);
    }
    DclList fields;
    dcl_fields(g->w->cx, ty_decl(ty), &fields);
    for (uint32_t n = 0; n < fields.count; n++) parts[n] = new_value(g, dcl_type(g->w->cx, fields.items[n]));
    return irb_struct(&g->b, ty, parts, fields.count);
}

/* ---- Ways out ---- */

static void give_back(Gen *g, const Thing *t, bool returns) {
    if (t->kind == K_OUT) { if (!returns) irb_destroy_addr(&g->b, t->mark); return; }
    if (t->box) { OP(&g->b, IR_DESTROY_VALUE_OP, AT(0), t->home); return; }
    if (t->kind == K_ROOT) { if (!returns) OP(&g->b, IR_DESTROY_VALUE_OP, AT(0), t->mark); return; }
    irb_destroy_addr(&g->b, t->mark);
    irb_dealloc_stack(&g->b, t->home);
}

static bool returns_self(Kind k) { return k >= K_STRUCT; }

static void leave(Gen *g, bool returns) {
    const Thing *self = &g->things[0];
    IrValue *result = returns ? NULL : CALL0(&g->b, fn_make(g, false));
    if (returns && self->kind == K_ROOT) result = self->mark;
    else if (returns && returns_self(self->kind)) result = irb_load(&g->b, self->mark, IR_F_COPY);
    for (uint32_t n = g->thing_count; n-- > 0;) give_back(g, &g->things[n], returns);
    if (returns) irb_return(&g->b, result); else irb_throw(&g->b, result);
}

/* ---- Statements ---- */

static void statements(Gen *g, uint32_t count);

static IrValue *condition(Gen *g) { return CALL0(&g->b, fn_cond(g)); }

static void assign_new(Gen *g, const Thing *t, bool whole) {
    if (whole && is_class_kind(t->kind)) return;
    if (!pick(g, 5)) {
        IrBlock *error;
        Tried tried = try_call(&g->b, fn_make(g, true), 0, NULL);
        error = tried.error;
        IrBlock *normal = g->b.block;
        irb_at(&g->b, error);
        for (uint32_t n = g->thing_count; n-- > 0;) give_back(g, &g->things[n], false);
        irb_throw(&g->b, tried.thrown);
        irb_at(&g->b, normal);
        Place p = some_place(g, t);
        if (p.ty == g->w->Obj) irb_assign(&g->b, tried.result, p.address);
        else { irb_destroy(&g->b, tried.result); irb_assign(&g->b, new_value(g, p.ty), p.address); }
        done(g, p);
        return;
    }
    if (whole) { irb_assign(&g->b, new_value(g, t->ty), t->mark); return; }
    Place p = some_place(g, t);
    irb_assign(&g->b, new_value(g, p.ty), p.address);
    done(g, p);
}

static void assign_all(Gen *g, const Thing *t) {
    if (!is_class_kind(t->kind)) { assign_new(g, t, true); return; }
    DclList fields;
    dcl_fields(g->w->cx, ty_decl(t->ty), &fields);
    for (uint32_t n = 0; n < fields.count; n++) {
        IrValue *x = new_value(g, dcl_type(g->w->cx, fields.items[n])), *self = borrow_self(g, t);
        irb_assign(&g->b, x, op(&g->b, IR_REF_ELEMENT_ADDR_OP, (IrAttrs){.decl = fields.items[n]}, 1, &self));
        irb_end_borrow(&g->b, self);
    }
}

static void assign_through_memory(Gen *g, const Thing *t) {
    Place p = some_place(g, t);
    if (!pick(g, 4) && t->kind != K_STRUCT_DELEGATING) {
        CALL(&g->b, fn_address(g, "fill", p.ty, IR_INDIRECT_OUT), p.address);           /* only right if nothing is there */
    } else {
        IrValue *temp = irb_alloc_stack(&g->b, p.ty, NULL);
        CALL(&g->b, fn_address(g, "fill", p.ty, IR_INDIRECT_OUT), temp);
        irb_copy_addr(&g->b, temp, p.address, IR_F_TAKE);
        irb_dealloc_stack(&g->b, temp);
    }
    done(g, p);
}

static void read_some(Gen *g, const Thing *t) {
    Place p = some_place(g, t);
    uint32_t how = pick(g, 3);
    if (how == 0 && p.ty == g->w->Obj) {
        IrValue *x = irb_load(&g->b, p.address, IR_F_COPY);
        CALL(&g->b, fn_use(g), x);
        irb_destroy(&g->b, x);
    } else if (how == 1) {
        CALL(&g->b, fn_address(g, "change", p.ty, IR_INDIRECT_INOUT), p.address);
    } else {
        CALL(&g->b, fn_address(g, "look", p.ty, IR_INDIRECT_IN_GUARANTEED), p.address);
    }
    done(g, p);
}

/* super.init or self.init of a class; self.init of a struct is an ordinary assignment of all of it. */
static void init_self(Gen *g, const Thing *t) {
    World *w = g->w;
    bool super = t->kind == K_DERIVED, throws = pick(g, 2);
    const Ty *ty = super ? w->Root : t->ty;
    const Dcl *decl = super || t->ty == w->Root ? w->root_init : w->derived_init;
    SigText s = {.rep = IR_REP_METHOD, .params = {slot(ty, IR_IN_OWNED)}, .results = {slot(ty, IR_OUT_OWNED)}};
    if (throws) s.error = slot(w->Obj, IR_OUT_OWNED);
    IrFunc *f = declare(w, one_printf(w->cx->arena, "%sinit_%u", throws ? "try_" : "", ty->id), make_sig(w, &s), decl);
    IrValue *self = irb_load(&g->b, t->mark, IR_F_TAKE);
    if (super) self = op(&g->b, IR_UPCAST_OP, (IrAttrs){.ty = ty}, 1, &self);
    if (throws) {
        Tried tried = try_call(&g->b, f, 1, &self);
        irb_at(&g->b, tried.error);
        for (uint32_t n = g->thing_count; n-- > 0;) give_back(g, &g->things[n], false);
        irb_throw(&g->b, tried.thrown);
        irb_at(&g->b, tried.normal);
        self = tried.result;
    } else {
        self = CALL(&g->b, f, self);
    }
    if (super) self = op(&g->b, IR_UNCHECKED_REF_CAST_OP, (IrAttrs){.ty = t->ty}, 1, &self);
    irb_store(&g->b, self, t->mark, IR_F_INIT);
}

static void with_accessor(Gen *g, const Thing *t) {
    World *w = g->w;
    IrSlotTy meta = {0};
    if (pick(g, 2)) meta = slot(ty_metatype_as(w->cx, ty_metatype(w->cx, w->Acc), TY_META_THIN), IR_IN_TRIVIAL);
    IrFunc *init = fn(w, meta.ty ? "init_accessor_of_type" : "init_accessor", (SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_OWNED), slot(w->Obj, IR_INDIRECT_INOUT), meta},
                                                    .results = {slot(w->Obj, IR_INDIRECT_OUT), slot(w->Obj, IR_INDIRECT_OUT)}});
    IrFunc *set = fn(w, "setter", (SigText){.rep = IR_REP_METHOD, .params = {slot(w->Obj, IR_IN_OWNED), slot(w->Acc, IR_INDIRECT_INOUT)}});
    IrValue *x = new_value(g, w->Obj);
    OP(&g->b, IR_ASSIGN_OR_INIT_OP, AT(.decl = w->acc_w, .func = init, .func2 = set), x, t->mark);
}

static void branch(Gen *g) {
    IrBlock *yes = irb_block(&g->b), *no = irb_block(&g->b), *on = irb_block(&g->b);
    bool leaves = !pick(g, 4);
    irb_cond_br(&g->b, condition(g), yes, no);
    irb_at(&g->b, yes);
    statements(g, 1 + pick(g, 3));
    if (leaves) leave(g, g->thing_count == 1 && g->kind != K_OUT && pick(g, 2));
    else irb_br(&g->b, on, NULL, 0);
    irb_at(&g->b, no);
    if (pick(g, 2)) statements(g, 1 + pick(g, 3));
    irb_br(&g->b, on, NULL, 0);
    irb_at(&g->b, on);
}

static void loop(Gen *g) {
    IrBlock *head = irb_block(&g->b), *body = irb_block(&g->b), *on = irb_block(&g->b);
    irb_br(&g->b, head, NULL, 0);
    irb_at(&g->b, head);
    irb_cond_br(&g->b, condition(g), body, on);
    irb_at(&g->b, body);
    statements(g, 1 + pick(g, 3));
    irb_br(&g->b, head, NULL, 0);
    irb_at(&g->b, on);
}

static void statement(Gen *g) {
    const Thing *t = &g->things[pick(g, g->thing_count)];
    switch (pick(g, 12)) {
    case 0: case 1: case 2: assign_new(g, t, false); return;
    case 3: assign_all(g, t); return;
    case 4: assign_through_memory(g, t); return;
    case 5: case 6: read_some(g, t); return;
    case 7: case 8: branch(g); return;
    case 9: loop(g); return;
    case 10:
        if (is_self_var(t->kind)) init_self(g, t);
        else if (t->kind == K_ACCESSOR) with_accessor(g, t);
        return;
    default: irb_destroy(&g->b, new_value(g, g->w->Obj)); return;
    }
}

static void statements(Gen *g, uint32_t count) {
    for (; count && g->left; count--, g->left--) statement(g);
}

/* ---- One program ---- */

static const Ty *type_of(const World *w, Kind k) {
    switch (k) {
    case K_VAR: case K_LET: return w->Obj;
    case K_VAR_TUPLE: case K_BOX: case K_OUT: return w->Nested;
    case K_STRUCT: case K_STRUCT_DELEGATING: return w->Trio;
    case K_ROOT: return w->Root;
    case K_ACCESSOR: return w->Acc;
    default: return w->Derived;
    }
}

static IrB open_function(World *w, Kind k, const Ty *ty, const char *name) {
    SigText s = {.rep = IR_REP_THIN, .error = slot(w->Obj, IR_OUT_OWNED)};
    const Dcl *decl = k == K_ROOT ? w->root_init : is_self_var(k) ? w->derived_init : NULL;
    if (k == K_OUT) s.results[0] = slot(ty, IR_INDIRECT_OUT);
    if (returns_self(k)) s.results[0] = slot(ty, IR_OUT_OWNED);
    if (is_class_kind(k)) s.params[0] = slot(ty, IR_IN_OWNED);
    return begin(w, name, make_sig(w, &s), decl);
}

static void add_thing(Gen *g, Kind k) {
    static const uint8_t marks[K_COUNT] = {IR_UNINIT_VAR, IR_UNINIT_VAR, IR_UNINIT_VAR, IR_UNINIT_VAR, IR_UNINIT_OUT, IR_UNINIT_ROOT_SELF,
        IR_UNINIT_DELEGATING_SELF, IR_UNINIT_ROOT_SELF, IR_UNINIT_DERIVED_SELF, IR_UNINIT_DELEGATING_SELF, IR_UNINIT_ROOT_SELF};
    World *w = g->w;
    Thing t = {.kind = k, .ty = type_of(w, k)};
    IrValue *memory;
    if (k == K_OUT || k == K_ROOT) memory = param(&g->b, 0);
    else {
        t.box = k == K_BOX || !pick(g, 3);
        t.home = memory = t.box ? irb_alloc_box(&g->b, t.ty, NULL) : irb_alloc_stack(&g->b, t.ty, NULL);
    }
    const Dcl *var = k == K_LET ? w->a_let : k == K_VAR ? w->a_var : NULL;
    if (t.box && pick(g, 2)) {                        /* the mark on the box, as the stock compiler has it */
        t.home = irb_mark_uninit(&g->b, t.home, (IrUninit)marks[k], var);
        t.mark = irb_project_box(&g->b, t.home, t.ty);
    } else {
        if (t.box) memory = irb_project_box(&g->b, t.home, t.ty);
        t.mark = irb_mark_uninit(&g->b, memory, (IrUninit)marks[k], var);
    }
    if (is_self_var(k)) irb_store(&g->b, param(&g->b, 0), t.mark, IR_F_INIT);
    g->things[g->thing_count++] = t;
}

IrFunc *random_function(World *w, uint64_t seed, uint32_t number) {
    Gen g = {.w = w, .random = seed, .left = 14};
    for (int n = 0; n < 4; n++) pick(&g, 2);
    Kind k = g.kind = (Kind)pick(&g, K_COUNT);
    g.b = open_function(w, k, type_of(w, k), one_printf(w->cx->arena, "f%u", number));
    IrBlock *again = NULL;
    if (k <= K_BOX && !pick(&g, 4)) {                 /* the memory is made anew in each round */
        again = irb_block(&g.b);
        irb_br(&g.b, again, NULL, 0);
        irb_at(&g.b, again);
    }
    add_thing(&g, k);
    if (!pick(&g, 3)) add_thing(&g, (Kind)pick(&g, K_VAR_TUPLE + 1));
    if (pick(&g, 2)) assign_all(&g, &g.things[0]);
    statements(&g, 1 + pick(&g, 6));
    if (pick(&g, 4)) assign_all(&g, &g.things[0]);
    if (is_self_var(k) && pick(&g, 6)) init_self(&g, &g.things[0]);
    g.left = 4;
    statements(&g, pick(&g, 3));
    if (again) {
        for (uint32_t n = g.thing_count; n-- > 0;) give_back(&g, &g.things[n], true);
        g.thing_count = 0;
        IrBlock *out = irb_block(&g.b);
        irb_cond_br(&g.b, condition(&g), again, out);
        irb_at(&g.b, out);
        irb_return(&g.b, NULL);
    } else {
        leave(&g, true);
    }
    return g.b.f;
}

/* ---- Looking at one program ---- */

enum { PATHS = 48, MORE_PATHS = 100000 };

typedef struct Tally { uint32_t accepted, refused, unconfirmed, unsupported, paths; } Tally;

static int complain(const World *w, IrFunc *f, uint64_t seed, const char *what, const char *detail) {
    OneText t = {.arena = w->cx->arena};
    printf("FAIL program %llu %s: %s %s\n", (unsigned long long)seed, f->symbol, what, detail);
    ir_print_func(&t, f);
    printf("%s\n", t.items ? t.items : "");
    return 1;
}

static bool some_path_fails(World *w, const IrFunc *f) {
    for (uint32_t p = 0; p < MORE_PATHS; p++) {
        Run r = run_function(w, f, p);
        bool bad = r.error[0] != 0;
        run_free(&r);
        if (bad) return true;
    }
    return false;
}

static int check_accepted(World *w, IrFunc *f, uint64_t seed, const Run *before) {
    uint32_t from = one_mark(w->cx);
    if (!ir_verify_func(w->m, f)) { print_refusals(w, from); return complain(w, f, seed, "is not valid after the pass", ""); }
    for (uint32_t p = 0; p < PATHS; p++) {
        if (before[p].error[0]) return complain(w, f, seed, "was accepted, but", before[p].error);
        if (before[p].given_up) continue;
        Run after = run_function(w, f, p);
        bool same = !after.error[0] && !strcmp(after.trace, before[p].trace);
        if (!same) printf("  path %u\n  before %s\n  after  %s\n", p, before[p].trace, after.trace);
        int bad = same ? 0 : complain(w, f, seed, "behaves in another way after the pass", after.error);
        run_free(&after);
        if (bad) return bad;
    }
    return 0;
}

static int check_program(World *w, uint64_t seed, uint32_t number, Tally *tally) {
    uint32_t from = one_mark(w->cx);
    IrFunc *f = random_function(w, seed, number);
    if (!one_clean_since(w->cx, from) || !ir_verify_func(w->m, f)) {
        print_refusals(w, from);
        return complain(w, f, seed, "is not valid before the pass", "");
    }
    Run before[PATHS];
    int bad = 0;
    for (uint32_t p = 0; p < PATHS; p++) { before[p] = run_function(w, f, p); tally->paths += !before[p].given_up; }
    if (ir_init_pass(w->m, f)) {
        tally->accepted++;
        bad = check_accepted(w, f, seed, before);
    } else if (refused_with(w, from, ONE_WHY_UNSUPPORTED)) {
        tally->unsupported++;
    } else {
        tally->refused++;
        if (!some_path_fails(w, f)) {
            tally->unconfirmed++;
            print_refusals(w, from);
            bad = complain(w, f, seed, "was refused, but no path fails", "");
        }
    }
    for (uint32_t p = 0; p < PATHS; p++) run_free(&before[p]);
    return bad;
}

int test_random(uint32_t programs, uint64_t seed) {
    static const uint32_t in_world = 50;
    Tally t = {0};
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3;) {
        World *w = world_new();
        for (uint32_t k = 0; k < in_world && n < programs && bad < 3; k++, n++) bad += check_program(w, seed + n, k, &t);
        world_free(w);
    }
    printf("random: %u accepted, %u refused, %u refused without a failing path, %u not supported, %u paths compared, %d failures\n",
           t.accepted, t.refused, t.unconfirmed, t.unsupported, t.paths, bad);
    return bad;
}
