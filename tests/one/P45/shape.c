/*
 * shape.c: IR for the programs of shape.h, in the form in which lw_ownership.c and lw_var.c write it.
 */
#include "shape.h"

#include <ctype.h>

typedef struct Var { IrValue *home, *mark; } Var;

typedef struct Lent { IrValue *access, *value; } Lent;      /* access: NULL for a closure */

typedef struct Shape {
    World *w;
    IrB b;
    const char *at;
    const Ty *type;
    ShapeOf of;
    Var vars[2];
    uint32_t count, which;
    Lent lent[4];
    uint32_t lent_count;
    const char *path;            /* properties, one letter each */
    uint32_t path_length;
    IrBlock *out, *again, *caught;
    bool dead;                   /* no way leads here */
} Shape;

static IrFunc *fn(World *w, const char *name, SigText s) {
    s.rep = IR_REP_THIN;
    return declare(w, one_printf(w->cx->arena, "%s", name), make_sig(w, &s), NULL);
}

static IrValue *made(Shape *s, const Ty *ty) {
    const char *name = one_printf(s->w->cx->arena, "make%.*s", (int)ty_decl(ty)->name.len, ty_decl(ty)->name.ptr);
    return CALL0(&s->b, fn(s->w, name, (SigText){.results = {slot(ty, IR_OUT_OWNED)}}));
}

static void give(Shape *s, const char *name, IrConv conv, IrValue *v) {
    const char *full = one_printf(s->w->cx->arena, "%s%.*s", name, (int)ty_decl(v->ty)->name.len, ty_decl(v->ty)->name.ptr);
    CALL(&s->b, fn(s->w, full, (SigText){.params = {slot(v->ty, conv)}}), v);
}

static IrBlock *turn(Shape *s, bool reached, IrBlock *to) {
    if (reached) irb_br(&s->b, to, NULL, 0);
    return to;
}

static IrValue *flip(Shape *s) { return CALL0(&s->b, fn(s->w, "cond", (SigText){.results = {slot(s->w->Int1, IR_OUT_TRIVIAL)}})); }

static void declare_var(Shape *s, bool has_value) {
    Var *v = &s->vars[s->count++];
    v->home = irb_alloc_stack(&s->b, s->type, NULL);
    v->mark = OP(&s->b, IR_CHECK_NONCOPYABLE_OP, AT(.number = s->of == OF_FIXED ? IR_MOVE_ASSIGN : IR_MOVE_ALL), v->home);
    if (!has_value) return;
    IrValue *first = made(s, s->type);
    if (s->of == OF_DROPPED) first = OP(&s->b, IR_DROP_DEINIT_OP, AT(0), first);
    irb_store(&s->b, first, v->mark, IR_F_INIT);
}

static void destroy_vars(Shape *s) {
    for (uint32_t n = s->count; n-- > 0;) {
        DclList fields;
        if (s->of != OF_DROPPED) irb_destroy_addr(&s->b, s->vars[n].mark);
        else if (dcl_fields(s->w->cx, ty_decl(s->type), &fields))
            for (uint32_t k = 0; k < fields.count; k++) irb_destroy_addr(&s->b, irb_field(&s->b, s->vars[n].mark, fields.items[k]));
        irb_dealloc_stack(&s->b, s->vars[n].home);
    }
}

static IrValue *part_of(Shape *s, IrValue *a) {
    for (uint32_t n = 0; n < s->path_length; n++) {
        DclList fields;
        if (!dcl_fields(s->w->cx, ty_decl(a->ty), &fields)) break;
        for (uint32_t k = 0; k < fields.count; k++)
            if (fields.items[k]->name.ptr[0] == s->path[n * 2]) { a = irb_field(&s->b, a, fields.items[k]); break; }
    }
    s->which = s->path_length = 0;
    return a;
}

static void use(Shape *s, char what) {
    IrValue *access = irb_begin_access(&s->b, s->vars[s->which].mark, what == 'U' ? IR_ACCESS_READ : IR_ACCESS_MODIFY, false);
    IrValue *part = part_of(s, access);              /* the access is to the whole variable */
    if (what == 'T' || what == 'E') {
        IrValue *v = irb_load(&s->b, part, IR_F_TAKE);
        irb_end_access(&s->b, access);
        if (what == 'E') give(s, "eat", IR_IN_OWNED, v);
        else irb_destroy(&s->b, v);
        return;
    }
    if (what == '=') irb_assign(&s->b, made(s, part->ty), part);
    else {
        IrValue *v = irb_load_borrow(&s->b, part);
        give(s, "look", IR_IN_GUARANTEED, v);
        irb_end_borrow(&s->b, v);
    }
    irb_end_access(&s->b, access);
}

static void lend(Shape *s, bool to_closure) {
    Lent *l = &s->lent[s->lent_count++ % 4];
    IrValue *var = s->vars[s->which].mark;
    if (!to_closure) {
        l->access = irb_begin_access(&s->b, var, IR_ACCESS_READ, false);
        l->value = irb_load_borrow(&s->b, part_of(s, l->access));
        return;
    }
    const IrSig *made = make_sig(s->w, &(SigText){.rep = IR_REP_THICK, .noescape = true});
    l->access = NULL;
    var = part_of(s, var);
    const char *body = one_printf(s->w->cx->arena, "body%.*s", (int)ty_decl(var->ty)->name.len, ty_decl(var->ty)->name.ptr);
    l->value = OP(&s->b, IR_PARTIAL_APPLY_OP, AT(.sig = made, .flags = IR_F_ON_STACK),
                  irb_func_ref(&s->b, fn(s->w, body, (SigText){.params = {slot(var->ty, IR_INDIRECT_ALIASABLE)}})), var);
}

