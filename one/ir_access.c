/*
 * ir_access.c: overlapping accesses to the same memory that can be proven where the function is compiled.
 *
 * Runs on raw IR, before the initialization pass: every access still stands as it was written. An access has a storage (a
 * local variable, a box, an inout parameter, a global) and a path of fields and tuple elements in it. Two of the same
 * storage that are open at the same time overlap if one path begins with the other; that is an error if one of them
 * modifies. What a class instance holds is left to the check at run time, as in the stock compiler: which object it is, is
 * not known here.
 *
 * A closure that cannot escape runs while the accesses around the call are open. What it does with the variables that it
 * captured by address is worked out once per function: IrFunc.touches.
 *
 * The cost is one walk over the function, and for each begin of an access the number of those that are open.
 */
#include "ir_pass.h"

/* ---- Paths ---- */

/* From the storage inwards. `part` is the declaration of a field, or the number of a tuple element + 1; `step` goes there. */
typedef struct AcPath { const struct AcPath *outer; const void *part; const IrInst *step; uint32_t depth; } AcPath;

static const AcPath *cut(const AcPath *p, uint32_t depth) {
    while (p && p->depth > depth) p = p->outer;
    return p;
}

static uint32_t depth_of(const AcPath *p) { return p ? p->depth : 0; }

static bool same_path(const AcPath *a, const AcPath *b) {
    if (depth_of(a) != depth_of(b)) return false;
    for (; a != b; a = a->outer, b = b->outer) if (a->part != b->part) return false;
    return true;
}

/* One is a part of the other, or they are the same. */
static bool overlap(const AcPath *a, const AcPath *b) {
    uint32_t depth = depth_of(a) < depth_of(b) ? depth_of(a) : depth_of(b);
    return same_path(cut(a, depth), cut(b, depth));
}

/* ---- What a function does with a parameter that it gets by address ---- */

typedef struct AcTouch { const AcPath *path; bool modifies; SrcLoc loc; } AcTouch;
typedef struct AcParam { ONE_VEC(AcTouch) list; } AcParam;
struct IrTouches { AcParam *params; };        /* by parameter of the entry block */

/* ---- One function ---- */

/* `storage` NULL: it cannot be told apart from others here. `address` is that of the storage. */
typedef struct AcPlace { const void *storage; const IrValue *address; const AcPath *path; } AcPlace;

typedef struct AcOpen { const struct AcOpen *outer; const IrInst *inst; AcPlace place; } AcOpen;

typedef struct Ac {
    OneCx *cx;
    IrFunc *f;
    Arena *arena;                /* gone when the function is done */
    Arena *keep;                 /* for what other functions ask about: until the file is done */
    const IrInst **user;         /* by value id: the one instruction that works on an address; see find_users */
    bool *shared;                /* by value id: there are several */
    bool *is_let;                /* by value id: bound directly to a local `let` variable */
    ONE_VEC(IrFunc *) todo;      /* functions whose touches are being worked out */
    bool changed;
} Ac;

static bool is_addr_part(IrOp op) { return op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP; }
static bool is_val_part(IrOp op) { return op == IR_STRUCT_EXTRACT_OP || op == IR_TUPLE_EXTRACT_OP; }
static bool is_struct_part(IrOp op) { return op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_STRUCT_EXTRACT_OP; }

static const void *part_of(const IrInst *i) {
    return is_struct_part(i->op) ? (const void *)i->at.decl : (const void *)(uintptr_t)(i->at.index + 1u);
}

static const AcPath *longer(Arena *arena, const AcPath *outer, const IrInst *step) {
    AcPath *p = ONE_NEW(arena, AcPath);
    *p = (AcPath){outer, part_of(step), step, depth_of(outer) + 1};
    return p;
}

static bool is_ignored_user(IrOp op) {
    return op == IR_END_ACCESS_OP || op == IR_END_BORROW_OP || op == IR_DESTROY_VALUE_OP || op == IR_DEBUG_VALUE_OP;
}

