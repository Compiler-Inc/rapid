/*
 * test_init.c: programs written by hand for the initialization pass, each with the reason why it is refused or with
 * what must be in the function afterwards.
 */
#include "world.h"

static IrFunc *fn(World *w, const char *name, SigText s) {
    s.rep = IR_REP_THIN;
    return declare(w, name, make_sig(w, &s), NULL);
}
static IrValue *obj(World *w, IrB *b) { return CALL0(b, fn(w, "make", (SigText){.results = {slot(w->Obj, IR_OUT_OWNED)}})); }

typedef struct Var { IrValue *home, *mark; } Var;
static Var var(World *w, IrB *b, const Ty *ty, IrUninit kind, const Dcl *decl) {
    (void)w;
    IrValue *home = irb_alloc_stack(b, ty, NULL);
    return (Var){home, irb_mark_uninit(b, home, kind, decl)};
}
static void drop(IrB *b, Var v) {
    if (!v.home) return;        /* the caller owns an inout parameter */
    irb_destroy_addr(b, v.mark);
    irb_dealloc_stack(b, v.home);
}

static void let_twice(World *w, IrB *b) {
    Var v = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_let);
    irb_assign(b, obj(w, b), v.mark);
    irb_assign(b, obj(w, b), v.mark);
    drop(b, v);
    irb_return(b, NULL);
}

static void read_unset(World *w, IrB *b) {
    Var v = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_var);
    irb_destroy(b, irb_load(b, v.mark, IR_F_COPY));
    drop(b, v);
    irb_return(b, NULL);
}

static IrValue *no_copies(IrB *b, IrValue *x) { return OP(b, IR_CHECK_NONCOPYABLE_OP, AT(.number = IR_MOVE_ALL), x); }

/* A place inside a marked Optional can be read repeatedly. Nothing may empty it behind the mark. */
static IrValue *payload(World *w, IrB *b, Var *v, IrOp projection) {
    if (b->f->sig->param_count) {
        *v = (Var){.mark = no_copies(b, param(b, 0))};
    } else {
        *v = var(w, b, w->OptObj, IR_UNINIT_VAR, w->a_let);
        irb_assign(b, OP(b, IR_ENUM_OP, AT(.ty = w->OptObj, .decl = w->some), obj(w, b)), v->mark);
    }
    return OP(b, projection, AT(.decl = w->some), v->mark);
}

static void read_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    irb_destroy(b, irb_load(b, inside, IR_F_COPY));
    irb_destroy(b, irb_load(b, v.mark, IR_F_COPY));
    drop(b, v);
    irb_return(b, NULL);
}

static void project_taken_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_TAKE_ENUM_DATA_ADDR_OP);
    irb_destroy(b, irb_load(b, inside, IR_F_COPY));
    drop(b, v);
    irb_return(b, NULL);
}

static void take_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    irb_destroy(b, irb_load(b, inside, IR_F_TAKE));
    drop(b, v);
    irb_return(b, NULL);
}

static void change_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    irb_assign(b, obj(w, b), inside);
    drop(b, v);
    irb_return(b, NULL);
}

static void close_over_payload(World *w, IrB *b, bool stack) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    IrFunc *body = fn(w, "body", (SigText){.params = {slot(w->Obj, IR_INDIRECT_IN_GUARANTEED)}});
    const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THICK, .noescape = stack});
    IrValue *closure = OP(b, IR_PARTIAL_APPLY_OP, AT(.sig = sig, .flags = stack ? IR_F_ON_STACK : 0), irb_func_ref(b, body), inside);
    if (stack) {
        OP(b, IR_APPLY_OP, AT(0), closure);
        irb_dealloc_stack(b, closure);
    } else irb_destroy(b, closure);
    drop(b, v);
    irb_return(b, NULL);
}
static void capture_payload(World *w, IrB *b) { close_over_payload(w, b, false); }
static void borrow_payload(World *w, IrB *b) { close_over_payload(w, b, true); }

