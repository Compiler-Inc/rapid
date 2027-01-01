/*
 * ir_move.c: what is moved out of memory, and when the rest of it goes away. Part of the initialization pass; it runs
 * first, for the memory behind mark_unresolved_non_copyable_value.
 *
 * Where a value is moved out on some paths only, no flag remembers that at run time. The other paths destroy it, at the
 * end of the block that joins the path on which it is gone. That is what the stock compiler does, and since the deinit of
 * a value is visible to the program, the place counts. Behind such a place stock forgets the scope of a variable whose
 * type cannot be copied: a new value lives only as long as it is used. One whose type can be copied, but that a `consume`
 * names, lives to the end of its scope.
 *
 * Parts are told apart: a stored property that is moved out by itself leaves the others where they are. In which order the
 * rest goes was measured (tests/one/P45/main.c, steps/order). Neighbours go together, first the ones at the end of the value. Only at
 * the start of what lies behind a branch the ones at the front go first; but what goes there on every way out of the branch
 * goes after everything else, and again from the back.
 *
 * Memory out of which nothing is moved costs nothing but the walk that finds this out. For the rest, the cost is the size
 * of the part of the function in which it is alive.
 */
#include "ir_pass.h"

#include <stdlib.h>
#include <string.h>

/* Proposed for ir_pass.h (REVIEW_BUILDERS.md, P45); this line goes when it is there. */
bool ir_move_pass(IrModule *m, IrFunc *f);

/* ---- What is known ---- */

/* A part of the memory. Its children, the stored properties or elements, are made when an instruction names one. They
 * are followed one by one only if the part is `split`: something moves or fills one of them alone. */
typedef struct MvPart {
    const Ty *ty;                /* lowered */
    const Dcl *field;            /* NULL: element `index` of a tuple, or everything */
    uint32_t index, up;
    uint32_t child, child_count;
    uint32_t first, count;       /* elements */
    bool split, bare, can_bare;  /* bare: its own deinit does not run any more; can_bare: a drop_deinit touches it */
} MvPart;

typedef enum MvKind {
    MV_START = 0,                /* the mark */
    MV_FILL,                     /* the call before this block has written its result */
    MV_HOLD,                     /* an access, a borrow or a closure ends: what was touched through it was lent up to here */
    MV_READ,
    MV_TAKE,
    MV_DESTROY,
    MV_INIT,
    MV_ASSIGN,
    MV_DROP_DEINIT,              /* `discard self`: own deinit does not run on this path */
    MV_LEAVE,                    /* the function ends and the memory is the caller's */
} MvKind;

typedef struct MvEvent {
    MvKind kind;
    uint32_t part, place, order; /* place: of the block in the order of the walk */
    IrBlock *block;
    IrInst *inst;
    bool is_closure;             /* whoever holds the closure can still read the memory */
    bool drops_deinit;           /* INIT/ASSIGN: the stored value has already lost its own deinit */
    uint32_t access;             /* HOLD: number of the access that ends, and one more; 0: something else ends */
    const uint8_t *found;        /* ASSIGN: by element, what the new value finds */
} MvEvent;

/* Stock looks at one kind of variable after the other. The first and the last kind go from the last variable to the first. */
typedef enum MvTurn {
    MV_NONCOPYABLE = 0,
    MV_VARIABLE,
    MV_CONSTANT,                 /* has its value from the start; stock keeps it in no memory */
    MV_PARAMETER,
    MV_TURNS
} MvTurn;

typedef struct MvMem {
    IrInst *mark;
    bool is_param;               /* all exits share the end of its scope */
    MvTurn turn;
    bool starts_set;             /* a parameter, or part of something that lives longer */
    bool is_lent;                /* and it has to be set when the function ends */
    bool is_aliasable;           /* @inout_aliasable closure capture */
    bool copyable, moves, opened;    /* opened: a part is bare, so it must not go as a whole */
    ONE_VEC(MvPart) parts;       /* 0: everything */
    bool *trivial;               /* by element: there is nothing to destroy */
    ONE_VEC(MvEvent) events;
} MvMem;

typedef enum MvWay { MV_NO_WAY = 0, MV_MEMORY, MV_INSIDE, MV_BUILD, MV_LOAN } MvWay;
typedef struct MvLink { MvWay way; uint32_t mem, part, access; } MvLink;      /* by value id; `access`: number of the innermost one, and one more */

/* An access is mostly to a whole variable, even if only a part of it is wanted. */
typedef struct MvAccess {
    uint32_t outer;              /* as in MvLink */
    ONE_VEC(uint32_t) parts;     /* what is looked at or filled through it, by number */
    ONE_VEC(uint32_t) taken;     /* what is moved out or destroyed through it: that need not be there at its end */
} MvAccess;
/* Memory that a value holds until it ends. A closure or a call can hold several. */
typedef struct MvLoan { MvLink link; uint32_t next; } MvLoan;
typedef struct MvEnd { MvLink link; IrInst *inst; uint32_t order; } MvEnd;

/* Where the only way from a block leads. */
typedef enum MvExit { MV_ON = 0, MV_RETURN, MV_THROW, MV_EXITS } MvExit;

typedef enum MvDrop { MV_KEEP = 0, MV_DROP, MV_DROP_LAST } MvDrop;

/* What to change. All of it is found out first. */
typedef struct MvEdit {
    MvMem *mem;
    uint8_t *drop;               /* by element: whether to destroy it here, an MvDrop; NULL: only remove `inst` */
    bool *bare;                  /* by MvPart: own deinit is dropped on this path; NULL: use MvPart.bare */
    IrInst *inst;                /* behind this one */
    bool before, removed, copy_take;    /* instead: before it; it goes away; copy instead of taking */
    IrBlock *from;               /* or on the way out of this block to successor `succ` */
    uint32_t succ;
    IrBlock *start;              /* or at the start of this block */
    const IrBlock *branch;       /* the place is the start of a way out of this block; NULL: it is another one */
} MvEdit;

/* What is known of the ways that begin at one branch. */
typedef struct MvBranch { uint32_t first_way, seen; uint8_t *everywhere; } MvBranch;

typedef struct MvBlock {
    IrBlock *block;
    uint32_t first, count;       /* its events */
    uint8_t *in, *out;           /* by element: unset, set, either, as in ir_pass.h */
    uint8_t *bare_in, *bare_out; /* by bare slot: unset (keep deinit), set (dropped), either */
    bool *gone;                  /* by element: on a way here it was moved out, whatever has happened since */
    uint8_t given;               /* on the way here: IN_SET once it had its first value, moved out since or not */
    bool *live;                  /* by element: used again before it is replaced. Only where `gone` */
} MvBlock;

typedef ONE_VEC(MvBlock) MvBlocks;

typedef struct Mv {
    In *in;
    IrBlock *const *order;
    uint32_t order_count, block_count, value_count;      /* as they were */
    uint32_t *place;             /* by block id: position in `order`, and one more; 0: not reached */
    MvLink *links;
    ONE_VEC(MvMem) mems;
    ONE_VEC(MvAccess) accesses;
    ONE_VEC(MvEnd) ends;         /* of accesses; a loop may show what they held after them */
    ONE_VEC(MvLoan) loans;
    uint32_t *loan_of;           /* by value id: the last of its loans, and one more; 0: none */
    ONE_VEC(uint32_t) lent;      /* those of the caller */
    ONE_VEC(MvEdit) edits;
    MvBlocks blocks;             /* memory for the region of one variable after the other, and of what is known of its blocks */
    ONE_VEC(uint32_t) places;
    uint8_t *facts;
    size_t fact_room;
    uint32_t *slot;              /* by position: number in the region that is looked at, and one more */
    MvBranch *branches;          /* by block id */
    uint32_t *way_in;            /* by block id: the way that leads there with nothing on it, one more; 0: none, or several */
    const IrBlock **branch;      /* by way */
    bool *closed;                /* by block id: stock has an instruction at the end that does nothing at run time */
    bool *begun;                 /* by way: something is destroyed at its start already */
    uint8_t *exit;               /* by block id: an MvExit */
} Mv;

static bool mv_refuse(const Mv *v, const IrInst *at, OneWhy why, const char *place, const char *text) {
    return one_refuse_at(v->in->cx, place, ONE_VERIFY, why, ONE_CAP_OWNERSHIP, at->loc, "%s", text);
}
#define MV_REFUSE(v, at, why, text) mv_refuse((v), (at), (why), ONE_HERE, (text))

/* ---- Parts ---- */

static bool make_children(Mv *v, MvMem *mem, uint32_t n) {
    const Ty *ty = mem->parts.items[n].ty;
    if (mem->parts.items[n].child_count) return true;
    uint32_t first = mem->parts.count;
    if (ty_is(ty, TY_TUPLE)) {
        for (uint32_t i = 0; i < ty->as.tuple.count; i++)
            *ONE_PUSH(v->in->arena, &mem->parts) = (MvPart){.ty = ty->as.tuple.elems[i].type, .index = i, .up = n};
    } else {
        DclList fields;
        if (!ty_decl(ty) || !dcl_fields(v->in->cx, ty_decl(ty), &fields))
            return MV_REFUSE(v, mem->mark, ONE_WHY_UNKNOWN, "the stored properties of a value are not known");
        for (uint32_t i = 0; i < fields.count; i++) {
            const Dcl *d = fields.items[i];
            const Ty *held = ir_held_type(v->in->cx, ty, d, v->in->f->generics);
            if (ty_known(held)) held = tl_lower(v->in->cx, held, tl_of_decl(v->in->cx, d));
            if (!ty_known(held)) return MV_REFUSE(v, mem->mark, ONE_WHY_UNKNOWN, "the type of a stored property is not known");
            *ONE_PUSH(v->in->arena, &mem->parts) = (MvPart){.ty = held, .field = d, .index = i, .up = n};
        }
    }
    mem->parts.items[n].child = first;
    mem->parts.items[n].child_count = mem->parts.count - first;
    return true;
}