static bool is_local_let(const Dcl *d) {
    return d && d->kind == DCL_VAR && (d->flags & DCL_F_LET) && dcl_is_local(d);
}

/* Only the uses of accesses and of the parts taken from them are asked for. */
static void find_users(Ac *a) {
    a->user = ONE_NEW_N(a->arena, const IrInst *, a->f->value_count + 1);
    a->shared = ONE_NEW_N(a->arena, bool, a->f->value_count + 1);
    a->is_let = ONE_NEW_N(a->arena, bool, a->f->value_count + 1);
    for (uint32_t s = 0; s < a->f->scopes.count; s++) {
        const IrScope *sc = a->f->scopes.items[s];
        if (sc && sc->value && is_local_let(sc->var)) a->is_let[sc->value->id] = true;
    }
    for (uint32_t b = 0; b < a->f->blocks.count; b++)
        for (const IrInst *i = a->f->blocks.items[b]->first; i; i = i->next) {
            if (is_ignored_user(i->op)) continue;
            for (uint32_t r = 0; r < i->result_count; r++)
                if (is_local_let(i->results[r]->var)) a->is_let[i->results[r]->id] = true;
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *v = i->operands[n];
                if (a->user[v->id]) a->shared[v->id] = true;
                a->user[v->id] = i;
            }
        }
}

static bool modifies(const IrInst *access) { return access->at.number != IR_ACCESS_READ; }

static bool is_transparent_value(const IrInst *i) {
    return i->op == IR_BEGIN_BORROW_OP || i->op == IR_COPY_VALUE_OP || i->op == IR_MOVE_VALUE_OP;
}

static bool is_read_load(const IrInst *access, const IrInst *user) {
    return !modifies(access) && (user->op == IR_LOAD_BORROW_OP || (user->op == IR_LOAD_OP && !(user->at.flags & IR_F_TAKE)));
}

/* As long as only one part of the memory is used at all, the access is one of that part. A read that loads the whole
 * value only to extract one field touches that field, which is how a constant stored property is read. Stop at a value
 * bound to a local `let` variable (e.g. `let copy = self`): that reads the whole aggregate, not just a later field. */
static const AcPath *accessed(const Ac *a, Arena *arena, const IrInst *access, const AcPath *path) {
    bool by_value = false;
    for (const IrValue *v = access->results[0]; !a->shared[v->id];) {
        if (by_value && a->is_let[v->id]) break;
        const IrInst *user = a->user[v->id];
        if (!user) break;
        if (!by_value && is_addr_part(user->op)) {
            path = longer(arena, path, user);
        } else if (!by_value && is_read_load(access, user)) {
            by_value = true;
        } else if (by_value && is_transparent_value(user)) {
            /* Look through borrows, copies and moves of the loaded value. */
        } else if (by_value && is_val_part(user->op)) {
            path = longer(arena, path, user);
        } else {
            break;
        }
        v = user->results[0];
    }
    return path;
}

static bool same_object(IrOp op) {
    return op == IR_BEGIN_BORROW_OP || op == IR_COPY_VALUE_OP || op == IR_MOVE_VALUE_OP || op == IR_MARK_UNINIT_OP ||
           op == IR_CHECK_NONCOPYABLE_OP;
}

static const IrValue *the_box(const IrValue *box) {
    while (box->def && same_object(box->def->op)) box = box->def->operands[0];
    return !box->def || box->def->op == IR_ALLOC_BOX_OP ? box : NULL;
}