static void cast_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    IrValue *to = irb_alloc_stack(b, w->Root, NULL);
    OP(b, IR_UNCONDITIONAL_CAST_OP, AT(.ty = w->Obj, .ty2 = w->Root), inside, to);
    irb_destroy_addr(b, to);
    irb_dealloc_stack(b, to);
    drop(b, v);
    irb_return(b, NULL);
}

static void try_cast_payload(World *w, IrB *b, bool copy) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    IrValue *to = irb_alloc_stack(b, w->Root, NULL);
    IrSucc way[2] = {{irb_block(b), 2, 0}, {irb_block(b), 2, 0}};
    OP(b, IR_CHECKED_CAST_ADDR_BR_OP, AT(.ty = w->Obj, .ty2 = w->Root, .number = copy ? IR_CAST_COPY : IR_CAST_TAKE_ON_SUCCESS,
                                        .succs = way, .succ_count = 2), inside, to);
    for (int n = 0; n < 2; n++) {
        irb_at(b, way[n].block);
        if (!n) irb_destroy_addr(b, to);
        irb_dealloc_stack(b, to);
        drop(b, v);
        irb_return(b, NULL);
    }
}
static void cast_copy(World *w, IrB *b) { try_cast_payload(w, b, true); }
static void cast_take(World *w, IrB *b) { try_cast_payload(w, b, false); }

/* A checked copy preserves the source, but on success it initializes the destination. */
static void cast_into_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    IrValue *from = irb_alloc_stack(b, w->Root, NULL);
    irb_store(b, CALL0(b, fn(w, "make_root", (SigText){.results = {slot(w->Root, IR_OUT_OWNED)}})), from, IR_F_INIT);
    IrValue *open = irb_begin_access(b, inside, IR_ACCESS_MODIFY, false);
    IrSucc way[2] = {{irb_block(b), 2, 0}, {irb_block(b), 2, 0}};
    OP(b, IR_CHECKED_CAST_ADDR_BR_OP, AT(.ty = w->Root, .ty2 = w->Obj, .number = IR_CAST_COPY,
                                        .succs = way, .succ_count = 2), from, open);
    for (int n = 0; n < 2; n++) {
        irb_at(b, way[n].block);
        irb_end_access(b, open);
        irb_destroy_addr(b, from);
        irb_dealloc_stack(b, from);
        drop(b, v);
        irb_return(b, NULL);
    }
}

static void resume_into_payload(World *w, IrB *b) {
    Var v;
    IrValue *inside = payload(w, b, &v, IR_ENUM_DATA_ADDR_OP);
    IrValue *k = OP(b, IR_GET_CONTINUATION_OP, AT(.ty = w->Obj), inside);
    IrSucc to = {irb_block(b), 1, 0};
    OP(b, IR_AWAIT_CONTINUATION_OP, AT(.succs = &to, .succ_count = 1), k);
    irb_at(b, to.block);
    drop(b, v);
    irb_return(b, NULL);
}

static void self_too_early(World *w, IrB *b) {
    Var v = var(w, b, w->Pair, IR_UNINIT_ROOT_SELF, NULL);
    irb_assign(b, obj(w, b), irb_field(b, v.mark, w->pair_x));
    irb_destroy(b, irb_load(b, v.mark, IR_F_COPY));
    drop(b, v);
    irb_return(b, NULL);
}

static void let_property_twice(World *w, IrB *b) {
    Var v = var(w, b, w->Trio, IR_UNINIT_ROOT_SELF, NULL);
    for (int n = 0; n < 2; n++) irb_assign(b, obj(w, b), irb_field(b, v.mark, w->trio_fields[1]));
    drop(b, v);
    irb_return(b, NULL);
}

/* Memory that a throwing call fills is empty where it threw. */
static void filled_or_thrown(World *w, IrB *b) {
    IrFunc *f = fn(w, "try_fill", (SigText){.results = {slot(w->Obj, IR_INDIRECT_OUT)}, .error = slot(w->Error, IR_OUT_OWNED)});
    Var v = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_let);
    Tried t = try_call(b, f, 1, &v.mark);
    drop(b, v);
    irb_return(b, NULL);
    irb_at(b, t.error);
    drop(b, v);
    irb_destroy(b, t.thrown);
    irb_return(b, NULL);
}

