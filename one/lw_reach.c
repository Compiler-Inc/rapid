/*
 * lw_reach.c: can the end of a function be reached that has to return something?
 *
 * Stock asks this after it has folded constants, so `if t { return 1 }` is all that a function needs when `let t = true`.
 * tt_fold.c follows constants the way stock does and marks the conditions that it can decide. This looks at the rest: what
 * comes out of literals, variables that a literal was put into, and transparent functions might be known to stock as well.
 * With such a branch in the way the function is refused as not supported, and not called wrong.
 *
 * It runs only for a function that is left without a return, and looks at each value and each block once.
 */
#include "lw.h"
#include "ty_say.h"

typedef enum What {
    ASKED = 1,          /* being looked at: it depends on itself, by way of a loop */
    VARIES,             /* no constant */
    PERHAPS,            /* stock might know it */
    KNOWN,              /* made by `Reach.made` */
} What;

typedef struct Fact { uint8_t what; const IrInst *made; } Fact;

typedef struct Reach {
    LwFn *f;
    Fact *facts;                /* by value */
    uint8_t *stored;            /* by value: a What for an allocation, 0 if not looked for yet */
    bool has_stores;
} Reach;

static Fact look(Reach *r, const IrValue *v);

/* ---- Memory ---- */

/* The local variable that the address belongs to, or NULL. */
static const IrValue *variable_of(const IrValue *address) {
    for (;;) {
        const IrInst *i = address->def;
        if (!i) return NULL;
        switch (i->op) {
        case IR_ALLOC_STACK_OP: case IR_ALLOC_BOX_OP: return address;
        case IR_BEGIN_ACCESS_OP: case IR_MARK_UNINIT_OP: case IR_PROJECT_BOX_OP: case IR_BEGIN_BORROW_OP: case IR_COPY_VALUE_OP:
        case IR_MOVE_VALUE_OP: case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP: address = i->operands[0]; break;
        default: return NULL;
        }
    }
}

/* A variable might be known if anything that might be known is put into it. Which of its values a load sees is not asked. */
static void find_stores(Reach *r) {
    const IrFunc *func = r->f->func;
    r->has_stores = true;
    for (uint32_t b = 0; b < func->blocks.count; b++)
        for (const IrInst *i = func->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_STORE_OP && i->op != IR_ASSIGN_OP) continue;
            const IrValue *variable = variable_of(i->operands[1]);
            if (variable && r->stored[variable->id] != PERHAPS && look(r, i->operands[0]).what != VARIES) r->stored[variable->id] = PERHAPS;
        }
}

static Fact loaded(Reach *r, const IrValue *address) {
    const IrValue *variable = variable_of(address);
    if (!r->has_stores) find_stores(r);
    return (Fact){variable && r->stored[variable->id] == PERHAPS ? PERHAPS : VARIES, NULL};
}

/* ---- Branches ---- */

/* Types of which no value can be anything else, so that a cast from one to the other is decided by the types. */
static bool is_exact(const Ty *t) {
    if (ty_is(t, TY_TUPLE)) return true;
    const Dcl *d = ty_decl(t);
    return d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM) && !(t->flags & (TY_HAS_PARAM | TY_HAS_OPENED));
}

static int case_of(const IrInst *last, const Dcl *decl) {
    int other = -1;
    for (uint32_t i = 0; i < last->at.case_count; i++) {
        if (last->at.cases[i].decl == decl) return (int)i;
        if (last->at.cases[i].is_default) other = (int)i;
    }
    return other;
}

/* The only successor that is taken, or -1. *perhaps: stock might know one. */
static int only_way(Reach *r, const IrInst *last, bool *perhaps) {
    *perhaps = false;
    if (last->op == IR_CHECKED_CAST_BR_OP || last->op == IR_CHECKED_CAST_ADDR_BR_OP) {
        *perhaps = is_exact(last->operands[0]->ty);
        return -1;
    }
    if (last->op != IR_COND_BR_OP && last->op != IR_SWITCH_ENUM_OP && last->op != IR_SWITCH_VALUE_OP) return -1;
    if (last->op == IR_COND_BR_OP && last->at.number) return last->at.number == IR_ALWAYS ? 0 : 1;
    const Fact on = look(r, last->operands[0]);
    *perhaps = on.what != VARIES;
    if (on.what != KNOWN) return -1;
    if (last->op == IR_SWITCH_ENUM_OP && on.made->op == IR_ENUM_OP) return case_of(last, on.made->at.decl);
    if (last->op == IR_COND_BR_OP && on.made->op == IR_INTEGER_LITERAL_OP) return sv_eq_cstr(on.made->at.text, "0") ? 1 : 0;
    return -1;
}

/* ---- Values ---- */

/* Whether a branch in front of the block might be decided, so that not every edge into it counts. */
static bool ways_are_open(Reach *r, const IrBlock *to) {
    Arena *arena = r->f->cx->arena;
    ONE_VEC(const IrBlock *) work = {0};
    bool *seen = ONE_NEW_N(arena, bool, r->f->func->block_count);
    *ONE_PUSH(arena, &work) = to;
    while (work.count) {
        const IrBlock *b = work.items[--work.count];
        for (uint32_t i = 0; i < b->preds.count; i++) {
            const IrBlock *from = b->preds.items[i];
            bool perhaps;
            if (seen[from->id]) continue;
            seen[from->id] = true;
            if (from->last && (only_way(r, from->last, &perhaps) >= 0 || perhaps)) return true;
            *ONE_PUSH(arena, &work) = from;
        }
    }
    return false;
}