/* The storage behind an address and the way to it. An access inside of another one has that one as its storage. */
static AcPlace place_of(Arena *arena, const IrValue *v) {
    const IrInst *i = v->def;
    if (!i) return v->block->id ? (AcPlace){0} : (AcPlace){v, v, NULL};
    switch (i->op) {
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP: {
        AcPlace p = place_of(arena, i->operands[0]);
        if (p.storage) p.path = longer(arena, p.path, i);
        return p;
    }
    case IR_MARK_UNINIT_OP: case IR_CHECK_NONCOPYABLE_OP: return place_of(arena, i->operands[0]);
    case IR_ALLOC_STACK_OP: case IR_BEGIN_ACCESS_OP: return (AcPlace){v, v, NULL};
    case IR_PROJECT_BOX_OP: return (AcPlace){the_box(i->operands[0]), v, NULL};
    case IR_GLOBAL_ADDR_OP: case IR_GLOBAL_INIT_ADDR_OP: return (AcPlace){i->at.global, v, NULL};
    default: return (AcPlace){0};
    }
}

/* ---- Closures ---- */

/* The closure that stands behind a function value, if it was made here. A local function that is only handed on is made like
 * one that can escape; what it has by address is lent all the same, as ir_escape.c sees to. */
static const IrInst *closure_of(const IrValue *v) {
    while (v->def) {
        const IrInst *i = v->def;
        switch (i->op) {
        case IR_CONVERT_FUNCTION_OP: case IR_MARK_DEPENDENCE_OP: case IR_BEGIN_BORROW_OP: case IR_COPY_VALUE_OP: case IR_MOVE_VALUE_OP:
        case IR_CONVERT_ESCAPE_OP:
            v = i->operands[0];
            continue;
        case IR_PARTIAL_APPLY_OP: return i;
        default: return NULL;
        }
    }
    return NULL;
}

static IrFunc *known_function(const IrValue *callee) {
    const IrInst *i = callee->def;
    return i && i->op == IR_FUNCTION_REF_OP && !i->at.func->is_declaration && i->at.func->blocks.count ? i->at.func : NULL;
}

/* A captured address, and the parameter of the function that gets it. */
typedef void (*AcCapture)(Ac *a, void *data, const IrInst *at, const IrValue *address, IrFunc *f, uint32_t param);

static void captures_of_closure(Ac *a, const IrInst *at, const IrInst *closure, AcCapture each, void *data) {
    IrFunc *f = known_function(closure->operands[0]);
    const uint32_t first = ir_first_capture(closure);
    if (f) {
        const uint32_t params = f->blocks.items[0]->params.count, count = closure->operand_count - first;
        for (uint32_t n = 0; n < count && count <= params; n++) {
            const IrValue *v = closure->operands[first + n];
            const IrSlotTy *slot = ir_capture_slot(f->sig, n, count);
            if (v->is_addr && slot && slot->conv == IR_INDIRECT_ALIASABLE) each(a, data, at, v, f, params - count + n);
        }
    }
    /* A thunk around a closure: what it captured is called as well. */
    for (uint32_t n = first; n < closure->operand_count; n++) {
        const IrInst *inner = closure->operands[n]->is_addr ? NULL : closure_of(closure->operands[n]);
        if (inner) captures_of_closure(a, at, inner, each, data);
    }
    const IrInst *whole = closure_of(closure->operands[0]);
    if (whole) captures_of_closure(a, at, whole, each, data);
}

/* All variables that the functions run by a call were given by address: closures among the arguments, a closure that is
 * called on the spot, and a local function that gets its captures as arguments. */
static void captures_of_call(Ac *a, const IrInst *call, AcCapture each, void *data) {
    IrFunc *f = known_function(call->operands[0]);
    const uint32_t own = ir_own_operands(call);
    for (uint32_t n = 0; n < own; n++) {
        const IrValue *v = call->operands[n];
        if (v->is_addr) {
            const IrSlotTy *slot = f && n ? ir_arg_slot(f->sig, n - 1) : NULL;
            if (slot && slot->conv == IR_INDIRECT_ALIASABLE) each(a, data, call, v, f, n - 1);
        } else if (ty_is(v->ty, TY_LFUNC)) {
            const IrInst *closure = closure_of(v);
            if (closure) captures_of_closure(a, call, closure, each, data);
        }
    }
}

