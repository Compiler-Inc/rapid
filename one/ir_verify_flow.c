/*
 * ir_verify_flow.c: ownership, borrows, accesses, stack order and yields on every path, in one walk.
 *
 * What is open at a point is a set of values: owned ones not consumed yet, borrows, accesses, slots, tokens. The walk
 * goes depth first through the blocks and takes back its changes on the way up, so the set is always the one of the path
 * from the entry. Every other edge into a block must bring the same set. Sets are compared by a 64-bit hash that is kept
 * up to date with each change, which makes the walk linear; only after a difference are they compared one by one.
 *
 * Where every way ends in `unreachable` nothing has to be cleaned up any more, so what is open may differ. Where such ways
 * meet, only what is open on all of them can be used: the block is walked again whenever a way takes something from that.
 * It can only shrink, so this comes to an end, for all but odd functions after the second time.
 *
 * Other values have owners: the open values they are part of or point into. A use needs its owners open.
 */
#include "ir_pass.h"

typedef struct Life {
    bool alive;                  /* in the set now */
    bool has_life;               /* must be ended: takes part in the set */
    bool joined;                 /* depends on what each operand of its instruction depends on; a parameter: on `others` */
    uint32_t locks;              /* borrows, accesses and stack closures that need it */
    uint32_t lent;               /* addresses: load_borrow of exactly this one */
    uint32_t lent_inside;        /* addresses: load_borrow of this one or a part of it */
    uint32_t stamp;
    uint32_t common;             /* the last look at a meeting of ways that found it open on all of them */
    uint32_t epoch;              /* unowned: number of the last release before it was made */
    uint32_t before, after;      /* the set as a ring; the entry behind the last value is its start */
    uint32_t others;             /* a parameter with several owners: list in Fl.others */
    const IrValue *owner;        /* NULL: none */
} Life;

typedef enum Change { CH_ALIVE, CH_LOCK, CH_LENT, CH_INSIDE } Change;
typedef struct Undo { uint32_t value; Change what; int32_t by; } Undo;
typedef struct Slot { uint32_t value, below, depth; uint64_t hash; } Slot;   /* the stack, as a list that shares tails */
/* Memory on the stack and the tokens of running coroutines each have an order of their own. */
enum { ON_STACK, ON_TOKENS, ORDERS };
typedef struct State { uint64_t hash; uint32_t count, top[ORDERS], waiting; bool yielded; } State;
typedef struct Frame { const IrBlock *block; uint32_t succ, undo; State state; } Frame;
typedef struct Other { const IrValue *owner; uint32_t next; } Other;

/* Where ways meet that all end in `unreachable`: what they have in common. */
typedef struct Kept { uint32_t value; bool locked; } Kept;
typedef struct Lender { uint32_t param; const IrValue *owner; } Lender;
typedef struct Meet {
    ONE_VEC(Kept) kept;          /* open on every way so far; locked: borrowed on one of them */
    ONE_VEC(Lender) lenders;     /* what the parameters are part of, on any way */
    State state;
    bool mixed[ORDERS];          /* the stacks differ: nothing that lies on them can be given back */
    bool news;                   /* the way that is walked now leaves less to rely on than the others did */
} Meet;

typedef struct Fl {
    Vf *v;
    Life *life;                  /* by value id */
    ONE_VEC(Undo) undo;
    ONE_VEC(Slot) slots;         /* number 0: the empty stack */
    ONE_VEC(Frame) frames;
    State now;
    State *entry;                /* by block id: what is open at its start, without its own parameters */
    bool *seen;
    const bool *doomed;          /* by block id: every way from its start ends in `unreachable` */
    const IrValue *const *places;   /* by value id: the first address of the same memory, NULL: not looked at; NULL: nothing is lent here */
    Meet **meets;                /* by block id: doomed blocks that several edges lead to, once one has been walked */
    ONE_VEC(Other) others;       /* number 0: the end of a list */
    Meet *meet;                  /* that add_lender works on */
    uint32_t epoch, stamp, looks;
    uint32_t wanted;             /* block whose set is written down in `snapshot`, UINT32_MAX: none */
    bool *snapshot;
} Fl;

/* ---- Changes ---- */

