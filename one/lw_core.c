/*
 * lw_core.c: the frame that all lowering runs in. The state of one function: open cleanups, targets of jumps, variables,
 * the ways out; and the dispatch to the handlers.
 *
 * Code behind a call that never returns has no block. The builder then makes values that are in no block, so handlers
 * need not ask. A way out is remembered and written at the end: one `return` for all returns of a function.
 */
#include "ir_region.h"
#include "lw.h"
#include "lw_place.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P17); these lines go when they are there. */
bool lw_bind_params(LwFn *f, const TtBody *body);
bool lw_never_called(LwFn *f, const TtBody *body);
bool lw_is_shared(LwFn *f, const Dcl *decl);
void lw_set_shared(LwFn *f, const Dcl *decl);
void lw_set_local_func(LwFn *f, const TtBody *body);
const TtBody *lw_find_local_func(LwFn *f, const Dcl *decl);

/* Proposed for lw.h (REVIEW_BUILDERS.md, P44); these lines go when they are there. */
LwVal lw_own_pack(LwFn *f, IrValue *pack);
bool lw_put_pack(LwFn *f, LwVal pack, IrValue *whole, uint32_t first);

/* ---- State ---- */

typedef struct Cleanup {
    LwCleanupFn run;             /* NULL: it ends the scope of a variable and writes no code */
    void *data;
    bool on;
    bool stays;                  /* memory for an index or beside the wanted element: it outlives the read around it */
    bool lends;                                              /* a value that cannot escape borrows from what it ends */
    bool no_lend;                /* consumed IR_INDIRECT_IN temp: emptied by the callee, cannot lend a lifetime */
} Cleanup;

typedef struct Target {
    const TtStmt *stmt;
    LwJump *on_break, *on_continue;
} Target;

typedef struct ErrorTarget {
    LwJump *to;
    const Ty *type;
    IrValue *into;               /* memory for an error of unknown size; else the block takes the error */
    LwUnseen *unseen;            /* nobody looks at the error: it does not go there */
} ErrorTarget;

/* From the id of a declaration or the number of a placeholder to what it stands for. */
typedef struct Map {
    struct { uint32_t key; void *value; } *slots;            /* value NULL: free */
    uint32_t count, cap;                                     /* cap: 0 or a power of two */
} Map;

/* The first return is kept open. If it stays the only one, `return` goes right there; else all of them branch to one block. */
typedef struct Return {
    bool seen;
    IrBlock *open;
    IrValue **values;                                        /* the direct results */
    uint32_t count;
    IrBlock *block;
    const IrScope *scope;                                    /* what is visible at every one of them */
    SrcLoc first_loc; const IrScope *first;                  /* where the first one stands: the function ends there if it is the only one */
} Return;

struct LwState {
    ONE_VEC(Cleanup) cleanups;
    ONE_VEC(Target) targets;
    ONE_VEC(ErrorTarget) errors;
    ONE_VEC(LwJump *) nils;
    Map vars, holes, parts, shared, moved, funcs;
    IrScope *scope;                                          /* of the code that comes next, see `see` */
    bool begun;                                              /* the body, behind parameters and captures */
    LwVal *params;
    IrValue *const *outs;                                    /* the addresses in front of the parameters */
    LwJump error_exit;                                       /* block NULL: nobody asked for it yet */
    LwLent lent;
    Return ret;
    uint32_t mark;
    const char *outer_symbol;
};

static bool bug(LwFn *f, const char *what) { return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "%s", what); }

static uint32_t map_slot(const Map *m, uint32_t key) {
    uint32_t i = key * 2654435769u;
    i ^= i >> 16;
    for (i &= m->cap - 1; m->slots[i].value && m->slots[i].key != key; i = (i + 1) & (m->cap - 1)) {}
    return i;
}

static void *map_get(const Map *m, uint32_t key) { return m->cap ? m->slots[map_slot(m, key)].value : NULL; }

static void map_set(Arena *arena, Map *m, uint32_t key, void *value) {
    if (2 * (m->count + 1) > m->cap) {
        Map bigger = {.count = m->count, .cap = m->cap ? 2 * m->cap : 16};
        bigger.slots = one_alloc(arena, bigger.cap * sizeof *bigger.slots);
        for (uint32_t i = 0; i < m->cap; i++) {
            if (m->slots[i].value) bigger.slots[map_slot(&bigger, m->slots[i].key)] = m->slots[i];
        }
        *m = bigger;
    }
    uint32_t i = map_slot(m, key);
    if (!m->slots[i].value) m->count++;
    m->slots[i].key = key;
    m->slots[i].value = value;
}

/* ---- Cleanups ---- */

LwCleanup lw_push_cleanup(LwFn *f, LwCleanupFn run, void *data) {
    *ONE_PUSH(f->cx->arena, &f->state->cleanups) = (Cleanup){.run = run, .data = data, .on = true};
    return (LwCleanup){f->state->cleanups.count};
}

static void cleanup_switch(LwFn *f, LwCleanup c, bool on) {
    if (!c.index) return;
    if (c.index > f->state->cleanups.count) { bug(f, "a value is used after the end of its scope"); return; }
    f->state->cleanups.items[c.index - 1].on = on;
}
void lw_cleanup_off(LwFn *f, LwCleanup c) { cleanup_switch(f, c, false); }
void lw_cleanup_on(LwFn *f, LwCleanup c) { cleanup_switch(f, c, true); }

LwScope lw_scope(LwFn *f) { return f->state->cleanups.count; }

/* A variable can be seen from the next statement or expression on: then its value is there. */
static void see(LwFn *f) { f->b.scope = f->state->scope; }

/* The second form is that of wf_param, where the body has another `self` than the function. */
static bool is_self(const Dcl *d) {
    return d->kind == DCL_PARAM && (d->sub == UINT32_MAX || (d->flags & DCL_F_IMPLICIT && sv_eq_cstr(d->name, "self")));
}

