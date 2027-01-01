/*
 * tt_fold.h: what tt_fold.c, which follows constants through a program as far as they go, shares with tt_constant.c, which
 * follows every step of one call.
 */
#ifndef RAPIDC_ONE_TT_FOLD_H
#define RAPIDC_ONE_TT_FOLD_H

#include "ir.h"
#include "tt.h"

__extension__ typedef unsigned __int128 Wide;
__extension__ typedef __int128 SignedWide;
typedef Wide StoredWide __attribute__((aligned(8)));       /* the arena aligns to 8 */

typedef enum CvKind {
    CV_INT,             /* Builtin.Int<bits> */
    CV_FLOAT,           /* Builtin.FPIEEE<bits> */
    CV_LITERAL,         /* Builtin.IntLiteral */
    CV_NUMBER,          /* a literal of a library type that nothing has looked into yet */
    CV_LATER,           /* a transparent getter without arguments, like `Int.max`, that nothing has looked into yet */
    CV_PARTS,           /* a struct or tuple; a part may be NULL */
    CV_TYPE,            /* a metatype */
    /* These only where every step is followed: tt_constant.c. */
    CV_TEXT,            /* a String: `digits` */
    CV_CASE,            /* a case of an enum: `getter`, with its values as `parts` */
    CV_CLOSURE,         /* `body`, with what it has captured as `parts` */
} CvKind;

typedef struct Cv Cv;
struct Cv {
    CvKind kind;
    uint32_t bits;
    StoredWide n;                   /* LITERAL: without its sign */
    bool negative, too_big;         /* LITERAL: more than 128 bits, and then `n` is 0 */
    StrView digits;                 /* LITERAL: as written, without its sign */
    double d;
    const TtExpr *lit;              /* NUMBER */
    const Dcl *getter;              /* LATER */
    const Substs *subs;
    const Ty *ty;                   /* NUMBER, PARTS of a struct */
    const Cv **parts;
    uint32_t count;
    const TtBody *body;             /* CLOSURE */
    uint32_t frame;                 /* CLOSURE: the call of the function that made it */
};

/* A value; NULL: not known. Trees of library bodies are shared, so nothing is written into them. */

typedef struct Slot {
    const Cv *value;
    uint32_t stamp;                 /* which store or load the value comes from */
    uint32_t frame;                 /* of the code that set it */
    uint32_t epoch;
} Slot;
typedef struct Change { uint32_t var; Slot old; } Change;
typedef struct Known {
    const Dcl *decl;
    TtBody *body;
    bool active;
    TyAnswer leads;                 /* fold_leads_to_pointer */
    const char *why, *place;        /* without a body: the first refusal */
} Known;
typedef struct Hole { uint32_t number; const Cv *value; } Hole;

typedef struct Outcome {
    Change *changes;                /* `old` holds the new state here */
    uint32_t count;
    bool dead;
    const Cv *value;
} Outcome;

/* What can be left with `break`. */
typedef struct Target {
    struct Target *up;
    const TtStmt *stmt;
    bool left, again, falls;        /* by a break, a continue, a fallthrough that is reached */
} Target;

typedef struct Around {
    uint32_t frame;
    uint32_t floor;                 /* older frames are outside of the closure */
    uint32_t loop_floor;            /* a `var` of an older frame may be changed by the next round */
    Target *targets;
    const Substs *subs;             /* inside a library body: of its generic parameters */
    const Dcl *self;
    uint32_t depth;                 /* of library bodies; 0: the program */
    bool dead;
    const Cv *returned, *yielded;
    uint32_t returns, yields;
} Around;

typedef struct Fold {
    OneCx *cx;
    Arena arena;                    /* values; freed at the end */
    ONE_VEC(Slot) slots;            /* dense by slot index (mapped from Dcl.id) */
    ONE_VEC(uint8_t) shared;        /* dense by slot index: a closure or a defer writes it */
    uint32_t *slot_keys, *slot_vals; /* open-addressed Dcl.id+1 -> dense slot index */
    uint32_t slot_cap, slot_used;
    ONE_VEC(Change) trail;
    ONE_VEC(uint32_t) touched;      /* every variable that got a new stamp, in order, also on paths that were taken back */
    ONE_VEC(Known) known;           /* library bodies, a hash table by declaration */
    uint32_t known_count;
    ONE_VEC(Hole) holes;
    uint32_t stamp, epoch;
    Around now;
    SrcLoc at;                      /* the call or literal in the program */
    bool exact;                     /* tt_constant.c is at work */
    bool copy;                      /* the body in work is a library function made for one text, but may call for others */
    bool seeks, sought;             /* fold_leads_to_pointer */
    ONE_VEC(const Cv *) held;       /* by Dcl.id: tt_constant.c */
} Fold;

#define FOLD_MOST_DEPTH 48u

Cv *fold_value(Fold *f, CvKind kind);
const Cv *fold_int(Fold *f, uint32_t bits, Wide n);
Cv *fold_parts(Fold *f, const Ty *ty, uint32_t count);
const Ty *fold_here(Fold *f, const Ty *t);                      /* in terms of the program */
const Cv *fold_look(Fold *f, const Cv *v);                      /* a literal as the struct that its type makes of it */
const Cv *fold_number(Fold *f, TtExpr *e);
const Cv *fold_scalar(const Cv *v);
const Cv *fold_builtin(Fold *f, StrView name, const Cv *const *a, uint32_t count);
bool fold_field(Fold *f, const TtExpr *e, uint32_t *at, uint32_t *of);
const Dcl *fold_meant(Fold *f, const TtRef *r, const Substs **subs);
uint32_t fold_known(Fold *f, const Dcl *d);                     /* the place of its body in `known`, which may move with the next one */
/* The same for the value of a default argument, a body that returns it. */
uint32_t fold_known_default(Fold *f, const Dcl *func, uint32_t param);
/* Whether the body of `d`, with the transparent functions that it calls, asks for the address of a constant text. */
bool fold_leads_to_pointer(Fold *f, const Dcl *d);
/* Finds out which text that is for the call `e`, or refuses it. */
void fold_find_constant(Fold *f, TtExpr *e);

#endif