static uint64_t mix(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static void link_alive(Fl *fl, uint32_t id, bool alive) {
    Life *all = fl->life, *l = &all[id];
    uint32_t start = fl->v->f->value_count;
    if (alive) {
        l->before = start;
        l->after = all[start].after;
        all[l->after].before = all[start].after = id;
    } else {
        all[l->before].after = l->after;
        all[l->after].before = l->before;
    }
    l->alive = alive;
}

static void change(Fl *fl, uint32_t id, Change what, int32_t by) {
    Life *l = &fl->life[id];
    switch (what) {
    case CH_ALIVE:
        link_alive(fl, id, by > 0);
        fl->now.hash ^= mix(id);
        fl->now.count += (uint32_t)by;
        break;
    case CH_LOCK: l->locks += (uint32_t)by; break;
    case CH_LENT: l->lent += (uint32_t)by; break;
    case CH_INSIDE: l->lent_inside += (uint32_t)by; break;
    }
}

static void apply_change(Fl *fl, uint32_t id, Change what, int32_t by) {
    *ONE_PUSH(fl->v->arena, &fl->undo) = (Undo){id, what, by};
    change(fl, id, what, by);
}

static void back_to(Fl *fl, uint32_t mark, State state) {
    while (fl->undo.count > mark) {
        Undo u = fl->undo.items[--fl->undo.count];
        change(fl, u.value, u.what, -u.by);
    }
    fl->now = state;
}

static void push_slot(Fl *fl, uint32_t id, int order) {
    Slot below = fl->slots.items[fl->now.top[order]];
    uint32_t top = fl->slots.count;
    *ONE_PUSH(fl->v->arena, &fl->slots) = (Slot){id, fl->now.top[order], below.depth + 1, mix(below.hash ^ id)};
    fl->now.top[order] = top;
}

/* ---- Owners ---- */

/* The one value that `x` depends on, `x` itself if it has a life or several owners, or NULL. */
static const IrValue *root(const Fl *fl, const IrValue *x) {
    const Life *l = &fl->life[x->id];
    return l->has_life || l->joined ? x : l->owner;
}

typedef bool Visit(Fl *fl, const IrValue *owner, int32_t by);

/* Each open value behind `x` once. */
static bool owners(Fl *fl, const IrValue *x, Visit *visit, int32_t by) {
    const IrValue *r = root(fl, x);
    if (!r || fl->life[r->id].stamp == fl->stamp) return true;
    fl->life[r->id].stamp = fl->stamp;
    if (!fl->life[r->id].joined) return visit(fl, r, by);
    for (uint32_t k = fl->life[r->id].others; k; k = fl->others.items[k].next)
        if (!owners(fl, fl->others.items[k].owner, visit, by)) return false;
    if (!r->def) return true;
    for (uint32_t n = 0; n < r->def->operand_count; n++)
        if (!owners(fl, r->def->operands[n], visit, by)) return false;
    return true;
}

static bool each_owner(Fl *fl, const IrValue *x, Visit *visit, int32_t by) {
    fl->stamp++;
    return owners(fl, x, visit, by);
}

static bool must_live(Fl *fl, const IrValue *owner, int32_t by) {
    (void)by;
    return fl->life[owner->id].alive || VF_BAD(fl->v, "value %u is used after its end", owner->id);
}
static bool lock(Fl *fl, const IrValue *owner, int32_t by) {
    apply_change(fl, owner->id, CH_LOCK, by);
    return true;
}

static void no_owner(Life *l) {
    l->owner = NULL;
    l->joined = false;
    l->others = 0;
}

static void set_owner(Fl *fl, const IrValue *x, const IrValue *from) {
    const IrValue *r = root(fl, from);
    Life *l = &fl->life[x->id];
    if (!r || l->joined || r == l->owner) return;
    if (l->owner) l->joined = true;
    else l->owner = r;
}

/* ---- Memory that a load_borrow looks at ---- */

/* Each access to a variable, and each way to a field of it, makes an address of its own. All that mean the same memory
 * count as the first of them. Behind the mark of a value that cannot be copied nothing counts before ir_move.c has judged
 * the program: whoever moves away there what is lent has made an error in the source. */
static bool is_same_memory(const IrInst *i) {
    return (i->op == IR_BEGIN_ACCESS_OP || i->op == IR_MARK_UNINIT_OP || i->op == IR_CHECK_NONCOPYABLE_OP ||
            i->op == IR_DROP_DEINIT_OP) && i->operands[0]->is_addr;
}

static const IrValue *address_base(const Fl *fl, const IrValue *a) {
    if (!a->def) return NULL;
    switch (a->def->op) {
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP: case IR_INDEX_ADDR_OP:
        return a->def->operands[0]->is_addr ? fl->places[a->def->operands[0]->id] : NULL;
    default: return NULL;
    }
}

static void lend(Fl *fl, const IrValue *a, int32_t by) {
    a = fl->places[a->id];
    if (!a) return;
    apply_change(fl, a->id, CH_LENT, by);
    for (; a; a = address_base(fl, a)) apply_change(fl, a->id, CH_INSIDE, by);
}

static bool writable(Fl *fl, const IrValue *a) {
    if (!fl->places) return true;
    a = fl->places[a->id];
    if (!a) return true;
    if (fl->life[a->id].lent_inside) return VF_BAD(fl->v, "memory changes while its value is borrowed");
    for (; a; a = address_base(fl, a))
        if (fl->life[a->id].lent) return VF_BAD(fl->v, "memory changes while its value is borrowed");
    return true;
}

static bool changes_memory(IrConv c) {
    return c == IR_INDIRECT_IN || c == IR_INDIRECT_INOUT || c == IR_INDIRECT_OUT || c == IR_PACK_OWNED || c == IR_PACK_INOUT || c == IR_PACK_OUT;
}

/* Only asked of operands that are addresses. */
static bool writes(Vf *v, const IrInst *i, uint32_t n, const IrSig *call) {
    switch (i->op) {
    case IR_STORE_OP: case IR_ASSIGN_OP: case IR_STORE_REF_OP: case IR_STORE_BORROW_OP: return n == 1;
    case IR_COPY_ADDR_OP: return n == 1 || (i->at.flags & IR_F_TAKE);
    case IR_LOAD_OP: case IR_LOAD_REF_OP: return (i->at.flags & IR_F_TAKE) != 0;
    case IR_DESTROY_ADDR_OP: case IR_DROP_DEINIT_OP: case IR_INJECT_ENUM_ADDR_OP: case IR_INIT_ENUM_DATA_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_INIT_EXISTENTIAL_ADDR_OP: case IR_DEINIT_EXISTENTIAL_ADDR_OP: case IR_DEALLOC_STACK_OP: case IR_UNCONDITIONAL_CAST_OP:
    case IR_ASSIGN_OR_INIT_OP: case IR_GET_CONTINUATION_OP: case IR_START_ASYNC_LET_OP:
        return true;
    case IR_CHECKED_CAST_ADDR_BR_OP: return n == 1 || i->at.number != IR_CAST_COPY;
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: return n && changes_memory(ir_arg_slot(call, n - 1)->conv);
    case IR_YIELD_OP: return changes_memory(v->f->sig->yields[n].conv);
    case IR_PARTIAL_APPLY_OP: return ir_takes_capture(i, ir_capture_operand(v->cx, i, n, v->f->generics));
    case IR_BUILTIN_OP: {
        switch (ir_find_builtin(i->at.text)) {
        case IR_BI_RESUME_VALUE: case IR_BI_RESUME_THROWING: case IR_BI_PUSH_LOCAL:
            return n == 1;
        case IR_BI_IS_UNIQUE: case IR_BI_IS_UNIQUE_N:
        case IR_BI_BEGIN_COW: case IR_BI_BEGIN_COW_N:
            return true;
        default:
            return false;
        }
    }
    default: return false;
    }
}

/* ---- Beginning and end of lives ---- */

static void open_life(Fl *fl, const IrValue *x) {
    Life *l = &fl->life[x->id];
    l->has_life = true;
    l->joined = false;
    l->owner = NULL;
    apply_change(fl, x->id, CH_ALIVE, 1);
}

static bool end_life(Fl *fl, const IrValue *x) {
    const Life *l = &fl->life[x->id];
    if (!l->has_life) return VF_BAD(fl->v, "value %u is not ours to end", x->id);
    if (!l->alive) return VF_BAD(fl->v, "value %u ends twice", x->id);
    if (l->locks) return VF_BAD(fl->v, "value %u ends while it is borrowed", x->id);
    apply_change(fl, x->id, CH_ALIVE, -1);
    return true;
}

static bool consume(Fl *fl, const IrValue *x) {
    if (x->is_addr || x->own == IR_NONE) return each_owner(fl, x, must_live, 0);
    return end_life(fl, x);
}

/* The operands that must stay as they are until the instruction's own life ends. */
static bool lock_operands(Fl *fl, const IrInst *i, int32_t by) {
    fl->stamp++;
    for (uint32_t n = 0; n < i->operand_count; n++)
        if (!owners(fl, i->operands[n], lock, by)) return false;
    return true;
}

/* begin_apply hands over its owned arguments for good, so only what is still there is locked, and the same later. */
static bool lock_call(Fl *fl, const IrInst *i, int32_t by) {
    const IrSig *sig = ir_call_sig(fl->v->cx, i, fl->v->f->generics);
    fl->stamp++;
    for (uint32_t n = 0; n < i->operand_count; n++)
        if (vf_role(fl->v, i, n, sig) == VF_LOOK && !owners(fl, i->operands[n], lock, by)) return false;
    return true;
}

static bool on_stack(const IrInst *i) {
    return i->op == IR_ALLOC_STACK_OP || i->op == IR_ALLOC_PACK_OP || i->op == IR_BEGIN_APPLY_OP ||
           (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK));
}

