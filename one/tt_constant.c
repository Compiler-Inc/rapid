/*
 * tt_constant.c: the text of a log message, worked out while the program is compiled.
 *
 * A log function takes the address of its format with Builtin.globalStringTablePointer, which works for a constant only.
 * Stock puts the bodies of transparent functions in place of their calls and evaluates the library functions that make the
 * message. This evaluates the same bodies on the typed tree. It knows no function by its name: which text is meant is what
 * arrives at that Builtin function, and what a library does with a String is said by its @_semantics.
 *
 * Unlike tt_fold.c this follows one path, step by step. A value may be unknown (NULL), and what is made of it is unknown
 * too, but a branch on an unknown value, a loop, or anything else that is not followed ends the search. Then the program is
 * refused. Values that do not matter for the text, like the closures that write the arguments, stay unknown. So do the
 * arguments that cannot be followed, a level that depends on something: if the text needs one of them, it is not found.
 */
#include "dcl_image.h"
#include "tt_fold.h"
#include "tq.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

typedef enum Flow {
    ON = 0,
    RETURN, YIELD,              /* with Exact.value */
    BREAK, FALL,                /* out of `left`; into clause `clause` */
    NOTHING,                    /* a link of a chain found nil */
    STOP,                       /* found, or lost */
} Flow;

typedef struct Exact {
    Fold *f;
    Flow flow;
    const Cv *value;
    const TtStmt *left;
    uint32_t clause;
    const Dcl *self;                                /* in a function of the library */
    const Dcl *calls[FOLD_MOST_DEPTH];              /* the library functions that run now, the outermost first */
    uint32_t frames[FOLD_MOST_DEPTH + 1u];          /* their numbers; the first one is the program */
    uint32_t depth, last_frame;
    uint32_t chains;                                /* that the expression in work stands in */
    uint32_t guards;                                /* of the function in work, that let it go on although nobody knows that */
    const TtExpr *program;                          /* the call in the program */
    bool found;
    StrView text;
    const char *why;
    const char *lost;                               /* why the first part that was given up was; NULL: none */
    const char *unread, *unread_at;                 /* why the first function that could not be read was not; NULL: none */
} Exact;

static const Cv *eval(Exact *x, TtExpr *e);
static void run(Exact *x, TtStmt *const *stmts, uint32_t count);

static const Cv *stop(Exact *x, const char *why) {
    if (x->flow != STOP) x->why = why;
    x->flow = STOP;
    return NULL;
}

/* ---- Variables ---- */

static void hold(Exact *x, const Dcl *d, const Cv *v) {
    Fold *f = x->f;
    while (f->held.count <= d->id) *ONE_PUSH(&f->arena, &f->held) = NULL;
    f->held.items[d->id] = v;
}

static const Cv *held(const Exact *x, const Dcl *d) { return d->id < x->f->held.count ? x->f->held.items[d->id] : NULL; }

/* ---- Values ---- */

/* 1, 0, or -1: not known. */
static int truth(Exact *x, const Cv *v) {
    v = fold_look(x->f, v);
    if (v && v->kind == CV_PARTS && v->count == 1) v = v->parts[0];
    return v && v->kind == CV_INT ? v->n != 0 : -1;
}

static const Cv *text_value(Exact *x, StrView s) {
    Cv *v = fold_value(x->f, CV_TEXT);
    v->digits = s;
    return v;
}

static bool is_text(const Cv *v) { return v && v->kind == CV_TEXT; }

static const Cv *joined(Exact *x, const Cv *a, const Cv *b) {
    if (!is_text(a) || !is_text(b)) return NULL;
    char *all = ONE_NEW_N(&x->f->arena, char, a->digits.len + b->digits.len + 1u);
    memcpy(all, a->digits.ptr, a->digits.len);
    memcpy(all + a->digits.len, b->digits.ptr, b->digits.len);
    return text_value(x, sv_make(all, a->digits.len + b->digits.len));
}

static const Cv *percent_doubled(Exact *x, const Cv *v) {
    if (!is_text(v)) return NULL;
    char *all = ONE_NEW_N(&x->f->arena, char, 2u * v->digits.len + 1u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->digits.len; i++) {
        if (v->digits.ptr[i] == '%') all[n++] = '%';
        all[n++] = v->digits.ptr[i];
    }
    return text_value(x, sv_make(all, n));
}

static const Cv *the_case(Exact *x, const Dcl *d, uint32_t count) {
    Cv *v = fold_parts(x->f, NULL, count);
    v->kind = CV_CASE;
    v->getter = d;
    return v;
}

/* `payload` NULL and `some` false: nil. */
static const Cv *optional(Exact *x, bool some, const Cv *payload) {
    const Dcl *type = dcl_known(x->f->cx, DCL_K_OPTIONAL);
    DclList cases;
    for (uint32_t i = 0; type && dcl_cases(x->f->cx, type, &cases) && i < cases.count; i++) {
        DclParam const *params;
        uint32_t count;
        if (!dcl_params(x->f->cx, cases.items[i], &params, &count) || (count == 1) != some) continue;
        const Cv *v = the_case(x, cases.items[i], count);
        if (some) v->parts[0] = payload;
        return v;
    }
    return stop(x, "the cases of Optional are not known");
}

static const Cv *with_part(Exact *x, const Cv *whole, const Ty *ty, uint32_t at, uint32_t of, const Cv *part) {
    whole = fold_look(x->f, whole);
    Cv *now = fold_parts(x->f, ty, of);
    if (whole && whole->kind == CV_PARTS && whole->count == of) memcpy(now->parts, whole->parts, sizeof(Cv *) * of);
    now->parts[at] = part;
    return now;
}

static const Cv *part_of(Exact *x, const Cv *whole, uint32_t at, uint32_t of) {
    whole = fold_look(x->f, whole);
    return whole && whole->kind == CV_PARTS && whole->count == of ? whole->parts[at] : NULL;
}

static const Cv *with_hole(Exact *x, uint32_t hole, const Cv *v, TtExpr *body) {
    *ONE_PUSH(&x->f->arena, &x->f->holes) = (Hole){hole, v};
    const Cv *result = eval(x, body);
    x->f->holes.count--;
    return result;
}

static const Cv *in_hole(const Fold *f, uint32_t hole) {
    for (uint32_t i = f->holes.count; i; i--)
        if (f->holes.items[i - 1].number == hole) return f->holes.items[i - 1].value;
    return NULL;
}

/* ---- Functions ---- */

/* What a function did: nothing is known about one that is not followed, but that it may have changed what it got. */
typedef struct Done { bool followed; const Cv *result; } Done;
static const Done not_followed = {false, NULL};

typedef enum Meaning { M_NONE = 0, M_FOLLOW, M_EMPTY, M_CONCAT, M_PLUS_EQUALS, M_APPEND, M_EQUALS, M_DOUBLE_PERCENT } Meaning;

/* The words are those that stock's own evaluation of constants looks at. For a getter they may stand at its property. */
static Meaning meaning(Exact *x, const Dcl *d) {
    static const struct { const char *text; Meaning is; } table[] = {
        {"constant_evaluable", M_FOLLOW}, {"string.init_empty", M_EMPTY}, {"string.concat", M_CONCAT},
        {"string.plusequals", M_PLUS_EQUALS}, {"string.append", M_APPEND}, {"string.equals", M_EQUALS},
        {"string.escapePercent.get", M_DOUBLE_PERCENT},
    };
    const StrView *texts;
    uint32_t count;
    Meaning is = dcl_is_transparent(d) ? M_FOLLOW : M_NONE;
    if (dcl_is_in_code(d) || !dcl_semantics(x->f->cx, d, &texts, &count)) return is;
    for (uint32_t i = 0; i < count; i++)
        for (size_t k = 0; k < sizeof table / sizeof *table; k++)
            if (sv_eq_cstr(texts[i], table[k].text) && table[k].is > is) is = table[k].is;
    return is == M_NONE && d->kind == DCL_ACCESSOR ? meaning(x, d->parent) : is;
}

/* What a function did that may have returned at a guard, after all of it: only a text on the way there is sure. */
static void left_early(Exact *x) {
    if (x->flow != STOP) stop(x, "whether a guard returns is known only when the program runs");
}

