#ifndef RAPIDC_ONE_ABI_INTERNAL_H
#define RAPIDC_ONE_ABI_INTERNAL_H

#include "one_abi.h"

typedef struct AbiBuild {
    OneCx *cx;
    Arena *arena;
    const Substs *subs;
    const GenSig *in;                 /* caller context for substitutions */
    const IrSig *variadic_decl;       /* fixed part before expansion */
    AbiCall *call;
    ONE_VEC(AbiArg) args;
    uint32_t next_x, next_d, stack;
    const char *problem;
    IrSlotTy slot;
    uint32_t slot_index;
} AbiBuild;

/* A closure may have no generic arguments of its own but still refer
 * to the type parameters of the surrounding function. */
static inline const GenSig *abi_scope(const AbiBuild *b) {
    return b->call->sig->generics ? b->call->sig->generics : b->in;
}

/* A failed query is still pure. Only the caller that needs a concrete
 * plan asks for text, and reports it at the use site. */
static inline bool abi_fail(AbiBuild *b, const char *part, const IrSlotTy *slot, uint32_t index) {
    if (!b->problem) {
        b->problem = part;
        b->slot = slot ? *slot : (IrSlotTy){0};
        b->slot_index = slot ? index : UINT32_MAX;
    }
    return false;
}

/* Aggregate reports contain type categories only. The enclosing
 * refusal carries the symbol in its private field. */
static inline const char *abi_type_category(const Ty *ty) {
    if (!ty) return "missing type";
    if (ty_is(ty, TY_NOMINAL) && ty->as.nominal.decl) {
        switch (ty->as.nominal.decl->kind) {
        case DCL_CLASS: return "class";
        case DCL_ACTOR: return "actor";
        case DCL_STRUCT: return "struct";
        case DCL_ENUM: return "enum";
        default: break;
        }
    }
    if (ty_is(ty, TY_METATYPE)) {
        static const char *const meta[] = {"formal metatype", "thin metatype", "thick metatype", "objc metatype"};
        return (unsigned)ty->meta < sizeof(meta) / sizeof(*meta) ? meta[ty->meta] : "invalid metatype";
    }
    static const char *const kinds[] = {
        "unknown", "builtin", "nominal", "tuple", "function", "lowered function", "metatype",
        "existential", "existential metatype", "type parameter", "associated type", "opaque type",
        "opened existential", "pack", "pack expansion", "dynamic Self", "reference storage",
        "integer", "error box", "pack element", "block storage"
    };
    return (unsigned)ty->kind < sizeof(kinds) / sizeof(*kinds) ? kinds[ty->kind] : "invalid type";
}

const char *abi_problem(const AbiBuild *b);
const AbiCall *abi_plan_checked(OneCx *cx, const IrSig *sig, const Substs *subs,
                                const GenSig *in, const char **why);
const AbiCall *abi_entry_checked(OneCx *cx, const IrFunc *f, const char **why);
const AbiCall *abi_expanded_call(OneCx *cx, const IrSig *decl, const IrSig *expanded, const char **why);

static inline bool abi_add_u32(uint32_t a, uint32_t b, uint32_t *out) {
    if (b > UINT32_MAX - a) return false;
    *out = a + b;
    return true;
}

static inline bool abi_align_u32(uint32_t offset, uint32_t alignment, uint32_t *out) {
    if (!alignment || (alignment & (alignment - 1))) return false;
    return abi_add_u32(offset, (0u - offset) & (alignment - 1), out);
}

static inline AbiSpot abi_x(unsigned reg) {
    return (AbiSpot){.where = ABI_X, .reg = (uint8_t)reg};
}

static inline AbiSpot abi_d(unsigned reg) {
    return (AbiSpot){.where = ABI_D, .reg = (uint8_t)reg};
}

static inline AbiPiece abi_word(void) {
    return (AbiPiece){.size = 8, .width = 8, .cls = ABI_WORD};
}

static inline bool abi_needs_memory(const AbiPiece *pieces, uint32_t count) {
    if (count > 4) return true;
    for (uint32_t i = 0, words = 0; i < count; ++i) {
        words += pieces[i].cls == ABI_PAIR ? 2 : 1;
        if (words > 4) return true;
    }
    return false;
}

/* reg = -1 consumes the next ordinary argument location. Others name a
 * dedicated register. A returned argument lasts until the next append. */
AbiArg *abi_add_word(AbiBuild *b, AbiArgKind kind, uint32_t index, uint32_t ir_index,
                     const Ty *type, int reg);
bool abi_add_generics(AbiBuild *b);
bool abi_add_self_generics(AbiBuild *b);   /* of a method that Objective-C calls */
bool abi_add_error_buffer(AbiBuild *b);
bool abi_place(AbiBuild *b, AbiPiece piece, AbiSpot *spot);
bool abi_spill(AbiBuild *b, uint32_t size, uint32_t align, AbiSpot *spot);
bool abi_shape(OneCx *cx, Arena *arena, const Ty *ty, const GenSig *in,
               const AbiPiece **pieces, uint32_t *count);
bool abi_native_results(AbiBuild *b, const IrSlotTy *slots, uint32_t count, AbiResults *out);
bool abi_build_foreign(AbiBuild *b, bool variadic, uint32_t fixed_args);

#endif