static bool end_operand(Fl *fl, const IrValue *x) {
    const IrInst *made = x->def;
    if (!fl->life[x->id].has_life) return true;                       /* the borrow of a trivial value */
    if (made->op == IR_BEGIN_APPLY_OP ? !lock_call(fl, made, -1) : !lock_operands(fl, made, -1)) return false;
    if (made->op == IR_LOAD_BORROW_OP) lend(fl, made->operands[0], -1);
    if (!end_life(fl, x)) return false;
    if (!on_stack(made)) return true;
    uint32_t *at = &fl->now.top[made->op == IR_BEGIN_APPLY_OP ? ON_TOKENS : ON_STACK];
    Slot top = fl->slots.items[*at];
    if (!*at || top.value != x->id) return VF_BAD(fl->v, "value %u is not the last one on the stack", x->id);
    *at = top.below;
    return true;
}

/* ---- Unowned values: nothing may be released before they are copied ---- */

static bool releases(const IrInst *i) {
    if (ir_op_info[i->op].flags & (IR_OPF_CALL | IR_OPF_SUSPEND | IR_OPF_YIELD)) return true;
    switch (i->op) {
    case IR_DESTROY_VALUE_OP: case IR_DESTROY_ADDR_OP: case IR_DEALLOC_BOX_OP: case IR_DEALLOC_REF_OP: case IR_DEALLOC_PARTIAL_REF_OP:
    case IR_ASSIGN_OP: case IR_ASSIGN_OR_INIT_OP: case IR_DEINIT_EXISTENTIAL_ADDR_OP:
        return true;
    case IR_STORE_OP: case IR_STORE_REF_OP: return (i->at.flags & IR_F_ASSIGN) != 0;
    case IR_COPY_ADDR_OP: return !(i->at.flags & IR_F_INIT);
    default: return false;
    }
}

