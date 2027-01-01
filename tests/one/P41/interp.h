/*
 * interp.h: runs IR of the kind that cbody_lower.c makes, on real memory. A value is its bytes; an address or pointer is
 * one of this process. An object is a fake one with a counter: see Object.
 */
#ifndef RAPIDC_TESTS_P41_INTERP_H
#define RAPIDC_TESTS_P41_INTERP_H

#include "ir.h"

typedef struct Object { int64_t count; uint64_t magic; } Object;
#define OBJECT_MAGIC UINT64_C(0x4f424a4543543431)

/* A C function: writes its result to `result`, args[i] points to argument i. */
typedef void (*HostFunc)(void *result, void **args);

typedef struct Interp {
    HostFunc (*find)(const char *symbol);        /* NULL: there is none */
    void *(*data)(const char *symbol);
    uint64_t steps, max_steps;
    int64_t stack;                               /* alloc_stack without its dealloc_stack */
    uint32_t depth;
    const char *error;                           /* NULL: all went well */
    bool trapped;                                /* the program ended itself, or ran into undefined behaviour */
} Interp;

/* `args[i]` points to argument i; the result, if any, is copied to `result`. False: see `error` and `trapped`. */
bool interp_run(Interp *in, const IrFunc *f, void **args, void *result);

#endif /* RAPIDC_TESTS_P41_INTERP_H */