/* `values` has one more than `count`: self. Afterwards they hold what the parameters do. */
static Done enter(Exact *x, const Dcl *d, const Substs *subs, const Cv **values, uint32_t count) {
    Fold *f = x->f;
    const uint32_t at = fold_known(f, d);              /* first: it may move the table */
    const TtBody *body = f->known.items[at].body;
    if (!body || body->param_count != count + body->has_self) {
        if (!body && !x->unread) x->unread = f->known.items[at].why, x->unread_at = f->known.items[at].place;
        return not_followed;
    }
    bool again = x->depth == FOLD_MOST_DEPTH;
    for (uint32_t i = 0; i < x->depth; i++) again |= x->calls[i] == d;
    if (again) { stop(x, "a library function calls itself"); return not_followed; }
    const Substs *out_subs = f->now.subs;
    const Dcl *out_self = x->self;
    const uint32_t out_guards = x->guards;
    x->guards = 0;
    x->calls[x->depth++] = d;
    x->frames[x->depth] = ++x->last_frame;
    f->now.subs = subs;
    x->self = body->has_self ? body->params[count] : NULL;
    for (uint32_t i = 0; i < body->param_count; i++) hold(x, body->params[i], values[i]);
    run(x, body->stmts, body->stmt_count);
    if (x->guards) left_early(x);
    if (x->flow == STOP) return not_followed;           /* the functions stay where they are: they are the answer */
    x->guards = out_guards;
    for (uint32_t i = 0; i < body->param_count; i++) values[i] = held(x, body->params[i]);
    const Done done = {true, d->kind == DCL_INIT ? values[count] : x->flow == RETURN ? x->value : NULL};
    x->flow = ON;
    x->depth--;
    f->now.subs = out_subs;
    x->self = out_self;
    return done;
}

static bool is_function(const Dcl *d) { return d->kind == DCL_FUNC || d->kind == DCL_ACCESSOR || d->kind == DCL_INIT; }

static bool makes_struct(Exact *x, const Dcl *init) {
    const Dcl *type = dcl_nominal(x->f->cx, init);
    return type && (type->kind == DCL_STRUCT || type->kind == DCL_ENUM) && !(init->flags & DCL_F_FAILABLE);
}

static Done follow(Exact *x, const Dcl *d, const Substs *subs, const Cv **values, uint32_t count) {
    if (!d || !is_function(d) || (d->kind == DCL_INIT && !makes_struct(x, d))) return not_followed;
    switch (meaning(x, d)) {
    case M_NONE: return not_followed;
    case M_FOLLOW: return enter(x, d, subs, values, count);
    case M_EMPTY: return (Done){true, text_value(x, sv_from_cstr(""))};
    case M_CONCAT: return count == 2 ? (Done){true, joined(x, values[0], values[1])} : not_followed;
    case M_DOUBLE_PERCENT: return (Done){true, percent_doubled(x, values[count])};
    case M_PLUS_EQUALS: case M_APPEND: {
        const bool appends = count == 1;
        if (!appends && count != 2) return not_followed;
        const Cv **whole = appends ? &values[1] : &values[0];
        *whole = joined(x, *whole, values[count - 1u]);
        return (Done){true, NULL};
    }
    case M_EQUALS: {
        if (count != 2 || !is_text(values[0]) || !is_text(values[1])) return not_followed;
        Cv *is = fold_parts(x->f, NULL, 1);              /* a Bool holds one bit */
        is->parts[0] = fold_int(x->f, 1, sv_eq(values[0]->digits, values[1]->digits));
        return (Done){true, is};
    }
    }
    return not_followed;
}

/* Where the search stands, to go back to when a part of it has come to an end without a text. */
typedef struct Place { const Substs *subs; const Dcl *self; uint32_t depth, chains, guards, holes; } Place;
static Place here(const Exact *x) {
    return (Place){x->f->now.subs, x->self, x->depth, x->chains, x->guards, x->f->holes.count};
}
static void back_to(Exact *x, Place p) {
    if (!x->lost) x->lost = x->why;
    x->flow = ON;
    x->found = false;
    x->f->now.subs = p.subs;
    x->self = p.self;
    x->depth = p.depth;
    x->chains = p.chains;
    x->guards = p.guards;
    x->f->holes.count = p.holes;
}

/* A function that depends on something, which way a name is stored, is not followed. A text that it asks for all the same is
 * refused when its body is lowered. */
static Done apply(Exact *x, const Dcl *d, const Substs *subs, const Cv **values, uint32_t count) {
    const Place p = here(x);
    const Done done = follow(x, d, subs, values, count);
    if (x->flow != STOP || x->found) return done;
    back_to(x, p);
    return not_followed;
}

/* ---- Closures ---- */

static bool shares_variable(const TtBody *b) {
    for (uint32_t i = 0; i < b->capture_count; i++)
        if (b->captures[i].kind == TT_CAP_BOX || b->captures[i].kind == TT_CAP_ADDRESS) return true;
    return false;
}

static const Cv *closure(Exact *x, const TtBody *b) {
    Cv *v = fold_parts(x->f, NULL, b->capture_count);
    v->kind = CV_CLOSURE;
    v->body = b;
    v->subs = x->f->now.subs;
    v->frame = x->frames[x->depth];
    for (uint32_t i = 0; i < b->capture_count; i++) {
        const TtCapture *c = &b->captures[i];
        if (c->kind == TT_CAP_VALUE) v->parts[i] = c->init ? eval(x, c->init) : held(x, c->var);
    }
    return v;
}

static Done run_closure(Exact *x, const Cv *v, const Cv **values, uint32_t count) {
    const TtBody *b = v->body;
    if (b->refused || b->param_count != count) return not_followed;
    bool there = !shares_variable(b);                   /* its variables are gone with the call that they belong to */
    for (uint32_t i = 0; i <= x->depth; i++) there |= x->frames[i] == v->frame;
    if (!there) return not_followed;
    for (uint32_t i = 0; i < b->capture_count; i++) {
        const TtCapture *c = &b->captures[i];
        if (c->kind == TT_CAP_VALUE) hold(x, c->inner, v->parts[i]);
        else if (c->kind != TT_CAP_METATYPE && c->inner != c->var) return not_followed;
    }
    for (uint32_t i = 0; i < count; i++) hold(x, b->params[i], values[i]);
    const Substs *out = x->f->now.subs;
    const uint32_t out_guards = x->guards;
    x->guards = 0;
    x->f->now.subs = v->subs;
    run(x, b->stmts, b->stmt_count);
    if (x->guards) left_early(x);
    if (x->flow == STOP) return not_followed;
    x->guards = out_guards;
    x->f->now.subs = out;
    for (uint32_t i = 0; i < count; i++) values[i] = held(x, b->params[i]);
    const Done done = {true, x->flow == RETURN ? x->value : NULL};
    x->flow = ON;
    return done;
}

/* ---- Places ---- */

static const Cv *computed(Exact *x, TtExpr *e) {
    const TtRef *r = &e->as.ref;
    const Cv *values[1] = {r->base ? eval(x, r->base) : NULL};
    const Substs *subs;
    TtRef ref = *r;
    if (r->dispatch == TT_WITNESS && r->decl->kind == DCL_VAR) ref.decl = dcl_accessor(x->f->cx, r->decl, DCL_GET);
    const Dcl *var = x->flow == ON && ref.decl ? fold_meant(x->f, &ref, &subs) : NULL;
    const Dcl *getter = var && var->kind == DCL_VAR ? dcl_accessor(x->f->cx, var, DCL_GET) : var;
    return getter && !(getter->flags & DCL_F_MUTATING) ? apply(x, getter, subs, values, 0).result : NULL;
}

static bool is_variable(const TtExpr *e) { return e->kind == TT_E_VAR && !e->as.ref.base && dcl_is_in_code(e->as.ref.decl); }

static const Cv *read_place(Exact *x, TtExpr *e) {
    uint32_t at, of;
    if (is_variable(e)) return held(x, e->as.ref.decl);
    if (e->kind == TT_E_ELEM) return part_of(x, eval(x, e->as.elem.base), e->as.elem.index, e->as.elem.base->ty->as.tuple.count);
    return fold_field(x->f, e, &at, &of) ? part_of(x, eval(x, e->as.ref.base), at, of) : computed(x, e);
}