/* ---- One instruction ---- */

static bool look(Fl *fl, const IrValue *x) {
    if (x->own == IR_UNOWNED && fl->life[x->id].epoch != fl->epoch) return VF_BAD(fl->v, "unowned value %u may be gone already", x->id);
    return each_owner(fl, x, must_live, 0);
}

static bool take_operands(Fl *fl, const IrInst *i, uint32_t own, const IrSig *call) {
    for (uint32_t n = 0; n < own; n++)
        if (vf_role(fl->v, i, n, call) == VF_CONSUME && !consume(fl, i->operands[n])) return false;
    for (uint32_t n = 0; n < own; n++) {
        const IrValue *x = i->operands[n];
        if (vf_role(fl->v, i, n, call) == VF_LOOK && !look(fl, x)) return false;
        if (x->is_addr && writes(fl->v, i, n, call) && !writable(fl, x)) return false;
    }
    for (uint32_t n = 0; n < own; n++)
        if (vf_role(fl->v, i, n, call) == VF_END && !end_operand(fl, i->operands[n])) return false;
    return true;
}

/* Whether `x`, made from operand `from` without a life of its own, is valid only as long as that. A trivial part of an
 * owned value is a copy; a closure that cannot escape stays bound to its captures. */
static bool depends(const IrInst *i, const IrValue *x, const IrValue *from) {
    if (i->op == IR_CONVERT_ESCAPE_OP) return true;
    if (i->op == IR_PROJECT_ERROR_BOX_OP && from->own == IR_OWNED) return false;       /* the box may move on before it is filled */
    if (x->is_addr) return i->op != IR_POINTER_TO_ADDRESS_OP;
    return x->own == IR_GUARANTEED || (from->own == IR_NONE && !from->is_addr);
}

static bool passes_on(const IrInst *i, const IrValue *r) {
    char letter = ir_letter(ir_op_info[i->op].results, r->index, i->result_count);
    return r->is_addr || letter == 'p' || letter == 'f' || i->op == IR_CONVERT_ESCAPE_OP;
}

static bool born(Fl *fl, const IrInst *i, const IrValue *r) {
    Life *l = &fl->life[r->id];
    char letter = ir_letter(ir_op_info[i->op].results, r->index, i->result_count);
    if (r->own == IR_UNOWNED) { l->epoch = fl->epoch; return true; }
    if (on_stack(i) && (i->op != IR_BEGIN_APPLY_OP || letter == 'k')) {
        open_life(fl, r);
        push_slot(fl, r->id, i->op == IR_BEGIN_APPLY_OP ? ON_TOKENS : ON_STACK);
        return i->op == IR_BEGIN_APPLY_OP ? lock_call(fl, i, 1) : lock_operands(fl, i, 1);
    }
    if (i->op == IR_BEGIN_APPLY_OP && (r->is_addr || r->own == IR_GUARANTEED)) {
        l->owner = i->results[i->result_count - 1];
        return true;
    }
    if (letter == 'k' || i->op == IR_BEGIN_ACCESS_OP || i->op == IR_GET_CONTINUATION_OP || i->op == IR_STORE_BORROW_OP ||
        (letter == 'g' && r->own == IR_GUARANTEED)) {
        open_life(fl, r);
        if (i->op == IR_LOAD_BORROW_OP) lend(fl, i->operands[0], 1);
        return lock_operands(fl, i, 1);
    }
    if (r->own == IR_OWNED) { open_life(fl, r); return true; }
    no_owner(l);
    if (!passes_on(i, r)) return true;
    for (uint32_t n = 0; n < i->operand_count; n++)
        if (depends(i, r, i->operands[n])) set_owner(fl, r, i->operands[n]);
    return true;
}