/* The part that a struct_element_addr or tuple_element_addr leads to; UINT32_MAX: none. */
static uint32_t child_of(const MvMem *mem, uint32_t n, const IrInst *i) {
    const MvPart *p = &mem->parts.items[n];
    if (i->op == IR_TUPLE_ELEMENT_ADDR_OP) return i->at.index < p->child_count ? p->child + i->at.index : UINT32_MAX;
    for (uint32_t c = p->child; c < p->child + p->child_count; c++) if (mem->parts.items[c].field == i->at.decl) return c;
    return UINT32_MAX;
}

static bool has_deinit(Mv *v, const Ty *ty, bool *out) {
    const Dcl *type = ty_decl(ty);
    DclList members;
    *out = false;
    if (!type || type->kind != DCL_STRUCT) return true;
    if (!dcl_members(v->in->cx, type, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) *out |= members.items[i]->kind == DCL_DEINIT;
    return true;
}

/* Part `n` is moved, filled or destroyed by itself. */
static bool split_above(Mv *v, MvMem *mem, uint32_t n, const IrInst *at, bool moves) {
    while (n) {
        n = mem->parts.items[n].up;
        MvPart *p = &mem->parts.items[n];
        bool deinit = false;
        if (moves && !p->can_bare && !has_deinit(v, p->ty, &deinit))
            return MV_REFUSE(v, at, ONE_WHY_UNKNOWN, "it is not known whether a type has a deinit");
        if (deinit) return MV_REFUSE(v, at, ONE_WHY_SOURCE, "a part is moved out of a value that has a deinit");
        p->split = true;
    }
    return true;
}

static uint32_t number_part(MvMem *mem, uint32_t n, uint32_t next) {
    MvPart *p = &mem->parts.items[n];
    p->first = next;
    for (uint32_t i = 0; p->split && i < p->child_count; i++) next = number_part(mem, p->child + i, next);
    if (!p->split) next++;
    p->count = next - p->first;
    return next;
}

/* The nearest part around `n` that is followed by itself. */
static const MvPart *followed(const MvMem *mem, uint32_t n) {
    uint32_t top = n;
    for (uint32_t k = n; k;) {
        k = mem->parts.items[k].up;
        if (!mem->parts.items[k].split) top = k;
    }
    return &mem->parts.items[top];
}

/* ---- One walk over the function: who touches what ---- */

static MvEvent *event(Mv *v, MvLink l, MvKind kind, IrInst *inst, uint32_t order) {
    MvMem *mem = &v->mems.items[l.mem];
    MvEvent *e = ONE_PUSH(v->in->arena, &mem->events);
    *e = (MvEvent){.kind = kind, .part = l.part, .place = v->place[inst->block->id], .order = order, .block = inst->block, .inst = inst};
    return e;
}

/* The access holds the part, and so does each one around it. Or the part leaves through them. */
static void note_in_access(Mv *v, MvLink l, bool leaves) {
    for (uint32_t a = l.access; a; a = v->accesses.items[a - 1].outer) {
        MvAccess *access = &v->accesses.items[a - 1];
        if (leaves) { *ONE_PUSH(v->in->arena, &access->taken) = l.part; continue; }
        if (access->parts.count && access->parts.items[access->parts.count - 1] == l.part) continue;
        *ONE_PUSH(v->in->arena, &access->parts) = l.part;
    }
}

static bool touch(Mv *v, MvLink l, MvKind kind, IrInst *inst, uint32_t order) {
    MvMem *mem = &v->mems.items[l.mem];
    event(v, l, kind, inst, order);
    note_in_access(v, l, kind == MV_TAKE || kind == MV_DESTROY);
    if (kind == MV_TAKE) {
        if (mem->mark->at.number != IR_MOVE_ALL)
            return MV_REFUSE(v, inst, ONE_WHY_SOURCE, "a value is moved out of memory that has to keep it");
        mem->moves = true;
    }
    bool alone = kind == MV_TAKE || kind == MV_INIT || kind == MV_DESTROY || kind == MV_FILL;
    return !alone || split_above(v, mem, l.part, inst, kind == MV_TAKE);
}

/* The value that is stored has lost its deinit: a deinit works on its own self, and may take it apart. */
static bool is_dropped(const IrInst *i) { return i->op == IR_STORE_OP && i->operands[0]->def && i->operands[0]->def->op == IR_DROP_DEINIT_OP; }

/* An indirect result is there only behind the call, on the way without an error. */
static bool filled_by_try(Mv *v, MvLink l, IrInst *call) {
    IrBlock *to = call->at.succs[0].block;
    if (to->preds.count != 1) return MV_REFUSE(v, call, ONE_WHY_UNSUPPORTED, "a call that can throw writes to followed memory");
    MvEvent *e = event(v, l, MV_FILL, call, 0);
    e->block = to;
    e->place = v->place[to->id];
    return split_above(v, &v->mems.items[l.mem], l.part, call, false);
}

/* Without its deinit a part goes field by field on paths where drop_deinit ran. */
static bool drop_own_deinit(Mv *v, MvLink l, const IrInst *at) {
    MvMem *mem = &v->mems.items[l.mem];
    if (!make_children(v, mem, l.part)) return false;
    mem->parts.items[l.part].can_bare = mem->opened = true;
    return split_above(v, mem, l.part, at, false);
}

static void follow(Mv *v, const IrValue *value, MvLink l, MvWay way) {
    l.way = way;
    v->links[value->id] = l;
}

static void lend(Mv *v, const IrValue *to, MvLink l) {
    *ONE_PUSH(v->in->arena, &v->loans) = (MvLoan){l, v->loan_of[to->id]};
    v->loan_of[to->id] = v->loans.count;
}

/* `i` may end what `x` is, and with it the loans of `x`. */
static bool end_loans(Mv *v, const IrValue *x, IrInst *i, uint32_t order) {
    if (i->op != IR_END_BORROW_OP && i->op != IR_END_APPLY_OP && i->op != IR_ABORT_APPLY_OP && i->op != IR_DEALLOC_STACK_OP) return true;
    for (uint32_t n = v->loan_of[x->id]; n; n = v->loans.items[n - 1].next)
        if (!touch(v, v->loans.items[n - 1].link, MV_HOLD, i, order)) return false;
    return true;
}

static void follow_access(Mv *v, const IrInst *begin, MvLink l) {
    *ONE_PUSH(v->in->arena, &v->accesses) = (MvAccess){.outer = l.access};
    l.access = v->accesses.count;
    follow(v, begin->results[0], l, l.way);
}

static bool end_access(Mv *v, MvLink l, IrInst *i, uint32_t order) {
    *ONE_PUSH(v->in->arena, &v->ends) = (MvEnd){l, i, order};
    return true;
}

static bool call_operand(Mv *v, MvLink l, IrInst *i, uint32_t operand, uint32_t order) {
    const IrSig *sig = ir_call_sig(v->in->cx, i, v->in->f->generics);
    const IrSlotTy *slot = sig && operand ? ir_arg_slot(sig, operand - 1) : NULL;
    if (!slot) return MV_REFUSE(v, i, ONE_WHY_BUG, "a call does not match its signature");
    if (i->op == IR_BEGIN_APPLY_OP && slot->conv != IR_INDIRECT_IN) {
        for (uint32_t r = 0; r < i->result_count; r++) follow(v, i->results[r], l, MV_LOAN);
        lend(v, i->results[i->result_count - 1], l);               /* the token */
    }
    if (slot->conv == IR_INDIRECT_OUT || sig->error == slot) {
        if (sig->error == slot) return MV_REFUSE(v, i, ONE_WHY_UNSUPPORTED, "an error is written to followed memory");
        return i->op == IR_TRY_APPLY_OP ? filled_by_try(v, l, i) : touch(v, l, MV_INIT, i, order);
    }
    return touch(v, l, slot->conv == IR_INDIRECT_IN ? MV_TAKE : MV_READ, i, order);
}

static bool captured(Mv *v, MvLink l, IrInst *i, uint32_t operand, uint32_t order) {
    const IrSlotTy *slot = ir_capture_operand(v->in->cx, i, operand, v->in->f->generics);
    if (!slot) return MV_REFUSE(v, i, ONE_WHY_BUG, "a closure does not match its signature");
    if (ir_takes_capture(i, slot)) return touch(v, l, MV_TAKE, i, order);
    if (!touch(v, l, MV_READ, i, order)) return false;
    MvMem *mem = &v->mems.items[l.mem];
    mem->events.items[mem->events.count - 1].is_closure = true;
    if (i->at.flags & IR_F_ON_STACK) lend(v, i->results[0], l);
    return true;
}

static bool part_of(Mv *v, MvLink l, IrInst *i) {
    MvMem *mem = &v->mems.items[l.mem];
    if (!make_children(v, mem, l.part)) return false;
    uint32_t child = child_of(mem, l.part, i);
    if (child == UINT32_MAX) return MV_REFUSE(v, i, ONE_WHY_BUG, "an address of something that is no part of the value");
    l.part = child;
    follow(v, i->results[0], l, MV_MEMORY);
    return true;
}

/* An address made of it leads inside, and what is borrowed holds it until the borrow ends. */
static bool read_use(Mv *v, MvLink l, IrInst *i, uint32_t order) {
    for (uint32_t r = 0; r < i->result_count; r++) if (i->results[r]->is_addr) follow(v, i->results[r], l, MV_INSIDE);
    if (i->op == IR_LOAD_BORROW_OP) { follow(v, i->results[0], l, MV_LOAN); lend(v, i->results[0], l); }
    return touch(v, l, MV_READ, i, order);
}

static bool memory_use(Mv *v, MvLink l, IrInst *i, uint32_t operand, uint32_t order) {
    const uint32_t f = i->at.flags;
    switch (i->op) {
    case IR_DEBUG_VALUE_OP: case IR_DEALLOC_STACK_OP: return true;
    case IR_END_ACCESS_OP: return end_access(v, l, i, order);
    case IR_BEGIN_ACCESS_OP: follow_access(v, i, l); return true;
    case IR_DROP_DEINIT_OP:
        follow(v, i->results[0], l, MV_MEMORY);
        if (!drop_own_deinit(v, l, i)) return false;
        event(v, l, MV_DROP_DEINIT, i, order);
        return true;
    case IR_LOAD_OP: case IR_LOAD_REF_OP: return touch(v, l, f & IR_F_TAKE ? MV_TAKE : MV_READ, i, order);
    case IR_ASSIGN_OP:
        if (v->mems.items[l.mem].turn == MV_CONSTANT) v->mems.items[l.mem].turn = MV_VARIABLE;    /* the value comes later */
        return touch(v, l, MV_ASSIGN, i, order);
    case IR_STORE_OP: case IR_STORE_REF_OP: {
        const bool drops = is_dropped(i);
        if (drops && !drop_own_deinit(v, l, i)) return false;
        if (!touch(v, l, f & IR_F_ASSIGN ? MV_ASSIGN : MV_INIT, i, order)) return false;
        if (drops) v->mems.items[l.mem].events.items[v->mems.items[l.mem].events.count - 1].drops_deinit = true;
        return true;
    }
    case IR_COPY_ADDR_OP:
        if (!operand) return touch(v, l, f & IR_F_TAKE ? MV_TAKE : MV_READ, i, order);
        return touch(v, l, f & IR_F_INIT ? MV_INIT : MV_ASSIGN, i, order);
    case IR_DESTROY_ADDR_OP: return touch(v, l, MV_DESTROY, i, order);
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP: return part_of(v, l, i);
    case IR_INIT_ENUM_DATA_ADDR_OP: follow(v, i->results[0], l, MV_BUILD); return true;
    case IR_INJECT_ENUM_ADDR_OP: return touch(v, l, MV_INIT, i, order);
    case IR_TAKE_ENUM_DATA_ADDR_OP: return touch(v, l, MV_TAKE, i, order);       /* the payload is on its own from here on */
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: return call_operand(v, l, i, operand, order);
    case IR_PARTIAL_APPLY_OP: return captured(v, l, i, operand, order);
    case IR_INIT_EXISTENTIAL_ADDR_OP: case IR_DEINIT_EXISTENTIAL_ADDR_OP: case IR_UNCONDITIONAL_CAST_OP:
    case IR_CHECKED_CAST_ADDR_BR_OP: case IR_GET_CONTINUATION_OP: case IR_ASSIGN_OR_INIT_OP:
        return MV_REFUSE(v, i, ONE_WHY_UNSUPPORTED, "an operation on memory out of which something is moved");
    default: return read_use(v, l, i, order);
    }
}

/* The payload of an enum, an element of an array: it can be looked at and replaced, but not moved. */
static bool inside_use(Mv *v, MvLink l, IrInst *i, uint32_t operand, uint32_t order) {
    if (i->op == IR_END_ACCESS_OP) return end_access(v, l, i, order);
    if (i->op == IR_BEGIN_ACCESS_OP) { follow_access(v, i, l); return true; }
    if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)) return captured(v, l, i, operand, order);
    if (ir_fills_or_empties(v->in->cx, i, operand, v->in->f->generics))
        return MV_REFUSE(v, i, ONE_WHY_UNSUPPORTED, "a part of a value that is no stored property is moved by itself");
    return read_use(v, l, i, order);
}

