/*
 * ir_pass.h: what the IR verifier and the initialization pass share. Private to ir_verify*.c, ir_init*.c, ir_flow.c.
 */
#ifndef RAPIDC_ONE_IR_PASS_H
#define RAPIDC_ONE_IR_PASS_H

#include "ir.h"
#include "tl.h"

/* ---- Pointer to number, for facts about interned things. In an arena, never shrinks. ---- */
typedef struct IrMap {
    Arena *arena;
    const void **keys;
    uint32_t *values;
    uint32_t cap, count;
} IrMap;
#define ID_MAP_NONE UINT32_MAX
uint32_t id_map_get(const IrMap *map, const void *key);     /* ID_MAP_NONE: not there */
void id_map_put(IrMap *map, const void *key, uint32_t value);

/* ---- Dominance (ir_flow.c) ---- */
struct IrDom {
    uint32_t block_count;
    uint32_t *first, *size;      /* by block id: interval in a walk over the dominator tree; size 0: not reached */
};

/* The blocks where the dominance of a block ends: there paths meet that have been through it with others that have not. */
typedef struct IrFront { IrBlock *block; uint32_t next; } IrFront;
typedef struct IrFronts {
    uint32_t *of;                /* by block id: list in `items`; 0: none */
    ONE_VEC(IrFront) items;
} IrFronts;
IrFronts ir_fronts(const IrFunc *f, const IrDom *d, Arena *arena);

/* ---- The letters of ir_ops.def ---- */
/* The letter for item `i` of `n`; 0 if the pattern has no place for it. */
char ir_letter(const char *pattern, uint32_t i, uint32_t n);
bool ir_letters_fit(const char *pattern, uint32_t n);

/* The type of stored property or payload `d` as the memory holds it: a weak or unowned one as TY_REF. Not lowered. */
const Ty *ir_held_type(OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in);

/* ---- What is added to the running task (ir_nest.c) ---- */
int ir_adds_to_task(const IrInst *i);       /* 1: takes memory of the task until it is removed, -1: removes the last one */
void ir_nest(IrFunc *f);                    /* no memory from before ends while something added later is still there */

/* ---- Calls ---- */
static inline bool ir_is_apply(const IrInst *i) {
    return i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP;
}
/* The signature of the callee with the substitutions of the call; for a variadic C function the one that has the extra
 * arguments of this call. NULL if operand 0 is no function or it does not fit. */
const IrSig *ir_call_sig(OneCx *cx, const IrInst *i, const GenSig *in);
/* The slot that argument `n` (operand n + 1) fills; NULL if there is none. */
const IrSlotTy *ir_arg_slot(const IrSig *sig, uint32_t n);
/* The parameter of the function that capture `n` of `count` of a partial_apply fills. */
const IrSlotTy *ir_capture_slot(const IrSig *sig, uint32_t n, uint32_t count);
/* Position of the first capture among the operands. */
static inline uint32_t ir_first_capture(const IrInst *i) { return i->at.flags & IR_F_ISOLATED_ANY ? 2u : 1u; }
/* The parameter filled by operand n of a partial_apply, or NULL for a non-capture. */
const IrSlotTy *ir_capture_operand(OneCx *cx, const IrInst *i, uint32_t n, const GenSig *in);
/* Even a guaranteed parameter is kept by value in an escaping closure. */
static inline bool ir_takes_capture(const IrInst *i, const IrSlotTy *slot) {
    return !(i->at.flags & IR_F_ON_STACK) && slot && (slot->conv == IR_INDIRECT_IN || slot->conv == IR_INDIRECT_IN_GUARANTEED);
}
/* Does this use initialize or consume the memory of address operand n? */
bool ir_fills_or_empties(OneCx *cx, const IrInst *i, uint32_t n, const GenSig *in);

/* ---- Verifier (ir_verify.c, ir_verify_ops.c) ---- */

typedef struct VfType {
    TlClass is;
    const Ty *type;
    uint32_t first_open, open_count;     /* in Vf.opens: the opened and pack element types in it */
} VfType;

typedef struct VfOpener {
    const IrInst *inst;
    uint32_t order;
} VfOpener;

typedef struct Vf {
    OneCx *cx;
    IrFunc *f;
    Arena *arena;                /* freed when the function is done */
    IrValue **values;            /* by id */
    uint32_t *order;             /* by value id: number of the instruction that makes it, 0 for block parameters */
    IrDom *dom;
    bool *reached;               /* by block id */
    IrMap type_ids;
    ONE_VEC(VfType) types;
    ONE_VEC(uint32_t) opens;
    IrMap opener_ids;            /* opened id + 1 -> index in openers: the ids are those of the whole file */
    ONE_VEC(VfOpener) openers;
    const IrInst *at;            /* what is being checked, for messages */
    const IrBlock *at_block;
    uint32_t at_order;
} Vf;