static bool leave(Fl *fl, const IrInst *i) {
    bool coroutine = fl->v->f->sig->coro != IR_CORO_NONE;
    if (coroutine && i->op != IR_THROW_OP && !fl->now.yielded) return VF_BAD(fl->v, "the coroutine ends without a yield");
    for (uint32_t n = 0; n < ORDERS; n++)
        if (fl->now.top[n]) return VF_BAD(fl->v, "value %u is still on the stack", fl->slots.items[fl->now.top[n]].value);
    if (!fl->now.count) return true;
    for (uint32_t id = 0; id < fl->v->f->value_count; id++)
        if (fl->life[id].alive) return VF_BAD(fl->v, "value %u is never ended before the %s", id, ir_op_info[i->op].name);
    return true;
}

/* A continuation may already be resumed on another thread: until the await the function has to stay on this one. */
static bool continuation(Fl *fl, const IrInst *i) {
    if (i->op == IR_AWAIT_CONTINUATION_OP && fl->now.waiting) fl->now.waiting--;
    else if (fl->now.waiting && ir_may_suspend(i)) return VF_BAD(fl->v, "the function suspends before it awaits its continuation");
    if (i->op == IR_GET_CONTINUATION_OP) fl->now.waiting++;
    return true;
}

/* In an async function memory comes from the task, as it does for what is added to it: ir_nest puts all in one order. */
static bool task_order(Fl *fl, const IrInst *i) {
    const int adds = fl->v->f->sig->async && fl->v->f->stage != IR_RAW ? ir_adds_to_task(i) : 0;
    if (adds > 0 && i->result_count) push_slot(fl, i->results[0]->id, ON_STACK);
    if (adds >= 0) return true;
    const Slot top = fl->slots.items[fl->now.top[ON_STACK]];
    const IrValue *last = fl->now.top[ON_STACK] ? fl->v->values[top.value] : NULL;
    if (!last || !last->def || ir_adds_to_task(last->def) <= 0)
        return VF_BAD(fl->v, "memory taken after something was added to the task is still there when that is removed");
    fl->now.top[ON_STACK] = top.below;
    return true;
}

static bool step(Fl *fl, const IrInst *i) {
    const IrSig *call = ir_is_apply(i) ? ir_call_sig(fl->v->cx, i, fl->v->f->generics) : NULL;
    if (!take_operands(fl, i, ir_own_operands(i), call)) return false;
    if (!continuation(fl, i) || !task_order(fl, i)) return false;
    if (releases(i)) fl->epoch++;
    for (uint32_t r = 0; r < i->result_count; r++)
        if (!born(fl, i, i->results[r])) return false;
    if (i->op == IR_YIELD_OP) {
        if (fl->now.yielded) return VF_BAD(fl->v, "the coroutine yields twice");
        fl->now.yielded = true;
    }
    return (i->op != IR_RETURN_OP && i->op != IR_THROW_OP && i->op != IR_UNWIND_OP) || leave(fl, i);
}

/* ---- Edges ---- */

/* The value that parameter `p` of a successor gets, if it can have an owner; NULL: it is new. */
static const IrValue *source(const IrInst *t, const IrSucc *e, uint32_t implicit, uint32_t p) {
    if (p >= implicit) return t->operands[e->first + p - implicit];
    return t->op == IR_SWITCH_ENUM_OP ? t->operands[0] : NULL;
}

static void enter_params(Fl *fl, const IrInst *t, const IrSucc *e, uint32_t implicit) {
    for (uint32_t p = 0; p < e->block->params.count; p++) {
        const IrValue *x = e->block->params.items[p], *from = source(t, e, implicit, p);
        if (x->own == IR_OWNED) { open_life(fl, x); continue; }
        no_owner(&fl->life[x->id]);
        if (x->own == IR_UNOWNED) fl->life[x->id].epoch = fl->epoch;
        else if (from && depends(t, x, from)) set_owner(fl, x, from);
    }
}

/* A parameter that is part of another value must be part of the same one on every way into the block. */
static bool same_owners(Fl *fl, const IrInst *t, const IrSucc *e, uint32_t implicit) {
    for (uint32_t p = 0; p < e->block->params.count; p++) {
        const IrValue *x = e->block->params.items[p], *from = source(t, e, implicit, p);
        if (x->own == IR_OWNED || !from || !depends(t, x, from)) continue;
        if (root(fl, from) != fl->life[x->id].owner) return VF_BAD(fl->v, "parameter %u of bb%u has another owner than on another way there", p, e->block->id);
    }
    return true;
}

static bool pass_args(Fl *fl, const IrInst *t, const IrSucc *e, uint32_t implicit) {
    for (uint32_t n = 0; n < e->count; n++) {
        const IrValue *x = t->operands[e->first + n];
        if (e->block->params.items[implicit + n]->own == IR_OWNED ? !consume(fl, x) : !look(fl, x)) return false;
    }
    return true;
}