static void two_vars(World *w, IrB *b) {
    Var x = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_var), y = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_let);
    irb_assign(b, obj(w, b), x.mark);
    irb_assign(b, obj(w, b), y.mark);
    irb_assign(b, obj(w, b), x.mark);
    drop(b, y);
    drop(b, x);
    irb_return(b, NULL);
}

static void set_sometimes(World *w, IrB *b) {
    IrFunc *f = fn(w, "cond", (SigText){.results = {slot(w->Int1, IR_OUT_TRIVIAL)}});
    IrBlock *yes = irb_block(b), *next = irb_block(b);
    Var x = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_var);
    irb_cond_br(b, CALL0(b, f), yes, next);
    irb_at(b, yes);
    irb_assign(b, obj(w, b), x.mark);
    irb_br(b, next, NULL, 0);
    irb_at(b, next);
    drop(b, x);
    irb_return(b, NULL);
}

static void weak_property(World *w, IrB *b) {
    Var v = var(w, b, w->Holder, IR_UNINIT_ROOT_SELF, NULL);
    for (int n = 0; n < 2; n++) {
        IrValue *x = OP(b, IR_ENUM_OP, AT(.ty = w->OptObj, .decl = w->some), obj(w, b));
        OP(b, IR_STORE_REF_OP, AT(.flags = IR_F_ASSIGN), x, irb_field(b, v.mark, w->holder_w));
        irb_destroy(b, x);
    }
    drop(b, v);
    irb_return(b, NULL);
}

static void cast(World *w, IrB *b) {
    IrValue *from = irb_alloc_stack(b, w->Root, NULL);
    irb_store(b, CALL0(b, fn(w, "make_root", (SigText){.results = {slot(w->Root, IR_OUT_OWNED)}})), from, IR_F_INIT);
    Var v = var(w, b, w->Derived, IR_UNINIT_VAR, w->a_let);
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    IrSucc to[2] = {{yes, 2, 0}, {no, 2, 0}};
    OP(b, IR_CHECKED_CAST_ADDR_BR_OP, AT(.ty = w->Root, .ty2 = w->Derived, .number = IR_CAST_TAKE_ALWAYS, .succs = to, .succ_count = 2), from, v.mark);
    irb_at(b, yes);
    drop(b, v);
    irb_dealloc_stack(b, from);
    irb_return(b, NULL);
    irb_at(b, no);
    drop(b, v);
    irb_dealloc_stack(b, from);
    irb_return(b, NULL);
}

static void actor(World *w, IrB *b) {
    IrValue *self = irb_mark_uninit(b, param(b, 0), IR_UNINIT_ROOT_SELF, NULL);
    IrValue *in = irb_borrow(b, self);
    irb_assign(b, obj(w, b), irb_field(b, in, w->act_e));
    irb_end_borrow(b, in);
    irb_return(b, self);
}

static void moved_object(World *w, IrB *b) {
    irb_destroy(b, no_copies(b, no_copies(b, obj(w, b))));
    irb_return(b, NULL);
}

static void copied_alone(World *w, IrB *b) {
    IrValue *x = no_copies(b, CALL0(b, fn(w, "make_lone", (SigText){.results = {slot(w->Lone, IR_OUT_OWNED)}})));
    irb_destroy(b, irb_copy(b, x));
    irb_destroy(b, x);
    irb_return(b, NULL);
}

static void marked_box(World *w, IrB *b) {
    IrValue *box = irb_mark_uninit(b, irb_alloc_box(b, w->Obj, NULL), IR_UNINIT_VAR, w->a_var);
    irb_assign(b, obj(w, b), irb_project_box(b, box, w->Obj));
    irb_assign(b, obj(w, b), irb_project_box(b, box, w->Obj));
    irb_destroy(b, box);
    irb_return(b, NULL);
}

static void first_access(World *w, IrB *b) {
    Var v = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_var);
    for (int n = 0; n < 2; n++) {
        IrValue *open = irb_begin_access(b, v.mark, IR_ACCESS_MODIFY, true);
        irb_assign(b, obj(w, b), open);
        irb_end_access(b, open);
    }
    drop(b, v);
    irb_return(b, NULL);
}