static void write_place(Exact *x, TtExpr *e, const Cv *v) {
    uint32_t at, of;
    while (e->kind == TT_E_INOUT || e->kind == TT_E_LOAD) e = e->kind == TT_E_LOAD ? e->as.load.place : e->as.unary;
    if (is_variable(e)) {
        hold(x, e->as.ref.decl, v);
    } else if (e->kind == TT_E_MEMBER && fold_field(x->f, e, &at, &of)) {
        TtExpr *base = e->as.ref.base;
        write_place(x, base, with_part(x, eval(x, base), base->ty, at, of, v));
    } else if (e->kind == TT_E_ELEM && e->as.elem.base->ty->kind == TY_TUPLE) {
        TtExpr *base = e->as.elem.base;
        write_place(x, base, with_part(x, eval(x, base), base->ty, e->as.elem.index, base->ty->as.tuple.count, v));
    } else {
        stop(x, "a place is written that is not followed");
    }
}

/* ---- Calls ---- */

static TtExpr *place_of(TtExpr *e) { return e->kind == TT_E_INOUT ? e->as.unary : e->lvalue ? e : NULL; }

/* A part of the call in the program. It runs before the library function, so a text that it finds is that of another call,
 * and nothing that is followed can be changed by it. */
static const Cv *eval_part(Exact *x, TtExpr *e) {
    const Place p = here(x);
    const Cv *v = eval(x, e);
    if (x->flow != STOP) return v;
    back_to(x, p);
    return NULL;
}

static const Cv *call(Exact *x, TtExpr *e) {
    const TtCall *c = &e->as.call;
    const Cv *(*const part)(Exact *, TtExpr *) = e == x->program ? eval_part : eval;
    const uint32_t n = c->arg_count;
    const Cv **values = ONE_NEW_N(&x->f->arena, const Cv *, n + 1u), **before = ONE_NEW_N(&x->f->arena, const Cv *, n + 1u);
    TtExpr **places = ONE_NEW_N(&x->f->arena, TtExpr *, n + 1u), *base = c->callee.base;
    const Cv *function = c->value ? eval(x, c->value) : NULL;
    if (base) {
        places[n] = place_of(base);
        values[n] = part(x, places[n] ? places[n] : base);
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = c->order ? c->order[i] : i;
        if (c->args[at].kind != TT_ARG_VALUE) return stop(x, "a call with any number of arguments");
        places[at] = c->args[at].expr->kind == TT_E_INOUT ? c->args[at].expr->as.unary : NULL;
        values[at] = part(x, places[at] ? places[at] : c->args[at].expr);
    }
    if (x->flow != ON) return NULL;
    memcpy(before, values, sizeof *values * (n + 1u));
    const Substs *subs = NULL;
    const Dcl *d = c->callee.decl ? fold_meant(x->f, &c->callee, &subs) : NULL;
    const Done done = d ? apply(x, d, subs, values, n)
                        : function && function->kind == CV_LATER ? apply(x, function->getter, function->subs, values, n)
                        : function && function->kind == CV_CLOSURE ? run_closure(x, function, values, n) : not_followed;
    if (x->flow != ON) return NULL;
    if (ty_is_never(x->f->cx, e->ty)) return stop(x, "the message ends the program");
    for (uint32_t i = 0; i <= n; i++) {
        if (!done.followed && before[i] && before[i]->kind == CV_CLOSURE && shares_variable(before[i]->body))
            return stop(x, "a closure that shares a variable goes to a function that is not followed");
        if (places[i] && (!done.followed || values[i] != before[i])) write_place(x, places[i], done.followed ? values[i] : NULL);
    }
    if (!c->callee.decl || c->callee.decl->kind != DCL_INIT || c->callee.allocating) return done.result;
    if (!x->self) return stop(x, "an init without self");
    hold(x, x->self, done.result);
    return NULL;
}

static const Cv *builtin(Exact *x, TtExpr *e) {
    const uint32_t count = e->as.builtin.arg_count;
    const Cv *args[3] = {0};
    for (uint32_t i = 0; i < count; i++) {
        if (e->as.builtin.args[i]->kind == TT_E_INOUT) return stop(x, "a Builtin function that changes a place");
        const Cv *v = eval(x, e->as.builtin.args[i]);
        if (i < 3) args[i] = v;
    }
    if (x->flow != ON) return NULL;
    if (ir_find_builtin(e->as.builtin.name) == IR_BI_GLOBAL_STRING) {
        x->found = is_text(args[0]);
        if (x->found) x->text = args[0]->digits;
        return stop(x, "it depends on something that is known only when the program runs");
    }
    for (uint32_t i = 0; i < 3; i++) args[i] = fold_scalar(fold_look(x->f, args[i]));
    return count <= 3 ? fold_builtin(x->f, e->as.builtin.name, args, count) : NULL;
}

static const Cv *default_value(Exact *x, const TtExpr *e) {
    Fold *f = x->f;
    const uint32_t at = fold_known_default(f, e->as.default_arg.func, e->as.default_arg.param);
    const TtBody *body = at == UINT32_MAX ? NULL : f->known.items[at].body;
    if (!body || body->param_count) return NULL;
    const Substs *out = f->now.subs, *own = e->as.default_arg.subs;
    if (own && out) own = ty_substs_compose(f->cx, own, out, NULL);
    f->now.subs = own;
    run(x, body->stmts, body->stmt_count);
    if (x->flow == STOP) return NULL;
    const Cv *v = x->flow == RETURN ? x->value : NULL;
    x->flow = ON;
    f->now.subs = out;
    return v;
}

/* ---- Expressions ---- */

static const Cv *text_literal(Exact *x, const TtExpr *e) {
    const Dcl *string = dcl_known(x->f->cx, DCL_K_STRING);
    const Cv *text = text_value(x, e->as.lit.text);
    if (!string) return NULL;
    if (ty_decl(fold_here(x->f, e->ty)) == string) return text;
    if (!e->as.lit.init.decl || !e->as.lit.raw || ty_decl(e->as.lit.raw) != string) return NULL;
    const Substs *subs;
    const Dcl *init = fold_meant(x->f, &e->as.lit.init, &subs);
    const Cv *values[2] = {text, NULL};
    return apply(x, init, subs, values, 1).result;
}

static const Cv *convert(Exact *x, const TtExpr *e) {
    const Cv *v = eval(x, e->as.convert.expr);
    if (x->flow != ON) return NULL;
    switch (e->as.convert.how) {
    case TT_C_WRAP: return optional(x, true, v);
    case TT_C_FUNC: return v;
    case TT_C_MAP_OPTIONAL:
        if (!v || v->kind != CV_CASE) return NULL;
        return v->count ? optional(x, true, with_hole(x, e->as.convert.hole, v->parts[0], e->as.convert.inner)) : v;
    default: return NULL;
    }
}

static const Cv *new_case(Exact *x, const TtExpr *e) {
    const TtCall *c = &e->as.call;
    const Cv *v = the_case(x, c->callee.decl, c->arg_count);
    for (uint32_t i = 0; i < c->arg_count; i++) {
        if (c->args[i].kind != TT_ARG_VALUE) return stop(x, "a case with any number of values");
        v->parts[i] = eval(x, c->args[i].expr);
    }
    return v;
}

static const Cv *items(Exact *x, const TtExpr *e) {
    Cv *v = fold_parts(x->f, NULL, e->as.list.count);
    for (uint32_t i = 0; i < v->count; i++) v->parts[i] = eval(x, e->as.list.items[i]);
    return v;
}

static const Cv *forced(Exact *x, const TtExpr *e) {
    const Cv *v = eval(x, e->as.unary);
    if (!v || v->kind != CV_CASE) return NULL;
    return v->count ? v->parts[0] : stop(x, "the message ends the program");
}

static const Cv *chain(Exact *x, const TtExpr *e) {
    x->chains++;
    const Cv *v = eval(x, e->as.unary);
    x->chains--;
    if (x->flow != NOTHING) return v;
    x->flow = ON;
    return optional(x, false, NULL);
}

/* The log call itself may stand in a chain. Then it runs only if there was something. */
static const Cv *link_of_chain(Exact *x, const TtExpr *e) {
    const Cv *v = eval(x, e->as.unary);
    if (x->flow != ON) return NULL;
    if (v && v->kind == CV_CASE && v->count) return v->parts[0];
    if (!v) return x->chains ? stop(x, "whether a chain ends is known only when the program runs") : NULL;
    if (v->kind == CV_CASE) x->flow = NOTHING;
    return NULL;
}