static bool same_state(Fl *fl, const State *a, const State *b) {
    for (uint32_t n = 0; n < ORDERS; n++) {
        const Slot *x = &fl->slots.items[a->top[n]], *y = &fl->slots.items[b->top[n]];
        if (x->depth != y->depth || x->hash != y->hash) return false;
    }
    return a->hash == b->hash && a->count == b->count && a->yielded == b->yielded && a->waiting == b->waiting;
}

/* Called twice for the same edge: the second walk has the set of the other way in `snapshot`. */
static bool tell_difference(Fl *fl, const IrBlock *to) {
    const State *first = &fl->entry[to->id];
    if (fl->now.yielded != first->yielded) return VF_BAD(fl->v, "bb%u is reached with and without a yield", to->id);
    if (fl->now.waiting != first->waiting) return VF_BAD(fl->v, "bb%u is reached with and without a continuation", to->id);
    for (uint32_t id = 0; id < fl->v->f->value_count; id++)
        if (fl->life[id].alive != fl->snapshot[id])
            return VF_BAD(fl->v, "value %u is %s on this way to bb%u, but not on another", id, fl->life[id].alive ? "open" : "ended", to->id);
    return VF_BAD(fl->v, "the stack is in another order on this way to bb%u", to->id);
}

static void first_visit(Fl *fl, const IrBlock *b) {
    fl->seen[b->id] = true;
    fl->entry[b->id] = fl->now;
    if (b->id == fl->wanted)
        for (uint32_t id = 0; id < fl->v->f->value_count; id++) fl->snapshot[id] = fl->life[id].alive;
    fl->epoch++;
}

/* ---- Ways that meet before the program ends ---- */

static bool add_lender(Fl *fl, const IrValue *owner, int32_t param) {
    Meet *m = fl->meet;
    if (fl->life[owner->id].common != fl->looks) return true;      /* not open on every way, so it cannot end from here on */
    for (uint32_t k = 0; k < m->lenders.count; k++)
        if (m->lenders.items[k].param == (uint32_t)param && m->lenders.items[k].owner == owner) return true;
    *ONE_PUSH(fl->v->arena, &m->lenders) = (Lender){(uint32_t)param, owner};
    return m->news = true;
}

/* The open values that the parameters get from this edge. */
static void add_lenders(Fl *fl, Meet *m, const IrInst *t, const IrSucc *e, uint32_t implicit) {
    fl->meet = m;
    fl->looks++;
    for (uint32_t k = 0; k < m->kept.count; k++) fl->life[m->kept.items[k].value].common = fl->looks;
    for (uint32_t p = 0; p < e->block->params.count; p++) {
        const IrValue *x = e->block->params.items[p], *from = source(t, e, implicit, p);
        if (x->own != IR_OWNED && from && depends(t, x, from)) each_owner(fl, from, add_lender, (int32_t)p);
    }
}

static Meet *new_meet(Fl *fl) {
    Meet *m = ONE_NEW(fl->v->arena, Meet);
    uint32_t start = fl->v->f->value_count;
    for (uint32_t id = fl->life[start].after; id != start; id = fl->life[id].after)
        *ONE_PUSH(fl->v->arena, &m->kept) = (Kept){id, fl->life[id].locks != 0};
    m->state = fl->now;
    return m;
}

static void narrow(Fl *fl, Meet *m) {
    for (uint32_t k = 0; k < m->kept.count;) {
        Kept *kept = &m->kept.items[k];
        const Life *l = &fl->life[kept->value];
        if (!l->alive) { *kept = m->kept.items[--m->kept.count]; m->news = true; continue; }
        if (l->locks && !kept->locked) kept->locked = m->news = true;
        k++;
    }
    for (uint32_t n = 0; n < ORDERS; n++) {
        const Slot *x = &fl->slots.items[fl->now.top[n]], *y = &fl->slots.items[m->state.top[n]];
        if (!m->mixed[n] && (x->depth != y->depth || x->hash != y->hash)) m->mixed[n] = m->news = true;
    }
    if (fl->now.yielded && !m->state.yielded) { m->state.yielded = true; m->news = true; }
    if (fl->now.waiting > m->state.waiting) { m->state.waiting = fl->now.waiting; m->news = true; }
}

/* Goes on with what all ways have in common. */
static void enter_meet(Fl *fl, const Meet *m) {
    uint32_t start = fl->v->f->value_count;
    fl->stamp++;
    for (uint32_t k = 0; k < m->kept.count; k++) {
        const Kept *kept = &m->kept.items[k];
        fl->life[kept->value].stamp = fl->stamp;
        if (kept->locked && !fl->life[kept->value].locks) apply_change(fl, kept->value, CH_LOCK, 1);
    }
    for (uint32_t id = fl->life[start].after, next; id != start; id = next) {
        next = fl->life[id].after;
        if (fl->life[id].stamp != fl->stamp) apply_change(fl, id, CH_ALIVE, -1);
    }
    for (int n = 0; n < ORDERS; n++) if (m->mixed[n]) push_slot(fl, UINT32_MAX, n);
    fl->now.yielded = m->state.yielded;
    fl->now.waiting = m->state.waiting;
}