static void marked_box_unset(World *w, IrB *b) {
    irb_destroy(b, irb_mark_uninit(b, irb_alloc_box(b, w->Obj, NULL), IR_UNINIT_VAR, w->a_var));
    irb_return(b, NULL);
}

static void moved_memory(World *w, IrB *b) {
    Var v = var(w, b, w->Obj, IR_UNINIT_VAR, w->a_var);
    irb_assign(b, obj(w, b), v.mark);
    irb_destroy(b, irb_load(b, no_copies(b, v.mark), IR_F_TAKE));
    irb_dealloc_stack(b, v.home);
    irb_return(b, NULL);
}

typedef struct Case {
    const char *name;
    void (*build)(World *w, IrB *b);
    const char *refused;         /* part of the message, or NULL */
    const char *after;           /* the instructions that touch memory, in order */
} Case;

static const Case cases[] = {
    {"let_twice", let_twice, "immutable value 'fixed' may only be initialized once", NULL},
    {"read_unset", read_unset, "variable 'free' used before being initialized", NULL},
    {"read_payload", read_payload, NULL, "store+init destroy_value destroy_value destroy_addr"},
    {"project_taken_payload", project_taken_payload, "a payload is taken in place out of marked memory", NULL},
    {"take_payload", take_payload, "a part of a value is filled or emptied by itself", NULL},
    {"change_payload", change_payload, "immutable value 'fixed' may only be initialized once", NULL},
    {"capture_payload", capture_payload, "a part of a value is filled or emptied by itself", NULL},
    {"borrow_payload", borrow_payload, NULL, "store+init destroy_addr"},
    {"cast_payload", cast_payload, "a part of a value is filled or emptied by itself", NULL},
    {"cast_copy", cast_copy, NULL, "store+init | destroy_addr destroy_addr | destroy_addr"},
    {"cast_take", cast_take, "a part of a value is filled or emptied by itself", NULL},
    {"cast_into_payload", cast_into_payload, "a part of a value is filled or emptied by itself", NULL},
    {"resume_into_payload", resume_into_payload, "a part of a value is filled or emptied by itself", NULL},
    {"self_too_early", self_too_early, "'self' used before all stored properties are initialized", NULL},
    {"let_property_twice", let_property_twice, "immutable value 'self.b' may only be initialized once", NULL},
    {"filled_or_thrown", filled_or_thrown, NULL, "| destroy_addr | destroy_value"},
    {"two_vars", two_vars, NULL, "store+init store+init store+assign destroy_addr destroy_addr"},
    {"set_sometimes", set_sometimes, NULL, "init_flag_set | store+init init_flag_set | init_flag_get | init_flag_set | destroy_addr |"},
    {"weak_property", weak_property, NULL, "store_ref+init destroy_value store_ref+assign destroy_value destroy_addr"},
    {"cast", cast, NULL, "store+init | destroy_addr |"},
    {"moved_object", moved_object, NULL, "destroy_value"},
    {"copied_alone", copied_alone, "a copy of a noncopyable value", NULL},
    {"first_access", first_access, NULL, "begin_access store+init begin_access+dynamic store+assign destroy_addr"},
    {"marked_box", marked_box, NULL, "store+init store+assign destroy_value"},
    {"marked_box_unset", marked_box_unset, NULL, "dealloc_box"},
    {"moved_memory", moved_memory, "a noncopyable value in memory", NULL},
    {"actor", actor, NULL, "store+init hop_to_executor"},
};