static void open_variable(LwFn *f, const Dcl *decl, IrValue *value) {
    struct LwState *s = f->state;
    if (!value || !decl->name.len || !(decl->kind == DCL_PARAM || (decl->kind == DCL_VAR && dcl_is_local(decl)))) return;
    if (sv_starts_with_cstr(decl->name, "$__")) return;     /* ds_fresh has made it: nobody wrote it */
    /* An init first has the type or the empty object as self, then the one that the body means. */
    for (IrScope *known = s->begun ? NULL : s->scope; known; known = known->parent) {
        if (known->var != decl && !(is_self(known->var) && is_self(decl))) continue;
        known->is_made_here = value->is_addr;
        known->var = decl;
        known->value = value;
        return;
    }
    IrScope *scope = ONE_NEW(f->cx->arena, IrScope);
    *scope = (IrScope){.parent = s->scope, .var = decl, .value = value, .id = f->func->scopes.count,
                       .is_param = !s->begun || decl->kind == DCL_PARAM};
    *ONE_PUSH(f->cx->arena, &f->func->scopes) = scope;
    s->scope = scope;
    lw_push_cleanup(f, NULL, scope);
}

/* A cleanup may open scopes of its own (defer), so the list can move under it: it works on a copy. All cleanups of a way
 * out belong to the innermost scope: who stops there still sees every variable. */
static void run_cleanup(LwFn *f, Cleanup c, bool on_error) {
    if (!c.run) {
        const IrScope *ended = c.data;
        f->state->scope = ended->parent;
    } else if (c.on && irb_reachable(&f->b)) {
        c.run(f, c.data, on_error);
    }
}

void lw_end_scope(LwFn *f, LwScope s) {
    const IrScope *here = f->state->scope;
    while (f->state->cleanups.count > s) {
        const Cleanup c = f->state->cleanups.items[--f->state->cleanups.count];
        f->b.scope = here;
        f->state->lent.ended += c.on && c.lends;
        run_cleanup(f, c, false);
    }
    see(f);
}

void lw_end_making(LwFn *f, LwScope s, LwLent before, const Ty *formal) {
    if (f->state->lent.all == before.all || !tl_may_not_escape(f->cx, formal, f->sig)) lw_end_scope(f, s);
}

/* In the stock compiler a temporary value lives up to its last use, the call, and one in memory up to the end of the scope.
 * What ends an access, a coroutine or a closure may need the values in front of it, so nothing is moved over that: gives the
 * place behind the last such cleanup. */
static uint32_t first_that_moves(const LwFn *f, LwScope s, bool behind_variables) {
    uint32_t i = f->state->cleanups.count;
    for (; i > s; i--) {
        const Cleanup *c = &f->state->cleanups.items[i - 1];
        if (!c->run ? behind_variables : c->on && !lw_ends_memory(c->run, c->data) && !lw_ends_value(c->run)) break;
    }
    return i;
}

static void end_values(LwFn *f, LwScope s) {
    const uint32_t first = first_that_moves(f, s, false);
    for (uint32_t i = f->state->cleanups.count; i > first; i--) {
        const Cleanup c = f->state->cleanups.items[i - 1];
        if (!c.on || !c.run || !lw_ends_value(c.run)) continue;
        f->state->cleanups.items[i - 1].on = false;
        f->state->lent.ended += c.lends;
        run_cleanup(f, c, false);
    }
}

void lw_end_temporaries(LwFn *f, LwScope s) {
    end_values(f, s);
    lw_end_scope(f, s);
}

/* Nobody can point into the memory of a trivial value that only went by its address because the callee is generic. `place`: here
 * somebody can. */
void lw_no_lend(LwFn *f, LwScope from);
void lw_no_lend(LwFn *f, LwScope from) {
    for (uint32_t i = from; i < f->state->cleanups.count; i++) f->state->cleanups.items[i].no_lend = true;
}

/* Cleanups from an overridden dependent operand no longer lend to the result of `_overrideLifetime`. */
void lw_clear_lent(LwFn *f, LwLent before, LwLent after, LwScope from, LwScope to);
void lw_clear_lent(LwFn *f, LwLent before, LwLent after, LwScope from, LwScope to) {
    for (uint32_t i = from; i < to && i < f->state->cleanups.count; i++) {
        f->state->cleanups.items[i].no_lend = true;
        f->state->cleanups.items[i].lends = false;
    }
    const uint32_t dall = after.all - before.all;
    const uint32_t dplaces = after.places - before.places;
    f->state->lent.all = f->state->lent.all >= dall ? f->state->lent.all - dall : 0;
    f->state->lent.places = f->state->lent.places >= dplaces ? f->state->lent.places - dplaces : 0;
}

static bool lends(LwFn *f, Cleanup c, bool *place) {
    if (!c.on || !c.run || c.no_lend || lw_ends_access(c.run)) return false;
    if (!lw_ends_memory(c.run, c.data)) return true;
    const TlInfo *info = tl_info(f->cx, ((const IrValue *)c.data)->ty, f->sig);
    const bool here = !info || !info->is.known || info->addressable;
    *place |= here;
    return here || !info->is.trivial;
}

/* Whether something was lent, and so stays. An access ends here all the same: the stock compiler ends it behind the last use, and
 * whoever changes the storage after that must not find it open. Nothing is read through it any more: lw_subscript.c lends a copy of
 * what others can change. */
static bool keep_lent(LwFn *f, LwScope s, const Ty *formal) {
    bool left = false, lent = false, place = false;
    if (!tl_may_not_escape(f->cx, formal, f->sig)) return false;
    for (uint32_t i = s; i < f->state->cleanups.count; i++) {
        Cleanup *c = &f->state->cleanups.items[i];
        c->lends |= lends(f, *c, &place);
        lent |= c->on && c->lends;
    }
    if (!lent) return false;
    for (uint32_t i = f->state->cleanups.count; i > s; i--) {
        const Cleanup c = f->state->cleanups.items[i - 1];
        if (!c.on || !c.run) continue;
        if (lw_ends_access(c.run) && !left) {
            f->state->cleanups.items[i - 1].on = false;
            run_cleanup(f, c, false);
        } else left = true;
    }
    f->state->lent.all++;
    f->state->lent.places += place;
    return true;
}