/* ---- Working out what functions touch ---- */

static void add_touch(Ac *a, AcParam *param, const AcPath *path, bool modifies, SrcLoc loc) {
    for (uint32_t n = 0; n < param->list.count; n++) {
        AcTouch *t = &param->list.items[n];
        if (!same_path(t->path, path)) continue;
        if (t->modifies || !modifies) return;
        t->modifies = true;                                   /* the change says more than the look before it */
        t->loc = loc;
        a->changed = true;
        return;
    }
    *ONE_PUSH(a->keep, &param->list) = (AcTouch){path, modifies, loc};
    a->changed = true;
}

static void ask_for(Ac *a, IrFunc *f) {
    if (f->touches) return;
    f->touches = ONE_NEW(a->keep, struct IrTouches);
    f->touches->params = ONE_NEW_N(a->keep, AcParam, f->blocks.items[0]->params.count + 1);
    *ONE_PUSH(a->arena, &a->todo) = f;
}

static const AcPath *join(Arena *arena, const AcPath *outer, const AcPath *inner) {
    return inner ? longer(arena, join(arena, outer, inner->outer), inner->step) : outer;
}

static bool is_param(const AcPlace *p) { return p->storage && p->address == p->storage && !p->address->def; }

static void pass_on(Ac *a, void *data, const IrInst *at, const IrValue *address, IrFunc *callee, uint32_t param) {
    (void)at;
    struct IrTouches *own = data;
    const AcPlace p = place_of(a->keep, address);
    ask_for(a, callee);
    if (!is_param(&p)) return;
    const AcParam *from = &callee->touches->params[param];
    for (uint32_t n = 0; n < from->list.count; n++) {
        const AcTouch t = from->list.items[n];                /* a function may call itself: the list grows */
        add_touch(a, &own->params[p.address->index], join(a->keep, p.path, t.path), t.modifies, t.loc);
    }
}

static void touches_of(Ac *a, IrFunc *f) {
    Ac one = {.cx = a->cx, .f = f, .arena = a->arena, .keep = a->keep};
    find_users(&one);
    one.todo = a->todo;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BEGIN_ACCESS_OP) {
                const AcPlace p = place_of(a->keep, i->operands[0]);
                if (is_param(&p)) add_touch(&one, &f->touches->params[p.address->index], accessed(&one, a->keep, i, p.path), modifies(i), i->loc);
            } else if (ir_is_apply(i)) {
                captures_of_call(&one, i, pass_on, f->touches);
            }
        }
    a->todo = one.todo;
    a->changed |= one.changed;
}

/* The function and all that it hands variables on to. Those it reaches come behind it in the list, so going backwards
 * settles everything but functions that call each other at once. */
static void work_out(Ac *a, IrFunc *f) {
    if (f->touches) return;
    a->todo.count = 0;
    ask_for(a, f);
    for (uint32_t n = 0; n < a->todo.count; n++) touches_of(a, a->todo.items[n]);
    do {
        a->changed = false;
        for (uint32_t n = a->todo.count; n-- > 0;) touches_of(a, a->todo.items[n]);
    } while (a->changed);
}

/* ---- Comparing ---- */

static const AcOpen *conflict(const AcOpen *open, const AcPlace *at, bool changes) {
    const AcOpen *first = NULL;
    for (; open; open = open->outer)                          /* the one that was opened first is named */
        if (open->place.storage == at->storage && (changes || modifies(open->inst)) && overlap(open->place.path, at->path)) first = open;
    return first;
}

static void write_part(OneText *t, const IrInst *step) {
    if (is_struct_part(step->op)) {
        one_text(t, ".%.*s", (int)step->at.decl->name.len, step->at.decl->name.ptr);
        return;
    }
    const Ty *tuple = step->operands[0]->ty;
    const StrView label = step->at.index < tuple->as.tuple.count ? tuple->as.tuple.elems[step->at.index].label : (StrView){0};
    if (label.len) one_text(t, ".%.*s", (int)label.len, label.ptr);
    else one_text(t, ".%u", step->at.index);
}