/* The same projections with a move marker on caller-owned storage. No mark_uninit to catch a bad take. */
static const Case inout_cases[] = {
    {"inout_read_payload", read_payload, NULL, "destroy_value destroy_value"},
    {"inout_change_payload", change_payload, NULL, "store+assign"},
    {"inout_borrow_payload", borrow_payload, NULL, ""},
    {"inout_take_payload", take_payload, "a part of a value that is no stored property is moved by itself", NULL},
    {"inout_capture_payload", capture_payload, "a part of a value that is no stored property is moved by itself", NULL},
    {"inout_cast_payload", cast_payload, "a part of a value that is no stored property is moved by itself", NULL},
    {"inout_cast_copy", cast_copy, NULL, "| destroy_addr |"},
    {"inout_cast_take", cast_take, "a part of a value that is no stored property is moved by itself", NULL},
    {"inout_cast_into_payload", cast_into_payload, "a part of a value that is no stored property is moved by itself", NULL},
    {"inout_resume_into_payload", resume_into_payload, "a part of a value that is no stored property is moved by itself", NULL},
};

/* What the pass is there for, as one line; `|` between blocks. */
static const char *memory_text(World *w, const IrFunc *f) {
    const char *text = "";
    for (uint32_t n = 0; n < f->blocks.count; n++) {
        if (n) text = one_printf(w->cx->arena, "%s%s|", text, *text ? " " : "");
        for (const IrInst *i = f->blocks.items[n]->first; i; i = i->next) {
            switch (i->op) {
            case IR_STORE_OP: case IR_STORE_REF_OP: case IR_DESTROY_ADDR_OP: case IR_DESTROY_VALUE_OP: case IR_INIT_FLAG_SET_OP:
            case IR_INIT_FLAG_GET_OP: case IR_DEALLOC_BOX_OP: case IR_BEGIN_ACCESS_OP: case IR_HOP_TO_EXECUTOR_OP: case IR_ASSIGN_OP: case IR_MARK_UNINIT_OP: case IR_CHECK_NONCOPYABLE_OP:
                text = one_printf(w->cx->arena, "%s%s%s%s", text, *text ? " " : "", ir_op_info[i->op].name,
                                  i->at.flags & IR_F_INIT ? "+init" : i->at.flags & IR_F_ASSIGN ? "+assign" :
                                  i->op == IR_BEGIN_ACCESS_OP && (i->at.flags & IR_F_DYNAMIC) ? "+dynamic" : "");
                break;
            default: break;
            }
        }
    }
    return text;
}

static int check_case(World *w, const Case *c, bool inout) {
    bool is_actor = c->build == actor;
    SigText s = {.rep = IR_REP_THIN, .async = is_actor || c->build == resume_into_payload};
    if (inout) s.params[0] = slot(w->OptObj, IR_INDIRECT_INOUT);
    if (is_actor) { s.params[0] = slot(w->Act, IR_IN_OWNED); s.results[0] = slot(w->Act, IR_OUT_OWNED); }
    IrB b = begin(w, c->name, make_sig(w, &s), is_actor ? w->act_init : NULL);
    uint32_t from = one_mark(w->cx);
    c->build(w, &b);
    if (!one_clean_since(w->cx, from) || !ir_verify_func(w->m, b.f)) {
        printf("FAIL %s is not valid before the pass\n", c->name);
        print_refusals(w, from);
        return 1;
    }
    bool ok = ir_init_pass(w->m, b.f);
    if (c->refused) {
        const char *text = w->cx->refusals.count > from ? w->cx->refusals.items[from].text : "";
        if (!ok && strstr(text, c->refused)) return 0;
        return printf("FAIL %s: %s\n", c->name, ok ? "was accepted" : text), 1;
    }
    if (!ok || !ir_verify_func(w->m, b.f)) {
        printf("FAIL %s was refused\n", c->name);
        print_refusals(w, from);
        return 1;
    }
    const char *text = memory_text(w, b.f);
    return strcmp(text, c->after) ? (printf("FAIL %s: expected %s\n     found %s\n", c->name, c->after, text), 1) : 0;
}

int test_init(void) {
    int bad = 0;
    uint32_t count = sizeof cases / sizeof *cases;
    World *w = world_new();
    for (uint32_t n = 0; n < count; n++) bad += check_case(w, &cases[n], false);
    uint32_t more = sizeof inout_cases / sizeof *inout_cases;
    for (uint32_t n = 0; n < more; n++) bad += check_case(w, &inout_cases[n], true);
    world_free(w);
    printf("init: %u programs by hand, %d failures\n", count + more, bad);
    return bad;
}
