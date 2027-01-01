/*
 * lw_flow.h: what the files for control flow, patterns, tuples and errors share: lw_stmt.c, lw_loop.c, lw_switch.c,
 * lw_pattern.c, lw_tuple.c, lw_var.c, lw_value.c and lw_error.c. Nobody else includes it.
 */
#ifndef RAPIDC_ONE_LW_FLOW_H
#define RAPIDC_ONE_LW_FLOW_H

#include "lw.h"

/* ---- Values (lw_pattern.c) ---- */

/* The Builtin.Int1 in a Bool. NULL after a refusal. */
IrValue *lw_truth(LwFn *f, LwVal v);
/* Evaluates a Bool; goes on if it is true. A literal makes no test. */
bool lw_test(LwFn *f, const TtExpr *e, LwJump *otherwise);
/* An owned value that outlives the temporaries it was made with. Memory for it lasts until the scope ends. */
bool lw_make(LwFn *f, const TtExpr *e, LwVal *out);
/* Ends a value that nobody wants any more. Its memory stays until the scope ends. */
void lw_drop(LwFn *f, LwVal v);
/* The same, but a tuple goes element by element, in the order of lw_end_rests. */
void lw_drop_parts(LwFn *f, LwVal v);

/* Evaluates what nobody has a name for. What can be an object ends as soon as it is made, the elements of a tuple one by
 * one; anything else lives as long as the temporaries around it. */
bool lw_unused(LwFn *f, const TtExpr *e);
/* Evaluates what has become part of a value that nobody uses: a tuple ends as one, its first element first. */
bool lw_ignore_whole(LwFn *f, const TtExpr *e, LwVal *out);

/* A value for a pattern. The elements of a tuple that is written out become parts of their own where the pattern takes it
 * apart, and those without a name are gone already: they have no value. */
typedef struct LwPart { const TtPat *pat; const TtExpr *e; LwVal v; IrValue *memory; LwCleanup made; } LwPart;
typedef struct LwParts { ONE_VEC(LwPart) items; } LwParts;
bool lw_make_parts(LwFn *f, const TtExpr *e, const TtPat *pat, LwParts *out);
bool lw_can_copy(LwFn *f, const Ty *lowered);                /* lw_ownership.c */

/* The same value with a cleanup that is the last one: what a variable gets has to end before what was bound before it. */
LwVal lw_newest(LwFn *f, LwVal v);

/* The parts of a tuple with `count` elements; they are owned if it was. */
LwVal *lw_split(LwFn *f, LwVal v, uint32_t count);
/* A tuple that nobody uses: from here on its elements end one by one, when the scope ends. */
void lw_loosen(LwFn *f, LwVal v);

/* What nobody took of a value that was taken apart, in the order in which it stood. */
typedef struct LwRests {
    ONE_VEC(LwVal) items;
    bool whole;                  /* a tuple is left over as one value, not as its elements */
} LwRests;
/* Adds an owned value. */
void lw_leave(LwFn *f, LwVal v, LwRests *rests);
/* Ends all of them, in the order of the stock compiler: see lw_pattern.c. */
void lw_end_rests(LwFn *f, LwRests *rests);
/* lw_pattern without the end of what is left over (lw_var.c). */
bool lw_bind_parts(LwFn *f, const TtPat *pat, LwVal value, LwRests *rests);

/* ---- Enums (lw_pattern.c) ---- */

typedef struct LwCase {
    const Dcl *decl;
    const DclParam *values;
    uint32_t value_count;
    const Ty *payload;           /* as the enum holds it, lowered; NULL: nothing */
    bool boxed;                  /* it is in a box, and `payload` is that box */
    const Ty *values_type;       /* lowered: of what is in the box, else the same as `payload` */
    TlPattern pattern;           /* the values as they are declared, several as a tuple */
} LwCase;
bool lw_case(LwFn *f, const Ty *enum_type, const Dcl *decl, LwCase *out);
bool lw_enum_cases(LwFn *f, const Ty *enum_type, DclList *out);
/* The case of Optional that holds a value, or the one that does not. */
const Dcl *lw_optional_case(LwFn *f, bool some);
/* Memory of this type can hold a value that is none of the cases known here. */
bool lw_enum_is_open(LwFn *f, const Dcl *decl);
/* The payload lies in the enum as it is, so its address can be had without taking the enum apart. */
bool lw_payload_in_place(LwFn *f, const Ty *ty);
/* Consumes `v`. Goes on if it is that case, with its payload; that of an indirect one is its box. */
bool lw_open_case(LwFn *f, LwVal v, const Dcl *decl, LwJump *otherwise, LwVal *payload);
/* A part of a payload as a value of its formal type: function values in it may be held in another way. */
bool lw_exact_part(LwFn *f, LwVal v, const Ty *formal, const LwCase *c, uint32_t index, LwVal *out);
#define LW_ALL_VALUES UINT32_MAX     /* as index: all values of the case, as one tuple */

/* ---- Patterns (lw_pattern.c) ---- */

bool lw_always_matches(const TtPat *pat);
/* Matches one pattern, from left to right, and declares its variables. Consumes the value on both ways. */
bool lw_match(LwFn *f, const TtPat *pat, LwVal v, LwJump *otherwise);
/* `value as? to`; `value` is only looked at. */
bool lw_try_cast(LwFn *f, IrValue *value, const TtPat *is, LwVal *optional);
bool lw_is_of_type(LwFn *f, IrValue *value, const TtPat *is, IrValue **bit);

/* ---- Several ways to one value (lw_stmt.c) ---- */

typedef struct LwJoin {
    LwJump end;                  /* first: lw_target finds the join by it */
    LwWant want;
    const Ty *ty;                /* lowered; NULL: there is no value to pass on */
    const Ty *noescape_ty;       /* if non-NULL, the join carries an escaping closure and converts back here */
    IrValue *memory, *param;     /* where the value is after the end: one of them, or neither */
} LwJoin;
/* All ways start in the scope of this call. */
void lw_join_begin(LwFn *f, LwJoin *j, const Ty *formal, LwWant want);
bool lw_join_expr(LwFn *f, LwJoin *j, const TtExpr *e);      /* evaluates it and goes to the end */
void lw_join_value(LwFn *f, LwJoin *j, LwVal v);
LwVal lw_join_end(LwFn *f, LwJoin *j);                       /* goes on behind the end */
void lw_go_on(LwFn *f, const LwJump *at);                    /* in this block, if anybody comes there */

/* ---- switch and catch (lw_switch.c) ---- */

typedef struct LwChoice {
    const TtClause *clauses;
    uint32_t clause_count;
    const Ty *formal;            /* of the value */
    const TtExpr *subject;       /* NULL: `error` is the value */
    IrValue *error;              /* what matches no clause is thrown again */
    bool exhaustive;             /* but here a clause takes every error */
    SrcLoc loc;
    SrcLoc place;                /* where the program is during the tests; those of a `catch` stand at their clauses */
} LwChoice;
bool lw_choose(LwFn *f, const LwChoice *choice, LwJump *end);

#endif /* RAPIDC_ONE_LW_FLOW_H */