static bool one_use_of(Mv *v, MvLink l, IrInst *i, uint32_t operand, uint32_t order) {
    switch (l.way) {
    case MV_NO_WAY: return true;
    case MV_MEMORY: return memory_use(v, l, i, operand, order);
    case MV_INSIDE: return inside_use(v, l, i, operand, order);
    case MV_BUILD:
        for (uint32_t r = 0; r < i->result_count; r++) if (i->results[r]->is_addr) follow(v, i->results[r], l, MV_BUILD);
        return true;
    case MV_LOAN: return true;                                    /* see end_loans */
    }
    return true;
}

static bool is_own_memory(const IrValue *x) {
    while (x->def && (x->def->op == IR_MARK_UNINIT_OP || x->def->op == IR_PROJECT_BOX_OP || x->def->op == IR_BEGIN_BORROW_OP)) x = x->def->operands[0];
    return x->def && (x->def->op == IR_ALLOC_STACK_OP || x->def->op == IR_ALLOC_BOX_OP);
}

/* A parameter that the caller gives away: it may be left empty. */
static bool is_given(const Mv *v, const IrValue *x) {
    const IrBlock *entry = v->in->f->blocks.items[0];
    const IrSig *sig = v->in->f->sig;
    const bool from_pack = x->def && x->def->op == IR_PACK_ELEMENT_GET_OP && x->def->operand_count;
    if (from_pack) x = x->def->operands[0];
    for (uint32_t p = 0, first = ir_sig_first_param(sig); !x->def && p < sig->param_count; p++)
        if (first + p < entry->params.count && entry->params.items[first + p] == x)
            return from_pack ? sig->params[p].conv == IR_PACK_OWNED : sig->params[p].conv == IR_INDIRECT_IN;
    return false;
}

/* A non-escaping closure capture passed by address (@inout_aliasable). */
static bool is_aliasable(const Mv *v, const IrValue *x) {
    const IrBlock *entry = v->in->f->blocks.items[0];
    const IrSig *sig = v->in->f->sig;
    for (uint32_t p = 0, first = ir_sig_first_param(sig); !x->def && p < sig->param_count; p++)
        if (first + p < entry->params.count && entry->params.items[first + p] == x)
            return sig->params[p].conv == IR_INDIRECT_ALIASABLE;
    return false;
}

static bool is_param(const IrValue *memory) {
    return !memory->def || (memory->def->op == IR_ALLOC_STACK_OP && memory->def->at.decl && memory->def->at.decl->kind == DCL_PARAM);
}

static bool is_constant(const IrValue *memory) {
    return memory->def && memory->def->op == IR_ALLOC_STACK_OP && memory->def->at.decl && (memory->def->at.decl->flags & DCL_F_LET);
}

static bool add_mark(Mv *v, IrInst *mark, uint32_t order) {
    const TlClass is = tl_class(v->in->cx, mark->results[0]->ty, v->in->f->generics);
    if (!is.known) return MV_REFUSE(v, mark, ONE_WHY_UNKNOWN, "it is not known how a type is held");
    const IrValue *memory = mark->operands[0];
    if (memory->def && memory->def->op == IR_MARK_UNINIT_OP && memory->uses > 1)    /* what happened beside this mark? */
        return MV_REFUSE(v, mark, ONE_WHY_UNSUPPORTED, "a noncopyable value in memory");
    MvLink l = {MV_MEMORY, v->mems.count, 0, 0};
    MvMem *mem = ONE_PUSH(v->in->arena, &v->mems);
    *mem = (MvMem){.mark = mark, .starts_set = !is_own_memory(mark->operands[0]), .copyable = is.copyable,
                   .is_param = is_param(memory), .is_aliasable = is_aliasable(v, mark->operands[0])};
    mem->turn = !is.copyable ? MV_NONCOPYABLE : mem->is_param ? MV_PARAMETER : !is.address_only && is_constant(memory) ? MV_CONSTANT : MV_VARIABLE;
    mem->is_lent = mem->starts_set && !is_given(v, mark->operands[0]);
    *ONE_PUSH(v->in->arena, &mem->parts) = (MvPart){.ty = mark->results[0]->ty};
    if (mem->is_lent && mark->at.number == IR_MOVE_ALL) *ONE_PUSH(v->in->arena, &v->lent) = l.mem;
    event(v, l, MV_START, mark, order);
    follow(v, mark->results[0], l, MV_MEMORY);
    return true;
}

static void hold_accesses(Mv *v) {
    for (uint32_t n = 0; n < v->ends.count; n++) {
        const MvEnd *end = &v->ends.items[n];
        const MvAccess *access = &v->accesses.items[end->link.access - 1];
        for (uint32_t k = 0; k < access->parts.count; k++) {
            MvLink l = end->link;
            l.part = access->parts.items[k];
            event(v, l, MV_HOLD, end->inst, end->order)->access = l.access;
        }
    }
}

static bool walk(Mv *v) {
    uint32_t order = 0;
    for (uint32_t b = 0; b < v->order_count; b++)
        for (IrInst *i = v->order[b]->first; i; i = i->next) {
            order++;
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *x = i->operands[k];
                if (v->links[x->id].way && !one_use_of(v, v->links[x->id], i, k, order)) return false;
                if (v->loan_of[x->id] && !end_loans(v, x, i, order)) return false;
            }
            if (i->op == IR_CHECK_NONCOPYABLE_OP && i->operands[0]->is_addr && !add_mark(v, i, order)) return false;
            if (i->op != IR_RETURN_OP && i->op != IR_THROW_OP && i->op != IR_UNWIND_OP) continue;
            for (uint32_t n = 0; n < v->lent.count; n++) event(v, (MvLink){.way = MV_MEMORY, .mem = v->lent.items[n]}, MV_LEAVE, i, order);
        }
    hold_accesses(v);
    return true;
}

/* ---- One piece of memory ---- */

typedef struct MvFlow {
    Mv *v;
    MvMem *mem;
    uint32_t elements;
    bool *trivial;               /* that of `mem` */
    MvBlocks blocks;             /* in the order of the walk; the first one has the mark */
    uint32_t exits[MV_EXITS];    /* of a parameter: how many ends of its scope lead there */
    bool *gone_at[MV_EXITS];     /* by element: gone at one of them */
    uint32_t bare_count;         /* parts that a drop_deinit touches */
    uint32_t *bare_parts;        /* by bare slot: index in mem->parts */
    bool *cond_bare;             /* by bare slot: not bare on every path reaching every destroy/take/assign/leave */
} MvFlow;

static int by_place(const void *a, const void *b) {
    const MvEvent *x = a, *y = b;
    if (x->place != y->place) return x->place < y->place ? -1 : 1;
    if (x->order != y->order) return x->order < y->order ? -1 : 1;
    return x->kind != y->kind ? (int)x->kind - (int)y->kind : x->part < y->part ? -1 : x->part > y->part;
}