void lw_end_call(LwFn *f, LwScope s, const Ty *formal) {
    if (!keep_lent(f, s, formal)) lw_end_temporaries(f, s);
}

void lw_keep_memory(LwFn *f, LwScope s) {
    for (uint32_t i = s; i < f->state->cleanups.count; i++) {
        Cleanup *c = &f->state->cleanups.items[i];
        c->stays = c->on && c->run && lw_ends_memory(c->run, c->data);
    }
}

/* Memory is freed in the order of the stack, so where some stays, all of it is freed later. */
void lw_end_read(LwFn *f, LwScope s, const Ty *formal) {
    bool stays = false;
    if (keep_lent(f, s, formal)) return;
    for (uint32_t i = s; i < f->state->cleanups.count; i++) {
        const Cleanup *c = &f->state->cleanups.items[i];
        if (!c->run) { stays = false; break; }
        stays = stays || (c->on && c->stays);
    }
    end_values(f, s);
    if (!stays) { lw_end_scope(f, s); return; }
    for (uint32_t i = f->state->cleanups.count; i > s; i--) {
        const Cleanup c = f->state->cleanups.items[i - 1];
        if (!c.on || c.stays || lw_frees_stack(c.run)) continue;
        f->state->cleanups.items[i - 1].on = false;
        f->state->lent.ended += c.lends;
        run_cleanup(f, c, false);
    }
}

LwLent lw_lent(LwFn *f) { return f->state->lent; }

bool lw_leaves_lender(LwFn *f, LwLent before, const Ty *formal) {
    return f->state->lent.places == before.places || !tl_may_not_escape(f->cx, formal, f->sig) ||
           lw_refuse(f, ONE_WHY_TODO, ONE_CAP_BASE, f->b.loc, "a value that cannot escape is given on, and it borrows from a temporary one");
}

/* `let s = a[i].span` keeps what `s` borrows from until the block ends. A coroutine or a write-back cannot wait so long: what
 * follows would find the storage in use, or unchanged. */
static bool keeps_only_values(LwFn *f, LwScope s) {
    for (uint32_t i = s; i < f->state->cleanups.count; i++) {
        const Cleanup c = f->state->cleanups.items[i];
        if (c.on && c.run && !lw_ends_value(c.run) && !lw_ends_memory(c.run, c.data) && !lw_ends_access(c.run)) {
            return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_BASE, f->b.loc, "a variable borrows from storage that is lent only for a call");
        }
    }
    return true;
}

/* An error ends the temporary values first, those of the calls around the one that throws too, and then the rest. */
void lw_leave_range(LwFn *f, LwScope s, LwScope count, bool on_error) {
    if (s > count || count > f->state->cleanups.count) { bug(f, "a jump into a scope that has ended"); return; }
    IrScope *here = f->state->scope;
    uint32_t first = count;
    if (on_error) {
        for (; first > s; first--) {
            const Cleanup *c = &f->state->cleanups.items[first - 1];
            if (!c->run || (c->on && !lw_ends_memory(c->run, c->data) && !lw_ends_value(c->run))) break;
        }
    }
    for (uint32_t pass = 0; pass < 2; pass++) {
        for (uint32_t i = count; i > (pass ? s : first); i--) {
            const Cleanup c = f->state->cleanups.items[i - 1];
            if (i > first && (c.run && lw_ends_value(c.run)) == (pass == 1)) continue;
            f->b.scope = here;
            run_cleanup(f, c, on_error);
        }
    }
    f->state->scope = here;
    see(f);
}

void lw_leave_to(LwFn *f, LwScope s, bool on_error) {
    lw_leave_range(f, s, f->state->cleanups.count, on_error);
}

/* ---- Variables and placeholders ---- */

LwVar *lw_var(LwFn *f, const Dcl *decl) { return map_get(&f->state->vars, decl->id); }

void lw_bind(LwFn *f, const Dcl *decl, LwVal value) {
    LwVar *var = ONE_NEW(f->cx->arena, LwVar);
    var->decl = decl;
    if (value.v && value.v->is_addr) var->addr = value.v;
    else var->value = value.v;
    if (value.v && !value.v->var) value.v->var = decl;
    open_variable(f, decl, value.v);
    map_set(f->cx->arena, &f->state->vars, decl->id, var);
}

void lw_bind_hole(LwFn *f, uint32_t hole, LwVal value) {
    LwVal *kept = ONE_NEW(f->cx->arena, LwVal);
    *kept = value;
    map_set(f->cx->arena, &f->state->holes, hole, kept);
}

bool lw_hole(LwFn *f, uint32_t hole, LwVal *out) {
    const LwVal *kept = map_get(&f->state->holes, hole);
    if (!kept) return bug(f, "a placeholder without a value");
    *out = *kept;
    return true;
}

/* The placeholder stands for a tuple that was taken apart. */
void lw_bind_split(LwFn *f, uint32_t hole, LwVal *parts) { map_set(f->cx->arena, &f->state->parts, hole, parts); }

bool lw_take_part(LwFn *f, const TtExpr *tuple, uint32_t index, LwVal *out) {
    LwVal *parts = tuple->kind == TT_E_PLACEHOLDER ? map_get(&f->state->parts, tuple->as.hole) : NULL;
    if (!parts) return false;
    *out = parts[index];
    if (out->cleanup.index) parts[index] = lw_plain(NULL);   /* moved away: nobody can have it a second time */
    return true;
}

/* Variables that a closure shares with this function: they need a box. */
bool lw_is_shared(LwFn *f, const Dcl *decl) { return map_get(&f->state->shared, decl->id) != NULL; }
void lw_set_shared(LwFn *f, const Dcl *decl) { map_set(f->cx->arena, &f->state->shared, decl->id, f->state); }

/* Variables that a `consume` names. */
bool lw_is_moved(LwFn *f, const Dcl *decl);
void lw_set_moved(LwFn *f, const Dcl *decl);
bool lw_is_moved(LwFn *f, const Dcl *decl) { return map_get(&f->state->moved, decl->id) != NULL; }
void lw_set_moved(LwFn *f, const Dcl *decl) { map_set(f->cx->arena, &f->state->moved, decl->id, f->state); }