/* An owner that is not open on every way cannot end from here on, so nothing has to be known about it. */
static void lend_params(Fl *fl, const Meet *m, const IrBlock *b) {
    for (uint32_t k = 0; k < m->lenders.count; k++) {
        const Lender *from = &m->lenders.items[k];
        Life *l = &fl->life[b->params.items[from->param]->id];
        if (!fl->life[from->owner->id].alive) continue;
        *ONE_PUSH(fl->v->arena, &fl->others) = (Other){from->owner, l->others};
        l->others = fl->others.count - 1;
        l->joined = true;
    }
}

/* ---- The walk ---- */

static bool walk_block(Fl *fl, const IrBlock *b) {
    fl->v->at_block = b;
    for (const IrInst *i = b->first; i; i = i->next) {
        fl->v->at = i;
        if (!step(fl, i)) return false;
    }
    *ONE_PUSH(fl->v->arena, &fl->frames) = (Frame){b, 0, fl->undo.count, fl->now};
    return true;
}

typedef enum Went { WENT_WRONG, WENT_ON, WENT_AGAIN } Went;

static Went walk_doomed(Fl *fl, const IrInst *t, const IrSucc *e, uint32_t implicit) {
    const IrBlock *to = e->block;
    Meet **m = &fl->meets[to->id];
    bool first = !*m;
    if (first) *m = new_meet(fl);
    (*m)->news = first;
    if (!first) narrow(fl, *m);
    add_lenders(fl, *m, t, e, implicit);
    if (!(*m)->news) return WENT_ON;
    if (!first) enter_meet(fl, *m);
    fl->epoch++;
    for (uint32_t p = 0; p < to->params.count; p++) {
        const IrValue *x = to->params.items[p];
        if (x->own == IR_OWNED) open_life(fl, x);
        else no_owner(&fl->life[x->id]);
        fl->life[x->id].epoch = fl->epoch;
    }
    lend_params(fl, *m, to);
    return walk_block(fl, to) ? WENT_ON : WENT_WRONG;
}

static Went walk_edge(Fl *fl, const IrInst *t, const IrSucc *e, uint32_t s) {
    uint32_t implicit;
    const IrBlock *to = e->block;
    if (!vf_implicit_params(fl->v, t, s, &implicit) || !pass_args(fl, t, e, implicit)) return WENT_WRONG;
    if (fl->doomed[to->id] && to->preds.count > 1) return walk_doomed(fl, t, e, implicit);
    if (!fl->seen[to->id] || fl->doomed[to->id]) {
        first_visit(fl, to);
        enter_params(fl, t, e, implicit);
        return walk_block(fl, to) ? WENT_ON : WENT_WRONG;
    }
    if (same_state(fl, &fl->now, &fl->entry[to->id])) return same_owners(fl, t, e, implicit) ? WENT_ON : WENT_WRONG;
    if (fl->wanted == to->id) { tell_difference(fl, to); return WENT_WRONG; }
    fl->wanted = to->id;
    return WENT_AGAIN;
}

static Went walk(Fl *fl) {
    Vf *v = fl->v;
    const IrBlock *start = v->f->blocks.items[0];
    v->at_block = start;
    v->at = NULL;
    first_visit(fl, start);
    for (uint32_t p = 0; p < start->params.count; p++) {
        if (start->params.items[p]->own == IR_OWNED) open_life(fl, start->params.items[p]);
        fl->life[start->params.items[p]->id].epoch = fl->epoch;
    }
    if (!walk_block(fl, start)) return WENT_WRONG;
    while (fl->frames.count) {
        Frame *at = &fl->frames.items[fl->frames.count - 1];
        const IrInst *t = at->block->last;
        if (at->succ == t->at.succ_count) { fl->frames.count--; continue; }
        uint32_t s = at->succ++;
        back_to(fl, at->undo, at->state);
        v->at_block = at->block;
        v->at = t;
        Went went = walk_edge(fl, t, &t->at.succs[s], s);
        if (went != WENT_ON) return went;
    }
    return WENT_ON;
}

/* A loop without an exit is not doomed: it goes on and has to clean up. */
static const bool *find_doomed(Vf *v) {
    bool *doomed = ONE_NEW_N(v->arena, bool, v->f->block_count + 1);
    uint32_t count;
    IrBlock *const *order = ir_order(v->f, v->arena, &count);
    while (count--) {
        const IrInst *t = order[count]->last;
        bool all = t->op == IR_UNREACHABLE_OP || t->at.succ_count;
        for (uint32_t s = 0; s < t->at.succ_count; s++) all &= doomed[t->at.succs[s].block->id];
        doomed[order[count]->id] = all;
    }
    return doomed;
}

static bool lends_memory(IrBlock *const *order, uint32_t count) {
    for (uint32_t b = 0; b < count; b++)
        for (const IrInst *i = order[b]->first; i; i = i->next) if (i->op == IR_LOAD_BORROW_OP) return true;
    return false;
}