/* A function of the library as a value: only one without a base. */
static const Cv *function_value(Exact *x, const TtExpr *e) {
    if (e->as.ref.base) return stop(x, "an expression in it is not followed");
    const Substs *subs;
    const Dcl *d = fold_meant(x->f, &e->as.ref, &subs);
    if (!d || d->kind != DCL_FUNC) return stop(x, "an expression in it is not followed");
    Cv *v = fold_value(x->f, CV_LATER);
    v->getter = d;
    v->subs = subs;
    return v;
}

static const Cv *statement(Exact *x, const TtExpr *e) {
    run(x, &(TtStmt *){e->as.stmt}, 1);
    if (x->flow != YIELD) return x->flow == ON ? stop(x, "a statement without a value") : NULL;
    x->flow = ON;
    return x->value;
}

static const Cv *eval(Exact *x, TtExpr *e) {
    if (!e || x->flow != ON) return NULL;
    switch (e->kind) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: return fold_number(x->f, e);
    case TT_E_STRING: return text_literal(x, e);
    case TT_E_NIL: return e->as.lit.conf ? NULL : optional(x, false, NULL);
    case TT_E_VAR: case TT_E_MEMBER: case TT_E_ELEM: return read_place(x, e);
    case TT_E_LOAD: return eval(x, e->as.load.place);
    case TT_E_TYPE: {
        Cv *v = fold_value(x->f, CV_TYPE);
        v->ty = fold_here(x->f, e->ty);
        return v;
    }
    case TT_E_PLACEHOLDER: return in_hole(x->f, e->as.hole);
    case TT_E_CALL: return call(x, e);
    case TT_E_CASE: return new_case(x, e);
    case TT_E_CLOSURE: return closure(x, e->as.closure);
    case TT_E_FUNC: return function_value(x, e);
    case TT_E_ASSIGN: {
        const Cv *v = eval(x, e->as.binary.rhs);
        if (x->flow == ON) write_place(x, e->as.binary.lhs, v);
        return NULL;
    }
    case TT_E_DISCARD: case TT_E_TYPE_OF: (void)eval(x, e->as.unary); return NULL;
    case TT_E_TRY: case TT_E_AWAIT: case TT_E_CONSUME: case TT_E_COPY: return eval(x, e->as.unary);
    case TT_E_OPT_SCOPE: return chain(x, e);
    case TT_E_OPT_BIND: return link_of_chain(x, e);
    case TT_E_TUPLE: return items(x, e);
    case TT_E_ARRAY: case TT_E_DICT: (void)items(x, e); return NULL;
    case TT_E_TERNARY: {
        const int yes = truth(x, eval(x, e->as.ternary.cond));
        if (x->flow != ON) return NULL;
        return yes < 0 ? stop(x, "a condition is known only when the program runs")
                       : eval(x, yes ? e->as.ternary.yes : e->as.ternary.no);
    }
    case TT_E_STMT: return statement(x, e);
    case TT_E_CONVERT: return convert(x, e);
    case TT_E_FORCE: return forced(x, e);
    case TT_E_LET: case TT_E_OPEN: {
        const Cv *v = eval(x, e->as.open.value);
        return with_hole(x, e->as.open.hole, e->kind == TT_E_LET ? v : NULL, e->as.open.body);
    }
    case TT_E_BUILTIN: return builtin(x, e);
    case TT_E_DEFAULT_ARG: return default_value(x, e);
    case TT_E_AVAILABLE: case TT_E_REGEX: case TT_E_SELECTOR: case TT_E_IMAGE_HANDLE: case TT_E_CURRENT_ISO: return NULL;
    default: return stop(x, "an expression in it is not followed");
    }
}

/* ---- Patterns and conditions: 1, 0, or -1 if it is not known ---- */

static int match(Exact *x, const TtPat *p, const Cv *v);

static int match_all(Exact *x, const TtPat *p, const Cv *whole) {
    if (p->sub_count && (!whole || whole->count != p->sub_count)) return -1;
    int all = 1;
    for (uint32_t i = 0; i < p->sub_count; i++) {
        const int one = match(x, p->subs[i], whole->parts[i]);
        if (one < all) all = all == 0 ? 0 : one;
    }
    return all;
}

/* Of a struct or enum the type itself is asked for: nothing inherits from it. */
static int is_type(Exact *x, const Ty *is, const Ty *asked) {
    asked = fold_here(x->f, asked);
    if (!is || !ty_is(is, TY_METATYPE) || !ty_is(asked, TY_METATYPE)) return -1;
    const Dcl *a = ty_decl(is->as.inner), *b = ty_decl(asked->as.inner);
    const bool plain = a && b && (a->kind == DCL_STRUCT || a->kind == DCL_ENUM) && (b->kind == DCL_STRUCT || b->kind == DCL_ENUM);
    return !plain ? -1 : is->as.inner == asked->as.inner;
}

static int match(Exact *x, const TtPat *p, const Cv *v) {
    switch (p->kind) {
    case TT_P_ANY: return 1;
    case TT_P_VAR: hold(x, p->decl, v); return 1;
    case TT_P_TUPLE:
        v = fold_look(x->f, v);
        return match_all(x, p, v && v->kind == CV_PARTS ? v : NULL);
    case TT_P_SOME:
        if (!v || v->kind != CV_CASE) return -1;
        return v->count ? match_all(x, p, v) : 0;
    case TT_P_CASE:
        if (!v || v->kind != CV_CASE) return -1;
        return v->getter == p->decl ? match_all(x, p, v) : 0;
    case TT_P_BOOL: {
        const int is = truth(x, v);
        return is < 0 ? -1 : is == p->value;
    }
    case TT_P_IS: {
        const int is = v && v->kind == CV_TYPE ? is_type(x, v->ty, p->cast) : -1;
        return is == 1 && p->sub_count ? -1 : is;
    }
    case TT_P_EXPR: return truth(x, with_hole(x, p->hole, v, p->match));
    }
    return -1;
}

static int conditions(Exact *x, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const Cv *v = eval(x, conds[i].expr);
        const int is = x->flow != ON ? -1 : conds[i].kind == TT_COND_BOOL ? truth(x, v) : match(x, conds[i].pat, v);
        if (is < 1) return is;
    }
    return 1;
}

/* ---- Statements ---- */

/* `guard c else { return }`, which names nothing. */
static bool only_returns(const TtStmt *s) {
    if (s->kind != TT_S_GUARD || s->as.if_.cond_count != 1 || s->as.if_.conds[0].kind != TT_COND_BOOL || s->as.if_.else_count != 1)
        return false;
    const TtStmt *last = s->as.if_.else_items[0];
    const TtExpr *value = last->kind == TT_S_RETURN ? last->as.expr : NULL;
    return last->kind == TT_S_RETURN && (!value || (value->kind == TT_E_TUPLE && !value->as.list.count));
}

static void run_if(Exact *x, const TtStmt *s) {
    const int is = conditions(x, s->as.if_.conds, s->as.if_.cond_count);
    if (is < 0 && x->flow == ON && only_returns(s)) x->guards++;       /* a text behind it is wanted only if it goes on */
    else if (is < 0) stop(x, "a condition is known only when the program runs");
    else if (!is) run(x, s->as.if_.else_items, s->as.if_.else_count);
    else if (s->kind == TT_S_IF) run(x, s->as.if_.then_items, s->as.if_.then_count);
}

/* The number of the clause that is taken, or UINT32_MAX. */
static uint32_t choose(Exact *x, const TtStmt *s) {
    const Cv *subject = eval(x, s->as.switch_.subject);
    uint32_t otherwise = UINT32_MAX;
    for (uint32_t i = 0; i < s->as.switch_.clause_count && x->flow == ON; i++) {
        const TtClause *c = &s->as.switch_.clauses[i];
        if (c->is_default) otherwise = i;
        for (uint32_t k = 0; !c->is_default && k < c->pat_count; k++) {
            int is = match(x, c->pats[k], subject);
            if (is == 1 && c->wheres && c->wheres[k]) is = truth(x, eval(x, c->wheres[k]));
            if (is < 0) stop(x, "which case it is is known only when the program runs");
            if (is) return i;
        }
    }
    return otherwise;
}

