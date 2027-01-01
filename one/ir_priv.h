/*
 * ir_priv.h: what the files ir_module.c, ir_sig.c, ir_ops.c, ir_build.c, ir_edit.c, ir_ref.c, ir_print.c and ir_parse.c
 * share. Nobody else includes it.
 */
#ifndef RAPIDC_ONE_IR_PRIV_H
#define RAPIDC_ONE_IR_PRIV_H

#include "ir.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

/* ---- The text of an instruction (ir_ops.c) ----
 * One pattern per op, read by the printer and by the parser, so that the two cannot disagree. After the name of the op
 * come, in this order: `[implicit]`, `[flags=0x..]` for flags that the pattern has no place for, the pattern, and
 * `, loc line:col` if there is a place. In a pattern
 *   1 .. 9      that operand                         *   the operands not named, without those of successors; an
 *   ~           the same, in parentheses unless          ordinary star if a blank follows
 *               there is exactly one                 &T  `$*type` of ty           'T 'U  the type without `$`
 *   T U         `$type` of ty, ty2                   W   `$type` of ty with the representation in number
 *   P           `$signature`                         J   the signature of operand 1 as declared, or P if P is given
 *   R           `$type` of the result, `$()`: none   C   `(conformances)`
 *   D           `#M.Box.n`, see "References"         V   `let, name "x"`, or `#M.Box.n`
 *   S           `<types>`, nothing if there are none
 *   F H G       `@symbol` of func, func2, global, with `: $type` for function_ref and global_addr
 *   I           index          N   number, decimal   O   number as a system version
 *   X           "text"         Z   text as it is     Y   number, hexadecimal
 *   A M Q E     number as IrAccess `[read]`, IrUninit `[var]`, IrCastTake `take_always`, IrStrKind `utf8`
 *   L           `mutable_access` or `immutable_access`
 *   B           the next successor `bb1(%2, %3)`     K   the cases, `, case #M.E.a!enumelt: bb1, default bb2`
 *   [word]      a flag, with a space behind it       { } left out if what the first letter in it stands for is missing
 *                                                        or is what ir_fill gives
 * and everything else is written as it stands. */
extern const char *const ir_syntax[IR_OP_COUNT];

typedef struct IrFlagName {
    const char *name;
    uint32_t flag;
} IrFlagName;
extern const IrFlagName ir_flag_names[];                    /* ends with a NULL name */
uint32_t ir_flag_named(const char *word, uint32_t len);     /* 0: none */

extern const char *const ir_access_names[4], *const ir_uninit_names[5], *const ir_take_names[3], *const ir_known_names[3],
    *const ir_move_names[4], *const ir_own_names[4],
    *const ir_string_names[5];

/* Which members of IrAttrs an op uses, one bit for each: 1u << (letter - 'A') of the last but one column. */
#define IR_ATTR(letter) (1u << ((letter) - 'A'))
typedef struct IrOpNeed {
    uint32_t allowed, required;
    uint32_t min_operands, max_operands;                    /* UINT32_MAX: no upper bound */
    uint32_t min_succs, max_succs;
    uint32_t flags, written;                                /* that it may have; that its pattern has a place for */
} IrOpNeed;
const IrOpNeed *ir_op_need(IrOp op);
IrOp ir_find_op(StrView name);                              /* IR_OP_NONE */

static inline bool ir_is_call(IrOp op) {
    return op == IR_APPLY_OP || op == IR_TRY_APPLY_OP || op == IR_BEGIN_APPLY_OP;
}
static inline bool ir_names_method(IrOp op) {
    return op == IR_CLASS_METHOD_OP || op == IR_SUPER_METHOD_OP || op == IR_OBJC_METHOD_OP ||
           op == IR_OBJC_SUPER_METHOD_OP || op == IR_WITNESS_METHOD_OP || op == IR_DYNAMIC_METHOD_BR_OP;
}

/* ---- Tables (ir_module.c) ---- */
uint64_t ir_hash_bytes(const char *p, uint32_t len);
static inline uint64_t ir_hash_mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15u;
    return h ^ (h >> 29);
}