/* Report and return false. `vf_unknown` is for a fact that another part could not give. */
bool vf_bad(Vf *v, const char *place, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool vf_unknown(Vf *v, const char *place, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#define VF_BAD(v, ...) vf_bad((v), ONE_HERE, __VA_ARGS__)
#define VF_UNKNOWN(v, ...) vf_unknown((v), ONE_HERE, __VA_ARGS__)

/* Facts about a type; NULL after a refusal. */
const VfType *vf_type(Vf *v, const Ty *t);
/* Whether `actual` is a lowered form of `formal`. */
bool vf_fits(Vf *v, const Ty *formal, const Ty *actual);
/* Table, attributes, types, ownership of the results. */
bool vf_op(Vf *v, const IrInst *i);
/* Parameters of the successors against what the terminator gives them. */
bool vf_edges(Vf *v, const IrInst *i);
/* How many parameters of successor `s` the terminator fills itself; the forwarded arguments follow. False: not known. */
bool vf_implicit_params(Vf *v, const IrInst *i, uint32_t s, uint32_t *count);

typedef enum VfRole {
    VF_LOOK = 0,
    VF_CONSUME,      /* an owned operand ends here */
    VF_END,          /* ends a borrow, an access, a stack slot or a token */
} VfRole;
VfRole vf_role(Vf *v, const IrInst *i, uint32_t operand, const IrSig *call);

bool vf_flow(Vf *v);             /* ir_verify_flow.c: ownership, borrows, stack order on every path */


/* ---- Initialization pass (ir_init.c, ir_init_self.c) ---- */

/* What is known about a piece of memory at a point: it may be unset, it may be set, or either. 0: not reached. */
enum { IN_UNSET = 1, IN_SET = 2, IN_EITHER = 3 };
#define IN_NONE UINT32_MAX

/* Memory is followed in elements: tuples element by element, `self` of a struct or class field by field. An InNode is
 * a type in that tree and covers the elements first .. first + count - 1. */
typedef struct InNode {
    const Ty *ty;                /* lowered */
    const Dcl *field;            /* property that this is, or NULL */
    uint32_t first, count;
    uint32_t child, child_count; /* neighbours in InMem.nodes; none: one element */
    bool is_tuple, let;
} InNode;

typedef enum InKind {            /* order: what happens first if one instruction does several */
    IN_START = 0,        /* mark_uninit: everything is unset */
    IN_READ,             /* must be set */
    IN_LENT,             /* inout: must be set, and counts as set afterwards, so that one error is enough */
    IN_WHOLE,            /* use of all of self: must be complete */
    IN_ISOLATION,        /* asks where the init of an actor runs: on self once that is complete, before that nowhere */
    IN_GONE,             /* dealloc_stack: must hold nothing */
    IN_SELF_CALL,        /* self.init or super.init */
    IN_TAKE,             /* must be set, is unset afterwards */
    IN_TAKE_SELF,        /* the variable of a class self is emptied, for a call that gives it back */
    IN_DESTROY,          /* whatever is set goes away */
    IN_DESTROY_BOX,
    IN_DESTROY_SELF,     /* class */
    IN_ACCESSOR,         /* assign_or_init */
    IN_INIT,             /* must be unset, is set afterwards */
    IN_ASSIGN,           /* set afterwards; what was there before is replaced */
    IN_FIRST_SELF,       /* the variable of a class self gets the bare object */
    IN_GIVEN_SELF,       /* ... gets it back from self.init or super.init */
} InKind;

typedef struct InEvent {
    uint32_t order;              /* of the instruction in the function */
    InKind kind;
    bool on_edge;                /* takes effect only on the way to successor 0 */
    bool completes;              /* self is complete from here on */
    bool aside;                  /* written in a `defer`: stock does not count it as setting anything */
    uint32_t node;
    IrInst *inst;
    IrValue *value;              /* the operand that leads to the memory */
    const uint8_t *before;       /* state of the elements of `node` (class: of all); NULL if nobody needs it */
    const DclStorage *storage;   /* ACCESSOR */
} InEvent;

typedef struct InMem {
    IrInst *mark;
    IrUninit kind;
    bool is_class, self_is_object, wants_hop;
    ONE_VEC(InNode) nodes;       /* 0: everything; for a class its fields */
    IrMap fields;                /* Dcl -> node */
    uint32_t super_node, ref_node;       /* class: super.init is done, the variable holds the object; else IN_NONE */
    uint32_t elements;
    bool *trivial, *let, *flagged;       /* by element; `trivial`: whether it is set makes no difference to its end */
    bool has_deinit;                     /* a struct that this init makes: once all is set it ends with its deinit */
    IrValue **flag;                      /* by element: its drop flag, or NULL */
    ONE_VEC(InEvent) events;
} InMem;

/* ir_init_flow.c: the state of a piece of memory at the start of the blocks that matter for it. */
typedef struct InPart {
    IrBlock *block;
    uint32_t first, count;       /* its events */
    uint8_t *in;                 /* by element, and one more: whether any path leads here from the mark */
    bool waiting, is_def, by_edge;
} InPart;

typedef struct InLink { uint32_t to; bool on_edge; } InLink;        /* on_edge: with the events that wait for successor 0 */

typedef struct InSolve {
    struct In *in;
    IrDom *dom;
    IrFronts fronts;
    uint32_t *part_of;           /* by block id: number of the part, valid if stamp fits */
    uint32_t *stamp, now;
    ONE_VEC(InPart) parts;
    ONE_VEC(uint32_t) queue;
    uint32_t *link_first;        /* by part */
    InLink *links;
    bool sparse;
} InSolve;

typedef struct InDynamic { uint32_t order; InMem *mem; InEvent *event; } InDynamic;

typedef struct In {
    OneCx *cx;
    IrModule *m;
    IrFunc *f;
    Arena *arena;
    IrB b;
    ONE_VEC(IrInst *) dead;      /* removed at the end, so that `next` stays valid */
    ONE_VEC(IrValue *) asked, answers;   /* the results of IN_ISOLATION, and what takes their place */
    ONE_VEC(IrInst *) opened;    /* project_box that the pass put in front of a mark */
    ONE_VEC(InDynamic) dynamic;
    ONE_VEC(IrValue *) flags;
    ONE_VEC(SrcLoc) said;        /* where the program is wrong */
    bool is_wrong;               /* what was looked at last is a fault of the program, so the rest can still be looked at */
} In;

/* Where new instructions go: before one, or, NULL, to the end of the builder's block. */
typedef struct InPut { In *in; IrInst *before; } InPut;

void in_solver(InSolve *s, struct In *in);
/* `state`: room for the elements and one more. */
void in_solve(InSolve *s, const InMem *mem, uint8_t *state);
static inline bool in_part_has(const InMem *mem, const InPart *p, uint32_t e) { return e < p->first + p->count && e < mem->events.count; }
void in_effect(const InMem *mem, const InEvent *e, uint8_t *state);

bool in_source(In *in, const IrInst *at, const char *text);       /* refuse: the program is wrong */
bool in_refuse(In *in, const IrInst *at, OneWhy why, const char *place, const char *text);
#define IN_REFUSE(in, at, why, text) in_refuse((in), (at), (why), ONE_HERE, (text))

/* ir_init_say.c: the same in the words of the stock compiler. `element`: the first one that is wrong. */
const char *in_name_of(In *in, const InMem *mem, uint32_t node);     /* "self.a.1" */
bool in_say_twice(In *in, const InMem *mem, const InEvent *e, uint32_t element);
/* The `defer` that the place is written in, unless the memory belongs to it too; NULL: none. */
const IrSpan *in_defer(const In *in, const InMem *mem, SrcLoc at);
bool in_say_delegated(In *in, const IrInst *at, const IrValue *address);
bool in_say_unset(In *in, const InMem *mem, const InEvent *e, const uint8_t *state);
bool in_say_self_twice(In *in, const InEvent *e);
bool in_say_super_early(In *in, const InMem *mem, const InEvent *e, const uint8_t *state);

IrInst *in_put(const InPut *p, IrOp op, IrValue *const *operands, uint32_t count, const IrAttrs *at);
static inline IrValue *in_put1(const InPut *p, IrOp op, IrValue *x, const IrAttrs *at) {
    IrInst *i = in_put(p, op, &x, 1, at);
    return i->result_count ? i->results[0] : NULL;
}
bool in_trivial(In *in, const Ty *lowered);
/* Tests the drop flag of an element: goes on in the first block if it is set, else in the second. */
void in_test_flag(In *in, const InMem *mem, uint32_t element, IrBlock *yes, IrBlock *no);
/* Destroys what is set in `node`, whose memory is at `addr`; `state` starts at the first element of the node. */
void in_destroy(const InPut *p, const InMem *mem, uint32_t node, IrValue *addr, const uint8_t *state);
void in_kill(In *in, IrInst *i);

/* ir_init_self.c */
/* A class self goes away before or after it is complete. False: some of it is known only at run time. */
bool in_self_is_static(const InMem *mem, const InEvent *e);
void in_destroy_self(const InPut *p, const InMem *mem, const InEvent *e);
bool in_accessor(In *in, const InMem *mem, const InEvent *e);
/* An assign_or_init of memory that nobody marked: always the setter. */
bool in_call_setter(In *in, IrInst *i);
void in_empty_fields(const InPut *p, const InMem *mem, const InEvent *e);
bool in_sets_again_by_flags(const InMem *mem, const InEvent *e);
bool in_wants_hop(In *in, const InMem *mem);
void in_hop(const InPut *p, const InMem *mem);
bool in_asks_isolation(const IrInst *i);
bool in_isolation(In *in, const InMem *mem, const InEvent *e);

#endif /* RAPIDC_ONE_IR_PASS_H */