static void run_switch(Exact *x, const TtStmt *s) {
    uint32_t i = choose(x, s);
    if (x->flow != ON) return;
    if (i == UINT32_MAX) { stop(x, "no case fits"); return; }
    for (;; i = x->clause, x->flow = ON) {
        run(x, s->as.switch_.clauses[i].body, s->as.switch_.clauses[i].body_count);
        if (x->flow != FALL) return;
    }
}

static void leave(Exact *x, Flow how, TtExpr *e) {
    const Cv *v = eval(x, e);
    if (x->flow != ON) return;
    x->flow = how;
    x->value = v;
}

static void run_one(Exact *x, TtStmt *s) {
    switch (s->kind) {
    case TT_S_EXPR: (void)eval(x, s->as.expr); break;
    case TT_S_LET_VAR: {
        const Cv *v = eval(x, s->as.let_var.init);
        if (x->flow == ON && match(x, s->as.let_var.pat, v) != 1) stop(x, "parts of a value are not known");
        break;
    }
    case TT_S_FUNC: case TT_S_TYPE: break;
    case TT_S_RETURN: leave(x, RETURN, s->as.expr); break;
    case TT_S_YIELD_VALUE: leave(x, YIELD, s->as.expr); break;
    case TT_S_BREAK: x->flow = BREAK; x->left = s->as.target; break;
    case TT_S_FALLTHROUGH: x->flow = FALL; x->clause = s->as.fall; break;
    case TT_S_BLOCK: run(x, s->as.block.items, s->as.block.count); break;
    case TT_S_IF: case TT_S_GUARD: run_if(x, s); break;
    case TT_S_SWITCH: run_switch(x, s); break;
    case TT_S_DO: run(x, s->as.do_.items, s->as.do_.count); break;
    default: stop(x, "a statement in it is not followed"); break;
    }
    if (x->flow == BREAK && x->left == s) x->flow = ON;
}

static void run(Exact *x, TtStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count && x->flow == ON; i++) run_one(x, stmts[i]);
}

/* ---- AST reachability for Builtin.globalStringTablePointer ---- */

/* Before typechecking a library body just to learn whether it asks for a constant text, run a breadth-first walk over
 * its syntax tree in the SDK image, following only @_transparent SDK declarations visible in each declaration's module
 * scope. A non-log @_transparent function (e.g. a math or vector operator) whose body cannot be typechecked has no path
 * to globalStringTablePointer and can be called via its library symbol without failing as a log function. */

typedef struct StrInitEntry {
    SdkDeclId id;
    SdkModuleId mod;
} StrInitEntry;

struct TtConstCache {
    pthread_mutex_t mu;
    SdkImage *img;
    _Atomic uint8_t *state;             /* 0=unknown, 1=false (whole decl), 2=true (whole decl) */
    uint32_t state_count;
    StrInitEntry *str_inits;
    uint32_t str_init_count;
    _Atomic bool ready;
};

void tt_const_cache_init(OneModule *m);
void tt_const_cache_init(OneModule *m) {
    if (!m || m->const_cache) return;
    struct TtConstCache *c = calloc(1, sizeof(*c));
    if (!c) return;
    if (pthread_mutex_init(&c->mu, NULL) != 0) { free(c); return; }
    m->const_cache = c;
}

void tt_const_cache_free(OneModule *m);
void tt_const_cache_free(OneModule *m) {
    struct TtConstCache *c = m ? m->const_cache : NULL;
    if (!c) return;
    free(c->state);
    free(c->str_inits);
    pthread_mutex_destroy(&c->mu);
    free(c);
    m->const_cache = NULL;
}

static struct TtConstCache *const_cache_for(OneCx *cx, SdkImage *img) {
    OneModule *m = cx->module;
    struct TtConstCache *c = m ? m->const_cache : NULL;
    if (!c || !img) return NULL;
    if (atomic_load_explicit(&c->ready, memory_order_acquire) && c->img == img) return c;
    pthread_mutex_lock(&c->mu);
    if (c->img != img) {
        free(c->state);
        free(c->str_inits);
        c->img = img;
        c->state_count = sdk_decl_count(img) + 1u;
        c->state = calloc(c->state_count, sizeof(*c->state));
        c->str_inits = NULL;
        c->str_init_count = 0;
        const SdkIds ids = sdk_members_anywhere(img, sv_from_cstr("init"));
        uint32_t cap = 0;
        for (uint32_t i = 0; i < ids.count; i++) {
            SdkDecl cd;
            if (!sdk_decl(img, ids.ids[i], &cd)) continue;
            if (!(cd.flags & SDK_DECL_TRANSPARENT) || !cd.full_name) continue;
            if (strcmp(cd.full_name, "init(stringLiteral:)") != 0 &&
                strcmp(cd.full_name, "init(stringInterpolation:)") != 0) continue;
            if (c->str_init_count == cap) {
                uint32_t ncap = cap ? cap * 2u : 16u;
                StrInitEntry *more = realloc(c->str_inits, ncap * sizeof(*more));
                if (!more) break;
                c->str_inits = more;
                cap = ncap;
            }
            c->str_inits[c->str_init_count++] = (StrInitEntry){.id = ids.ids[i], .mod = cd.module};
        }
        atomic_store_explicit(&c->ready, c->state != NULL, memory_order_release);
    }
    pthread_mutex_unlock(&c->mu);
    return c->state ? c : NULL;
}

typedef struct ModScope { SdkModuleId mod; SdkScope *scope; bool str_init_done; } ModScope;

typedef struct AstSeek {
    SdkImage *img;
    struct TtConstCache *cache;
    Arena arena;
    ONE_VEC(SdkDeclId) seen;            /* open-addressed hash set of enqueued SdkDeclIds */
    uint32_t seen_count;
    ONE_VEC(SdkDeclId) queue;           /* BFS worklist */
    ONE_VEC(ModScope) scopes;
    SdkDeclId root;
    bool partial_root;
    bool partial_root_skipped;
} AstSeek;

typedef struct AstEnv {
    uint32_t ms_idx;
    SdkDeclId nominal;
} AstEnv;

static bool ast_walk_stmts(AstSeek *s, const AstEnv *env, AstStmt *const *stmts, uint32_t count);
static bool ast_walk_expr(AstSeek *s, const AstEnv *env, const AstExpr *e);

static void grow_seen(AstSeek *s) {
    const uint32_t count = s->seen.count, size = count ? count * 2u : 64u;
    const SdkDeclId *old = s->seen.items;
    s->seen.items = ONE_NEW_N(&s->arena, SdkDeclId, size);
    s->seen.count = s->seen.cap = size;
    for (uint32_t i = 0; i < count; i++) {
        if (!old[i]) continue;
        uint32_t at = old[i] * 2654435769u & (size - 1u);
        while (s->seen.items[at]) at = (at + 1u) & (size - 1u);
        s->seen.items[at] = old[i];
    }
}

static void ast_enqueue(AstSeek *s, SdkDeclId id) {
    if (!id) return;
    if (s->partial_root && id == s->root) {
        s->partial_root_skipped = true;
        return;
    }
    if (s->cache && id < s->cache->state_count &&
        atomic_load_explicit(&s->cache->state[id], memory_order_relaxed) == 1u) return;
    if (s->seen_count * 2u >= s->seen.count) grow_seen(s);
    uint32_t at = id * 2654435769u & (s->seen.count - 1u);
    while (s->seen.items[at] && s->seen.items[at] != id) at = (at + 1u) & (s->seen.count - 1u);
    if (s->seen.items[at]) return;
    s->seen.items[at] = id;
    s->seen_count++;
    *ONE_PUSH(&s->arena, &s->queue) = id;
}

static uint32_t seek_scope(AstSeek *s, SdkModuleId mod) {
    for (uint32_t i = 0; i < s->scopes.count; i++)
        if (s->scopes.items[i].mod == mod) return i;
    SdkModule m;
    if (!sdk_module(s->img, mod, &m)) return UINT32_MAX;
    SdkModuleId *mods = ONE_NEW_N(&s->arena, SdkModuleId, m.imports.count + 1u);
    mods[0] = mod;
    if (m.imports.count) memcpy(mods + 1, m.imports.ids, sizeof *mods * m.imports.count);
    SdkScope *scope = sdk_scope_create(s->img, mods, m.imports.count + 1u);
    const uint32_t idx = s->scopes.count;
    *ONE_PUSH(&s->arena, &s->scopes) = (ModScope){.mod = mod, .scope = scope};
    return idx;
}

