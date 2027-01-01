/*
 * own.h: proves for one function that references and memory are kept, or for two functions that they end the same objects at
 * the same places. A tool of the tests, no part of the compiler. What the answers mean and what they rest on: own.c.
 */
#ifndef OWN_H
#define OWN_H
#include "ir_pass.h"

typedef enum OwnSays { OWN_PROVEN = 0, OWN_WRONG, OWN_DIFFERS, OWN_UNKNOWN } OwnSays;
typedef struct OwnAnswer {
    OwnSays says;
    char why[240];               /* of all but PROVEN */
    uint32_t way_count;          /* of WRONG: the way there. `true` results of calls and throws, in the order in which they come */
    uint8_t way[4096];
    uint32_t states, ways;       /* different states looked at; ways that were followed to their end or to a known state */
} OwnAnswer;

/* Both functions must have passed ir_verify_func and be CANONICAL. */
OwnAnswer own_check(OneCx *cx, const IrFunc *f);
OwnAnswer own_same(OneCx *cx, const IrFunc *before, const IrFunc *after);
#endif