/* Local functions, by their declaration. A copy of the pointer is kept, so the map holds a writable cell. */
void lw_set_local_func(LwFn *f, const TtBody *body) {
    const TtBody **cell = ONE_NEW(f->cx->arena, const TtBody *);
    *cell = body;
    map_set(f->cx->arena, &f->state->funcs, body->decl->id, cell);
}
const TtBody *lw_find_local_func(LwFn *f, const Dcl *decl) {
    const TtBody **cell = map_get(&f->state->funcs, decl->id);
    return cell ? *cell : NULL;
}

/* ---- Jumps ---- */

LwJump lw_jump_here(LwFn *f) { return (LwJump){irb_block(&f->b), lw_scope(f), false}; }

static void jump(LwFn *f, LwJump *to, IrValue *const *args, uint32_t count, bool on_error) {
    if (!irb_reachable(&f->b)) return;
    lw_leave_to(f, to->scope, on_error);
    irb_br(&f->b, to->block, args, count);
    to->used = true;
}
void lw_go(LwFn *f, LwJump *to, IrValue *const *args, uint32_t count) { jump(f, to, args, count, false); }

void lw_push_target(LwFn *f, const TtStmt *stmt, LwJump *on_break, LwJump *on_continue) {
    *ONE_PUSH(f->cx->arena, &f->state->targets) = (Target){stmt, on_break, on_continue};
}
void lw_pop_target(LwFn *f) { f->state->targets.count--; }

/* From the innermost one: a jump over more than a few levels is rare. */
LwJump *lw_target(LwFn *f, const TtStmt *stmt, bool is_continue) {
    for (uint32_t i = f->state->targets.count; i > 0; i--) {
        const Target *t = &f->state->targets.items[i - 1];
        if (t->stmt == stmt) return is_continue ? t->on_continue : t->on_break;
    }
    bug(f, "a jump to a statement that is not around it");
    return NULL;
}

/* The function's own way out for errors. Its block takes the error, unless that goes to memory. */
static LwJump *error_exit(LwFn *f) {
    const IrSlotTy *error = f->func->sig->error;
    LwJump *exit = &f->state->error_exit;
    if (!error) { bug(f, "an error in a function that does not throw"); return NULL; }
    if (exit->block) return exit;
    exit->block = irb_block(&f->b);
    if (!ir_conv_is_addr(error->conv)) {
        irb_param(&f->b, exit->block, error->ty, false, error->conv == IR_OUT_TRIVIAL ? IR_NONE : IR_OWNED);
    }
    return exit;
}

LwJump *lw_error_target(LwFn *f) {
    uint32_t n = f->state->errors.count;
    return n ? f->state->errors.items[n - 1].to : error_exit(f);
}
void lw_push_error_memory(LwFn *f, LwJump *to, const Ty *error_type, IrValue *into) {
    *ONE_PUSH(f->cx->arena, &f->state->errors) = (ErrorTarget){to, error_type, into, NULL};
}
void lw_push_error_target(LwFn *f, LwJump *to, const Ty *error_type) { lw_push_error_memory(f, to, error_type, NULL); }
void lw_push_unseen_error(LwFn *f, LwJump *to, const Ty *error_type, LwUnseen *unseen) {
    *ONE_PUSH(f->cx->arena, &f->state->errors) = (ErrorTarget){to, error_type, NULL, unseen};
}
void lw_pop_error_target(LwFn *f) { f->state->errors.count--; }

const Ty *lw_error_type(LwFn *f) {
    uint32_t n = f->state->errors.count;
    if (n) return f->state->errors.items[n - 1].type;
    return f->func->sig->error ? f->func->sig->error->ty : NULL;
}

/* Where that target wants the error, if it is not handed over with the jump. */
static IrValue *error_memory(LwFn *f) {
    uint32_t n = f->state->errors.count;
    if (n) return f->state->errors.items[n - 1].into;
    return ir_sig_error_addr(f->func->sig) ? f->state->outs[ir_sig_indirect_results(f->func->sig)] : NULL;
}

static bool convert_error(LwFn *f, LwVal *error, const Ty *from, const Ty *to) {
    uint32_t hole = tt_new_hole(f->cx);
    lw_bind_hole(f, hole, *error);
    TtExpr *placeholder = tt_expr(f->cx, TT_E_PLACEHOLDER, from, f->b.loc);
    placeholder->as.hole = hole;
    const TtExpr *converted = tt_convert(f->cx, placeholder, to, f->sig, false);
    return converted && lw_expr(f, converted, lw_want(LW_OWNED), error);
}

/* The error ends right here, in front of everything that the jump leaves. lw_end_unseen may put that elsewhere. */
static void throw_unseen(LwFn *f, LwJump *to, LwUnseen *u, LwVal error, const Ty *error_type) {
    if (!u->type) u->type = error_type;
    if (u->type != error_type) u->mixed = true;
    LwUnseenError *e = ONE_PUSH(f->cx->arena, &u->errors);
    *e = (LwUnseenError){.v = lw_forward(f, error)};
    if (e->v && e->v->own != IR_NONE) {
        irb_destroy(&f->b, e->v);
        e->end = f->b.block->last;
    }
    lw_leave_to(f, to->scope, true);
    if (!irb_reachable(&f->b)) return;
    e->from = f->b.block;
    irb_br(&f->b, to->block, NULL, 0);
    to->used = true;
}

/* Measured with the stock compiler at -Onone. An error that nobody looks at ends where it is thrown, in front of the
 * temporaries there. If there are several places, those of a `do`, or of a `try?` with errors of different types, end it
 * after them. A box made at the only place of a `do` lives as long as the catch clause, which gets it from here. */