static const SdkScope *env_scope(const AstSeek *s, const AstEnv *env) {
    return env->ms_idx < s->scopes.count ? s->scopes.items[env->ms_idx].scope : NULL;
}

static void ast_enqueue_ids(AstSeek *s, SdkIds ids, const SdkScope *scope) {
    for (uint32_t i = 0; i < ids.count; i++) {
        const SdkDeclId id = ids.ids[i];
        if (s->cache && id < s->cache->state_count &&
            atomic_load_explicit(&s->cache->state[id], memory_order_relaxed) == 1u) continue;
        uint32_t flags = 0;
        SdkModuleId mod = SDK_NONE;
        if (!sdk_decl_brief(s->img, id, NULL, &flags, &mod)) continue;
        if ((flags & SDK_DECL_TRANSPARENT) && sdk_scope_has(scope, mod)) ast_enqueue(s, id);
    }
}

static void ast_enqueue_type_inits(AstSeek *s, SdkIds ids, const SdkScope *scope) {
    for (uint32_t i = 0; i < ids.count; i++) {
        AstDeclKind kind = DECL_STRUCT;
        SdkModuleId mod = SDK_NONE;
        if (!sdk_decl_brief(s->img, ids.ids[i], &kind, NULL, &mod) || !sdk_scope_has(scope, mod)) continue;
        if (kind != DECL_STRUCT && kind != DECL_ENUM && kind != DECL_CLASS && kind != DECL_ACTOR) continue;
        ast_enqueue_ids(s, sdk_members(s->img, ids.ids[i], sv_from_cstr("init")), scope);
    }
}

static void ast_enqueue_string_inits(AstSeek *s, uint32_t ms_idx) {
    if (ms_idx >= s->scopes.count || !s->scopes.items[ms_idx].scope || s->scopes.items[ms_idx].str_init_done) return;
    s->scopes.items[ms_idx].str_init_done = true;
    const SdkScope *scope = s->scopes.items[ms_idx].scope;
    if (s->cache) {
        for (uint32_t i = 0; i < s->cache->str_init_count; i++) {
            const StrInitEntry e = s->cache->str_inits[i];
            if (sdk_scope_has(scope, e.mod)) ast_enqueue(s, e.id);
        }
        return;
    }
    const SdkIds ids = sdk_members_anywhere(s->img, sv_from_cstr("init"));
    for (uint32_t i = 0; i < ids.count; i++) {
        SdkDecl cd;
        if (!sdk_decl(s->img, ids.ids[i], &cd)) continue;
        if (!(cd.flags & SDK_DECL_TRANSPARENT) || !sdk_scope_has(scope, cd.module) || !cd.full_name) continue;
        if (strcmp(cd.full_name, "init(stringLiteral:)") == 0 ||
            strcmp(cd.full_name, "init(stringInterpolation:)") == 0)
            ast_enqueue(s, ids.ids[i]);
    }
}

static bool ast_walk_pat(AstSeek *s, const AstEnv *env, const AstPattern *p) {
    if (!p) return false;
    switch (p->kind) {
    case PAT_VALUE_BINDING: return ast_walk_pat(s, env, p->as.binding.inner);
    case PAT_TUPLE:
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
            if (ast_walk_pat(s, env, p->as.tuple.elems[i].pat)) return true;
        return false;
    case PAT_ENUM_CASE: return ast_walk_pat(s, env, p->as.enum_case.sub_pat);
    case PAT_OPTIONAL: return ast_walk_pat(s, env, p->as.optional.inner);
    case PAT_IS: return ast_walk_pat(s, env, p->as.is_pat.sub);
    case PAT_EXPR: return ast_walk_expr(s, env, p->as.expr_pat.expr);
    default: return false;
    }
}

static bool ast_walk_conds(AstSeek *s, const AstEnv *env, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (ast_walk_expr(s, env, conds[i].expr)) return true;
        if (ast_walk_pat(s, env, conds[i].pattern)) return true;
    }
    return false;
}

static bool ast_walk_switch_cases(AstSeek *s, const AstEnv *env, const AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstSwitchCase *c = &cases[i];
        for (uint32_t k = 0; k < c->pattern_count; k++) {
            if (ast_walk_pat(s, env, c->patterns[k])) return true;
            if (c->where_clauses && ast_walk_expr(s, env, c->where_clauses[k])) return true;
        }
        if (ast_walk_stmts(s, env, c->stmts, c->stmt_count)) return true;
        for (uint32_t k = 0; k < c->if_config_count; k++) {
            if (ast_walk_stmts(s, env, c->if_config[k].stmts, c->if_config[k].stmt_count)) return true;
            if (ast_walk_switch_cases(s, env, c->if_config[k].cases, c->if_config[k].case_count)) return true;
        }
    }
    return false;
}

static bool ast_acc_matches(DclAcc acc, StrView kind) {
    if (acc == DCL_ACC_COUNT) return true;
    switch (acc) {
    case DCL_GET: return sv_eq_cstr(kind, "get") || kind.len == 0;
    case DCL_SET: return sv_eq_cstr(kind, "set");
    case DCL_MODIFY: return sv_eq_cstr(kind, "_modify");
    case DCL_READ: return sv_eq_cstr(kind, "_read");
    case DCL_WILL_SET: return sv_eq_cstr(kind, "willSet");
    case DCL_DID_SET: return sv_eq_cstr(kind, "didSet");
    case DCL_INIT_ACC: return sv_eq_cstr(kind, "init");
    case DCL_ADDRESS: return sv_eq_cstr(kind, "unsafeAddress");
    case DCL_MUT_ADDRESS: return sv_eq_cstr(kind, "unsafeMutableAddress");
    case DCL_BORROW: return sv_eq_cstr(kind, "borrow");
    case DCL_MUTATE: return sv_eq_cstr(kind, "mutate");
    default: return true;
    }
}

static bool ast_walk_decl(AstSeek *s, const AstEnv *env, const AstDecl *d, DclAcc acc) {
    if (!d) return false;
    switch (d->kind) {
    case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
        for (uint32_t i = 0; i < d->as.func_decl.param_count; i++)
            if (ast_walk_expr(s, env, d->as.func_decl.params[i].default_val)) return true;
        if (ast_walk_stmts(s, env, d->as.func_decl.body, d->as.func_decl.body_count)) return true;
        for (uint32_t i = 0; i < d->as.func_decl.accessor_count; i++) {
            const AstAccessor *a = &d->as.func_decl.accessors[i];
            if (ast_acc_matches(acc, a->kind) && ast_walk_stmts(s, env, a->body, a->body_count)) return true;
        }
        return false;
    case DECL_VAR: case DECL_LET:
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[i];
            if (ast_walk_expr(s, env, b->init)) return true;
            for (uint32_t k = 0; k < b->accessor_count; k++) {
                const AstAccessor *a = &b->accessors[k];
                if (ast_acc_matches(acc, a->kind) && ast_walk_stmts(s, env, a->body, a->body_count)) return true;
            }
        }
        return false;
    case DECL_IF_CONFIG:
        for (uint32_t i = 0; i < d->as.if_config.clause_count; i++) {
            const AstIfConfigClause *cl = &d->as.if_config.clauses[i];
            for (uint32_t k = 0; k < cl->decl_count; k++)
                if (ast_walk_decl(s, env, cl->decls[k], DCL_ACC_COUNT)) return true;
            if (ast_walk_stmts(s, env, cl->stmts, cl->stmt_count)) return true;
        }
        return false;
    case DECL_STMT: return ast_walk_stmts(s, env, &d->as.stmt_decl.stmt, 1u);
    case DECL_POUND_EXPR: return ast_walk_expr(s, env, d->as.pound_decl.expr);
    default: return false;
    }
}

