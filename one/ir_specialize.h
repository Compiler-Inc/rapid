#ifndef RAPIDC_ONE_IR_SPECIALIZE_H
#define RAPIDC_ONE_IR_SPECIALIZE_H

#include "ir.h"

enum { IR_SPEC_MAX_CAPTURES = 6 };

typedef enum IrSpecKind {
    IR_SPEC_GENERIC, IR_SPEC_EXISTENTIAL, IR_SPEC_CLOSURE, IR_SPEC_SIGNATURE, IR_SPEC_CONSTANT,
    IR_SPEC_BOUND, IR_SPEC_FIELD
} IrSpecKind;

typedef struct IrSpecCapture {
    const Ty *ty;
    IrConv conv;
    bool literal;
    IrOp op;
    uint32_t flags, index;
    uint64_t number;
    StrView text;
} IrSpecCapture;

/* Origin distinguishes distinct entries sharing a declaration, including default
 * arguments and nested closures. Its interned signature records all conventions.
 * No pointer into a caller's instructions escapes into the cache. */
typedef struct IrSpecKey {
    const IrFunc *origin;
    const Substs *subs;
    const Ty *concrete;
    const Conf *conf;
    const IrFunc *closure;
    const IrGlobal *global;
    IrSpecKind kind;
    uint32_t parameter, capture_count;
    uint64_t modes;
    bool nothrow, on_stack;
    IrSpecCapture captures[IR_SPEC_MAX_CAPTURES];
} IrSpecKey;

/* A hit can also be a previous failed attempt (refused), never a reason
 * to publish a partial clone or try to build the same body again. */
IrFunc *ir_spec_lookup(const IrModule *m, const IrSpecKey *key);
const IrGlobal *ir_spec_field_source(const IrFunc *f, uint32_t *parameter);
IrFunc *ir_spec_create(IrModule *m, const IrSpecKey *key, const IrSig *sig, uint32_t cost);
IrFunc *ir_spec_finish(IrModule *m, IrFunc *clone, uint32_t mark, bool built);
bool ir_spec_witness(IrModule *m, const Conf *self, const Dcl *requirement, DclWitness *out);
const Conf *ir_spec_witness_hint(IrModule *m, const Dcl *proto);

#endif