IrValue *lw_end_unseen(LwFn *f, LwUnseen *u) {
    if (f->func->refused || !u->errors.count) return NULL;
    const LwUnseenError *first = &u->errors.items[0];
    const bool several = u->errors.count > 1 && (u->of_do || u->mixed);
    const bool kept = u->errors.count == 1 && u->of_do && first->end && first->v->def &&
                      first->v->def->op == IR_ALLOC_ERROR_BOX_OP;
    for (uint32_t i = 0; (several || kept) && i < u->errors.count; i++) {
        const LwUnseenError *e = &u->errors.items[i];
        if (!e->end || !e->from) continue;
        if (several) ir_insert_before(e->from->last, e->end->op, e->end->operands, 1, NULL, NULL, 0);
        ir_remove(e->end);
    }
    return kept ? first->v : NULL;
}

/* Tells the runtime of a new error: debuggers and test libraries listen there. Measured: `throw` does it, in a `do` as well,
 * and so does an error that comes out of Objective-C, but not one that is only passed on. */
static bool announce(LwFn *f, LwVal error, const Ty *type) {
    IrValue *v = lw_borrowed(f, error);
    if (!v) return false;
    if (type->kind == TY_EXIST) {
        irb_builtin(&f->b, "willThrow", NULL, ty_void(f->cx), &v, 1);
        return true;
    }
    const Dcl *func = dcl_known(f->cx, DCL_K_WILL_THROW_TYPED);
    const GenSig *sig = NULL;
    const Substs *subs = func && dcl_sig(f->cx, func, &sig) && sig ? ty_substs(f->cx, sig, &type, f->sig) : NULL;
    LwVal arg = lw_plain(v), nothing;
    if (subs) return lw_call_decl(f, func, subs, &arg, 1, lw_want(LW_IGNORE), &nothing);
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_TYPED_THROWS, f->b.loc, "what tells the runtime of a typed error is not known");
}

static void throw_it(LwFn *f, LwVal error, const Ty *error_type, bool is_new) {
    LwJump *to = lw_error_target(f);
    const Ty *wanted = lw_error_type(f);
    if (!to || !irb_reachable(&f->b)) return;
    LwUnseen *unseen = f->state->errors.count ? f->state->errors.items[f->state->errors.count - 1].unseen : NULL;
    if (unseen) {
        const bool in_memory = error.v && error.v->is_addr;  /* of this scope, so only an object can leave it */
        const bool converts = error_type != wanted && (in_memory || unseen->of_do);
        if (converts && !convert_error(f, &error, error_type, wanted)) return;
        if (is_new && !announce(f, error, converts ? wanted : error_type)) return;
        throw_unseen(f, to, unseen, error, error_type);
        return;
    }
    if (error_type != wanted && !convert_error(f, &error, error_type, wanted)) return;
    if (is_new && !announce(f, error, wanted)) return;
    IrValue *into = error_memory(f);
    if (into) {
        lw_put(f, error, into);
        jump(f, to, NULL, 0, true);
        return;
    }
    IrValue *v = lw_forward(f, error);
    if (!v || v->is_addr) {
        bug(f, "an error of unknown size without memory for it");
        return;
    }
    jump(f, to, &v, 1, true);
}

void lw_throw(LwFn *f, LwVal error, const Ty *error_type) { throw_it(f, error, error_type, false); }
void lw_throw_new(LwFn *f, LwVal error, const Ty *error_type) { throw_it(f, error, error_type, true); }

LwJump *lw_nil_target(LwFn *f) {
    uint32_t n = f->state->nils.count;
    if (n) return f->state->nils.items[n - 1];
    bug(f, "an optional chain without an end");
    return NULL;
}
void lw_push_nil_target(LwFn *f, LwJump *to) { *ONE_PUSH(f->cx->arena, &f->state->nils) = to; }
void lw_pop_nil_target(LwFn *f) { f->state->nils.count--; }

/* ---- Dispatch ---- */

static const struct {
    bool (*run)(LwFn *, const TtExpr *, LwWant, LwVal *);
    const char *name;
    OneCap cap;
} exprs[TT_E_COUNT] = {
#define TT_EXPR(ID, name, cap) [TT_E_##ID] = {lw_expr_##name, #name, ONE_CAP_##cap},
#include "tt_nodes.def"
};

static const struct {
    bool (*run)(LwFn *, const TtStmt *);
    const char *name;
    OneCap cap;
} stmts[TT_S_COUNT] = {
#define TT_STMT(ID, name, cap) [TT_S_##ID] = {lw_stmt_##name, #name, ONE_CAP_##cap},
#include "tt_nodes.def"
};

static const struct {
    bool (*run)(LwFn *, const TtExpr *, LwWant, LwVal *);
    const char *name;
} convs[TT_C_COUNT] = {
#define TT_CONV(ID, name) [TT_C_##ID] = {lw_conv_##name, #name},
#include "tt_nodes.def"
};

/* A handler that fails has to say why, or the file would be refused without a reason. */
static bool settled(LwFn *f, bool ok, uint32_t mark, const char *what, const char *name) {
    if (!one_clean_since(f->cx, mark)) return false;
    return ok || lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, f->b.loc, "%s %s failed without a reason", what, name);
}

/* A variable, for one, has its functions as its own type says, while an array holds them as every T is held. A metatype holds
 * none, and that of Self is the one of its class here. */
static LwVal in_pattern(LwFn *f, LwVal v, const Ty *formal, TlPattern pattern) {
    if (v.v && ty_is(v.v->ty, TY_METATYPE)) return v;
    if (!v.v || !(v.v->ty->flags & TY_HAS_LOWERED) || (!pattern.orig && !pattern.opaque)) return v;
    return v.v->ty == lw_lowered(f, formal, pattern) ? v : lw_reabstract(f, v, formal, tl_exact(), pattern);
}

/* What the value borrows from must not have ended while it was made: `c ? make().span : other` ends it with the branch. A value that
 * can escape borrows from nothing, and what its parts borrowed from may be gone. */
static bool lender_is_there(LwFn *f, LwLent before, const Ty *formal) {
    if (f->state->lent.ended == before.ended) return true;
    if (tl_may_not_escape(f->cx, formal, f->sig)) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_BASE, f->b.loc, "a value that cannot escape borrows from a temporary one that ends before it");
    }
    f->state->lent.ended = before.ended;
    return true;
}