static int by_number(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static MvBlock *region_block(const MvFlow *w, const IrBlock *b) {
    uint32_t place = w->v->place[b->id], n = place ? w->v->slot[place - 1] : 0;
    return n ? &w->blocks.items[n - 1] : NULL;
}

/* Room for `size` bytes, all of them 0. */
static uint8_t *clear_facts(Mv *v, size_t size) {
    if (size > v->fact_room) {
        v->fact_room = size * 2;
        v->facts = ONE_NEW_N(v->in->arena, uint8_t, v->fact_room);
    }
    return memset(v->facts, 0, size);
}

static bool sets(MvKind k) { return k == MV_FILL || k == MV_INIT || k == MV_ASSIGN; }
static bool uses(MvKind k) { return k == MV_HOLD || k == MV_READ || k == MV_TAKE || k == MV_LEAVE; }

static bool is_inside_part(const MvMem *mem, uint32_t part, uint32_t ancestor) {
    for (;;) {
        if (part == ancestor) return true;
        if (!part) return false;
        part = mem->parts.items[part].up;
    }
}

static bool is_cond_bare(const MvFlow *w, uint32_t part) {
    for (uint32_t s = 0; s < w->bare_count; s++)
        if (w->cond_bare[s] && w->bare_parts[s] == part) return true;
    return false;
}

static bool any_cond_bare(const MvFlow *w) {
    for (uint32_t s = 0; s < w->bare_count; s++) if (w->cond_bare[s]) return true;
    return false;
}

static void bare_effect(const MvFlow *w, const MvEvent *e, uint8_t *bare) {
    if (!w->bare_count) return;
    if (e->kind == MV_START) {
        memset(bare, IN_UNSET, w->bare_count);
    } else if (e->kind == MV_DROP_DEINIT || (sets(e->kind) && e->drops_deinit)) {
        for (uint32_t s = 0; s < w->bare_count; s++) {
            if (w->bare_parts[s] == e->part) bare[s] = IN_SET;
            else if (sets(e->kind) && is_inside_part(w->mem, w->bare_parts[s], e->part)) bare[s] = IN_UNSET;
        }
    } else if (sets(e->kind)) {
        for (uint32_t s = 0; s < w->bare_count; s++)
            if (is_inside_part(w->mem, w->bare_parts[s], e->part)) bare[s] = IN_UNSET;
    }
}

static void collect_bare_parts(MvFlow *w) {
    MvMem *mem = w->mem;
    if (!mem->opened) return;
    for (uint32_t n = 0; n < mem->parts.count; n++) if (mem->parts.items[n].can_bare) w->bare_count++;
    if (!w->bare_count) return;
    w->bare_parts = ONE_NEW_N(w->v->in->arena, uint32_t, w->bare_count);
    w->cond_bare = ONE_NEW_N(w->v->in->arena, bool, w->bare_count);
    uint32_t k = 0;
    for (uint32_t n = 0; n < mem->parts.count; n++) if (mem->parts.items[n].can_bare) w->bare_parts[k++] = n;
}

static void find_region_blocks(MvFlow *w) {
    Mv *v = w->v;
    const MvMem *mem = w->mem;
    v->places.count = 0;
    w->blocks = v->blocks;
    w->blocks.count = 0;
    const uint32_t top = mem->events.items[0].place;
    for (uint32_t e = 0; e < mem->events.count; e++) {
        uint32_t p = mem->events.items[e].place;
        if (v->slot[p - 1]) continue;
        v->slot[p - 1] = 1;
        *ONE_PUSH(v->in->arena, &v->places) = p;
    }
    for (uint32_t n = 0; n < v->places.count; n++) {
        if (v->places.items[n] == top) continue;
        const IrBlock *b = v->order[v->places.items[n] - 1];
        for (uint32_t k = 0; k < b->preds.count; k++) {
            uint32_t p = v->place[b->preds.items[k]->id];
            if (!p || v->slot[p - 1]) continue;
            v->slot[p - 1] = 1;
            *ONE_PUSH(v->in->arena, &v->places) = p;
        }
    }
    qsort(v->places.items, v->places.count, sizeof *v->places.items, by_number);
}

static void solve_bare_flow(MvFlow *w, uint8_t *bare_in, uint8_t *bare_out, uint32_t count) {
    Mv *v = w->v;
    const MvMem *mem = w->mem;
    uint32_t *first = ONE_NEW_N(v->in->arena, uint32_t, count);
    uint32_t *ecount = ONE_NEW_N(v->in->arena, uint32_t, count);
    uint32_t e = 0;
    for (uint32_t n = 0; n < count; n++) {
        first[n] = e;
        while (e < mem->events.count && mem->events.items[e].place == v->places.items[n]) e++;
        ecount[n] = e - first[n];
        v->slot[v->places.items[n] - 1] = n + 1;
    }
    bool news = true;
    while (news) {
        news = false;
        for (uint32_t n = 0; n < count; n++) {
            uint8_t *bin = bare_in + (size_t)n * w->bare_count;
            uint8_t *bout = bare_out + (size_t)n * w->bare_count;
            memcpy(bout, bin, w->bare_count);
            for (uint32_t i = first[n]; i < first[n] + ecount[n]; i++) bare_effect(w, &mem->events.items[i], bout);
            const IrBlock *blk = v->order[v->places.items[n] - 1];
            for (uint32_t s = 0; s < blk->last->at.succ_count; s++) {
                uint32_t place = v->place[blk->last->at.succs[s].block->id];
                uint32_t to = place ? v->slot[place - 1] : 0;
                if (!to || to == 1) continue;
                uint8_t *tin = bare_in + (size_t)(to - 1) * w->bare_count;
                for (uint32_t k = 0; k < w->bare_count; k++) {
                    uint8_t both = tin[k] | bout[k];
                    news |= both != tin[k] && (to - 1) <= n;
                    tin[k] = both;
                }
            }
        }
    }
    for (uint32_t n = 0; n < count; n++) v->slot[v->places.items[n] - 1] = 0;
}

/* Determine which can_bare parts are bare on every path (so they can split unconditionally)
 * versus only on some paths (so we keep them whole unless split by another event). */
static void classify_bare(MvFlow *w) {
    MvMem *mem = w->mem;
    collect_bare_parts(w);
    if (!w->bare_count) return;
    find_region_blocks(w);
    uint32_t count = w->v->places.count;
    uint8_t *bare_in = ONE_NEW_N(w->v->in->arena, uint8_t, (size_t)count * w->bare_count);
    uint8_t *bare_out = ONE_NEW_N(w->v->in->arena, uint8_t, (size_t)count * w->bare_count);
    solve_bare_flow(w, bare_in, bare_out, count);
    uint8_t *state = ONE_NEW_N(w->v->in->arena, uint8_t, w->bare_count);
    uint32_t e = 0;
    for (uint32_t n = 0; n < count; n++) {
        memcpy(state, bare_in + (size_t)n * w->bare_count, w->bare_count);
        while (e < mem->events.count && mem->events.items[e].place == w->v->places.items[n]) {
            const MvEvent *ev = &mem->events.items[e++];
            if (ev->kind == MV_DESTROY || ev->kind == MV_TAKE || ev->kind == MV_ASSIGN || ev->kind == MV_LEAVE) {
                for (uint32_t s = 0; s < w->bare_count; s++) {
                    uint32_t bp = w->bare_parts[s];
                    if ((is_inside_part(mem, ev->part, bp) || is_inside_part(mem, bp, ev->part)) && state[s] != IN_SET)
                        w->cond_bare[s] = true;
                }
            }
            bare_effect(w, ev, state);
        }
    }
    for (uint32_t s = 0; s < w->bare_count; s++) {
        if (w->cond_bare[s]) continue;
        MvPart *p = &mem->parts.items[w->bare_parts[s]];
        p->bare = p->split = true;
    }
}

/* All blocks between the mark and the last use. */
static void find_region(MvFlow *w) {
    Mv *v = w->v;
    const MvMem *mem = w->mem;
    find_region_blocks(w);
    uint8_t *facts = clear_facts(v, (size_t)v->places.count * ((size_t)w->elements * 4 + (size_t)w->bare_count * 2));
    uint32_t e = 0;
    for (uint32_t n = 0; n < v->places.count; n++) {
        MvBlock *b = ONE_PUSH(v->in->arena, &w->blocks);
        *b = (MvBlock){.block = v->order[v->places.items[n] - 1], .first = e};
        while (e < mem->events.count && mem->events.items[e].place == v->places.items[n]) e++;
        b->count = e - b->first;
        b->in = facts;
        b->out = b->in + w->elements;
        b->gone = (bool *)(b->out + w->elements);
        b->live = b->gone + w->elements;
        b->bare_in = (uint8_t *)(b->live + w->elements);
        b->bare_out = b->bare_in + w->bare_count;
        facts += (size_t)w->elements * 4 + (size_t)w->bare_count * 2;
        v->slot[v->places.items[n] - 1] = n + 1;
    }
}

static void forget_region(const MvFlow *w) {
    w->v->blocks = w->blocks;
    for (uint32_t n = 0; n < w->blocks.count; n++) w->v->slot[w->v->place[w->blocks.items[n].block->id] - 1] = 0;
}

/* The block behind an edge if the memory is still the same there; the mark starts anew. */
static MvBlock *next_block(const MvFlow *w, const MvBlock *b, uint32_t succ) {
    MvBlock *to = region_block(w, b->block->last->at.succs[succ].block);
    return to == &w->blocks.items[0] ? NULL : to;
}

/* `whole`: the event is about that part and not only about something in it. */
static const MvPart *part_at(const MvFlow *w, const MvEvent *e, bool *whole) {
    const MvPart *p = followed(w->mem, e->part);
    *whole = p == &w->mem->parts.items[e->part];
    return p;
}

static void effect(const MvFlow *w, const MvEvent *e, uint8_t *state) {
    bool whole;
    const MvPart *p = part_at(w, e, &whole);
    uint8_t to;
    if (e->kind == MV_START) to = w->mem->starts_set ? IN_SET : IN_UNSET;
    else if (e->kind == MV_TAKE || e->kind == MV_DESTROY) to = IN_UNSET;
    else if (sets(e->kind) && whole) to = IN_SET;
    else return;
    memset(state + p->first, to, p->count);
}

static void solve_state(MvFlow *w) {
    bool news = true;
    while (news) {                                                /* once, and once more for each loop inside a loop */
        news = false;
        for (uint32_t n = 0; n < w->blocks.count; n++) {
            MvBlock *b = &w->blocks.items[n];
            memcpy(b->out, b->in, w->elements);
            if (w->bare_count) memcpy(b->bare_out, b->bare_in, w->bare_count);
            for (uint32_t e = b->first; e < b->first + b->count; e++) {
                effect(w, &w->mem->events.items[e], b->out);
                bare_effect(w, &w->mem->events.items[e], b->bare_out);
            }
            for (uint32_t s = 0; s < b->block->last->at.succ_count; s++) {
                MvBlock *to = next_block(w, b, s);
                for (uint32_t k = 0; to && k < w->elements; k++) {
                    uint8_t both = to->in[k] | b->out[k];
                    news |= both != to->in[k] && to <= b;
                    to->in[k] = both;
                }
                for (uint32_t k = 0; to && k < w->bare_count; k++) {
                    uint8_t both = to->bare_in[k] | b->bare_out[k];
                    news |= both != to->bare_in[k] && to <= b;
                    to->bare_in[k] = both;
                }
            }
        }
    }
}

/* Whether a block leaves the element behind as one that was moved out in it. */
static void moved_at_end(const MvFlow *w, const MvBlock *b, bool *moved) {
    memset(moved, 0, w->elements);
    for (uint32_t n = b->first; n < b->first + b->count; n++) {
        const MvEvent *e = &w->mem->events.items[n];
        bool whole;
        const MvPart *p = part_at(w, e, &whole);
        if (e->kind == MV_TAKE) memset(moved + p->first, 1, p->count);
        else if (e->kind == MV_DROP_DEINIT && is_cond_bare(w, e->part)) memset(moved + p->first, 1, p->count);
        else if (sets(e->kind) && whole) memset(moved + p->first, e->drops_deinit && is_cond_bare(w, e->part) ? 1 : 0, p->count);
    }
}

/* A type that can be copied is treated by what is true: once a new value is there, nothing is gone any more. */
static void solve_gone(MvFlow *w) {
    bool *moved = ONE_NEW_N(w->v->in->arena, bool, w->elements + 1), news = true;
    while (news) {
        news = false;
        for (uint32_t n = 0; n < w->blocks.count; n++) {
            MvBlock *b = &w->blocks.items[n];
            moved_at_end(w, b, moved);
            for (uint32_t k = 0; k < w->elements; k++) if (b->gone[k] && !(w->mem->copyable && b->out[k] == IN_SET)) moved[k] = true;
            for (uint32_t s = 0; s < b->block->last->at.succ_count; s++) {
                MvBlock *to = next_block(w, b, s);
                for (uint32_t k = 0; to && k < w->elements; k++) {
                    if (!moved[k] || to->gone[k]) continue;
                    to->gone[k] = true;
                    news |= to <= b;
                }
            }
        }
    }
}

/* An old value lives until the new one takes its place. */
static void find_replaced(const MvFlow *w) {
    uint8_t *state = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1);
    for (uint32_t n = 0; n < w->blocks.count; n++) {
        const MvBlock *b = &w->blocks.items[n];
        memcpy(state, b->in, w->elements);
        for (uint32_t k = b->first; k < b->first + b->count; k++) {
            MvEvent *e = &w->mem->events.items[k];
            if (e->kind == MV_ASSIGN) e->found = memcpy(ONE_NEW_N(w->v->in->arena, uint8_t, w->elements), state, w->elements);
            effect(w, e, state);
        }
    }
}