static bool ast_walk_expr(AstSeek *s, const AstEnv *env, const AstExpr *e) {
    if (!e) return false;
    const SdkScope *scope = env_scope(s, env);
    switch (e->kind) {
    case EXPR_IDENT: {
        const StrView name = e->as.ident.name;
        if (sv_eq_cstr(name, "globalStringTablePointer")) return true;
        if (!scope) return false;
        ast_enqueue_ids(s, sdk_lookup(s->img, name), scope);
        if (env->nominal != SDK_NONE) {
            ast_enqueue_ids(s, sdk_members(s->img, env->nominal, name), scope);
            const SdkIds supers = sdk_superclasses(s->img, env->nominal);
            for (uint32_t i = 0; i < supers.count; i++)
                ast_enqueue_ids(s, sdk_members(s->img, supers.ids[i], name), scope);
        }
        return false;
    }
    case EXPR_MEMBER: {
        if (ast_walk_expr(s, env, e->as.member.base)) return true;
        const StrView name = e->as.member.member.name;
        if (sv_eq_cstr(name, "globalStringTablePointer")) return true;
        if (!scope) return false;
        ast_enqueue_ids(s, sdk_lookup(s->img, name), scope);
        ast_enqueue_ids(s, sdk_members_anywhere(s->img, name), scope);
        return false;
    }
    case EXPR_IMPLICIT_MEMBER:
        if (scope) ast_enqueue_ids(s, sdk_members_anywhere(s->img, e->as.ident.name), scope);
        return false;
    case EXPR_CALL: {
        if (ast_walk_expr(s, env, e->as.call.callee)) return true;
        for (uint32_t i = 0; i < e->as.call.arg_count; i++)
            if (ast_walk_expr(s, env, e->as.call.args[i].value)) return true;
        for (uint32_t i = 0; i < e->as.call.trailer_count; i++)
            if (ast_walk_expr(s, env, e->as.call.trailers[i].closure)) return true;
        const AstExpr *callee = e->as.call.callee;
        while (callee && callee->kind == EXPR_SPECIALIZE) callee = callee->as.specialize.base;
        if (scope && callee) {
            if (callee->kind == EXPR_IDENT) {
                const StrView name = callee->as.ident.name;
                ast_enqueue_type_inits(s, sdk_lookup(s->img, name), scope);
                if (env->nominal != SDK_NONE)
                    ast_enqueue_type_inits(s, sdk_members(s->img, env->nominal, name), scope);
            } else if (callee->kind == EXPR_MEMBER) {
                const StrView name = callee->as.member.member.name;
                ast_enqueue_type_inits(s, sdk_lookup(s->img, name), scope);
                ast_enqueue_type_inits(s, sdk_members_anywhere(s->img, name), scope);
            } else if (callee->kind == EXPR_IMPLICIT_MEMBER && sv_eq_cstr(callee->as.ident.name, "init") &&
                       env->nominal != SDK_NONE) {
                ast_enqueue_ids(s, sdk_members(s->img, env->nominal, sv_from_cstr("init")), scope);
            }
        }
        return false;
    }
    case EXPR_SUBSCRIPT:
        if (ast_walk_expr(s, env, e->as.call.callee)) return true;
        for (uint32_t i = 0; i < e->as.call.arg_count; i++)
            if (ast_walk_expr(s, env, e->as.call.args[i].value)) return true;
        for (uint32_t i = 0; i < e->as.call.trailer_count; i++)
            if (ast_walk_expr(s, env, e->as.call.trailers[i].closure)) return true;
        if (scope) ast_enqueue_ids(s, sdk_members_anywhere(s->img, sv_from_cstr("subscript")), scope);
        return false;
    case EXPR_SPECIALIZE: return ast_walk_expr(s, env, e->as.specialize.base);
    case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY:
        if (ast_walk_expr(s, env, e->as.op_expr.lhs) || ast_walk_expr(s, env, e->as.op_expr.rhs)) return true;
        if (scope) ast_enqueue_ids(s, sdk_operator_functions(s->img, e->as.op_expr.op), scope);
        return false;
    case EXPR_ASSIGN:
        return ast_walk_expr(s, env, e->as.op_expr.lhs) || ast_walk_expr(s, env, e->as.op_expr.rhs);
    case EXPR_TERNARY:
        return ast_walk_expr(s, env, e->as.ternary.cond) || ast_walk_expr(s, env, e->as.ternary.then_expr) ||
               ast_walk_expr(s, env, e->as.ternary.else_expr);
    case EXPR_CAST: return ast_walk_expr(s, env, e->as.cast.expr);
    case EXPR_TRY: return ast_walk_expr(s, env, e->as.try_expr.expr);
    case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE:
    case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
        return ast_walk_expr(s, env, e->as.unary.inner);
    case EXPR_CLOSURE:
        for (uint32_t i = 0; i < e->as.closure.capture_count; i++)
            if (ast_walk_expr(s, env, e->as.closure.captures[i].init)) return true;
        return ast_walk_stmts(s, env, e->as.closure.body, e->as.closure.body_count);
    case EXPR_TUPLE:
        for (uint32_t i = 0; i < e->as.tuple.elem_count; i++)
            if (ast_walk_expr(s, env, e->as.tuple.elems[i].value)) return true;
        return false;
    case EXPR_ARRAY:
        for (uint32_t i = 0; i < e->as.array.elem_count; i++)
            if (ast_walk_expr(s, env, e->as.array.elems[i])) return true;
        return false;
    case EXPR_DICT:
        for (uint32_t i = 0; i < e->as.dict.elem_count; i++)
            if (ast_walk_expr(s, env, e->as.dict.elems[i].key) || ast_walk_expr(s, env, e->as.dict.elems[i].value)) return true;
        return false;
    case EXPR_STRING_INTERP:
        for (uint32_t i = 0; i < e->as.interp.part_count; i++)
            if (ast_walk_expr(s, env, e->as.interp.parts[i])) return true;
        ast_enqueue_string_inits(s, env->ms_idx);
        return false;
    case EXPR_STRING:
        ast_enqueue_string_inits(s, env->ms_idx);
        return false;
    case EXPR_KEYPATH:
        for (uint32_t i = 0; i < e->as.keypath.comp_count; i++)
            for (uint32_t k = 0; k < e->as.keypath.comps[i].arg_count; k++)
                if (ast_walk_expr(s, env, e->as.keypath.comps[i].args[k].value)) return true;
        return false;
    case EXPR_POUND_EXPR:
        if (ast_walk_expr(s, env, e->as.pound.expansion)) return true;
        for (uint32_t i = 0; i < e->as.pound.arg_count; i++)
            if (ast_walk_expr(s, env, e->as.pound.args[i].value)) return true;
        for (uint32_t i = 0; i < e->as.pound.trailer_count; i++)
            if (ast_walk_expr(s, env, e->as.pound.trailers[i].closure)) return true;
        return false;
    case EXPR_IF: case EXPR_SWITCH: case EXPR_DO:
        return ast_walk_stmts(s, env, &e->as.stmt_expr.stmt, 1u);
    case EXPR_IF_CONFIG:
        if (ast_walk_expr(s, env, e->as.if_config.base)) return true;
        for (uint32_t i = 0; i < e->as.if_config.clause_count; i++) {
            const AstIfConfigClause *cl = &e->as.if_config.clauses[i];
            if (ast_walk_expr(s, env, cl->chain)) return true;
            for (uint32_t k = 0; k < cl->decl_count; k++)
                if (ast_walk_decl(s, env, cl->decls[k], DCL_ACC_COUNT)) return true;
            if (ast_walk_stmts(s, env, cl->stmts, cl->stmt_count)) return true;
            if (ast_walk_switch_cases(s, env, cl->cases, cl->case_count)) return true;
        }
        return false;
    default: return false;
    }
}