/* Handlers may give what they have: the last step to what was wanted is done here. */
bool lw_expr(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const LwLent lent = f->state->lent;
    *out = lw_plain(NULL);
    if (!e || e->kind <= TT_E_NONE || e->kind >= TT_E_COUNT) return bug(f, "an expression without a kind");
    uint32_t mark = one_mark(f->cx);
    SrcLoc outer = f->b.loc;
    bool reachable = irb_reachable(&f->b);
    /* A number is a constant of whatever takes it, unless a type of the program makes something of it (lw_literal.c). */
    if (e->kind != TT_E_INT && e->kind != TT_E_FLOAT && e->kind != TT_E_BOOL) f->b.loc = e->loc;
    see(f);
    bool ok = one_use(f->cx, ONE_LOWER, exprs[e->kind].cap, e->loc) && exprs[e->kind].run(f, e, want, out);
    if (!settled(f, ok, mark, "expression", exprs[e->kind].name)) return false;
    if (!reachable) f->b.block = NULL;                       /* a handler has opened a block that nobody jumps to */
    if (!irb_reachable(&f->b) && !out->v && want.use != LW_INTO && want.use != LW_IGNORE && !ty_is_void(e->ty)) {
        IrAttrs at = {.ty = lw_lowered(f, e->ty, want.pattern)};
        *out = lw_plain(irb_inst(&f->b, IR_UNDEF_OP, NULL, 0, &at, NULL, 0)->results[0]);
    }
    if (!lender_is_there(f, lent, e->ty)) return false;
    if (irb_reachable(&f->b) && want.use != LW_IGNORE) *out = in_pattern(f, *out, e->ty, want.pattern);
    *out = lw_finish(f, *out, want);
    f->b.loc = outer;
    return one_clean_since(f->cx, mark);
}

/* Statements that leave something behind for those after them. */
static bool binds(const TtStmt *s) {
    return s->kind == TT_S_LET_VAR || s->kind == TT_S_GUARD || s->kind == TT_S_DEFER || s->kind == TT_S_FUNC ||
           s->kind == TT_S_ASYNC_LET;
}

bool lw_stmt(LwFn *f, const TtStmt *s) {
    if (!s || s->kind <= TT_S_NONE || s->kind >= TT_S_COUNT) return bug(f, "a statement without a kind");
    uint32_t mark = one_mark(f->cx);
    bool reachable = irb_reachable(&f->b);
    f->b.loc = s->loc;
    f->state->begun = true;
    see(f);
    LwScope scope = lw_scope(f);
    const LwLent lent = f->state->lent;
    bool ok = one_use(f->cx, ONE_LOWER, stmts[s->kind].cap, s->loc) && stmts[s->kind].run(f, s);
    if (!settled(f, ok, mark, "statement", stmts[s->kind].name)) return false;
    if (!reachable) f->b.block = NULL;
    if (!binds(s)) lw_end_scope(f, scope);
    else if (s->kind != TT_S_DEFER && f->state->lent.all != lent.all && !keeps_only_values(f, scope)) return false;
    return one_clean_since(f->cx, mark);
}

bool lw_block(LwFn *f, TtStmt *const *items, uint32_t count, SrcLoc end) {
    LwScope scope = lw_scope(f);
    for (uint32_t i = 0; i < count; i++) {
        /* A local function may be used in front of the `return` that it stands behind. */
        if (!irb_reachable(&f->b) && items[i]->kind != TT_S_FUNC) continue;
        if (!lw_stmt(f, items[i])) return false;
    }
    uint32_t mark = one_mark(f->cx);
    if (end.line) f->b.loc = end;
    lw_end_scope(f, scope);
    return one_clean_since(f->cx, mark);
}

bool lw_expr_convert(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    TtConvKind how = e->as.convert.how;
    if (how <= TT_C_NONE || how >= TT_C_COUNT) return bug(f, "a conversion without a kind");
    uint32_t mark = one_mark(f->cx);
    return settled(f, convs[how].run(f, e, want, out), mark, "conversion", convs[how].name);
}

/* ---- Statements and expressions without a topic of their own ---- */

bool lw_stmt_expr(LwFn *f, const TtStmt *s) {
    LwVal ignored;
    return lw_expr(f, s->as.expr, lw_want(LW_IGNORE), &ignored);
}

bool lw_stmt_block(LwFn *f, const TtStmt *s) { return lw_block(f, s->as.block.items, s->as.block.count, s->end); }

bool lw_stmt_type(LwFn *f, const TtStmt *s) { (void)f; (void)s; return true; }

/* An init hands out what its variable holds, or nil: lw_init.c. A deinit has more to do than its body says. */
bool lw_init_return(LwFn *f, const TtStmt *s);
__attribute__((weak)) bool lw_init_return(LwFn *f, const TtStmt *s) {
    return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_BASE, s->loc, "a return in an init or deinit");
}

static bool in_init_or_deinit(const LwFn *f) {
    const Dcl *d = f->body && !f->body->outer ? f->body->decl : NULL;
    return d && (d->kind == DCL_INIT || d->kind == DCL_DEINIT);
}