/* The name of the variable behind an address, as it is written in the source. */
static void write_storage(OneText *t, const IrValue *address) {
    const IrInst *i = address->def;
    const IrValue *box = i && i->op == IR_PROJECT_BOX_OP ? the_box(i->operands[0]) : NULL;
    const Dcl *d = i ? i->at.decl : address->var;
    if (i && is_addr_part(i->op)) {
        write_storage(t, i->operands[0]);
        write_part(t, i);
        return;
    }
    if (i && (same_object(i->op) || i->op == IR_BEGIN_ACCESS_OP)) {
        write_storage(t, i->operands[0]);
        return;
    }
    if (i && (i->op == IR_GLOBAL_ADDR_OP || i->op == IR_GLOBAL_INIT_ADDR_OP)) d = i->at.global->decl;
    if (box) d = box->def ? box->def->at.decl : box->var;
    if (!d) d = address->var;                                /* what a closure captures has its name there */
    if (d) one_text_sv(t, d->name);
}

static void write_path(OneText *t, const AcPath *p) {
    if (!p) return;
    write_path(t, p->outer);
    write_part(t, p->step);
}

/* The access that needs the memory for itself is the error; if both do, the one that was begun first. */
static void report(Ac *a, const AcOpen *open, const AcPlace *second, bool changes, SrcLoc loc) {
    const bool first = modifies(open->inst) || !changes;
    const AcPlace *place = first ? &open->place : second;
    const TlClass is = tl_class(a->cx, open->inst->results[0]->ty, a->f->generics);
    OneText name = {.arena = a->arena};
    write_storage(&name, place->address);
    write_path(&name, place->path);
    one_refuse_at(a->cx, ONE_HERE, ONE_VERIFY, ONE_WHY_SOURCE, ONE_CAP_BASE, first ? open->inst->loc : loc,
                  "overlapping accesses to '%s', but modification requires exclusive access%s", name.items ? name.items : "",
                  is.known && !is.copyable ? "" : "; consider copying to a local variable");
}

typedef struct AcCall { const AcOpen *open; } AcCall;

static bool before(SrcLoc a, SrcLoc b) { return a.line != b.line ? a.line < b.line : a.col < b.col; }

static void check_capture(Ac *a, void *data, const IrInst *at, const IrValue *address, IrFunc *f, uint32_t param) {
    (void)at;
    const AcCall *call = data;
    const AcPlace p = place_of(a->arena, address);
    AcPlace best_place = {0};
    if (!p.storage) return;
    work_out(a, f);
    const AcParam *touched = &f->touches->params[param];
    const AcOpen *best = NULL;
    const AcTouch *by = NULL;
    for (uint32_t n = 0; n < touched->list.count; n++) {
        const AcTouch *t = &touched->list.items[n];
        const AcPlace place = {p.storage, p.address, join(a->arena, p.path, t->path)};
        const AcOpen *open = conflict(call->open, &place, t->modifies);
        if (!open || (by && !before(t->loc, by->loc))) continue;
        best = open;
        by = t;
        best_place = place;
    }
    if (best) report(a, best, &best_place, by->modifies, by->loc);
}

/* The list is shared by the blocks behind this one, so what is taken out of the middle is copied above. */
static const AcOpen *without(Ac *a, const AcOpen *open, const IrInst *access) {
    if (!open) return NULL;
    if (open->inst == access) return open->outer;
    const AcOpen *outer = without(a, open->outer, access);
    if (outer == open->outer) return open;
    AcOpen *copy = ONE_NEW(a->arena, AcOpen);
    *copy = *open;
    copy->outer = outer;
    return copy;
}