/* A parameter of a block has a value for each edge: it is known if they are all the same. */
static Fact joined(Reach *r, const IrValue *param) {
    const IrBlock *to = param->block;
    Fact all = {0};
    bool perhaps = false, differs = false;
    if (!to->id) return (Fact){VARIES, NULL};
    for (uint32_t p = 0; p < to->preds.count; p++) {
        const IrInst *last = to->preds.items[p]->last;
        for (uint32_t s = 0; last && s < last->at.succ_count; s++) {
            const IrSucc *edge = &last->at.succs[s];
            if (edge->block != to) continue;
            const uint32_t given = to->params.count - edge->count;       /* what the branch itself gives comes first */
            if (param->index < given) return (Fact){VARIES, NULL};
            const Fact one = look(r, last->operands[edge->first + param->index - given]);
            if (one.what == VARIES || one.what == ASKED) return (Fact){VARIES, NULL};
            perhaps |= one.what == PERHAPS;
            differs |= all.made && one.made && all.made != one.made;
            if (one.made) all = one;
        }
    }
    if (perhaps) return (Fact){PERHAPS, NULL};
    if (differs) return (Fact){ways_are_open(r, to) ? PERHAPS : VARIES, NULL};
    return all.made ? all : (Fact){VARIES, NULL};
}

/* Whether stock looks through the call. When the type is known it goes from a requirement to the function that satisfies it
 * first; which one that is, is not always known here (the module of the conformance chose it), and then it might be. */
static bool may_be_transparent(OneCx *cx, const IrInst *i) {
    const IrInst *callee = i->operands[0]->def;
    const Dcl *d = NULL;
    if (callee && callee->op == IR_FUNCTION_REF_OP) {
        d = callee->at.func->decl;
    } else if (callee && callee->op == IR_WITNESS_METHOD_OP) {
        const Conf *conf = callee->at.conf_count ? callee->at.confs[0] : NULL;
        DclWitness w;
        if (!conf || conf->kind != CONF_CONCRETE) return false;
        if (!dcl_witness(cx, conf->stated, callee->at.decl, &w)) return true;
        d = w.decl;
    }
    return d && ((d->flags & DCL_F_TRANSPARENT) || dcl_is_transparent(d));       /* the program may have some of its own */
}

static Fact made_by(Reach *r, const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_ENUM_OP: return (Fact){KNOWN, i};
    case IR_MOVE_VALUE_OP: case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP: return look(r, i->operands[0]);
    case IR_LOAD_OP: case IR_LOAD_BORROW_OP: return loaded(r, i->operands[0]);
    case IR_STRUCT_EXTRACT_OP: {
        const Fact whole = look(r, i->operands[0]);
        if (whole.what != KNOWN || whole.made->op != IR_STRUCT_OP || whole.made->operand_count != 1) break;
        return look(r, whole.made->operands[0]);
    }
    case IR_APPLY_OP: if (!may_be_transparent(r->f->cx, i)) return (Fact){VARIES, NULL}; break;
    case IR_REF_ELEMENT_ADDR_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: return (Fact){VARIES, NULL};
    default: break;
    }
    /* Anything else is as good as what goes into it. */
    for (uint32_t n = 0; n < i->operand_count; n++)
        if (!i->operands[n]->is_addr && look(r, i->operands[n]).what == VARIES) return (Fact){VARIES, NULL};
    return i->op == IR_STRUCT_OP ? (Fact){KNOWN, i} : (Fact){PERHAPS, NULL};
}

static Fact look(Reach *r, const IrValue *v) {
    Fact *known = &r->facts[v->id];
    if (known->what) return *known;
    known->what = ASKED;
    const Fact found = v->def ? made_by(r, v->def) : joined(r, v);
    return *known = found;
}

/* ---- The end ---- */

static bool leads_to(Reach *r, const IrBlock *end, bool certain) {
    Arena *arena = r->f->cx->arena;
    ONE_VEC(const IrBlock *) work = {0};
    bool *seen = ONE_NEW_N(arena, bool, r->f->func->block_count);
    *ONE_PUSH(arena, &work) = r->f->func->blocks.items[0];
    seen[r->f->func->blocks.items[0]->id] = true;
    while (work.count) {
        const IrBlock *b = work.items[--work.count];
        if (b == end) return true;
        if (!b->last) continue;
        bool perhaps;
        const int only = only_way(r, b->last, &perhaps);
        if (certain && only < 0 && perhaps) continue;
        for (uint32_t i = 0; i < b->last->at.succ_count; i++) {
            const IrBlock *next = b->last->at.succs[i].block;
            if ((only >= 0 && i != (uint32_t)only) || seen[next->id]) continue;
            seen[next->id] = true;
            *ONE_PUSH(arena, &work) = next;
        }
    }
    return false;
}

bool lw_end_is_open(LwFn *f) {
    IrFunc *func = f->func;
    Reach r = {.f = f, .facts = ONE_NEW_N(f->cx->arena, Fact, func->value_count + 1u),
               .stored = ONE_NEW_N(f->cx->arena, uint8_t, func->value_count + 1u)};
    ir_preds(func);
    if (!leads_to(&r, f->b.block, false)) return false;
    if (!leads_to(&r, f->b.block, true)) {
        lw_refuse(f, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, func->end,
                  "the end of the function is reached or not depending on a condition that may be constant");
        return true;
    }
    const Ty *result = f->body->type->as.func.result;
    if (ty_is_never(f->cx, result)) {
        lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_BASE, func->end, "%s with uninhabited return type 'Never' is missing call to another "
                  "never-returning function on all paths", ty_say_code(f->body->decl));
    } else {
        lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_BASE, func->end, "missing return in %s expected to return '%s'", ty_say_code(f->body->decl),
                  ty_say(f->cx, result, f->body->decl));
    }
    return true;
}