/* A single result in memory is made in place. */
bool lw_stmt_return(LwFn *f, const TtStmt *s) {
    LwVal value = lw_plain(NULL);
    if (in_init_or_deinit(f)) return lw_init_return(f, s);
    if (!s->as.expr) return lw_return(f, value);
    ir_race_return(f->func, s->loc);
    const IrSig *sig = f->func->sig;
    if (sig->result_count == 1 && ir_conv_is_direct_addr(sig->results[0].conv)) {
        const bool is_mutate = sig->results[0].conv == IR_OUT_INOUT;
        const TtExpr *ret_expr = s->as.expr;
        if (!is_mutate && ret_expr->kind == TT_E_LOAD && !ret_expr->as.load.hop.actor)
            ret_expr = ret_expr->as.load.place;
        LwPlace *p = place_find(f, ret_expr, is_mutate ? IR_ACCESS_MODIFY : IR_ACCESS_READ);
        IrValue *addr = p ? place_return_addr(f, p, is_mutate) : NULL;
        if (!addr && !is_mutate && !p && lw_expr(f, s->as.expr, lw_want(LW_BORROWED), &value) && value.v && value.v->is_addr)
            addr = value.v;
        if (!addr) return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ACCESSORS, s->loc, "a borrow or mutate accessor returns no address");
        return lw_return(f, lw_plain(addr));
    }
    const Ty *lowered = lw_type(f, s->as.expr->ty);
    LwWant want = sig->result_count == 1 && sig->results[0].conv == IR_OUT_GUARANTEED
                ? lw_want(LW_BORROWED) : lw_want(LW_OWNED);
    if (sig->result_count == 1 && sig->results[0].conv == IR_INDIRECT_OUT && sig->results[0].ty == lowered) {
        want = lw_into(f->state->outs[0]);
    }
    const LwLent lent = f->state->lent;
    return lw_expr(f, s->as.expr, want, &value) && lw_leaves_lender(f, lent, s->as.expr->ty) && lw_return(f, value);
}

bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */

/* `_ = x` does nothing with x, and yet it reads it: not before x has a value, and not when it has gone to another task. */
static bool look_at(LwFn *f, const TtExpr *e) {
    LwVal v;
    switch (e->kind) {
    case TT_E_VAR:
        if (!irb_reachable(&f->b) || !lw_can_copy(f, lw_type(f, e->ty))) return true;
        if (!lw_expr(f, e, lw_want(LW_BORROWED), &v)) return false;
        if (v.v) irb_inst(&f->b, IR_FIX_LIFETIME_OP, &v.v, 1, NULL, NULL, 0);
        return true;
    case TT_E_CONVERT: return look_at(f, e->as.convert.expr);
    case TT_E_TUPLE:
        for (uint32_t i = 0; i < e->as.list.count; i++) if (!look_at(f, e->as.list.items[i])) return false;
        return true;
    default: return true;
    }
}

bool lw_expr_discard(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    LwWant read = lw_want(LW_IGNORE);
    read.is_read = true;
    return lw_expr(f, e->as.unary, read, out) && look_at(f, e->as.unary);
}

bool lw_expr_try(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) { return lw_expr(f, e->as.unary, want, out); }

bool lw_expr_never(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    (void)want;
    if (!lw_expr(f, e->as.unary, lw_want(LW_IGNORE), out)) return false;
    if (irb_reachable(&f->b)) irb_unreachable(&f->b);
    return true;
}

/* ---- Whole functions ---- */

LwFn *lw_begin(IrModule *m, IrFunc *func, SrcLoc loc) {
    OneCx *cx = m->cx;
    LwFn *f = ONE_NEW(cx->arena, LwFn);
    struct LwState *s = ONE_NEW(cx->arena, struct LwState);
    s->mark = one_mark(cx);
    s->outer_symbol = cx->symbol;
    cx->symbol = func->symbol;
    *f = (LwFn){.cx = cx, .m = m, .func = func, .sig = func->generics, .state = s};
    f->b = ir_builder(func);
    f->b.loc = loc;
    if (!f->b.block) return f;                               /* refused: it has a body already */

    IrValue *const *entry = f->b.block->params.items;
    uint32_t first = ir_sig_first_param(func->sig);
    s->outs = entry;
    s->params = ONE_NEW_N(cx->arena, LwVal, func->sig->param_count + 1);
    for (uint32_t i = 0; i < func->sig->param_count; i++) {
        IrConv conv = func->sig->params[i].conv;
        bool ours = conv == IR_IN_OWNED || conv == IR_INDIRECT_IN;
        if (conv == IR_PACK_OWNED) s->params[i] = lw_own_pack(f, entry[first + i]);
        else s->params[i] = ours ? lw_own(f, entry[first + i]) : lw_plain(entry[first + i]);
    }
    return f;
}

LwVal lw_param(LwFn *f, uint32_t index) {
    if (f->state->params && index < f->func->sig->param_count) return f->state->params[index];
    bug(f, "a parameter that the function does not have");
    return lw_plain(NULL);
}

static const IrScope *common(const IrScope *a, const IrScope *b) {
    while (a != b && a && b) {
        if (a->id > b->id) a = a->parent; else b = b->parent;
    }
    return a && b ? a : NULL;
}

static void add_return(LwFn *f, IrValue **values, uint32_t count) {
    Return *r = &f->state->ret;
    r->scope = r->seen ? common(r->scope, f->state->scope) : f->state->scope;
    if (!r->seen) {
        *r = (Return){.seen = true, .open = f->b.block, .values = values, .count = count, .scope = r->scope,
                      .first_loc = f->b.loc, .first = f->b.scope};
        f->b.block = NULL;
        return;
    }
    if (!r->block) {
        r->block = irb_block(&f->b);
        const IrSig *sig = f->func->sig;                     /* by the signature: `.none` may meet an owned value here */
        for (uint32_t i = 0; i < sig->result_count; i++) {
            const IrSlotTy *slot = &sig->results[i];
            if (ir_conv_is_addr(slot->conv)) continue;
            irb_param(&f->b, r->block, slot->ty, ir_conv_is_direct_addr(slot->conv),
                      slot->conv == IR_OUT_TRIVIAL || ir_conv_is_direct_addr(slot->conv) ? IR_NONE :
                      slot->conv == IR_OUT_GUARANTEED ? IR_GUARANTEED : IR_OWNED);
        }
        IrBlock *here = f->b.block;
        const SrcLoc loc = f->b.loc;
        const IrScope *scope = f->b.scope;
        irb_at(&f->b, r->open);
        f->b.loc = r->first_loc;
        f->b.scope = r->first;
        irb_br(&f->b, r->block, r->values, r->count);
        irb_at(&f->b, here);
        f->b.loc = loc;
        f->b.scope = scope;
    }
    irb_br(&f->b, r->block, values, count);
}