static bool ast_walk_stmts(AstSeek *s, const AstEnv *env, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *st = stmts[i];
        if (!st) continue;
        switch (st->kind) {
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW:
            if (ast_walk_expr(s, env, st->as.expr)) return true;
            break;
        case STMT_DECL:
            if (ast_walk_decl(s, env, st->as.decl, DCL_ACC_COUNT)) return true;
            break;
        case STMT_DEFER:
            if (ast_walk_stmts(s, env, st->as.block.body, st->as.block.body_count)) return true;
            break;
        case STMT_IF: case STMT_GUARD:
            if (ast_walk_conds(s, env, st->as.if_stmt.conds, st->as.if_stmt.cond_count) ||
                ast_walk_stmts(s, env, st->as.if_stmt.then_body, st->as.if_stmt.then_count) ||
                ast_walk_stmts(s, env, &st->as.if_stmt.else_if, st->as.if_stmt.else_if ? 1u : 0u) ||
                ast_walk_stmts(s, env, st->as.if_stmt.else_body, st->as.if_stmt.else_count)) return true;
            break;
        case STMT_SWITCH:
            if (ast_walk_expr(s, env, st->as.switch_stmt.subject) ||
                ast_walk_switch_cases(s, env, st->as.switch_stmt.cases, st->as.switch_stmt.case_count)) return true;
            break;
        case STMT_FOR_IN:
            if (ast_walk_expr(s, env, st->as.for_in.sequence) || ast_walk_expr(s, env, st->as.for_in.where_expr) ||
                ast_walk_pat(s, env, st->as.for_in.pattern) ||
                ast_walk_stmts(s, env, st->as.for_in.body, st->as.for_in.body_count)) return true;
            break;
        case STMT_WHILE:
            if (ast_walk_conds(s, env, st->as.while_stmt.conds, st->as.while_stmt.cond_count) ||
                ast_walk_stmts(s, env, st->as.while_stmt.body, st->as.while_stmt.body_count)) return true;
            break;
        case STMT_REPEAT_WHILE:
            if (ast_walk_stmts(s, env, st->as.repeat_while.body, st->as.repeat_while.body_count) ||
                ast_walk_expr(s, env, st->as.repeat_while.cond)) return true;
            break;
        case STMT_DO:
            if (ast_walk_stmts(s, env, st->as.do_stmt.body, st->as.do_stmt.body_count)) return true;
            for (uint32_t k = 0; k < st->as.do_stmt.catch_count; k++) {
                const AstCatchClause *cc = &st->as.do_stmt.catches[k];
                for (uint32_t p = 0; p < cc->pattern_count; p++) {
                    if (ast_walk_pat(s, env, cc->patterns[p])) return true;
                    if (cc->where_clauses && ast_walk_expr(s, env, cc->where_clauses[p])) return true;
                }
                if (ast_walk_stmts(s, env, cc->body, cc->body_count)) return true;
            }
            break;
        case STMT_LABELED:
            if (ast_walk_stmts(s, env, &st->as.labeled.stmt, 1u)) return true;
            break;
        case STMT_IF_CONFIG:
            for (uint32_t k = 0; k < st->as.if_config.clause_count; k++) {
                const AstIfConfigClause *cl = &st->as.if_config.clauses[k];
                for (uint32_t j = 0; j < cl->decl_count; j++)
                    if (ast_walk_decl(s, env, cl->decls[j], DCL_ACC_COUNT)) return true;
                if (ast_walk_stmts(s, env, cl->stmts, cl->stmt_count)) return true;
                if (ast_walk_switch_cases(s, env, cl->cases, cl->case_count)) return true;
            }
            break;
        default: break;
        }
    }
    return false;
}

static bool ast_bfs_reaches(AstSeek *s, SdkDeclId root, DclAcc root_acc) {
    s->root = root;
    s->partial_root = root_acc != DCL_ACC_COUNT;
    s->partial_root_skipped = false;
    if (s->seen_count * 2u >= s->seen.count) grow_seen(s);
    uint32_t rat = root * 2654435769u & (s->seen.count - 1u);
    while (s->seen.items[rat] && s->seen.items[rat] != root) rat = (rat + 1u) & (s->seen.count - 1u);
    s->seen.items[rat] = root;
    s->seen_count++;
    *ONE_PUSH(&s->arena, &s->queue) = root;
    for (uint32_t head = 0; head < s->queue.count; head++) {
        const SdkDeclId id = s->queue.items[head];
        SdkDecl decl;
        const AstDecl *ast = sdk_decl(s->img, id, &decl) ? sdk_ast_with_body(s->img, id) : NULL;
        if (!ast) continue;
        const AstEnv env = {.ms_idx = seek_scope(s, decl.module), .nominal = decl.nominal};
        if (ast_walk_decl(s, &env, ast, head == 0 ? root_acc : DCL_ACC_COUNT)) return true;
    }
    return false;
}

bool tt_ast_may_need_constant(OneCx *cx, const Dcl *d);
bool tt_ast_may_need_constant(OneCx *cx, const Dcl *d) {
    if (!d) return false;
    for (uint32_t i = 0; i < cx->without_constant.count; i++)
        if (cx->without_constant.items[i] == d) return false;
    SdkImage *img = dcl_sdk_image(cx);
    const Dcl *written = d->kind == DCL_ACCESSOR ? d->parent : d;
    if (!img || !written || !written->image_id) return true;
    const DclAcc root_acc = d->kind == DCL_ACCESSOR ? d->acc : DCL_ACC_COUNT;
    struct TtConstCache *cache = const_cache_for(cx, img);
    const SdkDeclId root = written->image_id;
    if (cache && root < cache->state_count) {
        const uint8_t st = atomic_load_explicit(&cache->state[root], memory_order_relaxed);
        if (st == 1u) return false;
        if (st == 2u && root_acc == DCL_ACC_COUNT) return true;
    }
    AstSeek s = {.img = img, .cache = cache};
    arena_init(&s.arena, 16u * 1024u);
    const bool may = ast_bfs_reaches(&s, root, root_acc);
    if (cache) {
        if (!may) {
            if (!s.partial_root_skipped) {
                const uint32_t first = root_acc == DCL_ACC_COUNT ? 0u : 1u;
                for (uint32_t i = first; i < s.queue.count; i++) {
                    const SdkDeclId qid = s.queue.items[i];
                    if (qid < cache->state_count)
                        atomic_store_explicit(&cache->state[qid], 1u, memory_order_relaxed);
                }
            }
        } else if (root_acc == DCL_ACC_COUNT && root < cache->state_count) {
            atomic_store_explicit(&cache->state[root], 2u, memory_order_relaxed);
        }
    }
    for (uint32_t i = 0; i < s.scopes.count; i++)
        if (s.scopes.items[i].scope) sdk_scope_free(s.scopes.items[i].scope);
    arena_free(&s.arena);
    if (!may) *ONE_PUSH(cx->arena, &cx->without_constant) = d;
    return may;
}

/* ---- The search ---- */

static const TtConstant *found(const Exact *x) {
    Arena *arena = x->f->cx->arena;
    TtConstant *c = ONE_NEW(arena, TtConstant);
    char *text = ONE_NEW_N(arena, char, x->text.len + 1u);
    const Dcl **chain = ONE_NEW_N(arena, const Dcl *, x->depth);
    memcpy(text, x->text.ptr, x->text.len);
    memcpy(chain, x->calls, sizeof *chain * x->depth);
    *c = (TtConstant){.text = sv_make(text, x->text.len), .chain = chain, .count = x->depth,
                      .number = ++x->f->cx->constant_count, .uses = ONE_NEW_N(arena, uint32_t, x->depth + 1u)};
    return c;
}

void fold_find_constant(Fold *f, TtExpr *e) {
    OneCx *cx = f->cx;
    if (!tt_ast_may_need_constant(cx, e->as.call.callee.decl) || !fold_leads_to_pointer(f, e->as.call.callee.decl)) {
        e->as.call.callee.wants_constant = false;
        return;
    }
    const uint32_t at = fold_known(f, e->as.call.callee.decl);
    if (!f->known.items[at].body && f->copy) return;
    if (!f->known.items[at].body) {
        one_refuse(cx, ONE_TREE, ONE_WHY_UNSUPPORTED, ONE_CAP_LIBRARY, e->loc, "a function for log messages cannot be read: %s (%s)",
                   f->known.items[at].why, f->known.items[at].place);
        return;
    }
    const Around out = f->now;
    const uint32_t mark = one_mark(cx), holes = f->holes.count;
    uint8_t used[ONE_CAP_COUNT];
    memcpy(used, cx->cap_used, sizeof used);
    f->now = (Around){.depth = 1};                      /* so that it writes nothing into the tree of the program */
    Exact x = {.f = f, .why = "it does not ask for a constant", .program = e};
    f->exact = true;
    (void)call(&x, e);
    f->exact = false;
    f->now = out;
    f->holes.count = holes;
    cx->refusals.count = mark;
    memcpy(cx->cap_used, used, sizeof used);
    if (x.found && x.depth) e->as.call.callee.constant = found(&x);
    else if (!f->copy) one_refuse(cx, ONE_TREE, ONE_WHY_UNSUPPORTED, ONE_CAP_LIBRARY, e->loc, "the format of a log message is not constant: %s%s%s%s%s",
                    x.lost ? x.lost : x.why, x.unread ? "; a function was not read: " : "", x.unread ? x.unread : "", x.unread ? " at " : "",
                    x.unread ? x.unread_at : "");
}
