/*
 * ir_region.h: no value that is not Sendable may be used by two tasks or actors at a time.
 *
 * The values of a function form regions: two of them are in one region if one may lead to the other. When a value goes to
 * another task or actor, its whole region goes, and whoever uses any of it afterwards is refused. What belongs to an
 * actor, or to the task that called the function, may not go anywhere.
 */
#ifndef RAPIDC_ONE_IR_REGION_H
#define RAPIDC_ONE_IR_REGION_H

#include "ir.h"

struct TtBody;

/* A call as the source has it: IR does not tell where a callee runs. */
typedef struct IrRaceCall {
    const IrValue *callee;         /* operand 0 of the call */
    DclIso to;                     /* where it runs */
    bool leaves;                   /* that is not where the code around runs */
    bool is_value;                 /* a function value, and not a function that is named */
} IrRaceCall;

/* What the pass has to know about a function. Only a function whose body was written has it. */
typedef struct IrRace {
    DclIso iso;
    const struct TtBody *body;
    ONE_VEC(IrRaceCall) calls;
    uint32_t returns;              /* how many `return x` */
    SrcLoc returned;               /* the last one */
} IrRace;

/* Lowering says it: once per body, and for each call whose place is known. */
void ir_race_body(IrFunc *f, const struct TtBody *body);
void ir_race_call(IrFunc *f, IrRaceCall call);
void ir_race_return(IrFunc *f, SrcLoc loc);

/* After the initialization pass. False: a race, which is refused as SOURCE, or a fact that is missing. The function is
 * not changed. Linear in its size, but for what lives across many blocks. */
bool ir_region_pass(IrModule *m, IrFunc *f);

#endif
