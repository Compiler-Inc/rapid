/*
 * em_value.h: what the files of the value handlers share: em_value.c, em_struct.c, em_enum.c, em_exist.c, em_cast.c and
 * em_class.c. Nobody else includes this.
 */
#ifndef RAPIDC_ONE_EM_VALUE_H
#define RAPIDC_ONE_EM_VALUE_H

#include "em_internal.h"

/* Registers of a handler: x0-x15 as arguments and scratch. x16 and x17 belong to the helpers (em.h). */
enum { EV_FP = 29, EV_ZERO = 31 };
enum { EV_EQ = 0, EV_NE = 1, EV_LS = 9 };

/* Runtime structures. */
enum {
    EV_VWT = -8,                                   /* of metadata */
    EV_VW_BUFFER_COPY = 0, EV_VW_DESTROY = 8, EV_VW_COPY = 16, EV_VW_COPY_ASSIGN = 24, EV_VW_TAKE = 32,
    EV_VW_TAKE_ASSIGN = 40, EV_VW_GET_SINGLE = 48, EV_VW_STORE_SINGLE = 56, EV_VW_SIZE = 64, EV_VW_STRIDE = 72, EV_VW_FLAGS = 80,
    EV_VW_GET_TAG = 88, EV_VW_PROJECT = 96, EV_VW_INJECT = 104,
    EV_NON_POD_BIT = 16, EV_NOT_INLINE_BIT = 17,   /* of the flags */
    EV_CLASS_SIZE = 48, EV_CLASS_ALIGN_MASK = 52,  /* of class metadata */
    EV_BUFFER = 24,                                /* bytes for the value in an `any P` */
    EV_EXIST_META = 24, EV_EXIST_TABLES = 32,
    EV_OBJECT_HEADER = 16
};

void ev_move(EmFn *e, int to, int from);
void ev_call(EmFn *e, int reg);                    /* blr */
/* reg = the function at `witness` in the value witness table of the metadata in `meta`, then the call. Uses x8. */
void ev_call_witness(EmFn *e, int meta, int witness);
void ev_zero(EmFn *e, EmMem to, uint32_t size);
/* `m` in a form that survives calls: a base that does not is moved into a held register. False after a refusal. */
bool ev_pin(EmFn *e, EmMem *m);

static inline uint32_t ev_size(const EmFn *e, const IrValue *v) {
    const EmHome *h = &e->homes[v->id];
    return h->kind == EM_HOME_NONE ? 0 : h->size;
}
/* The bits of operand or value `v` into memory, and the other way round. Nothing for a value without bits. */
void ev_value_to(EmFn *e, EmMem to, const IrValue *v);
void ev_value_from(EmFn *e, const IrValue *v, EmMem from);

bool ev_refuse(EmFn *e, OneWhy why, OneCap cap, const char *text);      /* where no instruction is at hand */

/* What the plan has to keep for one instruction: bytes of scratch and registers for em_hold. The first answers for the ops of
 * these files and for load and store, the second for one em_value_op whose places are not based on the frame. */
typedef struct EmNeeds { uint32_t scratch, holds; } EmNeeds;
EmNeeds em_value_needs(EmFn *e, const IrInst *i);
EmNeeds em_value_op_needs(EmFn *e, EmValueOp op, const Ty *t);

/* ---- What a type is ---- */

const TlInfo *ev_info(EmFn *e, const Ty *t);       /* NULL after a refusal */
bool ev_metadata(EmFn *e, int reg, const Ty *t);   /* em_metadata of a type with the layout of the lowered type `t` */
bool ev_is_native(EmFn *e, const Ty *t);           /* the Swift runtime counts it for sure; false is always safe */
bool ev_part_offset(EmFn *e, const Ty *aggregate, uint32_t index, uint32_t *offset);
/* An existential that keeps its value in a buffer, not as a reference. */
bool ev_is_opaque_exist(EmFn *e, const Ty *t);
uint32_t ev_table_count(const Ty *exist);          /* witness tables that values of it carry; also for EXIST_META */
bool ev_has_table(const Conf *c);
/* The runtime and whoever opens an `any P` treat a value as code does that knows nothing of its type. A metatype without bits
 * or a closure with parameters in registers looks different, also inside an Optional or a tuple. */
bool ev_is_generic_form(EmFn *e, const Ty *lowered, const Ty *formal);

/* ---- Enums (em_enum.c) ---- */

/* Inside a payload the bits that tell the cases of the enums around it apart are not part of the value. */
typedef struct EvClear {
    const struct EvClear *outer;
    const TlCase *of;
    int64_t base;                                  /* EmMem.offset of that enum */
} EvClear;
/* The bits of `size` bytes at `from` that belong to enums around the value. */
uint64_t ev_clear_mask(EmMem from, uint32_t size, const EvClear *clear);
void ev_load_clean(EmFn *e, int reg, EmMem from, uint32_t size, const EvClear *clear);
/* Jumps to labels[i] for a value of case i. A label may stand for several cases. Uses x9 to x11. */
void ev_enum_jump(EmFn *e, const TlEnum *en, EmMem value, const EvClear *clear, const int *labels);
/* `value` holds `size` bytes of the payload of case `c`: takes out the bits that only tell the case. */
void ev_clear_tag(EmFn *e, const TlCase *c, EmMem value, uint32_t size);

/* ---- Ends of blocks ---- */

/* Fills the parameter that the terminator provides for successor `index`, if the block has one. Before em_edge. */
bool ev_provide(EmFn *e, const IrInst *term, uint32_t index, EmMem from);

/* ---- Existentials (em_exist.c) ---- */
bool ev_exist_op(EmFn *e, EmValueOp op, const Ty *t, EmMem to, EmMem from);

/* ---- weak and unowned storage (em_cast.c) ---- */
bool ev_ref_op(EmFn *e, EmValueOp op, const Ty *ref, EmMem to, EmMem from);

/* ---- Outlined concrete value-op helpers (em_value.c) ---- */
void ev_reset_outlined(EmModule *em);
bool ev_emit_outlined(EmModule *em);

#endif /* RAPIDC_ONE_EM_VALUE_H */
