/* What a generated C function says about itself: see calls.c. */
#ifndef TEST_ONE_ABI_CALLS_H
#define TEST_ONE_ABI_CALLS_H

#include <arm_neon.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { uint32_t offset, size; } CallLeaf;

typedef struct {
    const char *scalar;         /* name of the Builtin type; NULL: a record */
    char sign;                  /* 's' or 'u' for a small integer */
    uint32_t size, align;
    const CallLeaf *leaves;     /* bytes with a meaning */
    uint32_t leaf_count;
    char lane;                  /* record: 'f' or 'v' if all leaves are of one such type, else 0 */
} CallType;

typedef struct {
    void (*function)(void);
    char form;                  /* c, m: method with receiver and selector, b: block */
    bool variadic;
    uint32_t fixed, count;
    const CallType *result;     /* NULL: none */
    const CallType *const *params;
} CallCase;

extern const CallCase call_cases[];
extern const uint32_t call_case_count;

/* The function called copies what it gets to call_seen and returns what lies in call_give. A small integer
 * is widened there, so its upper bits count. */
extern unsigned char call_seen[32][512], call_give[512];
extern long call_wide[32];

#endif