static void live_before(const MvFlow *w, const MvEvent *e, bool *live) {
    bool whole;
    const MvPart *p = part_at(w, e, &whole);
    if (uses(e->kind) || (e->kind == MV_ASSIGN && !whole)) memset(live + p->first, 1, p->count);
    else if (e->kind == MV_ASSIGN) for (uint32_t k = p->first; k < p->first + p->count; k++) live[k] = e->found[k] == IN_SET;
    else if (e->kind != MV_START && e->kind != MV_DROP_DEINIT && whole) memset(live + p->first, 0, p->count);
}

static void live_at_end(const MvFlow *w, const MvBlock *b, bool *live) {
    memset(live, 0, w->elements);
    for (uint32_t s = 0; s < b->block->last->at.succ_count; s++) {
        const MvBlock *to = next_block(w, b, s);
        for (uint32_t k = 0; to && k < w->elements; k++) live[k] |= to->live[k];
    }
}

static void solve_live(MvFlow *w) {
    bool *live = ONE_NEW_N(w->v->in->arena, bool, w->elements + 1), news = true;
    while (news) {
        news = false;
        for (uint32_t n = w->blocks.count; n-- > 0;) {
            MvBlock *b = &w->blocks.items[n];
            live_at_end(w, b, live);
            for (uint32_t e = b->first + b->count; e-- > b->first;) live_before(w, &w->mem->events.items[e], live);
            news |= memcmp(live, b->live, w->elements) != 0;
            memcpy(b->live, live, w->elements);
        }
    }
}

/* ---- Is the program right ---- */

static bool all_are(const uint8_t *state, const MvPart *p, uint8_t what) {
    for (uint32_t k = p->first; k < p->first + p->count; k++) if (state[k] != what) return false;
    return true;
}

/* Who lends a value finds it at the end, unless it was moved out through the same access. */
static bool still_there(const MvFlow *w, const MvEvent *e, const MvPart *p, const uint8_t *state) {
    const MvAccess *access = e->access ? &w->v->accesses.items[e->access - 1] : NULL;
    for (uint32_t k = p->first; k < p->first + p->count; k++) {
        bool there = state[k] == IN_SET;
        for (uint32_t n = 0; !there && access && n < access->taken.count; n++) {
            const MvPart *gone = followed(w->mem, access->taken.items[n]);
            there = gone->first <= k && k < gone->first + gone->count;
        }
        if (!there) return false;
    }
    return true;
}

static bool bare_is_either(const MvFlow *w, const uint8_t *bare, uint32_t part) {
    if (!bare || !w->bare_count) return false;
    for (uint32_t s = 0; s < w->bare_count; s++)
        if (is_inside_part(w->mem, part, w->bare_parts[s]) && bare[s] == IN_EITHER) return true;
    return false;
}

static bool check(const MvFlow *w, const MvBlock *b, const MvEvent *e, const uint8_t *state, const uint8_t *bare) {
    bool whole;
    const MvPart *p = part_at(w, e, &whole);
    switch (e->kind) {
    case MV_START: case MV_DROP_DEINIT: return true;
    case MV_HOLD:
        if (bare_is_either(w, bare, e->part))
            return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value is used that was discarded on some paths");
        return still_there(w, e, p, state) || MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value is moved away while a call or a closure still uses it");
    case MV_READ: case MV_TAKE:
        if (!all_are(state, p, IN_SET))
            return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value is used that was moved away or never set");
        if (bare_is_either(w, bare, e->part))
            return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value is used that was discarded on some paths");
        if (e->kind == MV_TAKE && w->bare_count) {
            for (uint32_t n = e->part; n;) {
                n = w->mem->parts.items[n].up;
                bool deinit = false;
                if (!has_deinit(w->v, w->mem->parts.items[n].ty, &deinit))
                    return MV_REFUSE(w->v, e->inst, ONE_WHY_UNKNOWN, "it is not known whether a type has a deinit");
                if (!deinit) continue;
                bool is_bare = w->mem->parts.items[n].bare;
                for (uint32_t s = 0; !is_bare && s < w->bare_count; s++)
                    if (w->bare_parts[s] == n && bare[s] == IN_SET) is_bare = true;
                if (!is_bare) return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a part is moved out of a value that has a deinit");
            }
        }
        return true;
    case MV_LEAVE:
        return all_are(state, p, IN_SET) || MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value of the caller was moved away and not replaced");
    case MV_ASSIGN:
        if (!all_are(state, p, IN_SET) && (!whole || e->part))
            return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a part of a value is set again after it was moved away");
        if (bare_is_either(w, bare, e->part))
            return MV_REFUSE(w->v, e->inst, ONE_WHY_SOURCE, "a value is replaced that was discarded on some paths");
        break;
    case MV_FILL: case MV_INIT:
        for (uint32_t k = p->first; k < p->first + p->count; k++)
            if (!w->trivial[k] && state[k] == IN_SET) return MV_REFUSE(w->v, e->inst, ONE_WHY_BUG, "memory is filled that still holds something");
        break;
    case MV_DESTROY: break;
    }
    for (uint32_t k = p->first; k < p->first + p->count; k++)
        if (state[k] == IN_EITHER && !w->trivial[k] && !b->gone[k])
            return MV_REFUSE(w->v, e->inst, ONE_WHY_UNSUPPORTED, "a value is moved away that is set on some paths only");
    return true;
}

/* ---- Where to destroy ---- */

/* The way out of a branch that begins with `inst`, one more; 0: something is in front of it. */
static uint32_t way_before(const Mv *v, const IrInst *inst) {
    const IrBlock *b = inst->block;
    return inst->prev ? 0 : v->way_in[b->id];
}

/* The branch, if the place is the start of a way out of it. That is so only for the first one who destroys something there. */
static const IrBlock *branch_of(Mv *v, const MvEdit *e) {
    uint32_t way = 0;
    if (e->inst) way = e->before ? way_before(v, e->inst) : 0;
    else if (e->from) way = e->from->last->at.succ_count > 1 ? v->branches[e->from->id].first_way + e->succ : way_before(v, e->from->last);
    if (!way || v->begun[way]) return NULL;
    v->begun[way] = true;
    return v->branch[way];
}