static void give_back(Shape *s) {
    const Lent *l = &s->lent[--s->lent_count % 4];
    if (!l->access) { irb_dealloc_stack(&s->b, l->value); return; }
    irb_end_borrow(&s->b, l->value);
    irb_end_access(&s->b, l->access);
}

static void steps(Shape *s);

static void branch(Shape *s) {
    IrBlock *yes = irb_block(&s->b), *no = irb_block(&s->b), *join = irb_block(&s->b);
    bool dead = s->dead;
    irb_cond_br(&s->b, flip(s), yes, no);
    irb_at(&s->b, yes);
    steps(s);
    bool both = s->dead;
    turn(s, !s->dead, join);
    s->dead = dead;
    if (*s->at == '|') s->at++;
    irb_at(&s->b, no);
    steps(s);
    s->at++;
    turn(s, !s->dead, join);
    s->dead = dead || (both && s->dead);
    irb_at(&s->b, join);
}

static void loop(Shape *s) {
    IrBlock *head = irb_block(&s->b), *body = irb_block(&s->b), *out = irb_block(&s->b);
    IrBlock *old_out = s->out, *old_again = s->again;
    irb_at(&s->b, turn(s, true, head));
    irb_cond_br(&s->b, flip(s), body, out);
    s->out = out;
    s->again = head;
    irb_at(&s->b, body);
    steps(s);
    s->at++;
    turn(s, !s->dead, head);
    s->dead = false;
    s->out = old_out;
    s->again = old_again;
    irb_at(&s->b, out);
}

static void attempt(Shape *s) {
    Tried t = try_call(&s->b, fn(s->w, "may", (SigText){.error = slot(s->w->Error, IR_OUT_OWNED)}), 0, NULL);
    irb_at(&s->b, t.error);
    destroy_vars(s);
    irb_destroy(&s->b, t.thrown);
    if (!s->caught) s->caught = irb_block(&s->b);
    irb_br(&s->b, s->caught, NULL, 0);
    irb_at(&s->b, t.normal);
}

static void one_step(Shape *s, char c) {
    switch (c) {
    case 'V': case 'D': declare_var(s, c == 'V'); return;
    case '}': destroy_vars(s); s->count = 0; return;
    case '\'': s->which = 1; return;
    case '.':
        if (!s->path_length++) s->path = s->at;
        s->at++;
        return;
    case 'T': case 'E': case 'U': case '=': use(s, c); return;
    case 'L': case 'C': lend(s, c == 'C'); return;
    case 'G': give_back(s); return;
    case '(': branch(s); return;
    case '[': loop(s); return;
    case '!': irb_br(&s->b, s->out, NULL, 0); s->dead = true; return;
    case '^': irb_br(&s->b, s->again, NULL, 0); s->dead = true; return;
    case 'R': destroy_vars(s); irb_return(&s->b, NULL); s->dead = true; return;
    case '?': attempt(s); return;
    default: CALL0(&s->b, fn(s->w, (char[]){c, 0}, (SigText){0})); return;
    }
}

static void steps(Shape *s) {
    while (*s->at && *s->at != '|' && *s->at != ')' && *s->at != ']') one_step(s, *s->at++);
}

IrFunc *shape_func(World *w, const char *text, const Ty *type, ShapeOf of) {
    static uint32_t number;
    const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THIN});
    Shape s = {.w = w, .b = begin(w, one_printf(w->cx->arena, "f%u", number++), sig, NULL), .at = text, .type = type, .of = of};
    steps(&s);
    if (s.count) destroy_vars(&s);
    if (s.caught) {
        IrBlock *rest = irb_block(&s.b);
        irb_br(&s.b, rest, NULL, 0);
        irb_at(&s.b, s.caught);
        CALL0(&s.b, fn(w, "k", (SigText){0}));
        irb_br(&s.b, rest, NULL, 0);
        irb_at(&s.b, rest);
    }
    irb_return(&s.b, NULL);
    return s.b.f;
}

/* make, cond and may only drive the program, and the type of an argument says nothing here. */
static void shorten(char *trace) {
    char *to = trace;
    for (char *word = strtok(trace, " "); word; word = strtok(NULL, " ")) {
        if (!strncmp(word, "make", 4) || !strncmp(word, "cond", 4) || !strncmp(word, "may", 3) || !strcmp(word, "return")) continue;
        size_t n = strncmp(word, "eat", 3) ? strncmp(word, "look", 4) ? strlen(word) : 4 : 3;
        if (to != trace) *to++ = ' ';
        memmove(to, word, n);
        to += n;
    }
    *to = 0;
}

char *shape_run(World *w, const IrFunc *f, uint64_t seed) {
    Run r = run_function(w, f, seed);
    if (r.error[0]) {
        printf("    seed %llu: %s after: %s\n", (unsigned long long)seed, r.error, r.trace);
        run_free(&r);
        return NULL;
    }
    if (r.given_up) r.trace[0] = 0;
    shorten(r.trace);
    return r.trace;
}
