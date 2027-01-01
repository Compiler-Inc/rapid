/* Physical locations of one native call, shared by the generator of random
 * calls (swift_calls_gen.c) and by the runtime that performs them. */
#ifndef TEST_ONE_ABI_SWIFT_CALLS_H
#define TEST_ONE_ABI_SWIFT_CALLS_H

#include <stdint.h>

enum { AT_X, AT_D, AT_STACK };
enum { IN_BYTES, IN_ADDRESS, IN_RESULT, IN_RESULTS, IN_ERROR, IN_CONTEXT, IN_METADATA, IN_WITNESS };
enum { MAX_VALUES = 24, VALUE_BYTES = 8192, MAX_STACK = 4096 };

typedef struct {
    uint32_t offset, stack;         /* in the value, from sp */
    uint8_t where, reg, size, width, bits, pair;
} Piece;
typedef struct {
    uint8_t kind;
    uint32_t value, offset, size;   /* which value, and the part of it */
    const Piece *pieces;
    uint32_t count;
} Input;
typedef struct { uint32_t from, to, size; } Slice;   /* value offset, buffer offset */
typedef struct {
    const Input *inputs;
    uint32_t input_count;
    const Slice *slices;            /* direct results in the combined buffer */
    uint32_t slice_count, result_size;
    const Piece *results;
    uint32_t result_count;
    uint8_t result_indirect;
    uint8_t throws, error_indirect; /* throws: 1 an object, 2 a value */
    const Piece *error;
    uint32_t error_count, error_size;
    uint32_t stack;
    uint8_t async, method, thick;
    void (*capture)(void);          /* our callee, or its async descriptor */
    void (*stock)(void);
} Call;

extern const Call calls[];
extern const uint32_t call_count;
#endif