static bool *bare_flags(MvFlow *w, const uint8_t *bare, uint32_t root, bool *any_bare) {
    bool *flags = NULL;
    if (any_bare) *any_bare = w->mem->parts.items[root].bare;
    if (!bare || !w->bare_count) return NULL;
    for (uint32_t s = 0; s < w->bare_count; s++) {
        uint32_t bp = w->bare_parts[s];
        if (!is_inside_part(w->mem, bp, root)) continue;
        if (bare[s] != IN_SET) continue;
        if (any_bare) *any_bare = true;
        if (!flags) flags = ONE_NEW_N(w->v->in->arena, bool, w->mem->parts.count);
        flags[bp] = true;
    }
    return flags;
}

static void add_edit_bare(MvFlow *w, MvEdit edit, const uint8_t *drop, bool *bare) {
    uint8_t *mine = NULL;
    for (uint32_t k = 0; drop && k < w->elements; k++) {
        if (!drop[k] || w->trivial[k]) continue;
        if (!mine) mine = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements);
        mine[k] = MV_DROP;
    }
    if (!mine && !edit.removed) return;
    if (mine) edit.branch = branch_of(w->v, &edit);
    edit.mem = w->mem;
    edit.drop = mine;
    edit.bare = bare;
    *ONE_PUSH(w->v->in->arena, &w->v->edits) = edit;
}

static void add_edit(MvFlow *w, MvEdit edit, const uint8_t *drop) {
    add_edit_bare(w, edit, drop, NULL);
}

/* Behind a move, a value whose type cannot be copied dies with its last use. */
static bool dies_early(const MvFlow *w, const MvBlock *b, uint32_t k) { return !w->mem->copyable && b->gone[k]; }

/* The assignment finds what is still there; without anything it is a first value. */
static void edit_assign(MvFlow *w, const MvEvent *e, const uint8_t *state, const uint8_t *bare) {
    bool whole, any = false, every = true, has_bare = false;
    const MvPart *p = part_at(w, e, &whole);
    uint8_t *drop = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1);
    for (uint32_t k = p->first; k < p->first + p->count; k++) {
        if (w->trivial[k]) continue;
        drop[k] = state[k] == IN_SET;
        any |= drop[k];
        every &= drop[k];
    }
    bool *bflags = any ? bare_flags(w, bare, e->part, &has_bare) : NULL;
    uint32_t other = e->inst->at.flags & ~(uint32_t)(IR_F_INIT | IR_F_ASSIGN | IR_F_TRIVIAL);
    uint32_t how = any && every && !has_bare ? IR_F_ASSIGN : IR_F_INIT;
    if (any && (!every || has_bare)) add_edit_bare(w, (MvEdit){.inst = e->inst, .before = true}, drop, bflags);
    if (e->inst->op == IR_COPY_ADDR_OP) { e->inst->at.flags = other | (how == IR_F_INIT ? IR_F_INIT : 0u); return; }
    if (e->inst->op == IR_ASSIGN_OP) e->inst->op = IR_STORE_OP;
    if (e->inst->op == IR_STORE_OP && in_trivial(w->v->in, e->inst->operands[0]->ty)) how = IR_F_TRIVIAL;
    e->inst->at.flags = other | how;
}

/* Stock ends the scope of a parameter in one place behind all returns. There goes what is left on all ways to it. */
static void find_exits(MvFlow *w) {
    Arena *arena = w->v->in->arena;
    if (!w->mem->is_param || w->mem->copyable || w->elements < 2) return;
    uint8_t *state = ONE_NEW_N(arena, uint8_t, w->elements);
    for (uint32_t x = MV_RETURN; x < MV_EXITS; x++) w->gone_at[x] = ONE_NEW_N(arena, bool, w->elements);
    for (uint32_t n = 0; n < w->blocks.count; n++) {
        const MvBlock *b = &w->blocks.items[n];
        memcpy(state, b->in, w->elements);
        for (uint32_t i = b->first; i < b->first + b->count; i++) {
            const MvEvent *e = &w->mem->events.items[i];
            const MvExit x = e->kind == MV_DESTROY && !e->part ? w->v->exit[b->block->id] : MV_ON;
            w->exits[x]++;
            for (uint32_t k = 0; x && k < w->elements; k++) w->gone_at[x][k] |= state[k] != IN_SET || dies_early(w, b, k);
            effect(w, e, state);
        }
    }
}

/* What the end of the scope finds. Whatever died earlier is not there any more. */
static void edit_destroy(MvFlow *w, const MvBlock *b, const MvEvent *e, const uint8_t *state, const uint8_t *bare) {
    bool whole, every = true, has_bare = false;
    const MvPart *p = part_at(w, e, &whole);
    const MvExit x = w->gone_at[MV_RETURN] && !e->part ? w->v->exit[b->block->id] : MV_ON;
    const bool shared = x && w->exits[x] > 1;
    uint8_t *drop = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1), *first = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1);
    for (uint32_t k = p->first; k < p->first + p->count; k++) {
        if (w->trivial[k]) continue;
        drop[k] = state[k] == IN_SET && !dies_early(w, b, k);
        every &= drop[k];
        if (!shared || !drop[k] || !w->gone_at[x][k]) continue;
        first[k] = 1;
        drop[k] = 0;
    }
    bool *bflags = bare_flags(w, bare, e->part, &has_bare);
    if (shared) add_edit_bare(w, (MvEdit){.inst = e->inst, .before = true}, first, bflags);
    const bool order_matters = w->elements > 1 && !w->mem->copyable && (shared || way_before(w->v, e->inst));
    if (!every || order_matters || has_bare)
        add_edit_bare(w, (MvEdit){.inst = e->inst, .before = true, .removed = true}, drop, bflags);
}

/* `after`: for each event of the block, what is still used behind it. */
static bool edit_last_uses(MvFlow *w, const MvBlock *b, const MvEvent *e, const uint8_t *state, const uint8_t *bare, const bool *after) {
    bool whole;
    const MvPart *p = part_at(w, e, &whole);
    uint8_t *drop = NULL;
    if (!uses(e->kind) && !sets(e->kind)) return true;
    for (uint32_t k = p->first; k < p->first + p->count; k++) {
        if (w->trivial[k] || !dies_early(w, b, k) || state[k] == IN_UNSET || after[k]) continue;
        if (state[k] != IN_SET) return MV_REFUSE(w->v, e->inst, ONE_WHY_BUG, "a value is used for the last time where it may be gone");
        if (!drop) drop = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1);
        drop[k] = 1;
    }
    if (!drop) return true;
    if (e->is_closure) return MV_REFUSE(w->v, e->inst, ONE_WHY_UNSUPPORTED, "a closure uses a value that is set again after a move");
    bool *bflags = bare_flags(w, bare, 0, NULL);
    if (e->kind == MV_FILL) { add_edit_bare(w, (MvEdit){.start = e->block}, drop, bflags); return true; }
    if (e->inst->next) { add_edit_bare(w, (MvEdit){.inst = e->inst}, drop, bflags); return true; }
    for (uint32_t s = 0; s < e->inst->at.succ_count; s++) add_edit_bare(w, (MvEdit){.from = b->block, .succ = s}, drop, bflags);
    return true;
}

/* A variable gets its first value on every way to a place or on none; that it was moved out since does not matter. */
static uint8_t given_behind(const MvFlow *w, const MvBlock *b, uint8_t given, const MvEvent **wrong) {
    for (uint32_t n = b->first; n < b->first + b->count; n++) {
        const MvEvent *e = &w->mem->events.items[n];
        if ((e->kind == MV_ASSIGN || e->kind == MV_DESTROY) && given == IN_EITHER && !*wrong) *wrong = e;
        if (e->kind == MV_START) given = IN_UNSET;
        if (sets(e->kind)) given = IN_SET;
    }
    return given;
}

static bool check_first_values(MvFlow *w) {
    const MvEvent *wrong = NULL;
    bool news = !w->mem->starts_set && !w->mem->copyable;
    while (news) {
        news = false;
        for (uint32_t n = 0; n < w->blocks.count; n++) {
            const MvBlock *b = &w->blocks.items[n];
            uint8_t given = given_behind(w, b, b->given, &wrong);
            for (uint32_t s = 0; s < b->block->last->at.succ_count; s++) {
                MvBlock *to = next_block(w, b, s);
                if (!to || (to->given | given) == to->given) continue;
                to->given |= given;
                news |= to <= b;
            }
        }
    }
    return !wrong || MV_REFUSE(w->v, wrong->inst, ONE_WHY_SOURCE, "a variable has a value on some paths only");
}

static bool look_at_block(MvFlow *w, const MvBlock *b) {
    if (!b->count) return true;
    Arena *arena = w->v->in->arena;
    uint8_t *state = ONE_NEW_N(arena, uint8_t, w->elements + 1);
    uint8_t *bare = w->bare_count ? ONE_NEW_N(arena, uint8_t, w->bare_count) : NULL;
    bool *after = ONE_NEW_N(arena, bool, (size_t)(b->count + 1) * w->elements);
    live_at_end(w, b, after + (size_t)b->count * w->elements);
    for (uint32_t n = b->count; n-- > 0;) {
        bool *here = after + (size_t)n * w->elements;
        memcpy(here, here + w->elements, w->elements);
        live_before(w, &w->mem->events.items[b->first + n], here);
    }
    memcpy(state, b->in, w->elements);
    if (bare) memcpy(bare, b->bare_in, w->bare_count);
    for (uint32_t n = 0; n < b->count; n++) {
        const MvEvent *e = &w->mem->events.items[b->first + n];
        bool whole;
        part_at(w, e, &whole);
        if (!check(w, b, e, state, bare)) return false;
        if (e->kind == MV_ASSIGN && whole) edit_assign(w, e, state, bare);
        if (e->kind == MV_DESTROY) edit_destroy(w, b, e, state, bare);
        effect(w, e, state);
        bare_effect(w, e, bare);
        if (!edit_last_uses(w, b, e, state, bare, after + (size_t)(n + 1) * w->elements)) return false;
    }
    return true;
}