typedef struct IrMapSlot {
    const void *a, *b, *c;                                  /* `a` NULL: free */
    uint64_t value;
} IrMapSlot;
typedef struct IrMap {              /* from three pointers to a word; zeroed is empty */
    IrMapSlot *slots;
    uint32_t count, cap;
} IrMap;
/* The place of the value, made with 0 if the key is new. Valid until the next call. */
uint64_t *ir_map_at(Arena *arena, IrMap *map, const void *a, const void *b, const void *c);

typedef struct IrOpaque {
    const Dcl *owner;
    const Ty *const *types;
    uint32_t count;
} IrOpaque;
struct IrNames {
    struct { const char *symbol; uint64_t hash; IrFunc *func; IrGlobal *global; } *slots;
    uint32_t count, cap;
    IrMap members;                                          /* lowered type of a member: ir_build.c */
    StrView decls;                                          /* source in the `decls` block that was read */
    ONE_VEC(IrOpaque) opaques;                              /* the `opaque` lines */
};

/* ---- Making instructions (ir_build.c) ----
 * Checks, computes the results and puts the instruction in front of `before`, or at the end of b->block. */
IrInst *ir_make(IrB *b, IrInst *before, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
                const Ty *const *result_types, uint32_t result_count);

/* Adds to `at` what follows from the operands and the other attributes and is therefore not in the text: the type of a
 * tuple without labels, conformances, the signature of a closure. What is there stays; what is not found stays out. */
void ir_fill(OneCx *cx, IrOp op, IrValue *const *operands, uint32_t count, const GenSig *in, IrAttrs *at);

/* ir_parse_sig for a place inside `in` (ir_parse.c). */
const IrSig *ir_parse_sig_in(OneCx *cx, const char **text, const GenSig *in, const char **why);
/* The full name of witness_proto, or NULL; `sig` is an interned one (ir_sig.c). */
const char *ir_sig_proto_name(const IrSig *sig);

/* Are the types equal, if one looks behind the `some` results that this file may know? A signature names those, the
 * body has the real type. (ir_sig.c) */
bool ir_same_behind(OneCx *cx, const Ty *declared, const Ty *real);

/* ---- References to declarations (ir_ref.c) ----
 * As in SIL: `#M.Box.n`, `#M.Box."+"`, `#M.E.a!enumelt`, `#M.C.n!getter`, `#M.C.init!allocator`; without labels. The
 * instructions that name a method have its formal type behind it, ` : (M.C) -> (Swift.Int) -> ()`, which tells
 * overloads apart. Where that is not enough, or for something that is not in a type, the full name in quotes:
 * `#"M.Box.set(_:at:)"`, with `#"<type>"` behind it if even that has overloads. */
typedef struct IrRef {
    StrView name;                      /* the full name, or that of the type it is in, or the module */
    StrView base;                      /* unless full */
    bool full;
    StrView suffix;                    /* "getter", "allocator.foreign", or empty */
    StrView type;                      /* the text of the type, or empty */
    bool requirement;                  /* only requirements of a protocol, not what its extensions add */
} IrRef;
const Dcl *ir_find_ref(OneCx *cx, const IrRef *ref);        /* NULL: none, or more than one */
void ir_write_ref(OneText *t, OneCx *cx, const Dcl *d, IrOp op, uint32_t flags);
static inline bool ir_is_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' ||
           (unsigned char)c >= 0x80;
}

/* ---- Writing text without printf (ir_print.c) ---- */
char *irt_room(OneText *t, uint32_t bytes);                 /* place for that many and a NUL; move t->count yourself */
static inline void irt_bytes(OneText *t, const char *p, uint32_t len) {
    char *to = irt_room(t, len);
    memcpy(to, p, len);
    to[len] = 0;
    t->count += len;
}
static inline void irt_str(OneText *t, const char *s) { irt_bytes(t, s, (uint32_t)strlen(s)); }
static inline void irt_char(OneText *t, char c) { irt_bytes(t, &c, 1); }
void irt_number(OneText *t, uint64_t n);
void irt_quoted(OneText *t, const char *p, uint32_t len);

#endif /* RAPIDC_ONE_IR_PRIV_H */