/* A field is known by the memory that it is in and by its declaration or number. */
typedef struct Field { const IrValue *in, *address; } Field;

static bool is_field(const IrInst *i) {
    return i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP ||
           i->op == IR_ENUM_DATA_ADDR_OP || i->op == IR_REF_ELEMENT_ADDR_OP ||
           i->op == IR_INDEX_ADDR_OP || i->op == IR_PROJECT_BOX_OP ||
           i->op == IR_PROJECT_ERROR_BOX_OP || i->op == IR_OPEN_ERROR_BOX_OP ||
           i->op == IR_POINTER_TO_ADDRESS_OP;
}

static const IrValue *first_like(Field *fields, uint32_t cap, const IrValue *in, const IrValue *a) {
    const IrInst *i = a->def;
    const uint64_t key = i->op == IR_TUPLE_ELEMENT_ADDR_OP ? i->at.index
                       : i->op == IR_INDEX_ADDR_OP ? (i->operand_count > 1 ? i->operands[1]->id : 0)
                       : (i->at.decl ? i->at.decl->id : 0);
    uint32_t at = (uint32_t)mix((key << 32) ^ (uint64_t)i->op ^ in->id) & (cap - 1);
    for (; fields[at].in; at = (at + 1) & (cap - 1)) {
        const IrInst *other = fields[at].address->def;
        if (fields[at].in != in || other->op != i->op) continue;
        if (i->op == IR_INDEX_ADDR_OP) {
            if (other->operand_count > 1 && i->operand_count > 1 && other->operands[1] == i->operands[1])
                return fields[at].address;
            continue;
        }
        if (other->at.decl == i->at.decl && other->at.index == i->at.index) return fields[at].address;
    }
    fields[at] = (Field){in, a};
    return a;
}

static const IrValue *const *find_places(Vf *v) {
    uint32_t count, fields = 0, cap = 4;
    IrBlock *const *order = ir_order(v->f, v->arena, &count);
    if (!lends_memory(order, count)) return NULL;
    for (uint32_t b = 0; b < count; b++) for (const IrInst *i = order[b]->first; i; i = i->next) fields += is_field(i);
    while (cap < 2 * fields + 2) cap *= 2;
    Field *table = ONE_NEW_N(v->arena, Field, cap);
    const IrValue **places = ONE_NEW_N(v->arena, const IrValue *, v->f->value_count + 1);
    for (uint32_t b = 0; b < count; b++) {                   /* an address comes behind the one that it is made of */
        for (uint32_t p = 0; p < order[b]->params.count; p++) places[order[b]->params.items[p]->id] = order[b]->params.items[p];
        for (const IrInst *i = order[b]->first; i; i = i->next) {
            for (uint32_t r = 0; r < i->result_count; r++) places[i->results[r]->id] = i->results[r];
            if (!i->result_count || !i->operand_count) continue;
            const IrValue *from = places[i->operands[0]->id];
            if (!from && i->results[0]->is_addr) places[i->results[0]->id] = NULL;
            else if (i->op == IR_CHECK_NONCOPYABLE_OP && v->f->stage == IR_RAW) places[i->results[0]->id] = NULL;
            else if (is_same_memory(i)) places[i->results[0]->id] = from;
            else if (is_field(i)) places[i->results[0]->id] = first_like(table, cap, from, i->results[0]);
        }
    }
    return places;
}

static Went walk_from_start(Vf *v, uint32_t wanted, const bool *doomed, const IrValue *const *places, uint32_t *next_wanted) {
    Fl fl = {.v = v, .wanted = wanted, .doomed = doomed, .places = places};
    fl.life = ONE_NEW_N(v->arena, Life, v->f->value_count + 1);
    fl.life[v->f->value_count] = (Life){.before = v->f->value_count, .after = v->f->value_count};
    fl.meets = ONE_NEW_N(v->arena, Meet *, v->f->block_count + 1);
    ONE_PUSH(v->arena, &fl.others);
    fl.entry = ONE_NEW_N(v->arena, State, v->f->block_count + 1);
    fl.seen = ONE_NEW_N(v->arena, bool, v->f->block_count + 1);
    if (wanted != UINT32_MAX) fl.snapshot = ONE_NEW_N(v->arena, bool, v->f->value_count + 1);
    ONE_PUSH(v->arena, &fl.slots);
    Went went = walk(&fl);
    *next_wanted = fl.wanted;
    return went;
}

bool vf_flow(Vf *v) {
    uint32_t wanted = UINT32_MAX;
    const bool *doomed = find_doomed(v);
    const IrValue *const *places = find_places(v);
    Went went = walk_from_start(v, wanted, doomed, places, &wanted);
    if (went == WENT_AGAIN) went = walk_from_start(v, wanted, doomed, places, &wanted);
    return went == WENT_ON;
}