/* Between a block where the value is there and one where it is gone, or not needed. */
static void look_at_edges(MvFlow *w, const MvBlock *b, uint8_t *drop, bool *live) {
    live_at_end(w, b, live);
    bool *bflags = w->bare_count ? bare_flags(w, b->bare_out, 0, NULL) : NULL;
    for (uint32_t s = 0; s < b->block->last->at.succ_count; s++) {
        const MvBlock *to = next_block(w, b, s);
        if (!to) continue;
        bool any = false;
        for (uint32_t k = 0; k < w->elements; k++) {
            bool ends;
            if (w->mem->copyable) ends = to->gone[k] && (to->in[k] & IN_UNSET) != 0;
            else if (!b->gone[k]) ends = to->gone[k] && !to->live[k];
            else ends = !to->live[k] && live[k];           /* else it is gone already */
            drop[k] = ends && b->out[k] == IN_SET;
            any |= drop[k];
        }
        if (any) add_edit_bare(w, (MvEdit){.from = b->block, .succ = s}, drop, bflags);
    }
}

/* What goes at the start of every way out of a branch, goes last there. */
static void find_last(MvFlow *w, uint32_t first_edit) {
    Mv *v = w->v;
    if (w->elements < 2) return;
    for (uint32_t n = first_edit; n < v->edits.count; n++) {
        const MvEdit *e = &v->edits.items[n];
        MvBranch *at = e->branch ? &v->branches[e->branch->id] : NULL;
        if (!at) continue;
        if (!at->seen++) at->everywhere = memcpy(ONE_NEW_N(v->in->arena, uint8_t, w->elements), e->drop, w->elements);
        else for (uint32_t k = 0; k < w->elements; k++) at->everywhere[k] &= e->drop[k];
    }
    for (uint32_t n = first_edit; n < v->edits.count; n++) {
        const MvEdit *e = &v->edits.items[n];
        const MvBranch *at = e->branch ? &v->branches[e->branch->id] : NULL;
        if (!at || at->seen != e->branch->last->at.succ_count) continue;
        for (uint32_t k = 0; k < w->elements; k++) if (at->everywhere[k]) e->drop[k] = MV_DROP_LAST;
    }
    for (uint32_t n = first_edit; n < v->edits.count; n++)
        if (v->edits.items[n].branch) v->branches[v->edits.items[n].branch->id].seen = 0;
}

static void element_facts(MvFlow *w) {
    MvMem *mem = w->mem;
    w->elements = number_part(mem, 0, 0);
    w->trivial = mem->trivial = ONE_NEW_N(w->v->in->arena, bool, w->elements + 1);
    for (uint32_t n = 0; n < mem->parts.count; n++) {
        const MvPart *p = &mem->parts.items[n];
        if (!p->split && followed(mem, n) == p) w->trivial[p->first] = in_trivial(w->v->in, p->ty);
    }
}

/* Only a struct without properties: nothing is left of it but the place where it goes. */
static void remove_destroys(MvFlow *w) {
    for (uint32_t n = 0; n < w->mem->events.count; n++) {
        const MvEvent *e = &w->mem->events.items[n];
        if (e->kind == MV_DESTROY) add_edit(w, (MvEdit){.inst = e->inst, .before = true, .removed = true}, ONE_NEW_N(w->v->in->arena, uint8_t, 1));
    }
}

/* Has a value from its declaration to its end, always a whole one, so that all is right as it stands. */
static bool stays_whole(const MvMem *mem) {
    if (mem->moves || mem->opened) return false;
    if (!mem->events.count || !is_own_memory(mem->mark->operands[0])) return true;
    bool set = false;
    for (uint32_t n = 0; n < mem->events.count; n++) {
        const MvEvent *e = &mem->events.items[n];
        if (e->kind == MV_ASSIGN) return false;                                  /* it may be the first value */
        set |= (e->kind == MV_INIT || e->kind == MV_FILL) && e->block == mem->mark->block;
    }
    return set;
}

/* A copyable @inout_aliasable closure capture consumed without full reinitialization on exit keeps the
 * caller's storage valid by copying on take, while still enforcing use-after-consume inside the closure. */
static bool can_copy_take(const MvEvent *e) {
    const IrInst *i = e->inst;
    return !e->part && (i->at.flags & IR_F_TAKE) &&
           (i->op == IR_LOAD_OP || i->op == IR_LOAD_REF_OP || i->op == IR_COPY_ADDR_OP);
}

static bool keep_aliasable(MvFlow *w, bool *ok) {
    MvMem *mem = w->mem;
    if (!mem->copyable || !mem->is_aliasable || !mem->moves) return false;
    uint8_t *state = ONE_NEW_N(w->v->in->arena, uint8_t, w->elements + 1);
    bool missing_at_leave = false;
    for (uint32_t n = 0; n < w->blocks.count && !missing_at_leave; n++) {
        const MvBlock *b = &w->blocks.items[n];
        memcpy(state, b->in, w->elements);
        for (uint32_t k = b->first; k < b->first + b->count; k++) {
            const MvEvent *e = &mem->events.items[k];
            bool whole;
            const MvPart *p = part_at(w, e, &whole);
            if (e->kind == MV_LEAVE && !all_are(state, p, IN_SET)) { missing_at_leave = true; break; }
            effect(w, e, state);
        }
    }
    if (!missing_at_leave) return false;
    for (uint32_t k = 0; k < mem->events.count; k++)
        if (mem->events.items[k].kind == MV_TAKE && !can_copy_take(&mem->events.items[k])) return false;
    for (uint32_t n = 0; n < w->blocks.count; n++) {
        const MvBlock *b = &w->blocks.items[n];
        memcpy(state, b->in, w->elements);
        for (uint32_t k = b->first; k < b->first + b->count; k++) {
            const MvEvent *e = &mem->events.items[k];
            if (e->kind != MV_LEAVE && !check(w, b, e, state, NULL)) { *ok = false; return true; }
            effect(w, e, state);
        }
    }
    for (uint32_t k = 0; k < mem->events.count; k++) {
        MvEvent *e = &mem->events.items[k];
        if (e->kind != MV_TAKE) continue;
        e->kind = MV_READ;
        *ONE_PUSH(w->v->in->arena, &w->v->edits) = (MvEdit){.mem = mem, .inst = e->inst, .copy_take = true};
    }
    for (uint32_t n = 0; n < w->blocks.count; n++) {
        memset(w->blocks.items[n].in, 0, w->elements);
        memset(w->blocks.items[n].out, 0, w->elements);
        memset(w->blocks.items[n].gone, 0, w->elements);
    }
    solve_state(w);
    solve_gone(w);
    return false;
}

static bool study(Mv *v, MvMem *mem) {
    MvFlow w = {.v = v, .mem = mem};
    if (stays_whole(mem)) return true;
    qsort(mem->events.items, mem->events.count, sizeof *mem->events.items, by_place);
    classify_bare(&w);
    element_facts(&w);
    if (!w.elements && !any_cond_bare(&w)) { remove_destroys(&w); return true; }
    find_region(&w);
    solve_state(&w);
    solve_gone(&w);
    bool ok = true;
    if (keep_aliasable(&w, &ok)) { forget_region(&w); return ok; }
    find_replaced(&w);
    if (!mem->copyable) solve_live(&w);
    const uint32_t first_edit = v->edits.count;
    find_exits(&w);
    ok = check_first_values(&w);
    for (uint32_t n = 0; ok && n < w.blocks.count; n++) ok = look_at_block(&w, &w.blocks.items[n]);
    uint8_t *drop = ONE_NEW_N(v->in->arena, uint8_t, w.elements);
    bool *live = ONE_NEW_N(v->in->arena, bool, w.elements);
    for (uint32_t n = 0; ok && n < w.blocks.count; n++) look_at_edges(&w, &w.blocks.items[n], drop, live);
    find_last(&w, first_edit);
    forget_region(&w);
    return ok;
}

/* ---- Changing the function ---- */

/* Destroys the children of a bare part without running its own deinit. */
static void drop_bare_children(const InPut *put, const MvMem *mem, uint32_t n, IrValue *addr, const bool *bare) {
    const MvPart *p = &mem->parts.items[n];
    for (uint32_t c = p->child; c < p->child + p->child_count; c++) {
        const MvPart *part = &mem->parts.items[c];
        if (in_trivial(put->in, part->ty)) continue;
        IrAttrs at = {.decl = part->field, .index = part->field ? 0 : part->index};
        IrValue *child = in_put1(put, part->field ? IR_STRUCT_ELEMENT_ADDR_OP : IR_TUPLE_ELEMENT_ADDR_OP, addr, &at);
        if (part->bare || (bare && bare[c])) drop_bare_children(put, mem, c, child, bare);
        else in_put1(put, IR_DESTROY_ADDR_OP, child, NULL);
    }
}

/* Destroys the elements from `from` up to `to`, in as few steps as the type allows. */
static void drop_run(const InPut *put, const MvMem *mem, uint32_t n, IrValue *addr, uint32_t from, uint32_t to, const bool *bare) {
    const MvPart *p = &mem->parts.items[n];
    if (p->first >= to || p->first + p->count <= from || in_trivial(put->in, p->ty)) return;
    const bool is_bare = p->bare || (bare && bare[n]);
    if (!p->split) {
        if (is_bare) drop_bare_children(put, mem, n, addr, bare);
        else in_put1(put, IR_DESTROY_ADDR_OP, addr, NULL);
        return;
    }
    if (!is_bare && from <= p->first && p->first + p->count <= to) { in_put1(put, IR_DESTROY_ADDR_OP, addr, NULL); return; }
    for (uint32_t c = p->child; c < p->child + p->child_count; c++) {
        const MvPart *part = &mem->parts.items[c];
        if (part->first >= to || part->first + part->count <= from || in_trivial(put->in, part->ty)) continue;
        IrAttrs at = {.decl = part->field, .index = part->field ? 0 : part->index};
        drop_run(put, mem, c, in_put1(put, part->field ? IR_STRUCT_ELEMENT_ADDR_OP : IR_TUPLE_ELEMENT_ADDR_OP, addr, &at), from, to, bare);
    }
}

