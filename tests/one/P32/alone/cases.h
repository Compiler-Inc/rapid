/* The calls of Builtin functions that both compilers translate. */
#ifndef P32_CASES_H
#define P32_CASES_H

#include <stdint.h>

enum { SLOT = 1024, MAX_OPERANDS = 5, MEMORY_SLOT = 5 };      /* every operand, and then the result, has so many bytes in the block */

typedef enum Rule {                          /* what the second operand may be */
    ANY = 0,
    SHIFT,                                   /* less than the number of bits */
    DIVISOR_S, DIVISOR_U,                    /* not zero; signed: no overflow either */
    INDEX,                                   /* less than the number of words of the literal */
    LANE,                                    /* the last operand is less than the number of lanes of the first */
    IN_RANGE_S, IN_RANGE_U,                  /* the only operand: a number that fits the result */
    CONSTANT,                                /* operands from the second on are zeroInitializer */
    MEMORY,                                  /* the first points to memory of the type of the second or the result */
    COPY_BYTES,                              /* (pointer, pointer, count, zeroInitializer), no overlap */
    ARRAY,                                   /* (pointer, pointer, count) or (pointer, count) of values of `type` */
    SAME,                                    /* equal now and then */
    BRIDGE,                                  /* the first is a bridge object */
    TO_BRIDGE_OBJECT,                        /* (object, bits that a bridge object has room for) */
    ALLOCATE                                 /* not compared: drive.c calls these itself */
} Rule;

typedef struct Case {
    char name[80];
    char operands[MAX_OPERANDS][24];
    int operand_count;
    char results[2][24];
    int result_count;                        /* two: a tuple */
    Rule rule;
    char type[16], metadata[16];               /* the type argument, if there is one: its name and its record */
    int layout_known;                        /* whether em_builtin_mem.c is told its layout */
} Case;

/* All of them; the count goes to *count. The order is always the same. */
const Case *all_cases(int *count);

#endif