/* Without a value where the function has one result in memory: it is there already. */
bool lw_return(LwFn *f, LwVal value) {
    uint32_t mark = one_mark(f->cx);
    if (!irb_reachable(&f->b)) return true;
    const IrSig *sig = f->func->sig;
    uint32_t n = sig->result_count, at = 0, direct = 0, out = 0;
    LwVal *parts = ONE_NEW_N(f->cx->arena, LwVal, n + 1);
    IrValue **values = ONE_NEW_N(f->cx->arena, IrValue *, n + 1);
    bool in_place = !value.v && n == 1 && sig->results[0].conv == IR_INDIRECT_OUT;
    if (n == 1 && ir_conv_is_direct_addr(sig->results[0].conv)) {
        values[direct++] = value.v;
    } else if (!in_place) {
        const Ty *ty = value.v ? value.v->ty : ty_void(f->cx);
        if (!lw_spread(f, value, ty, sig->results, n, &at, parts)) return false;
        if (at != n) return bug(f, "the value returned does not fit the results");
        for (uint32_t i = 0; i < n; i++) {
            if (sig->results[i].conv == IR_PACK_OUT) {
                if (!lw_put_pack(f, parts[i], f->state->outs[out++], 0)) return false;
            } else if (ir_conv_is_addr(sig->results[i].conv)) lw_put(f, parts[i], f->state->outs[out++]);
            else values[direct++] = sig->results[i].conv == IR_OUT_GUARANTEED
                                  ? lw_borrowed(f, parts[i]) : lw_forward(f, parts[i]);
        }
    }
    lw_leave_to(f, 0, false);
    if (irb_reachable(&f->b)) add_return(f, values, direct);
    return one_clean_since(f->cx, mark);
}

/* The end of the body is reached without a return: right for `()`; else no path may lead here. */
static void fall_out(LwFn *f) {
    if (!f->func->sig->result_count) { lw_return(f, lw_plain(NULL)); return; }
    if (!lw_end_is_open(f)) irb_unreachable(&f->b);
}

static void write_exits(LwFn *f) {
    const Return *r = &f->state->ret;
    if (r->seen) {
        irb_at(&f->b, r->block ? r->block : r->open);
        const SrcLoc end = f->b.loc;
        if (!r->block) f->b.loc = r->first_loc;
        f->b.scope = r->scope;
        irb_inst(&f->b, IR_RETURN_OP, r->block ? r->block->params.items : r->values, r->count, NULL, NULL, 0);
        f->b.loc = end;
    }
    f->b.scope = NULL;
    const LwJump *exit = &f->state->error_exit;
    if (exit->block) {                                       /* also if nobody came: a block must end */
        irb_at(&f->b, exit->block);
        if (exit->used) irb_throw(&f->b, exit->block->params.count ? exit->block->params.items[0] : NULL);
        else irb_unreachable(&f->b);
    }
}

/* Handlers make their blocks before they know whether anybody goes there. */
static void end_unused_blocks(LwFn *f) {
    IrFunc *func = f->func;
    ir_preds(func);
    f->b.loc = one_no_loc();
    for (uint32_t i = 1; i < func->blocks.count; i++) {
        IrBlock *b = func->blocks.items[i];
        if (b->first) continue;
        if (b->preds.count) { bug(f, "nothing was put into a block that is jumped to"); return; }
        irb_at(&f->b, b);
        irb_unreachable(&f->b);
    }
}

bool lw_end(LwFn *f) {
    if (f->func->end.line) f->b.loc = f->func->end;
    bool ok = one_clean_since(f->cx, f->state->mark) && !f->func->refused;
    if (ok) {
        if (irb_reachable(&f->b)) fall_out(f);
        write_exits(f);
        if (one_clean_since(f->cx, f->state->mark)) end_unused_blocks(f);
        ok = one_clean_since(f->cx, f->state->mark) && !f->func->refused;
    }
    if (!ok) f->func->refused = true;
    f->cx->symbol = f->state->outer_symbol;
    return ok;
}

/* A closure may have been declared by the code that makes it, a function by a call further up. */
static IrFunc *define(IrModule *m, const TtBody *body, TlFuncRef ref) {
    OneCx *cx = m->cx;
    bool named = ref.decl != NULL;
    const char *symbol = body->symbol ? body->symbol : named ? sym_func(cx, ref) : sym_closure(cx, body);
    const IrSig *sig = named && !body->capture_count ? tl_sig_of(cx, ref) : tl_sig_of_body(cx, body);
    if (!symbol || !sig) {
        const char *why = !symbol ? "" : named && !body->capture_count ? tl_sig_gap(cx, ref) : tl_sig_gap_of_body(cx, body);
        one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, body->loc, "the %s of a function is not known%s%s",
                   symbol ? "signature" : "symbol", symbol ? ", " : "", why);
        return NULL;
    }
    SymLink link = {.linkage = IR_PRIVATE, .defined_here = true};
    if (named && !sym_link(cx, ref, &link)) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, body->loc, "the linkage of a function is not known");
        return NULL;
    }
    const IrFunc *known = ir_find_func(m, symbol);
    IrLinkage linkage = known && !named ? known->linkage : link.linkage;
    IrFunc *func = ir_func(m, symbol, linkage, sig, body->decl);
    if (!func) return NULL;
    func->linkage = linkage;
    func->generics = body->sig;
    func->entry = (uint8_t)ref.entry;
    func->loc = body->loc;
    func->end = body->end;
    func->is_transparent = body->decl && (body->decl->flags & DCL_F_TRANSPARENT);
    return func;
}

bool lw_body(IrModule *m, const TtBody *body, TlFuncRef ref) {
    if (body->refused) return false;                         /* the tree builder has said why */
    IrFunc *func = define(m, body, ref);
    if (!func) return false;
    LwFn *f = lw_begin(m, func, body->loc);
    if (f->b.block && lw_bind_params(f, body)) {
        if (lw_never_called(f, body)) irb_unreachable(&f->b);
        else if (func->sig->async) lw_hop_back(f);
        lw_block(f, body->stmts, body->stmt_count, body->end);
    }
    return lw_end(f);
}