/* Lowering can defer end_access for an existential opened solely for one synchronous apply until an enclosing call
 * scope. Once that apply returns (or throws) without returning a non-escapable value, the access has already ended. */
static const AcOpen *end_spent_existential(Ac *a, const AcOpen *open, const IrInst *apply) {
    if (!open || (apply->op != IR_APPLY_OP && apply->op != IR_TRY_APPLY_OP)) return open;
    const IrSig *sig = ir_call_sig(a->cx, apply, a->f->generics);
    if (!sig) return open;
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (tl_may_not_escape(a->cx, sig->results[r].ty, a->f->generics)) return open;
    const AcOpen *outer = end_spent_existential(a, open->outer, apply);
    const IrValue *v = open->inst->results[0];
    while (!a->shared[v->id]) {
        const IrInst *u = a->user[v->id];
        if (!u || !is_addr_part(u->op)) break;
        v = u->results[0];
    }
    const IrInst *u = a->shared[v->id] ? NULL : a->user[v->id];
    const IrValue *opened = u && u->op == IR_OPEN_EXISTENTIAL_ADDR_OP ? u->results[0] : NULL;
    if (opened && !a->shared[opened->id] && a->user[opened->id] == apply) return outer;
    if (outer == open->outer) return open;
    AcOpen *copy = ONE_NEW(a->arena, AcOpen);
    *copy = *open;
    copy->outer = outer;
    return copy;
}

static const AcOpen *check_block(Ac *a, const IrBlock *b, const AcOpen *open) {
    for (const IrInst *i = b->first; i; i = i->next) {
        if (i->op == IR_BEGIN_ACCESS_OP) {
            AcPlace p = place_of(a->arena, i->operands[0]);
            if (!p.storage) continue;
            AcOpen *now = ONE_NEW(a->arena, AcOpen);
            p.path = accessed(a, a->arena, i, p.path);
            *now = (AcOpen){open, i, p};
            const AcOpen *other = conflict(open, &p, modifies(i));
            if (other) report(a, other, &p, modifies(i), i->loc);
            open = now;
        } else if (i->op == IR_END_ACCESS_OP) {
            open = without(a, open, i->operands[0]->def);
        } else if (open && ir_is_apply(i)) {
            captures_of_call(a, i, check_capture, &(AcCall){open});
            open = end_spent_existential(a, open, i);
        }
    }
    return open;
}

/* The same accesses are open on every way into a block, so the first way that leads there says which. */
static void check_all(Ac *a) {
    typedef struct Way { const IrBlock *block; const AcOpen *open; } Way;
    ONE_VEC(Way) ways = {0};
    bool *seen = ONE_NEW_N(a->arena, bool, a->f->block_count + 1);
    *ONE_PUSH(a->arena, &ways) = (Way){a->f->blocks.items[0], NULL};
    seen[a->f->blocks.items[0]->id] = true;
    while (ways.count) {
        const Way w = ways.items[--ways.count];
        const AcOpen *open = check_block(a, w.block, w.open);
        const IrInst *end = w.block->last;
        for (uint32_t s = end ? end->at.succ_count : 0; s-- > 0;) {
            const IrBlock *to = end->at.succs[s].block;
            if (seen[to->id]) continue;
            seen[to->id] = true;
            *ONE_PUSH(a->arena, &ways) = (Way){to, open};
        }
    }
}

static bool changes_anything(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_BEGIN_ACCESS_OP && modifies(i)) return true;
    return false;
}

bool ir_access_pass(IrModule *m, IrFunc *f) {
    if (f->is_declaration || f->stage != IR_RAW || !changes_anything(f)) return true;
    const uint32_t mark = one_mark(m->cx);
    Arena arena;
    arena_init(&arena, 16u * 1024u);
    Ac a = {.cx = m->cx, .f = f, .arena = &arena, .keep = m->cx->arena};
    find_users(&a);
    check_all(&a);
    arena_free(&arena);
    return one_clean_since(m->cx, mark);
}