/* Neighbours go together, and what lies behind a gap goes before what lies in front of it. */
static void drop_backward(const InPut *put, const MvEdit *e, MvDrop what) {
    const MvMem *mem = e->mem;
    for (uint32_t end = mem->parts.items[0].count; end > 0;) {
        if (e->drop[end - 1] != what) { end--; continue; }
        uint32_t start = end - 1;
        while (start && (e->drop[start - 1] == what || mem->trivial[start - 1])) start--;
        drop_run(put, mem, 0, mem->mark->operands[0], start, end, e->bare);
        end = start;
    }
}

static void drop_forward(const InPut *put, const MvEdit *e, MvDrop what) {
    const MvMem *mem = e->mem;
    const uint32_t count = mem->parts.items[0].count;
    for (uint32_t start = 0; start < count;) {
        if (e->drop[start] != what) { start++; continue; }
        uint32_t end = start + 1;
        while (end < count && (e->drop[end] == what || mem->trivial[end])) end++;
        drop_run(put, mem, 0, mem->mark->operands[0], start, end, e->bare);
        start = end;
    }
}

static void drop_elements(Mv *v, const MvEdit *e, IrInst *place) {
    const InPut put = {v->in, place};
    if (e->branch) drop_forward(&put, e, MV_DROP);
    else drop_backward(&put, e, MV_DROP);
    drop_backward(&put, e, MV_DROP_LAST);
}

/* A block of its own for an edge between a block with several ways out and one with several ways in. */
static IrBlock *split_edge(Mv *v, IrBlock *from, uint32_t succ) {
    In *in = v->in;
    IrBlock *to = from->last->at.succs[succ].block, *between = irb_block(&in->b);
    IrValue **args = ONE_NEW_N(in->arena, IrValue *, to->params.count + 1);
    for (uint32_t p = 0; p < to->params.count; p++) {
        const IrValue *x = to->params.items[p];
        args[p] = irb_param(&in->b, between, x->ty, x->is_addr, x->own);
    }
    in->b.loc = from->last->loc;
    irb_at(&in->b, between);
    irb_br(&in->b, to, args, to->params.count);
    from->last->at.succs[succ].block = between;
    *ONE_PUSH(in->cx->arena, &between->preds) = from;
    for (uint32_t p = 0; p < to->preds.count; p++) {
        if (to->preds.items[p] != from) continue;
        to->preds.items[p] = between;
        break;
    }
    return between;
}

static const MvMem *memory_behind(const Mv *v, const IrValue *address) {
    const MvLink *l = address->id < v->value_count ? &v->links[address->id] : NULL;
    return l && l->way ? &v->mems.items[l->mem] : NULL;
}

/* `last` uses the memory, or a value that was just moved out of a variable: then stock has cleaned up behind it. */
static bool ends_with(const Mv *v, const IrInst *last, const MvMem *mem) {
    for (uint32_t k = 0; k < last->operand_count; k++) {
        const IrInst *def = last->operands[k]->def;
        if (memory_behind(v, last->operands[k]) == mem) return true;
        const MvMem *from = def && def->op == IR_LOAD_OP && (def->at.flags & IR_F_TAKE) ? memory_behind(v, def->operands[0]) : NULL;
        if (from && from->copyable && from->turn != MV_CONSTANT) return true;
    }
    return false;
}

/* Behind everything in a block. But stock puts the end of a copyable variable in front of the last instruction, so that a
 * deinit runs before the last call of the block. */
static IrInst *end_place(Mv *v, const MvEdit *e, const IrBlock *b) {
    IrInst *last = b->last->prev;
    if (e->mem->turn == MV_NONCOPYABLE) v->closed[b->id] = true;
    if (!last || e->mem->turn != MV_VARIABLE || v->closed[b->id]) return b->last;
    v->closed[b->id] = ends_with(v, last, e->mem);
    return v->closed[b->id] ? b->last : last;
}

/* `starts`: by block id, what stood first in the block. Several things that go there keep their order that way. */
static IrInst *edit_place(Mv *v, const MvEdit *e, IrInst **starts) {
    if (e->inst) return e->before ? e->inst : e->inst->next;
    if (e->from && e->from->last->at.succ_count == 1) return end_place(v, e, e->from);
    IrBlock *to = e->start ? e->start : e->from->last->at.succs[e->succ].block;
    if (e->from && to->preds.count > 1) {
        const IrBlock *made = split_edge(v, e->from, e->succ);
        v->closed[made->id] = e->mem->turn == MV_NONCOPYABLE;
        return made->first;
    }
    if (to->id >= v->block_count) return end_place(v, e, to);     /* made for this edge just now */
    if (!starts[to->id]) starts[to->id] = to->first;
    return starts[to->id];
}

static void apply_edits(Mv *v) {
    IrInst **starts = ONE_NEW_N(v->in->arena, IrInst *, v->block_count + 1);
    v->closed = ONE_NEW_N(v->in->arena, bool, (size_t)v->block_count + v->edits.count + 1);     /* an edit makes one block at most */
    for (uint32_t n = 0; n < v->edits.count; n++) {
        const MvEdit *e = &v->edits.items[n];
        if (e->copy_take) {
            if (e->inst->op == IR_COPY_ADDR_OP) e->inst->at.flags &= ~(uint32_t)IR_F_TAKE;
            else e->inst->at.flags = (e->inst->at.flags & ~(uint32_t)IR_F_TAKE) | IR_F_COPY;
        }
        if (e->drop) drop_elements(v, e, edit_place(v, e, starts));
    }
    for (uint32_t n = 0; n < v->edits.count; n++) if (v->edits.items[n].removed) ir_remove(v->edits.items[n].inst);
}

/* The marks have said what they had to. */
static void remove_marks(Mv *v) {
    IrFunc *f = v->in->f;
    IrValue **by = ONE_NEW_N(v->in->arena, IrValue *, f->value_count + 1);
    for (uint32_t m = 0; m < v->mems.count; m++) by[v->mems.items[m].mark->results[0]->id] = v->mems.items[m].mark->operands[0];
    ir_replace_uses(f, by);
    for (uint32_t m = 0; m < v->mems.count; m++) ir_remove(v->mems.items[m].mark);
}

static bool study_all(Mv *v) {
    bool ok = true;
    for (MvTurn turn = MV_NONCOPYABLE; turn < MV_TURNS; turn++) {
        const bool backward = turn == MV_NONCOPYABLE || turn == MV_PARAMETER;
        for (uint32_t n = 0; n < v->mems.count; n++) {
            MvMem *mem = &v->mems.items[backward ? v->mems.count - 1 - n : n];
            if (mem->turn == turn) ok &= study(v, mem);
        }
    }
    return ok;
}

/* Blocks with nothing in them but the way on do not count: stock would not have made them. */
static uint32_t empty_way_to(const Mv *v, const IrBlock *b) {
    const IrBlock *from = b->preds.count == 1 ? b->preds.items[0] : NULL;
    if (!from || !v->place[from->id]) return 0;
    if (from->last->at.succ_count > 1) return v->way_in[b->id];  /* its own, as it was numbered */
    return from->first == from->last ? v->way_in[from->id] : 0;
}

static void look_at_ways(Mv *v) {
    uint32_t count = 1;
    v->branches = ONE_NEW_N(v->in->arena, MvBranch, v->block_count + 1);
    v->way_in = ONE_NEW_N(v->in->arena, uint32_t, v->block_count + 1);
    for (uint32_t b = 0; b < v->order_count; b++) {
        const IrInst *last = v->order[b]->last;
        v->branches[v->order[b]->id].first_way = count;
        for (uint32_t s = 0; s < last->at.succ_count; s++) v->way_in[last->at.succs[s].block->id] = count++;
    }
    for (uint32_t b = 0; b < v->order_count; b++) v->way_in[v->order[b]->id] = empty_way_to(v, v->order[b]);
    v->branch = ONE_NEW_N(v->in->arena, const IrBlock *, count);
    for (uint32_t b = 0; b < v->order_count; b++)
        for (uint32_t s = 0; s < v->order[b]->last->at.succ_count; s++) v->branch[v->branches[v->order[b]->id].first_way + s] = v->order[b];
    v->begun = ONE_NEW_N(v->in->arena, bool, count);
    v->exit = ONE_NEW_N(v->in->arena, uint8_t, v->block_count + 1);
    for (uint32_t b = v->order_count; b-- > 0;) {                 /* a way back into a loop ends nowhere */
        const IrInst *last = v->order[b]->last;
        v->exit[v->order[b]->id] = last->op == IR_RETURN_OP ? MV_RETURN : last->op == IR_THROW_OP ? MV_THROW :
                                   last->op == IR_BR_OP ? v->exit[last->at.succs[0].block->id] : MV_ON;
    }
}

static bool run(In *in) {
    Mv v = {.in = in, .block_count = in->f->block_count, .value_count = in->f->value_count};
    ir_preds(in->f);
    v.order = ir_order(in->f, in->arena, &v.order_count);
    v.place = ONE_NEW_N(in->arena, uint32_t, v.block_count + 1);
    v.slot = ONE_NEW_N(in->arena, uint32_t, v.order_count + 1);
    v.links = ONE_NEW_N(in->arena, MvLink, in->f->value_count + 1);
    v.loan_of = ONE_NEW_N(in->arena, uint32_t, in->f->value_count + 1);
    for (uint32_t b = 0; b < v.order_count; b++) v.place[v.order[b]->id] = b + 1;
    if (!walk(&v)) return false;
    if (v.mems.count) look_at_ways(&v);
    if (!study_all(&v)) return false;
    if (v.mems.count) { apply_edits(&v); remove_marks(&v); }
    return true;
}

/* Marks on objects stay: an object that cannot be copied is consumed at most once in any valid IR. */
bool ir_move_pass(IrModule *m, IrFunc *f) {
    Arena arena;
    const char *outer = m->cx->symbol;
    arena_init(&arena, 64u * 1024u);
    m->cx->symbol = f->symbol;
    In in = {.cx = m->cx, .m = m, .f = f, .arena = &arena, .b = {.m = m, .f = f, .loc = f->loc, .implicit = true}};
    const bool ok = run(&in);
    m->cx->symbol = outer;
    arena_free(&arena);
    return ok;
}
