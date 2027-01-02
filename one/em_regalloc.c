/*
 * em_regalloc.c: sound -O/-Osize full GP + FP register home allocator.
 *
 * Promotes two disjoint classes into registers:
 *   A. Non-escaping scalar SSA values (Builtin Int1/8/16/32/64, Word, RawPointer,
 *      FPIEEE32/64, and 1-field trivial scalar struct wrappers such as Int, UInt,
 *      UInt64, Bool, Double, Float) whose EVERY definition and EVERY use is in an
 *      explicitly audited handler.
 *   B. Non-escaping trivial scalar alloc_stack slots (1, 2, 4, 8 bytes) whose
 *      EVERY use flows strictly through static begin_access/end_access/load/store/
 *      dealloc_stack/debug_value/fix_lifetime and is never live-in at entry.
 *
 * Register pools:
 *   - GP callee-saved: x19..x28 (x20 reserved when frame calls, x21 reserved when
 *     function may throw or calls throwing callees or base != 29).
 *   - GP caller-saved: x2..x8 (x8 skipped for indirect results).
 *   - FP callee-saved: d8..d15.
 *   - FP caller-saved: d3..d7, d16..d31. Both caller pools require a
 *     clobber-free lifetime or explicit saves at every cold crossing.
 *
 * Features:
 *   - Dynamic arena-allocated bitset matrices (blocks <= 2048, values <= 32768,
 *     cands <= 2048) with runtime word counts so small functions stay fast.
 *   - Throwing-function support (reserving x21, excluding throw/try_apply edges).
 *   - Loop-weighted copy coalescing across SSA forwarding ops, struct wrappers,
 *     slot loads/stores, 2-address arithmetic/bitwise ops, and block edges.
 *   - Post-coloring alias-free register sharing for both GP and FP values.
 *   - Conservative scalar StackSlotColoring for unpromoted EM_HOME_SLOT values
 *     with safe frame_bytes shrinking.
 *
 * Guards: EM_SYNC, optimize != ONE_LEVEL_NONE, !dynamic_sp, no variable debug info.
 */
#include "em_regalloc.h"
#include "ir_pass.h"

#include <string.h>

enum {
    RA_MAX_BLOCKS = 2048,
    RA_MAX_VALUES = 32768,
    RA_MAX_CANDS = 2048,
    RA_MAX_COPIES = 24,
    RA_MAX_SPLITS = 128,
    RA_MAX_REMAT = 768,
};

/* ---- Dynamic Bitset Matrix ---- */

typedef struct BitMat {
    uint64_t *data;
    uint32_t rows;
    uint32_t words;
} BitMat;

static BitMat bm_new(Arena *a, uint32_t rows, uint32_t bits) {
    uint32_t words = (bits + 63u) >> 6;
    if (!words) words = 1u;
    size_t total = (size_t)rows * (size_t)words;
    return (BitMat){.data = ONE_NEW_N(a, uint64_t, total), .rows = rows, .words = words};
}

static inline uint64_t *bm_row(BitMat *m, uint32_t r) {
    return m->data + (size_t)r * m->words;
}

static inline const uint64_t *bm_crow(const BitMat *m, uint32_t r) {
    return m->data + (size_t)r * m->words;
}

static inline void bs_set(uint64_t *row, uint32_t idx) { row[idx >> 6] |= UINT64_C(1) << (idx & 63); }
static inline void bs_clr(uint64_t *row, uint32_t idx) { row[idx >> 6] &= ~(UINT64_C(1) << (idx & 63)); }
static inline bool bs_get(const uint64_t *row, uint32_t idx) { return (row[idx >> 6] >> (idx & 63)) & 1u; }
static inline void bs_zero(uint64_t *row, uint32_t words) { memset(row, 0, (size_t)words * sizeof(uint64_t)); }
static inline void bs_copy(uint64_t *dst, const uint64_t *src, uint32_t words) {
    memcpy(dst, src, (size_t)words * sizeof(uint64_t));
}
static inline void bs_or(uint64_t *dst, const uint64_t *src, uint32_t words) {
    for (uint32_t i = 0; i < words; ++i) dst[i] |= src[i];
}
static inline bool bs_eq(const uint64_t *a, const uint64_t *b, uint32_t words) {
    for (uint32_t i = 0; i < words; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

/* ---- Type Helpers ---- */

static bool is_word_enum_ty(OneCx *cx, const GenSig *gen, const Ty *t, uint32_t *out_size) {
    if (!cx || !t || !ty_is(t, TY_NOMINAL) || ty_decl(t)->kind != DCL_ENUM) return false;
    const TlInfo *info = tl_info(cx, t, gen);
    if (!info || !info->is.known || !info->fixed || !info->is.trivial || info->is.address_only)
        return false;
    if (info->size != 1 && info->size != 2 && info->size != 4 && info->size != 8)
        return false;
    const TlEnum *en = tl_enum(cx, t, gen);
    if (!en || !en->case_count) return false;
    /* Payload construction and extraction still need memory. Whole
     * values and empty cases only need the encoded bits. */
    for (uint32_t k = 0; k < en->case_count; k++) {
        for (uint32_t b = 0; b < en->cases[k].bit_count; b++) {
            if (en->cases[k].bits[b].offset + en->cases[k].bits[b].size > info->size)
                return false;
        }
    }
    if (out_size) *out_size = info->size;
    return true;
}

static bool unwrap_scalar_ty(OneCx *cx, const GenSig *gen, const Ty *t, uint32_t depth, uint32_t *out_bits) {
    if (!t || depth > 4) return false;
    if (ty_is(t, TY_BUILTIN)) {
        StrView name = t->as.builtin;
        if (sv_eq_cstr(name, "Int1")) { if (out_bits) *out_bits = 1; return true; }
        if (sv_eq_cstr(name, "Int8")) { if (out_bits) *out_bits = 8; return true; }
        if (sv_eq_cstr(name, "Int16")) { if (out_bits) *out_bits = 16; return true; }
        if (sv_eq_cstr(name, "Int32")) { if (out_bits) *out_bits = 32; return true; }
        if (sv_eq_cstr(name, "Int64") || sv_eq_cstr(name, "Word") || sv_eq_cstr(name, "RawPointer")) {
            if (out_bits) *out_bits = 64;
            return true;
        }
        return false;
    }
    uint32_t esz = 0;
    if (is_word_enum_ty(cx, gen, t, &esz)) {
        if (out_bits) *out_bits = esz * 8u;
        return true;
    }
    if (cx && ty_is(t, TY_NOMINAL) && ty_decl(t)->kind == DCL_STRUCT) {
        const TlInfo *info = tl_info(cx, t, gen);
        if (!info || !info->is.known || !info->fixed || !info->is.trivial || info->is.address_only)
            return false;
        const Ty *const *parts = NULL;
        uint32_t count = 0;
        if (!tl_parts(cx, t, gen, &parts, &count) || count != 1) return false;
        uint32_t off = 0;
        if (!tl_field_offset(cx, t, NULL, 0, gen, &off) || off != 0) return false;
        uint32_t bits = 0;
        if (!unwrap_scalar_ty(cx, gen, parts[0], depth + 1, &bits)) return false;
        uint32_t expect = bits <= 8 ? 1u : bits / 8u;
        if (info->size != expect) return false;
        if (out_bits) *out_bits = bits;
        return true;
    }
    return false;
}

static bool unwrap_fp_ty(OneCx *cx, const GenSig *gen, const Ty *t, uint32_t depth, uint32_t *out_size) {
    if (!t || depth > 4) return false;
    if (ty_is(t, TY_BUILTIN)) {
        StrView name = t->as.builtin;
        if (sv_eq_cstr(name, "FPIEEE64")) { if (out_size) *out_size = 8; return true; }
        if (sv_eq_cstr(name, "FPIEEE32")) { if (out_size) *out_size = 4; return true; }
        return false;
    }
    if (cx && ty_is(t, TY_NOMINAL) && ty_decl(t)->kind == DCL_STRUCT) {
        const TlInfo *info = tl_info(cx, t, gen);
        if (!info || !info->is.known || !info->fixed || !info->is.trivial || info->is.address_only)
            return false;
        const Ty *const *parts = NULL;
        uint32_t count = 0;
        if (!tl_parts(cx, t, gen, &parts, &count) || count != 1) return false;
        uint32_t off = 0;
        if (!tl_field_offset(cx, t, NULL, 0, gen, &off) || off != 0) return false;
        uint32_t sz = 0;
        if (!unwrap_fp_ty(cx, gen, parts[0], depth + 1, &sz) || info->size != sz) return false;
        if (out_size) *out_size = sz;
        return true;
    }
    return false;
}

bool em_regalloc_is_int1(const EmFn *e, const IrValue *v) {
    if (!v || v->is_addr || !v->ty) return false;
    uint32_t bits = 0;
    return unwrap_scalar_ty(e ? e->cx : NULL, (e && e->f) ? e->f->generics : NULL, v->ty, 0, &bits) && bits == 1;
}

bool em_is_scalar_fp_type(const EmFn *e, const Ty *t, uint32_t *out_size) {
    if (!t) return false;
    return unwrap_fp_ty(e ? e->cx : NULL, (e && e->f) ? e->f->generics : NULL, t, 0, out_size);
}

void em_regalloc_mov(EmFn *e, int dst, int src) {
    if (dst == src) return;
    em_word(e, 0xaa0003e0u | ((uint32_t)src << 16) | (uint32_t)dst);
}

void em_regalloc_zext(EmFn *e, int dst, int src, const IrValue *v, uint32_t size) {
    if (em_regalloc_is_int1(e, v)) {
        em_word(e, 0x12000000u | ((uint32_t)src << 5) | (uint32_t)dst); /* and wD, wS, #1 */
    } else if (size == 1) {
        em_word(e, 0x53001c00u | ((uint32_t)src << 5) | (uint32_t)dst); /* uxtb wD, wS */
    } else if (size == 2) {
        em_word(e, 0x53003c00u | ((uint32_t)src << 5) | (uint32_t)dst); /* uxth wD, wS */
    } else if (size == 4) {
        em_word(e, 0x2a0003e0u | ((uint32_t)src << 16) | (uint32_t)dst); /* mov wD, wS */
    } else {
        em_regalloc_mov(e, dst, src);
    }
}

void em_regalloc_fmov(EmFn *e, int dst, int src, uint32_t size) {
    if (dst == src) return;
    uint32_t op = (size == 8) ? 0x1e604000u : 0x1e204000u;
    em_word(e, op | ((uint32_t)src << 5) | (uint32_t)dst);
}

void em_regalloc_parallel_moves(EmFn *e, EmRegMove *moves, uint32_t count) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (moves[i].dst != moves[i].src) moves[n++] = moves[i];
    if (!n) return;
    while (n > 0) {
        uint32_t pick = n;
        for (uint32_t i = 0; i < n; ++i) {
            bool clobbers = false;
            for (uint32_t j = 0; j < n; ++j) {
                if (i != j && moves[j].src == moves[i].dst) { clobbers = true; break; }
            }
            if (!clobbers) { pick = i; break; }
        }
        if (pick < n) {
            em_regalloc_mov(e, moves[pick].dst, moves[pick].src);
            moves[pick] = moves[--n];
        } else {
            uint8_t saved = moves[0].dst;
            em_regalloc_mov(e, 14, saved);
            for (uint32_t j = 0; j < n; ++j)
                if (moves[j].src == saved) moves[j].src = 14;
        }
    }
}

static bool is_scalar_val(const EmFn *e, const IrValue *v) {
    if (!v || v->is_addr || v->id >= e->f->value_count) return false;
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_SLOT) return false;
    if (h->size != 1 && h->size != 2 && h->size != 4 && h->size != 8) return false;
    uint32_t bits = 0;
    if (!unwrap_scalar_ty(e->cx, e->f->generics, v->ty, 0, &bits)) return false;
    uint32_t expect = bits <= 8 ? 1u : bits / 8u;
    return h->size == expect;
}

/* An immutable, one-word borrow can pass through field projections
 * without a stack home. Its owner still has its ordinary lifetime.
 * Do not include consuming operations or instructions taking its address. */
static bool is_borrowed_word(const EmFn *e, const IrValue *v) {
    if (v->own != IR_GUARANTEED || v->is_addr || !v->def || v->id >= e->f->value_count ||
        e->homes[v->id].kind != EM_HOME_SLOT || e->homes[v->id].size != 8) return false;
    if (v->def->op != IR_BEGIN_BORROW_OP && v->def->op != IR_LOAD_BORROW_OP &&
        v->def->op != IR_STRUCT_EXTRACT_OP) return false;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    return t && t->is.known && !t->is.address_only && !t->is.trivial &&
           t->fixed && t->size == 8 && t->takable && !t->addressable;
}

static bool is_word_projection(const EmFn *e, const IrInst *i, const IrValue *v) {
    switch (i->op) {
    case IR_FIX_LIFETIME_OP: case IR_DEBUG_VALUE_OP: case IR_END_BORROW_OP:
    case IR_BEGIN_BORROW_OP: case IR_REF_TO_RAW_POINTER_OP: case IR_REF_ELEMENT_ADDR_OP:
        return true;
    case IR_REF_TAIL_ADDR_OP: {
        uint32_t offset;
        return em_object_tail_offset(e->cx, v->ty, i->at.ty, e->f->generics, &offset);
    }
    case IR_STRUCT_EXTRACT_OP: {
        uint32_t offset;
        return i->result_count == 1 && e->homes[i->results[0]->id].size == 8 &&
               tl_field_offset(e->cx, v->ty, i->at.decl, 0, e->f->generics, &offset) && offset == 0;
    }
    case IR_BUILTIN_OP:
        return ir_find_builtin(i->at.text) == IR_BI_BRIDGE_BITS &&
               i->operand_count == 1 && i->result_count == 1 &&
               v->id < e->f->value_count && i->results[0]->id < e->f->value_count &&
               e->homes[v->id].size == 8 && e->homes[i->results[0]->id].size == 8;
    default:
        return false;
    }
}

static bool is_scalar_alloc_stack(const EmFn *e, const IrValue *v) {
    if (!v || !v->is_addr || !v->def || v->def->op != IR_ALLOC_STACK_OP || v->id >= e->f->value_count)
        return false;
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_FRAME_ADDR) return false;
    if (h->size != 1 && h->size != 2 && h->size != 4 && h->size != 8) return false;
    uint32_t bits = 0;
    if (!unwrap_scalar_ty(e->cx, e->f->generics, v->ty, 0, &bits)) return false;
    uint32_t expect = bits <= 8 ? 1u : bits / 8u;
    return h->size == expect;
}

static bool is_scalar_fp_val(const EmFn *e, const IrValue *v) {
    if (!v || v->is_addr || v->id >= e->f->value_count) return false;
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_SLOT || (h->size != 4 && h->size != 8)) return false;
    uint32_t sz = 0;
    return unwrap_fp_ty(e->cx, e->f->generics, v->ty, 0, &sz) && h->size == sz;
}

static bool is_scalar_fp_alloc_stack(const EmFn *e, const IrValue *v) {
    if (!v || !v->is_addr || !v->def || v->def->op != IR_ALLOC_STACK_OP || v->id >= e->f->value_count)
        return false;
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_FRAME_ADDR || (h->size != 4 && h->size != 8)) return false;
    uint32_t sz = 0;
    return unwrap_fp_ty(e->cx, e->f->generics, v->ty, 0, &sz) && h->size == sz;
}

static bool is_trivial_val_ty(const EmFn *e, const IrValue *v) {
    if (!v || !v->ty) return false;
    const TlInfo *info = tl_info(e->cx, v->ty, e->f->generics);
    return info && info->is.known && info->fixed && info->is.trivial;
}

static bool is_allowed_builtin_op(const EmFn *e, const IrInst *i, bool is_def) {
    IrBuiltin id = ir_find_builtin(i->at.text);
    switch (id) {
    case IR_BI_COPY_ARRAY: case IR_BI_TAKE_ARRAY:
    case IR_BI_ASSIGN_COPY: case IR_BI_ASSIGN_TAKE:
        return !is_def && em_single_element_move(e, i);
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_SDIV: case IR_BI_UDIV: case IR_BI_SREM: case IR_BI_UREM:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
    case IR_BI_CMP:
    case IR_BI_TRUNC: case IR_BI_ZEXT: case IR_BI_SEXT:
    case IR_BI_TRUNC_OR: case IR_BI_ZEXT_OR: case IR_BI_SEXT_OR:
    case IR_BI_CTLZ: case IR_BI_CTTZ: case IR_BI_CTPOP: case IR_BI_BSWAP:
    case IR_BI_BITCAST: case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR:
    case IR_BI_ASSUME_NONNEG: case IR_BI_ASSUME_ALIGN: case IR_BI_EXPECT:
    case IR_BI_ASSERT_CONFIG: case IR_BI_IS_CONSTANT:
        return true;
    case IR_BI_BRIDGE_BITS:
        return i->operand_count == 1 && i->result_count == 1 &&
               i->operands[0]->id < e->f->value_count && i->results[0]->id < e->f->value_count &&
               e->homes[i->operands[0]->id].size == 8 &&
               e->homes[i->results[0]->id].size == 8;
    case IR_BI_FCMP: {
        if (!is_def || i->operand_count != 2 || i->result_count != 1) return false;
        uint32_t sz = 0;
        return em_is_scalar_fp_type(e, i->operands[0]->ty, &sz) &&
               (sz == 4 || sz == 8) &&
               e->homes[i->results[0]->id].size == 1;
    }
    case IR_BI_FP_TO_SI: case IR_BI_FP_TO_UI: {
        if (!is_def || i->operand_count != 1 || i->result_count != 1) return false;
        uint32_t sz = 0;
        /* em_builtin_fp.c emits fcvtzs/fcvtzu without narrow zero-extension. */
        return em_is_scalar_fp_type(e, i->operands[0]->ty, &sz) &&
               (sz == 4 || sz == 8) &&
               e->homes[i->results[0]->id].size == 8;
    }
    case IR_BI_SI_TO_FP: case IR_BI_UI_TO_FP: {
        if (is_def || i->operand_count != 1 || i->result_count != 1) return false;
        uint32_t sz = 0;
        return em_is_scalar_fp_type(e, i->results[0]->ty, &sz) &&
               (sz == 4 || sz == 8);
    }
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
        return !is_def;
    default:
        return false;
    }
}

static bool abi_scalar_x_arg(const AbiArg *a) {
    if (!a || a->temporary || a->count != 1) return false;
    if (a->spots[0].where != ABI_X || a->spots[0].reg >= 31 || a->spots[0].reg == 18) return false;
    if (a->pieces[0].cls == ABI_PAIR || a->pieces[0].size > 8 || a->pieces[0].offset != 0) return false;
    return true;
}

static bool abi_scalar_x_results(const AbiResults *r) {
    if (!r || r->indirect || r->count != 1 || r->piece_count != 1) return false;
    if (r->spots[0].where != ABI_X || r->spots[0].reg >= 31 || r->spots[0].reg == 18) return false;
    if (r->pieces[0].cls == ABI_PAIR || r->pieces[0].size > 8 || r->pieces[0].offset != 0) return false;
    return true;
}

static bool is_safe_edge_term(IrOp op) {
    return op == IR_BR_OP || op == IR_COND_BR_OP || op == IR_SWITCH_VALUE_OP || op == IR_SWITCH_ENUM_OP;
}

static bool is_allowed_def(EmFn *e, const IrValue *v, const bool *safe_bb_params) {
    if (!v->def) {
        const IrBlock *entry = e->f->blocks.items[0];
        for (uint32_t j = 0; j < entry->params.count; ++j) {
            if (entry->params.items[j] != v) continue;
            for (uint32_t aj = 0; aj < e->abi->arg_count; ++aj) {
                const AbiArg *a = &e->abi->args[aj];
                if (a->ir_index == j) return abi_scalar_x_arg(a);
            }
            return false;
        }
        for (uint32_t b = 1; b < e->f->blocks.count; ++b) {
            const IrBlock *bb = e->f->blocks.items[b];
            for (uint32_t j = 0; j < bb->params.count; ++j) {
                if (bb->params.items[j] == v) return safe_bb_params[bb->id];
            }
        }
        return false;
    }
    const IrInst *i = v->def;
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: {
        const Ty *ty = i->at.ty ? i->at.ty : v->ty;
        if (ty_is(ty, TY_BUILTIN) && sv_eq_cstr(ty->as.builtin, "IntLiteral")) return false;
        return !em_literal_all_inline_imm(e, i, v);
    }
    case IR_BUILTIN_OP:
        return is_allowed_builtin_op(e, i, true);
    case IR_MOVE_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_MARK_DEPENDENCE_OP: case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_COPY_VALUE_OP:
    case IR_REF_TO_RAW_POINTER_OP: case IR_ADDRESS_TO_POINTER_OP:
    case IR_IS_UNIQUE_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_DESTRUCTURE_TUPLE_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_STRUCT_EXTRACT_OP:
        return true;
    case IR_STRUCT_OP:
        return i->operand_count == 1 && is_scalar_val(e, v);
    case IR_ENUM_OP:
        return i->operand_count == 0 && is_word_enum_ty(e->cx, e->f->generics, v->ty, NULL);
    case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP:
        return i->operand_count >= 2 && is_scalar_val(e, v) &&
               tl_enum(e->cx, i->operands[0]->ty, e->f->generics) != NULL;
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0 || is_scalar_val(e, v);
    case IR_APPLY_OP: {
        if (em_can_fold_literal_apply(e, i)) return true;
        const AbiCall *c = em_call_plan(e, i);
        if (!c || c->is_c || c->may_throw || c->is_async || c->resume) return false;
        return abi_scalar_x_results(&c->results);
    }
    default:
        return false;
    }
}

static bool is_allowed_use(EmFn *e, const IrInst *i, const IrValue *v) {
    if (v->own == IR_GUARANTEED && i->op != IR_APPLY_OP && i->op != IR_BEGIN_APPLY_OP)
        return is_word_projection(e, i, v);
    uint32_t own = ir_own_operands(i);
    switch (i->op) {
    case IR_BUILTIN_OP:
        return is_allowed_builtin_op(e, i, false);
    case IR_MOVE_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_MARK_DEPENDENCE_OP: case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP:
    case IR_END_BORROW_OP: case IR_END_LIFETIME_OP:
    case IR_FIX_LIFETIME_OP: case IR_DEBUG_VALUE_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_INDEX_ADDR_OP:
    case IR_COND_FAIL_OP:
    case IR_STRUCT_OP: case IR_TUPLE_OP:
        return true;
    case IR_POINTER_TO_ADDRESS_OP:
        return i->operand_count == 1 && i->result_count == 1 &&
               e->homes[v->id].size == 8 &&
               i->results[0] && i->results[0]->id < e->f->value_count &&
               e->homes[i->results[0]->id].size == 8;
    case IR_STRUCT_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1 || !is_scalar_val(e, v)) return false;
        uint32_t off = 0;
        return tl_field_offset(e->cx, v->ty, i->at.decl, 0, e->f->generics, &off) && off == 0;
    }
    case IR_TUPLE_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1 || !is_scalar_val(e, v)) return false;
        uint32_t off = 0;
        return tl_field_offset(e->cx, v->ty, NULL, i->at.index, e->f->generics, &off) && off == 0;
    }
    case IR_STORE_OP:
        return i->operand_count >= 2 && i->operands[0] == v && i->operands[1] != v;
    case IR_ENUM_OP:
        return i->operand_count == 1 && i->operands[0] == v && is_scalar_val(e, v);
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
        return true;
    case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP:
        return i->operand_count >= 2 &&
               (i->operands[0] != v || is_word_enum_ty(e->cx, e->f->generics, v->ty, NULL));
    case IR_SWITCH_ENUM_OP: {
        if (i->operand_count < 1 || !i->at.succs) return false;
        if (i->operands[0] == v && !is_word_enum_ty(e->cx, e->f->generics, v->ty, NULL))
            return false;
        for (uint32_t s = 0; s < i->at.succ_count; ++s) {
            const IrSucc *sc = &i->at.succs[s];
            if (!sc->block || sc->block->params.count != sc->count) return false;
        }
        return true;
    }
    case IR_RETURN_OP:
        return abi_scalar_x_results(&e->abi->results);
    case IR_APPLY_OP:
    case IR_BEGIN_APPLY_OP:
    case IR_TRY_APPLY_OP: {
        if (i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i)) return false;
        const AbiCall *c = em_call_plan(e, i);
        if (!c || c->is_c || c->is_async || (c->resume != NULL) != (i->op == IR_BEGIN_APPLY_OP)) return false;
        if (i->op != IR_TRY_APPLY_OP && c->may_throw) return false;
        for (uint32_t k = 0; k < own; ++k) {
            if (i->operands[k] != v) continue;
            if (k == 0) return false;
            uint32_t ir_idx = k - 1;
            if (v->own == IR_GUARANTEED) {
                const IrSlotTy *param = c->applied ? ir_arg_slot(c->applied, ir_idx) : NULL;
                if (!param || param->conv != IR_IN_GUARANTEED) return false;
            }
            bool ok = false;
            for (uint32_t aj = 0; aj < c->arg_count; ++aj) {
                const AbiArg *a = &c->args[aj];
                if (a->ir_index == ir_idx) { ok = abi_scalar_x_arg(a); break; }
            }
            if (!ok) return false;
        }
        return true;
    }
    default:
        return false;
    }
}

typedef struct RaCross {
    IrInst *at, *last;
    bool reload;
    struct RaCross *next;
} RaCross;

typedef struct RaWork {
    IrValue **values;
    uint32_t *peak, *weights;
    uint32_t first, next, remaining;
} RaWork;

typedef struct RaCand {
    uint32_t vid;
    int score;
    bool is_slot;
    uint8_t pref_reg;
    uint32_t caller_forbid;
    RaCross *cold;
    uint32_t cold_cost, cold_count;
    uint32_t copies[RA_MAX_COPIES];
    uint32_t copy_w[RA_MAX_COPIES];
    uint32_t copy_count;
} RaCand;

static void add_copy_w(RaCand *cands, uint32_t a, uint32_t b, uint32_t w) {
    if (a == b || !w) return;
    if (w > 100000u) w = 100000u;
    RaCand *ca = &cands[a], *cb = &cands[b];
    bool seen = false;
    for (uint32_t k = 0; k < ca->copy_count; ++k) {
        if (ca->copies[k] == b) {
            if (ca->copy_w[k] < 100000000u - w) ca->copy_w[k] += w;
            seen = true;
            break;
        }
    }
    if (!seen && ca->copy_count < RA_MAX_COPIES) {
        ca->copies[ca->copy_count] = b;
        ca->copy_w[ca->copy_count] = w;
        ca->copy_count++;
    }
    seen = false;
    for (uint32_t k = 0; k < cb->copy_count; ++k) {
        if (cb->copies[k] == a) {
            if (cb->copy_w[k] < 100000000u - w) cb->copy_w[k] += w;
            seen = true;
            break;
        }
    }
    if (!seen && cb->copy_count < RA_MAX_COPIES) {
        cb->copies[cb->copy_count] = a;
        cb->copy_w[cb->copy_count] = w;
        cb->copy_count++;
    }
}

/* Strictly verifies an instruction never emits a call (direct, indirect, or runtime)
 * and never clobbers caller-saved registers x1..x8 (or d3..d7, d16..d31). */
static bool is_no_call_inst(const EmFn *e, const IrInst *i, bool for_fp) {
    switch (i->op) {
    case IR_FUNCTION_REF_OP:
        return i->result_count == 1 && i->results[0]->id < e->f->value_count &&
               e->homes[i->results[0]->id].kind == EM_HOME_NONE;
    case IR_ALLOC_STACK_OP:
        return i->result_count == 1 && i->results[0] &&
               i->results[0]->id < e->f->value_count &&
               e->homes[i->results[0]->id].kind == EM_HOME_FRAME_ADDR;
    case IR_DEALLOC_STACK_OP:
        return i->operand_count >= 1 && i->operands[0] &&
               i->operands[0]->id < e->f->value_count &&
               e->homes[i->operands[0]->id].kind == EM_HOME_FRAME_ADDR;
    case IR_END_ACCESS_OP: {
        const IrValue *v = i->operand_count ? i->operands[0] : NULL;
        return v && v->def && v->def->op == IR_BEGIN_ACCESS_OP &&
               !(v->def->at.flags & IR_F_DYNAMIC);
    }
    case IR_BEGIN_ACCESS_OP:
        return !(i->at.flags & IR_F_DYNAMIC);
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP:
    case IR_MARK_DEPENDENCE_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_BIND_MEMORY_OP:
    case IR_UNDEF_OP:
    case IR_COND_FAIL_OP:
    case IR_BR_OP:
    case IR_COND_BR_OP:
    case IR_SWITCH_VALUE_OP:
    case IR_RETURN_OP:
    case IR_UNREACHABLE_OP:
    case IR_INDEX_RAW_POINTER_OP:
    case IR_REF_TO_RAW_POINTER_OP:
    case IR_POINTER_TO_ADDRESS_OP:
    case IR_ADDRESS_TO_POINTER_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
        return true;
    case IR_COPY_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
    case IR_END_LIFETIME_OP:
        return i->operand_count >= 1 && is_trivial_val_ty(e, i->operands[0]);
    case IR_REF_ELEMENT_ADDR_OP: {
        uint32_t off;
        return em_object_offset(e->cx, i->operands[0]->ty, i->at.decl, e->f->generics, &off);
    }
    case IR_REF_TAIL_ADDR_OP: {
        uint32_t off;
        return em_object_tail_offset(e->cx, i->operands[0]->ty, i->at.ty, e->f->generics, &off);
    }
    case IR_STRUCT_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 &&
               tl_field_offset(e->cx, i->operands[0]->ty, i->at.decl, 0, e->f->generics, &off);
    }
    case IR_TUPLE_ELEMENT_ADDR_OP: {
        uint32_t off = 0;
        return i->operand_count >= 1 &&
               tl_field_offset(e->cx, i->operands[0]->ty, NULL, i->at.index, e->f->generics, &off);
    }
    case IR_INDEX_ADDR_OP: {
        if (!i->operand_count || !i->operands[0]) return false;
        const TlInfo *t = tl_info(e->cx, i->operands[0]->ty, e->f->generics);
        return t && t->is.known && t->fixed && t->stride;
    }
    case IR_INIT_ENUM_DATA_ADDR_OP:
        return true;
    case IR_ENUM_OP:
        return i->result_count == 1 && i->results[0] &&
               tl_enum(e->cx, i->results[0]->ty, e->f->generics) != NULL;
    case IR_INJECT_ENUM_ADDR_OP:
    case IR_UNCHECKED_ENUM_DATA_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_ENUM_DATA_ADDR_OP:
    case IR_SELECT_ENUM_OP:
    case IR_SELECT_ENUM_ADDR_OP:
    case IR_SWITCH_ENUM_OP:
    case IR_SWITCH_ENUM_ADDR_OP:
        return i->operand_count >= 1 && i->operands[0] &&
               tl_enum(e->cx, i->operands[0]->ty, e->f->generics) != NULL;
    case IR_LOAD_OP: case IR_STORE_OP: {
        if (i->at.flags & IR_F_TRIVIAL) return true;
        /* Taking or initializing a fixed, bitwise movable value emits
         * only a byte transfer. Copies and assignments can call out. */
        bool load = i->op == IR_LOAD_OP;
        if (!(i->at.flags & (load ? IR_F_TAKE : IR_F_INIT)) ||
            (i->at.flags & (IR_F_COPY | IR_F_ASSIGN)) ||
            (load ? !i->result_count : !i->operand_count)) return false;
        const IrValue *v = load ? i->results[0] : i->operands[0];
        const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
        return t && t->is.known && t->fixed && t->takable;
    }
    case IR_LOAD_BORROW_OP:
        return i->result_count == 1 && i->results[0] &&
               i->results[0]->id < e->f->value_count &&
               e->homes[i->results[0]->id].size <= 8u;
    case IR_GLOBAL_ADDR_OP: {
        const IrGlobal *g = i->at.global;
        if (!g || g->is_tls || g->is_declaration) return false;
        const TlInfo *info = tl_info(e->cx, g->ty, e->f->generics);
        return info && info->is.known && info->fixed;
    }
    case IR_APPLY_OP:
        return em_can_fold_literal_apply(e, i);
    case IR_BUILTIN_OP: {
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (id == IR_BI_NONE || (ir_builtins[id].flags & IR_BIF_CALL) != 0)
            return em_single_element_move(e, i) != 0;
        if (id == IR_BI_STACK_ALLOC || id == IR_BI_STACK_ALLOC_U) return false;
        if (id == IR_BI_FP_DOT || id == IR_BI_FP_MATVEC || id == IR_BI_FP_AFFINE_MAP)
            return false;
        if (for_fp && (id == IR_BI_FP_RECPE || id == IR_BI_FP_RECPS || id == IR_BI_FP_RSQRTE ||
                       id == IR_BI_FP_RSQRTS))
            return false;
        return true;
    }
    default:
        return false;
    }
}

static bool abi_uses_reg(const AbiCall *abi, uint8_t reg) {
    if (!abi) return false;
    if (reg == 21u && abi->status_spot.where == ABI_X && abi->status_spot.reg == 21u)
        return true;
    for (uint32_t j = 0; j < abi->arg_count; ++j) {
        const AbiArg *a = &abi->args[j];
        if (reg == 20u && a->kind == ABI_ARG_CONTEXT) return true;
        if (reg == 21u && a->kind == ABI_ARG_ERROR_ADDRESS) return true;
        if (!a->spots || !a->pieces) continue;
        for (uint32_t k = 0; k < a->count; ++k) {
            if (a->spots[k].where != ABI_X) continue;
            if (a->spots[k].reg == reg) return true;
            if (a->pieces[k].cls == ABI_PAIR && a->spots[k].reg + 1u == reg) return true;
        }
    }
    if (!abi->results.indirect && abi->results.spots && abi->results.pieces) {
        for (uint32_t k = 0; k < abi->results.piece_count; ++k) {
            if (abi->results.spots[k].where != ABI_X) continue;
            if (abi->results.spots[k].reg == reg) return true;
            if (abi->results.pieces[k].cls == ABI_PAIR && abi->results.spots[k].reg + 1u == reg) return true;
        }
    }
    return false;
}

static bool is_single_mov_u64(uint64_t v) {
    unsigned zeros = 0u, ones = 0u;
    for (unsigned k = 0; k < 4u; ++k) {
        uint16_t h = (uint16_t)(v >> (k * 16u));
        zeros += (h == 0u);
        ones += (h == UINT16_MAX);
    }
    if (zeros >= 3u || ones >= 3u) return true;
    /* A logical immediate repeats a power-of-two element containing
     * one circular run of ones. Each repetition has two transitions. */
    unsigned changes = (unsigned)__builtin_popcountll(v ^ ((v << 1) | (v >> 63)));
    if (changes == 2) return true;
    if (changes < 2 || (changes & (changes - 1u))) return false;
    unsigned width = 128u / changes;
    return v == ((v << width) | (v >> (64u - width)));
}

static bool parse_int_lit_u64(StrView lit, uint64_t *out) {
    if (!lit.ptr || !lit.len || lit.len > 22u) return false;
    bool neg = false;
    uint32_t idx = 0u;
    if (lit.ptr[0] == '-') {
        neg = true;
        idx = 1u;
        if (idx >= lit.len) return false;
    }
    uint64_t v = 0u;
    if (idx + 2u <= lit.len && lit.ptr[idx] == '0' &&
        (lit.ptr[idx + 1u] == 'x' || lit.ptr[idx + 1u] == 'X')) {
        idx += 2u;
        if (idx >= lit.len) return false;
        for (; idx < lit.len; ++idx) {
            char c = lit.ptr[idx];
            if (c == '_') continue;
            uint64_t d;
            if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
            else return false;
            if (v > (UINT64_MAX >> 4)) return false;
            v = (v << 4) | d;
        }
    } else {
        for (; idx < lit.len; ++idx) {
            char c = lit.ptr[idx];
            if (c == '_') continue;
            if (c < '0' || c > '9') return false;
            uint64_t d = (uint64_t)(c - '0');
            if (v > (UINT64_MAX - d) / 10u) return false;
            v = v * 10u + d;
        }
    }
    *out = neg ? (0u - v) : v;
    return true;
}

static bool is_pure_remat_int_val(const EmFn *e, const IrValue *v, bool *is_cheap_out) {
    if (is_cheap_out) *is_cheap_out = false;
    if (!v || !v->def) return false;
    const IrInst *d = v->def;
    /* Unwrap 1-field trivial struct wrappers (e.g. Int(0), UInt64(0)). */
    for (int depth = 0; depth < 3 && d && d->op == IR_STRUCT_OP && d->operand_count == 1; ++depth) {
        v = d->operands[0];
        d = v ? v->def : NULL;
    }
    if (!d) return false;
    if (d->op == IR_ENUM_OP && d->operand_count == 0) {
        if (is_cheap_out) *is_cheap_out = true;
        return true;
    }
    if (d->op == IR_FUNCTION_REF_OP) {
        if (is_cheap_out) *is_cheap_out = true;
        return true;
    }
    if (d->op == IR_INTEGER_LITERAL_OP) {
        uint64_t lv = 0u;
        if (parse_int_lit_u64(d->at.text, &lv)) {
            if (is_cheap_out) *is_cheap_out = is_single_mov_u64(lv);
        }
        return true;
    }
    /* Invariant frame address directly rooted at alloc_stack (zero-side-effect sp+imm). */
    if (e && v->is_addr &&
        (d->op == IR_ALLOC_STACK_OP ||
         ((d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
          d->operand_count >= 1 && d->operands[0] && d->operands[0]->def &&
          d->operands[0]->def->op == IR_ALLOC_STACK_OP) ||
         (d->op == IR_INDEX_ADDR_OP && d->operand_count == 2 &&
          d->operands[0] && d->operands[0]->def && d->operands[0]->def->op == IR_ALLOC_STACK_OP &&
          d->operands[1] && d->operands[1]->def && d->operands[1]->def->op == IR_INTEGER_LITERAL_OP))) {
        if (is_cheap_out) *is_cheap_out = true;
        return true;
    }
    return false;
}

static bool is_fp_imm8(uint64_t bits, uint32_t size) {
    if (size == 8u) {
        if ((bits << 1) == 0u) return true;
        uint32_t exp = (uint32_t)((bits >> 52) & 0x7ffu);
        uint64_t frac = bits & ((UINT64_C(1) << 52) - 1u);
        if ((frac & ((UINT64_C(1) << 48) - 1u)) != 0u) return false;
        return exp >= 0x3fcu && exp <= 0x403u;
    }
    if (size == 4u) {
        uint32_t b = (uint32_t)bits;
        if ((b << 1) == 0u) return true;
        uint32_t exp = (b >> 23) & 0xffu;
        uint32_t frac = b & ((1u << 23) - 1u);
        if ((frac & ((1u << 19) - 1u)) != 0u) return false;
        return exp >= 0x7cu && exp <= 0x83u;
    }
    return false;
}

static bool is_pure_remat_fp_val(const EmFn *e, const IrValue *v, bool *is_cheap_out) {
    if (is_cheap_out) *is_cheap_out = false;
    if (!v || !v->def) return false;
    const IrInst *d = v->def;
    for (int depth = 0; depth < 3 && d; ++depth) {
        if (d->op == IR_FLOAT_LITERAL_OP) {
            uint32_t sz = (e && v->id < e->f->value_count) ? e->homes[v->id].size : 8u;
            if (is_cheap_out) *is_cheap_out = is_fp_imm8(d->at.number, sz);
            return true;
        }
        if (d->op == IR_STRUCT_OP && d->operand_count == 1) {
            v = d->operands[0];
            d = v ? v->def : NULL;
            continue;
        }
        if (d->op == IR_APPLY_OP && ir_own_operands(d) == 3u &&
            d->operands[1] && d->operands[1]->def &&
            d->operands[1]->def->op == IR_FLOAT_LITERAL_OP &&
            e && em_can_fold_literal_apply(e, d)) {
            uint32_t sz = (v->id < e->f->value_count) ? e->homes[v->id].size : 8u;
            if (is_cheap_out) *is_cheap_out = is_fp_imm8(d->operands[1]->def->at.number, sz);
            return true;
        }
        break;
    }
    return false;
}

static bool is_coalesce_builtin(const IrInst *i, bool *comm) {
    if (!i || i->op != IR_BUILTIN_OP || i->result_count != 1 || i->operand_count < 1) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    switch (id) {
    case IR_BI_ADD: case IR_BI_MUL: case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
        if (comm) *comm = true;
        return i->operand_count == 2;
    case IR_BI_SUB: case IR_BI_SHL: case IR_BI_LSHR: case IR_BI_ASHR:
    case IR_BI_SDIV: case IR_BI_UDIV: case IR_BI_SREM: case IR_BI_UREM:
        if (comm) *comm = false;
        return i->operand_count == 2;
    default:
        return false;
    }
}

static bool same_scalar_rep(EmFn *e, const IrValue *a, const IrValue *b) {
    if (!a || !b || a->id >= e->f->value_count || b->id >= e->f->value_count) return false;
    if (e->homes[a->id].size != e->homes[b->id].size) return false;
    return em_regalloc_is_int1(e, a) == em_regalloc_is_int1(e, b);
}

static void compute_loop_weights(Arena *a, const IrFunc *f, uint32_t nb, const uint32_t *bb_idx, uint32_t *weights) {
    for (uint32_t i = 0; i < nb; ++i) weights[i] = 1;
    if (nb <= 1) return;
    /* Cap dominator matrix work on very large CFGs so compile time stays bounded. */
    if (nb > 512) {
        for (uint32_t b = 0; b < nb; ++b) {
            const IrInst *term = f->blocks.items[b]->last;
            if (!term || !term->at.succs) continue;
            for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                const IrBlock *to = term->at.succs[s].block;
                if (!to || to->id >= f->block_count) continue;
                uint32_t ti = bb_idx[to->id];
                if (ti < nb && ti <= b) {
                    for (uint32_t k = ti; k <= b; ++k)
                        if (weights[k] < 10) weights[k] = 10;
                }
            }
        }
        return;
    }
    BitMat dom = bm_new(a, nb, nb);
    uint32_t bw = dom.words;
    bs_set(bm_row(&dom, 0), 0);
    for (uint32_t i = 1; i < nb; ++i) {
        uint64_t *r = bm_row(&dom, i);
        for (uint32_t j = 0; j < nb; ++j) bs_set(r, j);
    }
    uint32_t *pred_count = ONE_NEW_N(a, uint32_t, nb);
    uint32_t *pred_cap = ONE_NEW_N(a, uint32_t, nb);
    uint32_t **preds = ONE_NEW_N(a, uint32_t *, nb);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *term = f->blocks.items[b]->last;
        if (!term || !term->at.succs) continue;
        for (uint32_t s = 0; s < term->at.succ_count; ++s) {
            const IrBlock *to = term->at.succs[s].block;
            if (!to || to->id >= f->block_count) continue;
            uint32_t ti = bb_idx[to->id];
            if (ti >= nb) continue;
            if (pred_count[ti] == pred_cap[ti]) {
                uint32_t nc = pred_cap[ti] ? pred_cap[ti] * 2 : 4;
                uint32_t *np = ONE_NEW_N(a, uint32_t, nc);
                if (pred_count[ti]) memcpy(np, preds[ti], pred_count[ti] * sizeof(uint32_t));
                preds[ti] = np;
                pred_cap[ti] = nc;
            }
            preds[ti][pred_count[ti]++] = b;
        }
    }
    uint64_t *nd = ONE_NEW_N(a, uint64_t, bw);
    for (uint32_t iter = 0; iter < 64; ++iter) {
        bool ch = false;
        for (uint32_t b = 1; b < nb; ++b) {
            if (!pred_count[b]) continue;
            bs_copy(nd, bm_crow(&dom, preds[b][0]), bw);
            for (uint32_t p = 1; p < pred_count[b]; ++p) {
                const uint64_t *pd = bm_crow(&dom, preds[b][p]);
                for (uint32_t w = 0; w < bw; ++w) nd[w] &= pd[w];
            }
            bs_set(nd, b);
            uint64_t *cur = bm_row(&dom, b);
            if (!bs_eq(nd, cur, bw)) { bs_copy(cur, nd, bw); ch = true; }
        }
        if (!ch) break;
    }
    uint32_t *depth = ONE_NEW_N(a, uint32_t, nb);
    uint32_t *stack = ONE_NEW_N(a, uint32_t, nb);
    bool *in_loop = ONE_NEW_N(a, bool, nb);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *term = f->blocks.items[b]->last;
        if (!term || !term->at.succs) continue;
        for (uint32_t s = 0; s < term->at.succ_count; ++s) {
            const IrBlock *to = term->at.succs[s].block;
            if (!to || to->id >= f->block_count) continue;
            uint32_t h = bb_idx[to->id];
            if (h >= nb || !bs_get(bm_crow(&dom, b), h)) continue;
            memset(in_loop, 0, nb * sizeof(bool));
            in_loop[h] = true;
            uint32_t sp = 0;
            if (b != h) { in_loop[b] = true; stack[sp++] = b; }
            while (sp) {
                uint32_t cur = stack[--sp];
                for (uint32_t p = 0; p < pred_count[cur]; ++p) {
                    uint32_t pr = preds[cur][p];
                    if (!in_loop[pr]) { in_loop[pr] = true; stack[sp++] = pr; }
                }
            }
            for (uint32_t k = 0; k < nb; ++k)
                if (in_loop[k] && depth[k] < 4) depth[k]++;
        }
    }
    static const uint32_t kW[5] = {1, 10, 100, 1000, 10000};
    for (uint32_t k = 0; k < nb; ++k) weights[k] = kW[depth[k]];

    /* A slow arm can include argument setup and cleanup blocks. Follow
     * single-entry straight lines to the first join. Never cool a latch,
     * the continuation itself or either side of a pair of calling arms. */
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *t = f->blocks.items[b]->last;
        if (!depth[b] || !t || t->op != IR_COND_BR_OP || t->at.succ_count != 2) continue;
        enum { MAX_ARM = 8 };
        uint32_t arm[2][MAX_ARM], count[2] = {0}, join[2] = {nb, nb};
        bool calls[2] = {false}, trap[2] = {false};
        for (unsigned s = 0; s < 2; ++s) {
            const IrBlock *cur = t->at.succs[s].block;
            while (cur && cur->id < f->block_count) {
                uint32_t k = bb_idx[cur->id];
                if (k >= nb || k == b || bs_get(bm_crow(&dom, b), k)) break;
                if (pred_count[k] > 1) { join[s] = k; break; }
                if (count[s] == MAX_ARM || !cur->last || depth[k] > depth[b]) break;
                arm[s][count[s]++] = k;
                for (const IrInst *i = cur->first; i; i = i->next) {
                    if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP ||
                        i->op == IR_BEGIN_APPLY_OP || i->op == IR_IS_UNIQUE_OP ||
                        (i->op == IR_BUILTIN_OP &&
                         (ir_builtins[ir_find_builtin(i->at.text)].flags & IR_BIF_CALL)))
                        calls[s] = true;
                }
                if (cur->last->op == IR_UNREACHABLE_OP) trap[s] = true;
                if (cur->last->op != IR_BR_OP || cur->last->at.succ_count != 1) break;
                const IrBlock *next = cur->last->at.succs[0].block;
                if (next && next->id < f->block_count && bb_idx[next->id] < nb &&
                    bs_get(bm_crow(&dom, k), bb_idx[next->id])) break;
                cur = next;
            }
        }
        for (unsigned s = 0; s < 2; ++s) {
            if (trap[1 - s]) continue;
            if (!trap[s] && (!calls[s] || calls[1 - s] ||
                             join[s] >= nb || join[s] != join[1 - s])) continue;
            for (uint32_t k = 0; k < count[s]; ++k) weights[arm[s][k]] = 1;
        }
    }

    /* A cached test branches directly to the common successor. The
     * alternative computes and caches the test, then retries that same
     * successor or takes a dedicated fallback. */
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *t = f->blocks.items[b]->last;
        if (!depth[b] || !t || t->op != IR_COND_BR_OP || t->at.succ_count != 2 || !t->operand_count) continue;
        const IrInst *load = t->operands[0]->def;
        if (!load || load->block != t->block || load->operand_count != 1 || load->op != IR_LOAD_OP ||
            !(load->at.flags & IR_F_TRIVIAL) || !load->operands[0]->def ||
            load->operands[0]->def->op != IR_ALLOC_STACK_OP) continue;
        const IrBlock *hot = t->at.succs[0].block, *test = t->at.succs[1].block;
        if (!hot || !test || !hot->last || !test->last || test->id >= f->block_count) continue;
        uint32_t k = bb_idx[test->id];
        if (k >= nb || depth[k] > depth[b] || pred_count[k] != 1 || bs_get(bm_crow(&dom, b), k) ||
            test->last->op != IR_COND_BR_OP || !test->last->operand_count || test->last->at.succ_count != 2 ||
            test->last->at.succs[0].block != hot) continue;
        const IrInst *saved = test->last->prev;
        if (!saved || saved->op != IR_STORE_OP || saved->operand_count != 2 ||
            !(saved->at.flags & IR_F_TRIVIAL) || saved->operands[0] != test->last->operands[0] ||
            saved->operands[1] != load->operands[0] || !saved->operands[0]->def ||
            saved->operands[0]->def->block != test) continue;
        weights[k] = 1;
        const IrBlock *fallback = test->last->at.succs[1].block;
        if (!fallback || !fallback->last || fallback->id >= f->block_count) continue;
        uint32_t j = bb_idx[fallback->id];
        if (j < nb && depth[j] <= depth[b] && pred_count[j] == 1 && !bs_get(bm_crow(&dom, k), j) &&
            hot->last->op == IR_BR_OP && fallback->last->op == IR_BR_OP &&
            hot->last->at.succ_count == 1 && fallback->last->at.succ_count == 1 &&
            fallback->last->at.succs[0].block == hot->last->at.succs[0].block)
            weights[j] = 1;
    }
}

/* Keep the optimized body immutable. The frame, register allocator and
 * emitter share a short-lived copy with the original block and value ids.
 * Only instructions, edges and values are mutable here. */
static void ra_insert(IrBlock *bb, IrInst *before, IrInst *i) {
    i->block = bb;
    i->prev = before ? before->prev : bb->last;
    i->next = before;
    if (i->prev) i->prev->next = i;
    else bb->first = i;
    if (before) before->prev = i;
    else bb->last = i;
}

static IrValue **ra_copy_values(Arena *a, IrValue **map, IrBlock *bb, IrInst *i,
                                IrValue *const *src, uint32_t count) {
    if (!count || !src) return NULL;
    IrValue **dst = ONE_NEW_N(a, IrValue *, count);
    for (uint32_t k = 0; k < count; ++k) {
        if (!src[k] || src[k]->id >= bb->func->value_count || map[src[k]->id]) return NULL;
        IrValue *v = ONE_NEW(a, IrValue);
        *v = *src[k];
        v->block = bb;
        v->def = i;
        v->uses = 0;
        map[v->id] = dst[k] = v;
    }
    return dst;
}

static IrFunc *ra_copy_body(Arena *a, const IrFunc *src, IrValue **map, const uint32_t *idx) {
    IrFunc *f = ONE_NEW(a, IrFunc);
    *f = *src;
    f->blocks.items = ONE_NEW_N(a, IrBlock *, f->blocks.count);
    f->blocks.cap = f->blocks.count;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        const IrBlock *old = src->blocks.items[b];
        IrBlock *bb = f->blocks.items[b] = ONE_NEW(a, IrBlock);
        bb->func = f;
        bb->id = old->id;
        bb->params.cap = bb->params.count = old->params.count;
        bb->params.items = ra_copy_values(a, map, bb, NULL, old->params.items, old->params.count);
        if (bb->params.count && !bb->params.items) return NULL;
        for (const IrInst *d = old->first; d; d = d->next) {
            IrInst *i = ONE_NEW(a, IrInst);
            *i = *d;
            ra_insert(bb, NULL, i);
            i->results = ra_copy_values(a, map, bb, i, d->results, d->result_count);
            if (i->result_count && !i->results) return NULL;
        }
    }
    if (src->self_from) {
        if (src->self_from->id >= f->value_count || !map[src->self_from->id]) return NULL;
        f->self_from = map[src->self_from->id];
    }
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->operand_count) {
                IrValue **old = i->operands;
                i->operands = ONE_NEW_N(a, IrValue *, i->operand_count);
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    if (!old || !old[k] || old[k]->id >= f->value_count) return NULL;
                    IrValue *v = map[old[k]->id];
                    if (!v) return NULL;
                    i->operands[k] = v;
                    v->uses++;
                }
            }
            if (!i->at.succ_count) continue;
            IrSucc *old = i->at.succs;
            if (!old || i != bb->last) return NULL;
            i->at.succs = ONE_NEW_N(a, IrSucc, i->at.succ_count);
            for (uint32_t k = 0; k < i->at.succ_count; ++k) {
                IrBlock *to = f->blocks.items[idx[old[k].block->id]];
                i->at.succs[k] = old[k];
                i->at.succs[k].block = to;
                *ONE_PUSH(a, &to->preds) = bb;
            }
        }
    }
    return f;
}

static bool ra_literal(const IrValue *v) {
    const IrInst *d = v->def;
    if (!d || d->operand_count || d->result_count != 1 || !v->ty ||
        v->is_addr || !ty_is(v->ty, TY_BUILTIN)) return false;
    uint64_t bits;
    uint32_t size;
    if (d->op == IR_INTEGER_LITERAL_OP)
        return unwrap_scalar_ty(NULL, NULL, v->ty, 0, NULL) &&
               parse_int_lit_u64(d->at.text, &bits) && is_single_mov_u64(bits);
    return d->op == IR_FLOAT_LITERAL_OP && unwrap_fp_ty(NULL, NULL, v->ty, 0, &size) &&
           is_fp_imm8(d->at.number, size);
}

/* Only extend a base that is already shared, or is a frame address.
 * Recreate the constant index too, so folding sees a local expression. */
static bool ra_offset(EmFn *e, const IrInst *d) {
    if (!d->operand_count) return false;
    const IrValue *base = d->operands[0], *out = d->results[0];
    IrBuiltin op = d->op == IR_BUILTIN_OP ? ir_find_builtin(d->at.text) : IR_BI_NONE;
    if (d->op == IR_STRUCT_OP || op == IR_BI_INT_TO_PTR)
        return d->operand_count == 1 && out->own == IR_NONE && ra_literal(base) &&
               (unwrap_scalar_ty(e->cx, e->f->generics, out->ty, 0, NULL) ||
                (d->op == IR_STRUCT_OP && base->def->op == IR_FLOAT_LITERAL_OP && !base->def->at.number &&
                 unwrap_fp_ty(e->cx, e->f->generics, out->ty, 0, NULL)));
    bool affine = op == IR_BI_ADD || op == IR_BI_SUB;
    if (!affine && d->op != IR_INDEX_ADDR_OP && d->op != IR_INDEX_RAW_POINTER_OP &&
        d->op != IR_STRUCT_ELEMENT_ADDR_OP && d->op != IR_TUPLE_ELEMENT_ADDR_OP &&
        d->op != IR_ADDRESS_TO_POINTER_OP && d->op != IR_POINTER_TO_ADDRESS_OP) return false;
    if (base->uses == 1 && (!base->def || base->def->op != IR_ALLOC_STACK_OP)) return false;
    if (d->op == IR_ADDRESS_TO_POINTER_OP)
        return d->operand_count == 1 && base->def && base->def->op == IR_ALLOC_STACK_OP;
    if (d->op == IR_POINTER_TO_ADDRESS_OP)
        return d->operand_count == 1 && !base->is_addr && base->own == IR_NONE;
    if (d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP) {
        uint32_t off;
        return d->operand_count == 1 &&
               tl_field_offset(e->cx, base->ty, d->at.decl, d->at.index, e->f->generics, &off) &&
               off <= 4095;
    }
    uint64_t off;
    if (d->operand_count != 2 || !ra_literal(d->operands[1]) ||
        d->operands[1]->def->op != IR_INTEGER_LITERAL_OP ||
        !parse_int_lit_u64(d->operands[1]->def->at.text, &off)) return false;
    if (off >> 63) off = 0u - off;
    if (affine)
        return out->uses <= base->uses && out->own == IR_NONE && unwrap_scalar_ty(NULL, NULL, out->ty, 0, NULL) &&
               (off <= 4095 || (!(off & 4095u) && (off >> 12) <= 4095));
    if (d->op == IR_INDEX_RAW_POINTER_OP) return off <= 4095;
    const TlInfo *t = tl_info(e->cx, base->ty, e->f->generics);
    return t && t->is.known && t->fixed && t->stride && off <= 4095 / t->stride;
}

/* A bounds check often keeps a separate bit live alongside its base
 * pointer. Rebuild the comparison at the guard so both the address and
 * the check can use one live pointer across the loop. */
static bool ra_pointer_bits(const IrValue *v) {
    const IrInst *d = v->def;
    return d && d->op == IR_BUILTIN_OP && d->operand_count == 1 && d->result_count == 1 &&
           ir_find_builtin(d->at.text) == IR_BI_PTR_TO_INT && d->operands[0]->own == IR_NONE;
}

/* A comparison with a cheap literal can be folded into the branch.
 * Prefer this when the other operand already has more uses than the
 * boolean, or a pointer conversion can be rebuilt from a shared base. */
static bool ra_guard(const IrInst *d) {
    if (d->op != IR_BUILTIN_OP || d->operand_count != 2 ||
        ir_find_builtin(d->at.text) != IR_BI_CMP || !ra_literal(d->operands[1])) return false;
    const IrValue *x = d->operands[0];
    if (ra_pointer_bits(x)) return x->def->operands[0]->uses > 1;
    return x->own == IR_NONE && x->uses > d->results[0]->uses &&
           unwrap_scalar_ty(NULL, NULL, x->ty, 0, NULL);
}

static IrValue *ra_repeat(Arena *a, IrFunc *f, IrInst *before, const IrInst *d) {
    IrInst *i = ONE_NEW(a, IrInst);
    *i = *d;
    if (d->operand_count) {
        i->operands = ONE_NEW_N(a, IrValue *, d->operand_count);
        if ((d->operand_count == 1 && ra_literal(d->operands[0])) ||
            (ra_pointer_bits(d->operands[0]) && ra_guard(d)))
            i->operands[0] = ra_repeat(a, f, before, d->operands[0]->def);
        else {
            i->operands[0] = d->operands[0];
            i->operands[0]->uses++;
        }
        if (d->operand_count == 2)
            i->operands[1] = ra_repeat(a, f, before, d->operands[1]->def);
    }
    IrValue *v = ONE_NEW(a, IrValue);
    *v = *d->results[0];
    v->def = i;
    v->block = before->block;
    v->id = f->value_count++;
    v->uses = 1;
    IrValue **out = ONE_NEW(a, IrValue *);
    *out = v;
    i->results = out;
    ra_insert(before->block, before, i);
    return v;
}

static void ra_drop_dead(IrInst *d) {
    if (d->prev) d->prev->next = d->next;
    else d->block->first = d->next;
    if (d->next) d->next->prev = d->prev;
    else d->block->last = d->prev;
    for (uint32_t k = 0; k < d->operand_count; ++k) {
        IrValue *v = d->operands[k];
        if (!--v->uses && (ra_literal(v) || ra_pointer_bits(v))) ra_drop_dead(v->def);
    }
}

/* Keep a checked operation and its plain result adjacent with identical
 * operands. Rebuilding a literal between them loses the direct flag
 * branch and forces an overflow tuple through memory. */
static IrInst *ra_checked_peer(IrInst *i) {
    IrInst *p = i->next;
    if (i->op != IR_BUILTIN_OP || i->operand_count != 3 || !p ||
        p->op != IR_BUILTIN_OP || p->operand_count != 2) return NULL;
    IrBuiltin plain;
    switch (ir_find_builtin(i->at.text)) {
    case IR_BI_SADD_O: case IR_BI_UADD_O: plain = IR_BI_ADD; break;
    case IR_BI_SSUB_O: case IR_BI_USUB_O: plain = IR_BI_SUB; break;
    case IR_BI_SMUL_O: case IR_BI_UMUL_O: plain = IR_BI_MUL; break;
    default: return NULL;
    }
    if (ir_find_builtin(p->at.text) != plain) return NULL;
    if (p->operands[0] == i->operands[0] && p->operands[1] == i->operands[1]) return p;
    if (plain == IR_BI_SUB || p->operands[0] != i->operands[1] ||
        p->operands[1] != i->operands[0]) return NULL;
    p->operands[0] = i->operands[0];
    p->operands[1] = i->operands[1];
    return p;
}

/* A loop-invariant overflow bit can be checked on the incoming
 * edge instead of living across the loop. Follow only an unconditional
 * transfer and operations which cannot trap or observe memory. */
static void ra_close_guard(EmFn *e, IrInst *checked, IrInst *plain) {
    IrInst *flag = plain->next;
    if (checked->result_count != 1 || checked->results[0]->uses != 1 || !flag ||
        flag->op != IR_TUPLE_EXTRACT_OP || flag->at.index != 1 || flag->operand_count != 1 ||
        flag->operands[0] != checked->results[0] || flag->result_count != 1 ||
        flag->results[0]->uses != 1) return;
    IrInst *p = flag->next;
    bool edge = false;
    for (unsigned step = 0; p && step < 8; ++step) {
        if (p->op == IR_COND_FAIL_OP) {
            if (p == flag->next || p->operand_count != 1 || p->operands[0] != flag->results[0] ||
                p->result_count || !p->next) return;
            if (p->prev) p->prev->next = p->next;
            else p->block->first = p->next;
            p->next->prev = p->prev;
            ra_insert(checked->block, flag->next, p);
            return;
        }
        if (!edge && p->op == IR_BR_OP && p->at.succ_count == 1 && p->at.succs[0].block &&
            p->at.succs[0].block != checked->block) {
            p = p->at.succs[0].block->first;
            edge = true;
            continue;
        }
        if (p->op == IR_STRUCT_EXTRACT_OP || p->op == IR_TUPLE_EXTRACT_OP) {
            uint32_t off;
            if (p->operand_count != 1 || p->result_count != 1 || p->results[0]->own == IR_OWNED ||
                !tl_field_offset(e->cx, p->operands[0]->ty, p->at.decl, p->at.index, e->f->generics, &off))
                return;
        } else if (p->op == IR_BUILTIN_OP) {
            IrBuiltin op = ir_find_builtin(p->at.text);
            if (op != IR_BI_ADD && op != IR_BI_SUB && op != IR_BI_MUL && op != IR_BI_SHL) return;
        } else if (p->op != IR_INTEGER_LITERAL_OP && p->op != IR_DEBUG_VALUE_OP &&
                   p->op != IR_INDEX_RAW_POINTER_OP) return;
        p = p->next;
    }
}

/* A select of wrapped integer literals can share one wrapper after
 * the choice. This exposes the existing raw tag selection and keeps
 * its alternative values out of the loop's live-in set. */
static void ra_select_literals(EmFn *e, IrInst *i) {
    if (i->operand_count < 3 || i->result_count != 1 || i->at.case_count + 1 != i->operand_count) return;
    IrValue *result = i->results[0];
    if (result->is_addr || result->own != IR_NONE ||
        !unwrap_scalar_ty(e->cx, e->f->generics, result->ty, 0, NULL)) return;
    const Ty *type = NULL;
    for (uint32_t k = 1; k < i->operand_count; ++k) {
        const IrValue *v = i->operands[k];
        const IrInst *d = v->def;
        if (v->ty != result->ty || v->own != IR_NONE || !d || d->op != IR_STRUCT_OP ||
            d->operand_count != 1 || !ra_literal(d->operands[0])) return;
        const Ty *t = d->operands[0]->ty;
        if ((type && type != t) || (!sv_eq_cstr(t->as.builtin, "Int32") &&
                                    !sv_eq_cstr(t->as.builtin, "Int64"))) return;
        type = t;
    }
    Arena *a = e->cx->scratch;
    IrInst *wrap = ONE_NEW(a, IrInst);
    *wrap = *i->operands[1]->def;
    wrap->loc = i->loc;
    wrap->results = i->results;
    result->def = wrap;
    ra_insert(i->block, i->next, wrap);
    IrValue *value = ONE_NEW(a, IrValue);
    *value = (IrValue){.id = e->f->value_count++, .ty = type, .block = i->block, .def = i, .uses = 1};
    IrValue **out = ONE_NEW(a, IrValue *);
    *out = value;
    i->results = out;
    wrap->operands = ONE_NEW(a, IrValue *);
    wrap->operands[0] = value;
    for (uint32_t k = 1; k < i->operand_count; ++k) {
        IrValue *old = i->operands[k];
        i->operands[k] = old->def->operands[0];
        i->operands[k]->uses++;
        if (!--old->uses) ra_drop_dead(old->def);
    }
}

/* Delay inexpensive pure definitions until use. A local immediate can
 * disappear entirely, and a non-encodable use need only hold a register
 * for one instruction. Leave literal constructors and call setup intact. */
static void ra_rematerialize(EmFn *e, uint32_t limit) {
    IrFunc *f = e->f;
    uint32_t original = f->value_count;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_SELECT_ENUM_OP && f->value_count < limit) ra_select_literals(e, i);
            if (i->op != IR_BUILTIN_OP && i->op != IR_STRUCT_OP &&
                i->op != IR_BR_OP && i->op != IR_COND_BR_OP && i->op != IR_COND_FAIL_OP &&
                i->op != IR_POINTER_TO_ADDRESS_OP && i->op != IR_INDEX_ADDR_OP &&
                i->op != IR_INDEX_RAW_POINTER_OP && i->op != IR_STRUCT_ELEMENT_ADDR_OP &&
                i->op != IR_TUPLE_ELEMENT_ADDR_OP && i->op != IR_SELECT_ENUM_OP &&
                !((i->op == IR_LOAD_OP || i->op == IR_STORE_OP) && (i->at.flags & IR_F_TRIVIAL)))
                continue;
            IrInst *peer = ra_checked_peer(i);
            if (peer) ra_close_guard(e, i, peer);
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                if (f->value_count + 2 > limit) return;
                IrValue *v = i->operands[k];
                IrInst *d = v->def;
                if (!d || v->id >= original || d->result_count != 1 ||
                    (d->block == bb && (d == i->prev || d->next == i->prev))) continue;
                bool local = d->block == bb;
                if (i->op == IR_SELECT_ENUM_OP && (!k || local || v->uses != 1 ||
                    (d->op != IR_STRUCT_OP && d->op != IR_INTEGER_LITERAL_OP))) continue;
                if (local && v->uses == 1) {
                    const IrInst *p = d->next;
                    for (unsigned n = 0; n < 6 && p && p != i; ++n) p = p->next;
                    if (p == i) continue;
                }
                if (d->op == IR_BUILTIN_OP &&
                    (local || i->op == IR_INDEX_ADDR_OP || i->op == IR_INDEX_RAW_POINTER_OP)) continue;
                if (local && d->op == IR_POINTER_TO_ADDRESS_OP) continue;
                if (!k && (i->op == IR_COND_FAIL_OP || i->op == IR_COND_BR_OP) && ra_guard(d)) {
                    if (f->value_count + 4 > limit) return;
                } else if (!ra_literal(v) && !ra_offset(e, d)) {
                    /* A single use in another block needs no second
                     * materialization, even for a multi-part literal. */
                    if (local || v->uses != 1 || i->op != IR_BUILTIN_OP ||
                        d->operand_count || !v->ty) continue;
                    if (d->op == IR_INTEGER_LITERAL_OP) {
                        if (!unwrap_scalar_ty(NULL, NULL, v->ty, 0, NULL)) continue;
                    } else if (d->op != IR_FLOAT_LITERAL_OP ||
                               !unwrap_fp_ty(NULL, NULL, v->ty, 0, NULL)) continue;
                }
                i->operands[k] = ra_repeat(e->cx->scratch, f, i, d);
                if (peer && k < 2) {
                    peer->operands[k] = i->operands[k];
                    i->operands[k]->uses++;
                    v->uses--;
                }
                if (!--v->uses) ra_drop_dead(d);
            }
            if (peer) i = peer;
        }
    }
}

/* A borrow can outlive the register that carried its bits. These markers
 * are retained in the IR but emit no read and need no save across a call. */
static bool ra_marker(IrOp op) {
    return op == IR_END_BORROW_OP || op == IR_END_LIFETIME_OP ||
           op == IR_FIX_LIFETIME_OP || op == IR_DEBUG_VALUE_OP;
}

static void ra_store_parts(EmFn *e, IrInst *store, uint32_t limit);

/* A delayed case test needs the tag as it was at the load, even when
 * a write or a call intervenes. Use the layout's case numbers, including
 * for tags encoded in payload bits. An exhaustive closed switch can use
 * its final edge as the integer default. Preserve the wide load whenever
 * a successor also needs the payload. */
static void ra_snapshot_tag(EmFn *e, IrInst *sw, uint32_t limit) {
    if (sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 || !sw->at.cases ||
        sw->at.case_count != sw->at.succ_count || sw->at.case_count < 2 || sw->at.case_count > 8) return;
    IrValue *v = sw->operands[0];
    IrInst *load = v->def;
    if (v->uses != 1 || v == e->f->self_from || v->own != IR_NONE || v->is_addr ||
        !load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) || load->next == sw ||
        load->operand_count != 1 || load->operands[0]->ty != v->ty || load->result_count != 1) return;
    const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
    const TlEnum *en = tl_enum(e->cx, v->ty, e->f->generics);
    if (!t || !t->is.known || !t->fixed || t->size <= 16 || !t->is.trivial || t->addressable ||
        t->is.address_only || !en || en->open || en->case_count != sw->at.case_count ||
        e->f->value_count + en->case_count > limit) return;
    uint32_t n = en->case_count;
    IrCase tags[8];
    unsigned seen = 0;
    for (uint32_t k = 0; k < n; ++k) {
        if (sw->at.succs[k].block->params.count || sw->at.succs[k].count || sw->at.cases[k].is_default) return;
        uint32_t c = 0;
        while (c < n && en->cases[c].decl != sw->at.cases[k].decl) ++c;
        if (c == n || (seen & (1u << c))) return;
        seen |= 1u << c;
        tags[k] = (IrCase){.number = en->cases[c].tag, .is_default = k + 1 == n};
    }
    Arena *a = e->cx->scratch;
    IrValue **args = ONE_NEW_N(a, IrValue *, n + 1);
    args[0] = load->operands[0];
    const Ty *word = ty_builtin(e->cx, "Int64");
    for (uint32_t k = 0; k < n; ++k) {
        IrInst *lit = ONE_NEW(a, IrInst);
        lit->op = IR_INTEGER_LITERAL_OP;
        lit->loc = load->loc;
        lit->at.ty = word;
        lit->at.text = sv_from_cstr(one_printf(a, "%u", (unsigned)tags[k].number));
        ra_insert(load->block, load, lit);
        IrValue **out = ONE_NEW(a, IrValue *);
        *out = args[k + 1] = ONE_NEW(a, IrValue);
        **out = (IrValue){.ty = word, .block = load->block, .def = lit, .uses = 1, .id = e->f->value_count++};
        lit->results = out;
        lit->result_count = 1;
    }
    v->ty = word;
    load->operands = args;
    load->operand_count = n + 1;
    load->op = IR_SELECT_ENUM_ADDR_OP;
    load->at = (IrAttrs){.cases = sw->at.cases, .case_count = n};
    sw->op = IR_SWITCH_VALUE_OP;
    sw->at.cases = memcpy(ONE_NEW_N(a, IrCase, n), tags, n * sizeof(IrCase));
}

/* Only compare address computations in one uninterrupted sequence of
 * projections, integer operations and ordinary reads. In particular a
 * store, a call or a lifetime boundary starts a new sequence. */
static bool ra_address_step(EmFn *e, const IrInst *i) {
    if (i->result_count != 1 || i->operand_count > 2 || i->at.subs || i->at.conf_count) return false;
    const IrValue *v = i->results[0];
    if (v->own != IR_NONE) {
        const IrInst *p = i->next;
        if (v->own != IR_GUARANTEED || v->uses != 1 || !p || p->operand_count != 1 || p->operands[0] != v ||
            (p->op != IR_STRUCT_EXTRACT_OP && p->op != IR_TUPLE_EXTRACT_OP &&
             !(p->op == IR_BUILTIN_OP && ir_find_builtin(p->at.text) == IR_BI_BRIDGE_BITS))) return false;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
        return true;
    case IR_INDEX_ADDR_OP: {
        const TlInfo *t = tl_info(e->cx, v->ty, e->f->generics);
        return t && t->is.known && t->fixed;
    }
    case IR_LOAD_OP:
        return i->at.flags == (IR_F_IMPLICIT | IR_F_TRIVIAL) &&
               unwrap_scalar_ty(NULL, NULL, v->ty, 0, NULL);
    case IR_BUILTIN_OP:
        switch (ir_find_builtin(i->at.text)) {
        case IR_BI_BRIDGE_BITS: case IR_BI_PTR_TO_INT: case IR_BI_INT_TO_PTR: case IR_BI_AND:
            return true;
        case IR_BI_CMP:
            return i->operand_count == 2 && unwrap_scalar_ty(NULL, NULL, i->operands[0]->ty, 0, NULL);
        default: return false;
        }
    default: return false;
    }
}

static bool ra_same_step(const IrInst *p, const IrInst *i, IrValue *const *by) {
    if (p->op != i->op || p->operand_count != i->operand_count ||
        p->at.flags != i->at.flags || p->at.decl != i->at.decl || p->at.index != i->at.index ||
        p->at.ty != i->at.ty || p->at.number != i->at.number || p->results[0]->ty != i->results[0]->ty ||
        p->results[0]->own != i->results[0]->own ||
        (i->op == IR_BUILTIN_OP && !sv_eq(p->at.text, i->at.text))) return false;
    for (uint32_t k = 0; k < i->operand_count; ++k) {
        const IrValue *x = p->operands[k], *y = i->operands[k];
        if (by && by[x->id]) x = by[x->id];
        if (by && by[y->id]) y = by[y->id];
        if (x == y) continue;
        if (!x->def || !y->def || x->ty != y->ty || x->def->op != IR_INTEGER_LITERAL_OP ||
            y->def->op != IR_INTEGER_LITERAL_OP || !sv_eq(x->def->at.text, y->def->at.text)) return false;
    }
    return true;
}

/* Repeated bounds and element addresses computed on entry can otherwise
 * occupy separate preserved registers for the whole loop. Keep local
 * recomputations inside the loop to avoid lengthening live ranges. */
static void ra_share_guards(EmFn *e, const uint32_t *idx, const uint32_t *weight) {
    IrFunc *f = e->f;
    IrValue **by = NULL;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        IrBlock *bb = f->blocks.items[b];
        if (weight[b] > 1) continue;
        const IrInst *t = bb->last;
        bool enters = false;
        for (uint32_t s = 0; s < t->at.succ_count; ++s)
            if (weight[idx[t->at.succs[s].block->id]] > 1) enters = true;
        if (!enters) continue;
        unsigned span = 0;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (!ra_address_step(e, i)) {
                span = 0;
                continue;
            }
            if (span < 32) ++span;
            if (!(i->at.flags & IR_F_IMPLICIT) || i->op == IR_INTEGER_LITERAL_OP ||
                i->results[0] == f->self_from) continue;
            IrInst *p = i->prev;
            for (uint32_t k = 1; k < span; ++k, p = p->prev) {
                if (!ra_same_step(p, i, by)) continue;
                if (!by) by = ONE_NEW_N(e->cx->scratch, IrValue *, f->value_count);
                IrValue *r = p->results[0];
                by[i->results[0]->id] = by[r->id] ? by[r->id] : r;
                break;
            }
        }
    }
    if (!by) return;
    IrFunc body = *f;
    body.scopes.count = 0; /* Scope records belong to the original body. */
    ir_replace_uses(&body, by);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->result_count == 1 && by[i->results[0]->id]) ir_remove(i);
        }
    }
}

/* Reserve ids before the frame allocates its value-indexed tables. They
 * have no home unless a caller register actually needs a split. */
extern void em_fold_enum_joins(EmFn *e, uint32_t *weights);
RaWork *em_regalloc_prepare(EmFn *e);
RaWork *em_regalloc_prepare(EmFn *e) {
    IrFunc *f = e->f;
    if (e->frame != EM_SYNC || !e->em || e->em->dbg || e->em->debug ||
        !e->cx->options || e->cx->options->optimize != ONE_LEVEL_SPEED ||
        f->blocks.count < 2 || f->blocks.count > RA_MAX_BLOCKS ||
        f->block_count > RA_MAX_BLOCKS || !f->value_count || f->value_count >= RA_MAX_VALUES)
        return NULL;
    Arena *a = e->cx->scratch;
    uint32_t nb = f->blocks.count;
    uint32_t *idx = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t k = 0; k < f->block_count; ++k) idx[k] = nb;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= f->block_count || idx[bb->id] != nb || !bb->last ||
            (bb->last->at.succ_count && !bb->last->at.succs)) return NULL;
        idx[bb->id] = b;
    }
    bool backedge = false;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *t = f->blocks.items[b]->last;
        for (uint32_t s = 0; s < t->at.succ_count; ++s) {
            const IrBlock *to = t->at.succs[s].block;
            if (!to || to->id >= f->block_count || idx[to->id] >= nb ||
                f->blocks.items[idx[to->id]] != to) return NULL;
            if (idx[to->id] <= b) backedge = true;
        }
    }
    if (!backedge) return NULL;
    uint32_t *weight = ONE_NEW_N(a, uint32_t, nb);
    compute_loop_weights(a, f, nb, idx, weight);
    bool loop = false;
    for (uint32_t b = 0; b < nb; ++b) loop |= weight[b] > 1;
    if (!loop) return NULL;
    RaWork *work = ONE_NEW(a, RaWork);
    work->weights = weight;
    work->first = f->value_count;
    work->values = ONE_NEW_N(a, IrValue *, f->value_count);
    work->peak = ONE_NEW_N(a, uint32_t, f->value_count);
    IrFunc *copy = ra_copy_body(a, f, work->values, idx);
    if (!copy) return NULL;
    e->f = copy;
    em_fold_enum_joins(e, weight);
    nb = copy->blocks.count;
    for (uint32_t k = 0; k < copy->block_count; ++k) idx[k] = nb;
    for (uint32_t b = 0; b < nb; ++b) idx[copy->blocks.items[b]->id] = b;
    ra_share_guards(e, idx, weight);
    uint32_t limit = f->value_count + RA_MAX_REMAT;
    if (limit > RA_MAX_VALUES) limit = RA_MAX_VALUES;
    for (uint32_t b = 0; b < nb; ++b)
        ra_snapshot_tag(e, copy->blocks.items[b]->last, limit);
    ra_rematerialize(e, limit);
    for (uint32_t b = 0; b < nb; ++b) {
        for (IrInst *i = copy->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op == IR_STORE_OP) ra_store_parts(e, i, limit);
        }
    }
    for (uint32_t b = 0; b < nb; ++b) {
        if (weight[b] <= 1) continue;
        for (const IrInst *i = copy->blocks.items[b]->first; i; i = i->next) {
            if (ra_marker(i->op)) continue;
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                for (unsigned n = 0; n < 5 && v->id < work->first; ++n) {
                    if (work->peak[v->id] < weight[b]) work->peak[v->id] = weight[b];
                    if (!v->def || v->def->op != IR_BEGIN_ACCESS_OP || v->def->operand_count != 1 ||
                        (v->def->at.flags & IR_F_DYNAMIC)) break;
                    v = v->def->operands[0];
                }
            }
        }
    }
    work->next = copy->value_count;
    work->remaining = (RA_MAX_VALUES - work->next) / 2;
    if (work->remaining > RA_MAX_SPLITS) work->remaining = RA_MAX_SPLITS;
    copy->value_count += 2 * work->remaining;
    return work;
}

static uint32_t root_slot_of(const IrValue *addr, const int32_t *slot_root, uint32_t vc) {
    if (!addr || addr->id >= vc) return UINT32_MAX;
    int32_t r = slot_root[addr->id];
    return r >= 0 ? (uint32_t)r : UINT32_MAX;
}

/* Keep register-homed bases and indices alive through folded address chains
 * (e.g. tuple_element_addr/index_addr/begin_access skipped by em_addr_is_dead_after_fold). */
static void mark_folded_addr_live(EmFn *e, const IrValue *v, const int32_t *vid_to_cid,
                                  const RaCand *cands, uint32_t vc, uint64_t *cur,
                                  bool is_clobber, bool is_x20_clob, bool is_x21_clob,
                                  bool *crosses_call, bool *crosses_x20, bool *crosses_x21,
                                  unsigned depth) {
    if (!v || depth > 8u) return;
    if (v->id < vc && vid_to_cid[v->id] >= 0 && !cands[vid_to_cid[v->id]].is_slot) {
        uint32_t cid = (uint32_t)vid_to_cid[v->id];
        if (is_clobber && crosses_call) crosses_call[cid] = true;
        if (is_x20_clob && crosses_x20) crosses_x20[cid] = true;
        if (is_x21_clob && crosses_x21) crosses_x21[cid] = true;
        bs_set(cur, cid);
        return;
    }
    const IrInst *d = v->def;
    if (!d || !d->operand_count) return;
    bool is_shl = (d->op == IR_BUILTIN_OP && ir_find_builtin(d->at.text) == IR_BI_SHL);
    if (!is_shl && !em_addr_is_dead_after_fold(e, v)) return;
    if (d->op == IR_STRUCT_ELEMENT_ADDR_OP || d->op == IR_TUPLE_ELEMENT_ADDR_OP ||
        d->op == IR_POINTER_TO_ADDRESS_OP || d->op == IR_BEGIN_BORROW_OP ||
        d->op == IR_MOVE_VALUE_OP || d->op == IR_COPY_VALUE_OP ||
        d->op == IR_UNCHECKED_OWNERSHIP_OP || d->op == IR_MARK_DEPENDENCE_OP ||
        (d->op == IR_BEGIN_ACCESS_OP && !(d->at.flags & IR_F_DYNAMIC)) || is_shl) {
        mark_folded_addr_live(e, d->operands[0], vid_to_cid, cands, vc, cur,
                              is_clobber, is_x20_clob, is_x21_clob,
                              crosses_call, crosses_x20, crosses_x21, depth + 1u);
    } else if ((d->op == IR_INDEX_ADDR_OP || d->op == IR_INDEX_RAW_POINTER_OP) &&
               d->operand_count >= 2) {
        mark_folded_addr_live(e, d->operands[0], vid_to_cid, cands, vc, cur,
                              is_clobber, is_x20_clob, is_x21_clob,
                              crosses_call, crosses_x20, crosses_x21, depth + 1u);
        mark_folded_addr_live(e, d->operands[1], vid_to_cid, cands, vc, cur,
                              is_clobber, is_x20_clob, is_x21_clob,
                              crosses_call, crosses_x20, crosses_x21, depth + 1u);
    }
}

static uint8_t pick_copy_color(const RaCand *c, const uint8_t *assigned, uint32_t forbid,
                               uint32_t allowed_mask) {
    uint8_t pick = 0;
    uint32_t best_w = 0;
    for (uint32_t k = 0; k < c->copy_count; ++k) {
        uint8_t pr = assigned[c->copies[k]];
        if (!pr || pr >= 32) continue;
        uint32_t bit = 1u << pr;
        if ((forbid & bit) || !(allowed_mask & bit)) continue;
        uint32_t w = c->copy_w[k];
        for (uint32_t k2 = k + 1; k2 < c->copy_count; ++k2) {
            if (assigned[c->copies[k2]] == pr && w < UINT32_MAX - c->copy_w[k2])
                w += c->copy_w[k2];
        }
        if (w > best_w) { best_w = w; pick = pr; }
    }
    return pick;
}

/* ---- Post-RA Dead-Home Elimination, Broad Slot Coloring & Hot-SP Compaction ---- */

enum { RA_MAX_COLOR_SLOTS = 2048 };

static inline bool is_reg_homed_val(const EmPlan *p, uint32_t vid) {
    return (p->reg_homes && p->reg_homes[vid]) ||
           (p->fp_reg_homes && p->fp_reg_homes[vid]) ||
           (p->slot_regs && p->slot_regs[vid]) ||
           (p->fp_slot_regs && p->fp_slot_regs[vid]);
}

/* Static projections can read either incoming or computed addresses
 * from registers. Check for a real destination before and after frame
 * compaction. Dynamic offsets may call before reading the base. */
static bool check_addr_fold_regs(EmFn *e, uint8_t *demote) {
    if (!e || !e->plan || !e->plan->reg_homes || !e->f) return false;
    const IrFunc *f = e->f;
    uint32_t vc = f->value_count;
    bool hit = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (!bb) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP &&
                !(i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC)))
                continue;
            if (i->operand_count < 1 || i->result_count != 1) continue;
            const IrValue *op = i->operands[0];
            if (!op || !op->is_addr || op->id >= vc || !e->plan->reg_homes[op->id]) continue;
            const IrValue *child = i->results[0];
            if (em_addr_is_dead_after_fold(e, child)) continue;
            const EmHome *h = &e->homes[child->id];
            uint32_t offset;
            if (child->is_addr && h->kind == EM_HOME_SLOT && h->size == 8 &&
                (h->offset || em_reg_of(e, child)) &&
                (i->op == IR_BEGIN_ACCESS_OP ||
                 tl_field_offset(e->cx, op->ty, i->at.decl, i->at.index, f->generics, &offset))) continue;
            if (!demote) return true;
            demote[op->id] = 0;
            hit = true;
        }
    }
    return hit;
}

static inline bool valid_slot_align(uint32_t n) {
    return n && n <= 16 && !(n & (n - 1));
}

static inline uint32_t pack_align_end(uint32_t cur, uint32_t size, uint32_t align) {
    if (!valid_slot_align(align)) return UINT32_MAX;
    uint64_t end = ((uint64_t)cur + size + align - 1u) & -(uint64_t)align;
    return end >= EM_BUFFER ? UINT32_MAX : (uint32_t)end;
}

static bool is_colorable_frame_slot(const EmFn *e, const IrValue *v,
                                    const EmPlan *p, const bool *is_entry_param,
                                    const bool *addr_taken) {
    if (!v || v->id >= e->f->value_count) return false;
    if (is_entry_param[v->id] || addr_taken[v->id] || is_reg_homed_val(p, v->id)) return false;
    /* The spill holds only the computed pointer, not the pointee.
     * Its bytes are live until the last use of that pointer. Keep
     * allocation owners, access records and edge addresses pinned. */
    if (v->is_addr) {
        if (!v->def || e->homes[v->id].size != 8) return false;
        switch (v->def->op) {
        case IR_INDEX_ADDR_OP: case IR_POINTER_TO_ADDRESS_OP:
        case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
        case IR_REF_ELEMENT_ADDR_OP: case IR_REF_TAIL_ADDR_OP:
        case IR_ENUM_DATA_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
        case IR_INIT_ENUM_DATA_ADDR_OP:
            if (!is_no_call_inst(e, v->def, false)) return false;
            break;
        default:
            return false;
        }
    }
    if (v->def && (v->def->op == IR_FUNCTION_REF_OP || v->def->op == IR_ALLOC_STACK_OP ||
                   v->def->op == IR_PARTIAL_APPLY_OP || v->def->op == IR_BEGIN_APPLY_OP ||
                   v->def->op == IR_START_ASYNC_LET_OP))
        return false;
    const EmHome *h = &e->homes[v->id];
    if (h->kind != EM_HOME_SLOT || !h->offset || (h->offset & EM_BUFFER)) return false;
    if (!h->size || h->size > 1024u || !valid_slot_align(h->align)) return false;
    return true;
}

typedef struct PlacedSlot {
    uint32_t start;
    uint32_t end;
    uint32_t size;
    uint32_t sid;
} PlacedSlot;

/* Place one colored slot `[end - sz, end)` at the lowest aligned offset >= `base`
 * that does not overlap any interfering already-placed slot, and avoids sharing
 * an 8-byte aligned word between slots of different sizes (partial-word STLF stalls). */
static bool place_colored_slot(Arena *a, PlacedSlot **placed_p, uint32_t *count_p, uint32_t *cap_p,
                               uint32_t *cur_p, uint32_t base, uint32_t sid,
                               uint32_t sz, uint32_t al, const uint64_t *interf_row,
                               uint32_t hint_end, uint32_t *out_end) {
    PlacedSlot *placed = *placed_p;
    uint32_t count = *count_p;
    if (hint_end >= sz && (hint_end - sz) >= base && !(hint_end & (al - 1u))) {
        uint32_t hstart = hint_end - sz;
        uint32_t hw_start = hstart & ~7u;
        uint32_t hw_end = (hint_end + 7u) & ~7u;
        bool ok_hint = true;
        for (uint32_t k = 0; k < count; ++k) {
            if (placed[k].sid == UINT32_MAX) {
                if (placed[k].end <= hstart || placed[k].start >= hint_end) continue;
                ok_hint = false;
                break;
            }
            if (placed[k].size != sz) {
                uint32_t pw_start = placed[k].start & ~7u;
                uint32_t pw_end = (placed[k].end + 7u) & ~7u;
                if (pw_end > hw_start && pw_start < hw_end) { ok_hint = false; break; }
                continue;
            }
            if (placed[k].end <= hstart || placed[k].start >= hint_end) continue;
            if (bs_get(interf_row, placed[k].sid)) { ok_hint = false; break; }
        }
        if (ok_hint) {
            if (count == *cap_p) {
                uint32_t ncap = *cap_p ? (*cap_p * 2u) : 64u;
                PlacedSlot *more = ONE_NEW_N(a, PlacedSlot, ncap);
                if (count) memcpy(more, placed, (size_t)count * sizeof(*more));
                *placed_p = placed = more;
                *cap_p = ncap;
            }
            placed[count++] = (PlacedSlot){.start = hstart, .end = hint_end, .size = sz, .sid = sid};
            *count_p = count;
            if (hint_end > *cur_p) *cur_p = hint_end;
            *out_end = hint_end;
            return true;
        }
    }
    uint32_t pos = base;
    for (;;) {
        uint32_t end = pack_align_end(pos, sz, al);
        if (end == UINT32_MAX) return false;
        uint32_t start = end - sz;
        uint32_t next_pos = 0;
        uint32_t w_start = start & ~7u;
        uint32_t w_end = (end + 7u) & ~7u;
        for (uint32_t k = 0; k < count; ++k) {
            if (placed[k].sid == UINT32_MAX) {
                if (placed[k].end <= start || placed[k].start >= end) continue;
                if (!next_pos || placed[k].end < next_pos) next_pos = placed[k].end;
                continue;
            }
            if (placed[k].size != sz) {
                uint32_t pw_start = placed[k].start & ~7u;
                uint32_t pw_end = (placed[k].end + 7u) & ~7u;
                if (pw_end <= w_start || pw_start >= w_end) continue;
                /* Do not pack different-size slots into the same 8-byte word. */
                if (!next_pos || pw_end < next_pos) next_pos = pw_end;
                continue;
            }
            if (placed[k].end <= start || placed[k].start >= end) continue;
            if (bs_get(interf_row, placed[k].sid)) {
                if (!next_pos || placed[k].end < next_pos) next_pos = placed[k].end;
            }
        }
        if (!next_pos) {
            if (count == *cap_p) {
                uint32_t ncap = *cap_p ? (*cap_p * 2u) : 64u;
                PlacedSlot *more = ONE_NEW_N(a, PlacedSlot, ncap);
                if (count) memcpy(more, placed, (size_t)count * sizeof(*more));
                *placed_p = placed = more;
                *cap_p = ncap;
            }
            placed[count++] = (PlacedSlot){.start = start, .end = end, .size = sz, .sid = sid};
            *count_p = count;
            if (end > *cur_p) *cur_p = end;
            *out_end = end;
            return true;
        }
        if (next_pos <= pos) return false;
        pos = next_pos;
    }
}

typedef struct SortEntry {
    uint32_t id;
    uint32_t key1;
    uint32_t key2;
} SortEntry;

static void sort_entries_desc(SortEntry *arr, uint32_t n) {
    for (uint32_t i = 1; i < n; ++i) {
        SortEntry key = arr[i];
        uint32_t j = i;
        while (j > 0 && (arr[j - 1].key1 < key.key1 ||
                         (arr[j - 1].key1 == key.key1 && arr[j - 1].key2 < key.key2))) {
            arr[j] = arr[j - 1];
            --j;
        }
        arr[j] = key;
    }
}

bool em_regalloc_compact_frame(EmFn *e, EmPlan *plan,
                               uint32_t *const *meta_slots,
                               const uint32_t *meta_sizes,
                               const uint32_t *meta_aligns,
                               uint32_t meta_count, const RaWork *work, const uint32_t *groups);

bool em_regalloc_compact_frame(EmFn *e, EmPlan *plan,
                               uint32_t *const *meta_slots,
                               const uint32_t *meta_sizes,
                               const uint32_t *meta_aligns,
                               uint32_t meta_count, const RaWork *work, const uint32_t *groups) {
    if (!e || !plan || plan->base != 29 || plan->dynamic_sp || e->frame != EM_SYNC) return false;
    if (!e->em || e->em->dbg) return false;
    if (!e->cx || !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE) return false;
    const IrFunc *f = e->f;
    if (!f || !f->blocks.count || !f->value_count ||
        f->blocks.count > RA_MAX_BLOCKS || f->block_count > RA_MAX_BLOCKS ||
        f->value_count > RA_MAX_VALUES)
        return false;

    Arena *a = e->cx->scratch;
    uint32_t nb = f->blocks.count, vc = f->value_count;
    uint32_t *bb_idx = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t b = 0; b < f->block_count; ++b) bb_idx[b] = UINT32_MAX;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= f->block_count) return false;
        bb_idx[bb->id] = b;
    }

    uint32_t *weights = work ? work->weights : ONE_NEW_N(a, uint32_t, nb);
    if (!work) compute_loop_weights(a, f, nb, bb_idx, weights);
    bool has_loop = false;
    for (uint32_t b = 0; b < nb; ++b) if (weights[b] >= 10) { has_loop = true; break; }
    uint32_t hot_thresh = has_loop ? 10u : 2u;

    /* Map static begin_access chains to their alloc_stack root for hotness propagation. */
    int32_t *access_root = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t v = 0; v < vc; ++v) access_root[v] = -1;
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 && i->results[0]->id < vc)
                access_root[i->results[0]->id] = (int32_t)i->results[0]->id;
        }
    }
    for (int pass = 0; pass < 4; ++pass) {
        bool ch = false;
        for (uint32_t b = 0; b < nb; ++b) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    uint32_t src = i->operands[0]->id, dst = i->results[0]->id;
                    if (src < vc && dst < vc && access_root[src] >= 0 && access_root[dst] < 0) {
                        access_root[dst] = access_root[src];
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }

    uint32_t *use_w = ONE_NEW_N(a, uint32_t, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        uint32_t w = weights[b];
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            const IrValue *v = bb->params.items[j];
            if (v && v->id < vc && use_w[v->id] < UINT32_MAX - w) use_w[v->id] += w;
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) continue;
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *r = i->results[j];
                if (r && r->id < vc && use_w[r->id] < UINT32_MAX - w) use_w[r->id] += w;
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *op = i->operands[k];
                if (!op || op->id >= vc) continue;
                if (use_w[op->id] < UINT32_MAX - w) use_w[op->id] += w;
                if (access_root[op->id] >= 0 && (uint32_t)access_root[op->id] != op->id) {
                    uint32_t rt = (uint32_t)access_root[op->id];
                    if (use_w[rt] < UINT32_MAX - w) use_w[rt] += w;
                }
            }
        }
    }

    bool *is_entry_param = ONE_NEW_N(a, bool, vc);
    const IrBlock *entry = f->blocks.items[0];
    for (uint32_t j = 0; j < entry->params.count; ++j) {
        if (entry->params.items[j] && entry->params.items[j]->id < vc)
            is_entry_param[entry->params.items[j]->id] = true;
    }
    /* A folded projection needs no storage. Its leaves must still be
     * available after coloring, which can change memory interference. */
    bool *omitted = ONE_NEW_N(a, bool, vc);
    ONE_VEC(const IrValue *) folded = {0};
    bool *addr_taken = ONE_NEW_N(a, bool, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_INTEGER_LITERAL_OP && i->result_count == 1 &&
                em_literal_all_inline_imm(e, i, i->results[0]))
                omitted[i->results[0]->id] = true;
            if (i->result_count == 1 && (i->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                i->op == IR_TUPLE_ELEMENT_ADDR_OP || i->op == IR_INDEX_ADDR_OP ||
                i->op == IR_INDEX_RAW_POINTER_OP || i->op == IR_POINTER_TO_ADDRESS_OP) &&
                !is_reg_homed_val(plan, i->results[0]->id) &&
                em_addr_is_dead_after_fold(e, i->results[0])) {
                omitted[i->results[0]->id] = true;
                *ONE_PUSH(a, &folded) = i->results[0];
            }
            if (i->op == IR_STORE_BORROW_OP || i->op == IR_LOAD_BORROW_OP ||
                i->op == IR_BEGIN_BORROW_OP || i->op == IR_END_BORROW_OP ||
                i->op == IR_MARK_DEPENDENCE_OP || i->op == IR_POINTER_TO_ADDRESS_OP ||
                i->op == IR_ADDRESS_TO_POINTER_OP || i->op == IR_UNCHECKED_BITCAST_OP ||
                i->op == IR_PROJECT_BOX_OP) {
                for (uint32_t k = 0; k < i->operand_count; ++k)
                    if (i->operands[k] && i->operands[k]->id < vc)
                        addr_taken[i->operands[k]->id] = true;
            }
        }
    }

    if (groups) {
        for (uint32_t v = 0; v < vc; ++v) {
            if (groups[v]) addr_taken[v] = addr_taken[groups[v] - 1] = true;
        }
    }

    /* Collect colorable non-escaping EM_HOME_SLOT values of any fixed size <= 1024. */
    int32_t *vid_to_sid = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t v = 0; v < vc; ++v) vid_to_sid[v] = -1;
    uint32_t *s_vid = ONE_NEW_N(a, uint32_t, RA_MAX_COLOR_SLOTS);
    uint32_t ns = 0;
    bool color_ok = true;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            const IrValue *v = bb->params.items[j];
            if (v && v->id < vc && vid_to_sid[v->id] < 0 &&
                is_colorable_frame_slot(e, v, plan, is_entry_param, addr_taken)) {
                if (ns >= RA_MAX_COLOR_SLOTS) { color_ok = false; break; }
                vid_to_sid[v->id] = (int32_t)ns;
                s_vid[ns++] = v->id;
            }
        }
        if (!color_ok) break;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *v = i->results[j];
                if (v && v->id < vc && !omitted[v->id] && vid_to_sid[v->id] < 0 &&
                    is_colorable_frame_slot(e, v, plan, is_entry_param, addr_taken)) {
                    if (ns >= RA_MAX_COLOR_SLOTS) { color_ok = false; break; }
                    vid_to_sid[v->id] = (int32_t)ns;
                    s_vid[ns++] = v->id;
                }
            }
            if (!color_ok) break;
        }
        if (!color_ok) break;
    }

    BitMat interf = {0};
    if (color_ok && ns >= 2) {
        BitMat live_in = bm_new(a, nb, ns);
        BitMat live_out = bm_new(a, nb, ns);
        uint32_t words = live_in.words;
        uint64_t *tmp = ONE_NEW_N(a, uint64_t, words);
        uint64_t *cur = ONE_NEW_N(a, uint64_t, words);
        bool converged = false;
        for (uint32_t iter = 0; iter < 64; ++iter) {
            bool ch = false;
            for (int32_t b = (int32_t)nb - 1; b >= 0; --b) {
                const IrBlock *bb = f->blocks.items[b];
                uint64_t *out = bm_row(&live_out, (uint32_t)b);
                bs_zero(out, words);
                const IrInst *term = bb->last;
                if (term && term->at.succs) {
                    for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                        const IrBlock *to = term->at.succs[s].block;
                        if (!to || to->id >= f->block_count) continue;
                        uint32_t ti = bb_idx[to->id];
                        if (ti >= nb) continue;
                        bs_copy(tmp, bm_crow(&live_in, ti), words);
                        for (uint32_t p = 0; p < to->params.count; ++p) {
                            int32_t pc = vid_to_sid[to->params.items[p]->id];
                            if (pc >= 0) bs_clr(tmp, (uint32_t)pc);
                        }
                        bs_or(out, tmp, words);
                    }
                }
                bs_copy(cur, out, words);
                for (const IrInst *i = bb->last; i; i = i->prev) {
                    for (uint32_t j = 0; j < i->result_count; ++j) {
                        const IrValue *r = i->results[j];
                        if (r && r->id < vc && vid_to_sid[r->id] >= 0)
                            bs_clr(cur, (uint32_t)vid_to_sid[r->id]);
                    }
                    for (uint32_t k = 0; k < i->operand_count; ++k) {
                        const IrValue *op = i->operands[k];
                        if (op && op->id < vc && vid_to_sid[op->id] >= 0)
                            bs_set(cur, (uint32_t)vid_to_sid[op->id]);
                    }
                }
                for (uint32_t p = 0; p < bb->params.count; ++p) {
                    int32_t pc = vid_to_sid[bb->params.items[p]->id];
                    if (pc >= 0) bs_clr(cur, (uint32_t)pc);
                }
                uint64_t *in_r = bm_row(&live_in, (uint32_t)b);
                if (!bs_eq(cur, in_r, words)) { bs_copy(in_r, cur, words); ch = true; }
            }
            if (!ch) { converged = true; break; }
        }
        if (!converged) {
            color_ok = false;
        } else {
            interf = bm_new(a, ns, ns);
            for (uint32_t b = 0; b < nb; ++b) {
                const IrBlock *bb = f->blocks.items[b];
                bs_copy(cur, bm_crow(&live_out, b), words);
                for (const IrInst *i = bb->last; i; i = i->prev) {
                    if (i == bb->last && i->at.succs) {
                        for (uint32_t k = 0; k < i->operand_count; ++k) {
                            const IrValue *op = i->operands[k];
                            if (op && op->id < vc && vid_to_sid[op->id] >= 0)
                                bs_set(cur, (uint32_t)vid_to_sid[op->id]);
                        }
                    }
                    /* Make every result interfere with live-out, co-results, AND same-inst operands
                     * so emitters that write result before finishing reading operand never self-clobber. */
                    for (uint32_t j = 0; j < i->result_count; ++j) {
                        const IrValue *r = i->results[j];
                        if (!r || r->id >= vc || vid_to_sid[r->id] < 0) continue;
                        uint32_t rc = (uint32_t)vid_to_sid[r->id];
                        uint64_t *ir = bm_row(&interf, rc);
                        for (uint32_t w = 0; w < words; ++w) {
                            uint64_t bits = cur[w];
                            while (bits) {
                                uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                                if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                                bits &= bits - 1;
                            }
                        }
                        for (uint32_t k = 0; k < i->operand_count; ++k) {
                            const IrValue *op = i->operands[k];
                            if (op && op->id < vc && vid_to_sid[op->id] >= 0) {
                                uint32_t oc = (uint32_t)vid_to_sid[op->id];
                                if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                            }
                        }
                        for (uint32_t j2 = j + 1; j2 < i->result_count; ++j2) {
                            const IrValue *r2 = i->results[j2];
                            if (r2 && r2->id < vc && vid_to_sid[r2->id] >= 0) {
                                uint32_t rc2 = (uint32_t)vid_to_sid[r2->id];
                                if (rc2 != rc) { bs_set(ir, rc2); bs_set(bm_row(&interf, rc2), rc); }
                            }
                        }
                        bs_clr(cur, rc);
                    }
                    for (uint32_t k = 0; k < i->operand_count; ++k) {
                        const IrValue *op = i->operands[k];
                        if (op && op->id < vc && vid_to_sid[op->id] >= 0)
                            bs_set(cur, (uint32_t)vid_to_sid[op->id]);
                    }
                }
                for (uint32_t p = 0; p < bb->params.count; ++p) {
                    int32_t pc = vid_to_sid[bb->params.items[p]->id];
                    if (pc < 0) continue;
                    uint64_t *ir = bm_row(&interf, (uint32_t)pc);
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (oc != (uint32_t)pc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), (uint32_t)pc); }
                            bits &= bits - 1;
                        }
                    }
                    for (uint32_t p2 = p + 1; p2 < bb->params.count; ++p2) {
                        int32_t pc2 = vid_to_sid[bb->params.items[p2]->id];
                        if (pc2 >= 0 && pc2 != pc) {
                            bs_set(ir, (uint32_t)pc2);
                            bs_set(bm_row(&interf, (uint32_t)pc2), (uint32_t)pc);
                        }
                    }
                    bs_clr(cur, (uint32_t)pc);
                }
            }
            /* Prevent cross-param parallel-copy cycles on branch edges (`(a, b) -> (b, a)`). */
            for (uint32_t b = 0; b < nb; ++b) {
                const IrInst *term = f->blocks.items[b]->last;
                if (!term || !term->at.succs) continue;
                for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                    const IrSucc *sc = &term->at.succs[s];
                    const IrBlock *to = sc->block;
                    if (!to || to->id >= f->block_count) continue;
                    uint32_t first = to->params.count > sc->count ? to->params.count - sc->count : 0;
                    for (uint32_t j = 0; j < sc->count && first + j < to->params.count; ++j) {
                        const IrValue *dst = to->params.items[first + j];
                        if (!dst || dst->id >= vc || vid_to_sid[dst->id] < 0) continue;
                        uint32_t dc = (uint32_t)vid_to_sid[dst->id];
                        uint64_t *dr = bm_row(&interf, dc);
                        for (uint32_t j2 = 0; j2 < sc->count; ++j2) {
                            if (j2 == j || sc->first + j2 >= term->operand_count) continue;
                            const IrValue *src = term->operands[sc->first + j2];
                            if (!src || src->id >= vc || vid_to_sid[src->id] < 0) continue;
                            uint32_t sc_id = (uint32_t)vid_to_sid[src->id];
                            if (sc_id != dc) { bs_set(dr, sc_id); bs_set(bm_row(&interf, sc_id), dc); }
                        }
                    }
                }
            }
        }
    } else {
        color_ok = false;
    }

    /* Transactional layout: compute all new offsets before committing. */
    uint32_t *new_meta = meta_count ? ONE_NEW_N(a, uint32_t, meta_count) : NULL;
    uint32_t *new_val_off = ONE_NEW_N(a, uint32_t, vc);
    uint32_t cur = 0u;

    /* 1. Metadata spans (sorted by alignment desc). */
    if (meta_count) {
        SortEntry *mo = ONE_NEW_N(a, SortEntry, meta_count);
        for (uint32_t k = 0; k < meta_count; ++k)
            mo[k] = (SortEntry){.id = k, .key1 = meta_aligns[k], .key2 = meta_sizes[k]};
        sort_entries_desc(mo, meta_count);
        for (uint32_t k = 0; k < meta_count; ++k) {
            uint32_t id = mo[k].id;
            uint32_t end = pack_align_end(cur, meta_sizes[id], meta_aligns[id]);
            if (end == UINT32_MAX) return false;
            new_meta[id] = cur = end;
        }
    }

    /* 2. Scratch area placed at the cold (high sp-offset) end so hot homes own [sp, #0..504]. */
    uint32_t new_scratch_off = pack_align_end(cur, plan->scratch_bytes, 16u);
    if (new_scratch_off == UINT32_MAX) return false;
    cur = new_scratch_off;

    /* Partition value homes into cold pinned, cold colored, hot colored, hot pinned. */
    SortEntry *cold_pin = ONE_NEW_N(a, SortEntry, vc);
    SortEntry *hot_pin = ONE_NEW_N(a, SortEntry, vc);
    SortEntry *cold_col = ONE_NEW_N(a, SortEntry, color_ok ? ns : 1u);
    SortEntry *hot_col = ONE_NEW_N(a, SortEntry, color_ok ? ns : 1u);
    uint32_t n_cp = 0, n_hp = 0, n_cc = 0, n_hc = 0;

    if (groups) {
        for (uint32_t v = 0; v < vc; ++v) {
            if (groups[v] && use_w[groups[v] - 1] < use_w[v]) use_w[groups[v] - 1] = use_w[v];
        }
    }
    for (uint32_t v = 0; v < vc; ++v) {
        if (groups && groups[v] && groups[v] != v + 1) continue;
        const EmHome *h = &e->homes[v];
        if (h->offset & EM_BUFFER) { new_val_off[v] = h->offset; continue; }
        if ((h->kind != EM_HOME_SLOT && h->kind != EM_HOME_FRAME_ADDR) || !h->offset) continue;
        if (omitted[v] || is_reg_homed_val(plan, v)) continue; /* no memory home */
        uint32_t sz = h->size ? h->size : 1u;
        uint32_t al = valid_slot_align(h->align) ? h->align : 8u;
        /* A third word or a trailing tag still leaves the leading
         * pair eligible for a short transfer in a hot loop. */
        bool compact = work && (sz <= 24u || ((sz & 7u) && sz <= 64u));
        bool is_hot = use_w[v] >= hot_thresh && (sz <= 16u || compact);
        if (color_ok && vid_to_sid[v] >= 0) {
            uint32_t sid = (uint32_t)vid_to_sid[v];
            if (is_hot) hot_col[n_hc++] = (SortEntry){.id = sid, .key1 = sz, .key2 = al};
            else cold_col[n_cc++] = (SortEntry){.id = sid, .key1 = sz, .key2 = al};
        } else {
            if (is_hot) hot_pin[n_hp++] = (SortEntry){.id = v, .key1 = use_w[v], .key2 = (16u - (sz <= 16u ? sz : 16u))};
            else cold_pin[n_cp++] = (SortEntry){.id = v, .key1 = al, .key2 = sz};
        }
    }

    /* 3. Cold pinned homes (align desc, size desc). */
    sort_entries_desc(cold_pin, n_cp);
    for (uint32_t k = 0; k < n_cp; ++k) {
        uint32_t v = cold_pin[k].id;
        const EmHome *h = &e->homes[v];
        uint32_t sz = h->size ? h->size : 1u;
        uint32_t al = valid_slot_align(h->align) ? h->align : 8u;
        uint32_t end = pack_align_end(cur, sz, al);
        if (end == UINT32_MAX) return false;
        new_val_off[v] = cur = end;
    }

    /* Collect bidirectional same-size copy-coalescing hints across copies and branch edges. */
    int32_t *slot_hint = color_ok ? ONE_NEW_N(a, int32_t, ns) : NULL;
    uint32_t *slot_hint_w = color_ok ? ONE_NEW_N(a, uint32_t, ns) : NULL;
    uint32_t *sid_placed_end = color_ok ? ONE_NEW_N(a, uint32_t, ns) : NULL;
    if (color_ok) {
        for (uint32_t s = 0; s < ns; ++s) slot_hint[s] = -1;
        for (uint32_t b = 0; b < nb; ++b) {
            const IrBlock *bb = f->blocks.items[b];
            uint32_t w = weights[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_COPY_VALUE_OP ||
                     i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP ||
                     i->op == IR_MARK_DEPENDENCE_OP || i->op == IR_STRUCT_OP ||
                     i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP) &&
                    i->result_count == 1 && i->operand_count == 1) {
                    const IrValue *rv = i->results[0], *ov = i->operands[0];
                    if (rv && ov && rv->id < vc && ov->id < vc &&
                        vid_to_sid[rv->id] >= 0 && vid_to_sid[ov->id] >= 0) {
                        uint32_t rs = (uint32_t)vid_to_sid[rv->id];
                        uint32_t os = (uint32_t)vid_to_sid[ov->id];
                        if (rs != os &&
                            e->homes[rv->id].size == e->homes[ov->id].size &&
                            e->homes[rv->id].align == e->homes[ov->id].align &&
                            !bs_get(bm_crow(&interf, rs), os)) {
                            if (w > slot_hint_w[rs]) { slot_hint[rs] = (int32_t)os; slot_hint_w[rs] = w; }
                            if (w > slot_hint_w[os]) { slot_hint[os] = (int32_t)rs; slot_hint_w[os] = w; }
                        }
                    }
                }
            }
            const IrInst *term = bb->last;
            if (term && term->at.succs) {
                for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                    const IrSucc *sc = &term->at.succs[s];
                    const IrBlock *to = sc->block;
                    if (!to || to->id >= f->block_count) continue;
                    uint32_t first = to->params.count > sc->count ? to->params.count - sc->count : 0;
                    for (uint32_t j = 0; j < sc->count && first + j < to->params.count; ++j) {
                        if (sc->first + j >= term->operand_count) break;
                        const IrValue *dst = to->params.items[first + j];
                        const IrValue *src = term->operands[sc->first + j];
                        if (!dst || !src || dst->id >= vc || src->id >= vc) continue;
                        if (vid_to_sid[dst->id] >= 0 && vid_to_sid[src->id] >= 0) {
                            uint32_t ds = (uint32_t)vid_to_sid[dst->id];
                            uint32_t ss = (uint32_t)vid_to_sid[src->id];
                            uint32_t ew = w;
                            uint32_t ti = bb_idx[to->id];
                            if (ti < nb && weights[ti] > ew) ew = weights[ti];
                            if (ds != ss &&
                                e->homes[dst->id].size == e->homes[src->id].size &&
                                e->homes[dst->id].align == e->homes[src->id].align &&
                                !bs_get(bm_crow(&interf, ds), ss)) {
                                if (ew > slot_hint_w[ds]) { slot_hint[ds] = (int32_t)ss; slot_hint_w[ds] = ew; }
                                if (ew > slot_hint_w[ss]) { slot_hint[ss] = (int32_t)ds; slot_hint_w[ss] = ew; }
                            }
                        }
                    }
                }
            }
        }
    }

    /* 4. Cold colored slots (size desc, align desc; coalesce copy partners before unrelated reuse). */
    PlacedSlot *placed = NULL;
    uint32_t pcount = 0, pcap = 0;
    bool *in_cold = color_ok ? ONE_NEW_N(a, bool, ns) : NULL;
    bool *in_hot = color_ok ? ONE_NEW_N(a, bool, ns) : NULL;
    if (color_ok) {
        for (uint32_t k = 0; k < n_cc; ++k) in_cold[cold_col[k].id] = true;
        for (uint32_t k = 0; k < n_hc; ++k) in_hot[hot_col[k].id] = true;
    }
    if (n_cc) {
        uint32_t cold_base = cur;
        sort_entries_desc(cold_col, n_cc);
        for (uint32_t k = 0; k < n_cc; ++k) {
            uint32_t sid = cold_col[k].id;
            if (sid_placed_end[sid]) continue;
            uint32_t v = s_vid[sid];
            const EmHome *h = &e->homes[v];
            uint32_t hint_end = (slot_hint[sid] >= 0) ? sid_placed_end[slot_hint[sid]] : 0u;
            uint32_t end = 0;
            if (!place_colored_slot(a, &placed, &pcount, &pcap, &cur, cold_base, sid,
                                    h->size, h->align, bm_crow(&interf, sid), hint_end, &end))
                return false;
            new_val_off[v] = end;
            sid_placed_end[sid] = end;
            /* Immediately co-place unplaced copy partners in the same pool. */
            int32_t p_sid = slot_hint[sid];
            if (p_sid >= 0 && in_cold[p_sid] && !sid_placed_end[p_sid]) {
                uint32_t pv = s_vid[p_sid];
                const EmHome *ph = &e->homes[pv];
                uint32_t pend = 0;
                if (!place_colored_slot(a, &placed, &pcount, &pcap, &cur, cold_base, (uint32_t)p_sid,
                                        ph->size, ph->align, bm_crow(&interf, (uint32_t)p_sid), end, &pend))
                    return false;
                new_val_off[pv] = pend;
                sid_placed_end[p_sid] = pend;
            }
        }
    }

    /* 5. Unified hot pool (hot_col + hot_pin), sorted ascending by loop-weighted
     * use frequency so the hottest items land closest to SP inside [sp, #0..504]. */
    if (n_hc || n_hp) {
        typedef struct HotItem {
            uint32_t id;
            uint32_t weight;
            uint32_t sz;
            bool is_pin;
        } HotItem;
        uint32_t hot_base = cur;
        uint32_t n_hot = n_hc + n_hp;
        HotItem *hot = ONE_NEW_N(a, HotItem, n_hot);
        uint32_t hi = 0;
        for (uint32_t k = 0; k < n_hc; ++k) {
            uint32_t sid = hot_col[k].id;
            uint32_t v = s_vid[sid];
            hot[hi++] = (HotItem){.id = sid, .weight = use_w[v], .sz = e->homes[v].size ? e->homes[v].size : 1u, .is_pin = false};
        }
        for (uint32_t k = 0; k < n_hp; ++k) {
            uint32_t v = hot_pin[k].id;
            hot[hi++] = (HotItem){.id = v, .weight = use_w[v], .sz = e->homes[v].size ? e->homes[v].size : 1u, .is_pin = true};
        }
        for (uint32_t i = 1; i < n_hot; ++i) {
            HotItem key = hot[i];
            uint32_t j = i;
            while (j > 0 && (hot[j - 1].weight > key.weight ||
                             (hot[j - 1].weight == key.weight && hot[j - 1].sz < key.sz))) {
                hot[j] = hot[j - 1];
                --j;
            }
            hot[j] = key;
        }
        for (uint32_t k = 0; k < n_hot; ++k) {
            if (hot[k].is_pin) {
                uint32_t v = hot[k].id;
                const EmHome *h = &e->homes[v];
                uint32_t sz = h->size ? h->size : 1u;
                uint32_t al = valid_slot_align(h->align) ? h->align : 8u;
                uint32_t end = pack_align_end(cur, sz, al);
                if (end == UINT32_MAX) return false;
                uint32_t start = end - sz;
                if (pcount == pcap) {
                    uint32_t ncap = pcap ? (pcap * 2u) : 64u;
                    PlacedSlot *more = ONE_NEW_N(a, PlacedSlot, ncap);
                    if (pcount) memcpy(more, placed, (size_t)pcount * sizeof(*more));
                    placed = more;
                    pcap = ncap;
                }
                placed[pcount++] = (PlacedSlot){.start = start, .end = end, .size = sz, .sid = UINT32_MAX};
                new_val_off[v] = cur = end;
            } else {
                uint32_t sid = hot[k].id;
                if (sid_placed_end[sid]) continue;
                uint32_t v = s_vid[sid];
                const EmHome *h = &e->homes[v];
                uint32_t hint_end = (slot_hint[sid] >= 0) ? sid_placed_end[slot_hint[sid]] : 0u;
                uint32_t end = 0;
                if (!place_colored_slot(a, &placed, &pcount, &pcap, &cur, hot_base, sid,
                                        h->size, h->align, bm_crow(&interf, sid), hint_end, &end))
                    return false;
                new_val_off[v] = end;
                sid_placed_end[sid] = end;
                int32_t p_sid = slot_hint[sid];
                if (p_sid >= 0 && in_hot[p_sid] && !sid_placed_end[p_sid] &&
                    use_w[s_vid[p_sid]] <= use_w[v]) {
                    uint32_t pv = s_vid[p_sid];
                    const EmHome *ph = &e->homes[pv];
                    uint32_t pend = 0;
                    if (!place_colored_slot(a, &placed, &pcount, &pcap, &cur, hot_base, (uint32_t)p_sid,
                                            ph->size, ph->align, bm_crow(&interf, (uint32_t)p_sid), end, &pend))
                        return false;
                    new_val_off[pv] = pend;
                    sid_placed_end[p_sid] = pend;
                }
            }
        }
    }

    if (groups) {
        for (uint32_t v = 0; v < vc; ++v) {
            if (!groups[v] || groups[v] == v + 1) continue;
            if (!new_val_off[groups[v] - 1]) return false;
            new_val_off[v] = new_val_off[groups[v] - 1];
        }
    }

    /* Recheck both reasons an address could be missing a memory home. */
    uint32_t *old_off = plan->reg_homes || folded.count ? ONE_NEW_N(a, uint32_t, vc) : NULL;
    for (uint32_t v = 0; v < vc; ++v) {
        const EmHome *h = &e->homes[v];
        if (h->offset & EM_BUFFER) continue;
        if (h->kind != EM_HOME_SLOT && h->kind != EM_HOME_FRAME_ADDR) continue;
        if (old_off) old_off[v] = h->offset;
        e->homes[v].offset = new_val_off[v];
    }
    bool invalid = check_addr_fold_regs(e, NULL);
    for (uint32_t k = 0; k < folded.count && !invalid; ++k)
        invalid = !em_addr_is_dead_after_fold(e, folded.items[k]);
    if (invalid) {
        for (uint32_t v = 0; v < vc; ++v) {
            const EmHome *h = &e->homes[v];
            if (h->offset & EM_BUFFER) continue;
            if (h->kind != EM_HOME_SLOT && h->kind != EM_HOME_FRAME_ADDR) continue;
            e->homes[v].offset = old_off[v];
        }
        return false;
    }
    for (uint32_t k = 0; k < meta_count; ++k) *meta_slots[k] = new_meta[k];
    plan->scratch_offset = new_scratch_off;
    plan->frame_bytes = cur;
    return true;
}

/* Visit the live-through set before adding operands. A final use that
 * needs staging for argument setup requires a save but no reload.
 * Entry hazards, terminators and the context/error masks stay hard. */
static void ra_cross(Arena *a, RaWork *work, RaCand *c, bool *hard,
                     IrInst *i, uint32_t weight, bool reload) {
    if (*hard) return;
    if (!work || !i->next || c->vid >= work->first || work->peak[c->vid] <= weight) {
        *hard = true;
        return;
    }
    const IrValue *v = work->values[c->vid];
    if (!v || ra_literal(v)) {
        *hard = true;
        return;
    }
    /* One spill can cover a sequence of calls with no intervening read.
     * A promoted slot may be redefined through a static access, so keep
     * those saves local to a single instruction. */
    if (!c->is_slot && c->cold && c->cold->at->block == i->block) {
        bool used = false;
        for (const IrInst *p = i->next; p != c->cold->at && !used; p = p->next)
            for (uint32_t k = 0; k < p->operand_count; ++k)
                if (p->operands[k] == v) { used = true; break; }
        if (!used) {
            c->cold->at = i;
            return;
        }
    }
    c->cold_cost += 2 * weight;
    if (c->cold_cost >= (uint32_t)c->score || c->cold_count >= 16) {
        *hard = true;
        return;
    }
    RaCross *site = ONE_NEW(a, RaCross);
    *site = (RaCross){.at = i, .last = i, .reload = reload, .next = c->cold};
    c->cold = site;
    c->cold_count++;
}

static IrValue *ra_transfer(Arena *a, IrInst *before, IrOp op, IrValue *src,
                            IrValue *slot, uint32_t id) {
    IrInst *i = ONE_NEW(a, IrInst);
    i->op = op;
    i->loc = before->loc;
    i->operand_count = slot ? 2 : 1;
    i->operands = ONE_NEW_N(a, IrValue *, i->operand_count);
    i->operands[0] = src;
    src->uses++;
    if (op == IR_LOAD_OP || op == IR_STORE_OP) i->at.flags = IR_F_TRIVIAL;
    ra_insert(before->block, before, i);
    if (slot) {
        i->operands[1] = slot;
        slot->uses++;
        return NULL;
    }
    IrValue *v = ONE_NEW(a, IrValue);
    *v = (IrValue){.ty = src->ty, .id = id, .block = i->block, .def = i,
                   .is_addr = op == IR_UNCHECKED_ADDR_CAST_OP};
    IrValue **out = ONE_NEW(a, IrValue *);
    *out = v;
    i->results = out;
    i->result_count = 1;
    return v;
}

/* A single-use trivial constructor immediately stored through an
 * indirect address needs no frame image. Keep the address materialized
 * once and let each scalar store fold its own constant displacement. */
static void ra_store_parts(EmFn *e, IrInst *store, uint32_t limit) {
    IrFunc *f = e->f;
    if (store->operand_count != 2 || (store->at.flags & ~IR_F_IMPLICIT) != IR_F_TRIVIAL)
        return;
    IrValue *v = store->operands[0], *dst = store->operands[1];
    IrInst *build = v->def;
    if (v->uses != 1 || v->own != IR_NONE || v->is_addr || v == f->self_from ||
        !dst->is_addr || dst->ty != v->ty || !dst->def ||
        (dst->def->op != IR_INDEX_ADDR_OP && dst->def->op != IR_POINTER_TO_ADDRESS_OP) ||
        !build || build != store->prev || build->result_count != 1 ||
        (build->op != IR_STRUCT_OP && build->op != IR_TUPLE_OP) ||
        build->operand_count < 2 || build->operand_count > 8 ||
        f->value_count + build->operand_count > limit) return;
    const TlInfo *t = tl_info(e->cx, v->ty, f->generics);
    if (!t || !t->is.known || !t->is.trivial || !t->fixed || t->is.address_only || t->size <= 8) return;
    bool tuple = build->op == IR_TUPLE_OP;
    DclList fields = {0};
    if (tuple && (!ty_is(v->ty, TY_TUPLE) || v->ty->as.tuple.count != build->operand_count)) return;
    if (!tuple && (!ty_is(v->ty, TY_NOMINAL) || ty_decl(v->ty)->kind != DCL_STRUCT ||
                   !dcl_fields(e->cx, ty_decl(v->ty), &fields) ||
                   fields.count != build->operand_count)) return;
    uint32_t end = 0;
    for (uint32_t k = 0; k < build->operand_count; ++k) {
        const IrValue *part = build->operands[k];
        const TlInfo *p = tl_info(e->cx, part->ty, f->generics);
        uint32_t off;
        if (part->own != IR_NONE || part->is_addr || !p || !p->is.known || !p->is.trivial ||
            p->is.address_only || !p->fixed || (p->size != 1 && p->size != 2 && p->size != 4 && p->size != 8) ||
            !tl_field_offset(e->cx, v->ty, NULL, k, f->generics, &off) || off != end ||
            (!tuple && (!tl_field_offset(e->cx, v->ty, fields.items[k], 0, f->generics, &off) ||
                        off != end))) return;
        end += p->size;
    }
    if (end != t->size) return;

    Arena *a = e->cx->scratch;
    for (uint32_t k = 0; k < build->operand_count; ++k) {
        IrValue *part = build->operands[k];
        IrOp op = tuple ? IR_TUPLE_ELEMENT_ADDR_OP : IR_STRUCT_ELEMENT_ADDR_OP;
        IrValue *addr = ra_transfer(a, store, op, dst, NULL, f->value_count++);
        addr->is_addr = true;
        addr->ty = part->ty;
        if (tuple) addr->def->at.index = k;
        else addr->def->at.decl = fields.items[k];
        ra_transfer(a, store, IR_STORE_OP, part, addr, 0);
    }
    ra_drop_dead(store);
    ra_drop_dead(build);
}

static IrValue *ra_save(EmFn *e, EmPlan *plan, RaWork *work, IrInst *at, IrOp op, IrValue *v) {
    IrValue *save = ra_transfer(e->cx->scratch, at, op, v, NULL, work->next++);
    EmHome h = e->homes[v->id];
    h.kind = EM_HOME_SLOT;
    h.offset = plan->frame_bytes = pack_align_end(plan->frame_bytes, h.size, h.align);
    e->homes[save->id] = h;
    return save;
}

static void ra_stage_args(IrInst *i, IrValue *v, IrValue *save) {
    for (uint32_t k = 1; k < i->operand_count; ++k) {
        if (i->operands[k] != v) continue;
        i->operands[k] = save;
        v->uses--;
        save->uses++;
    }
}

/* Two live names can share a register, e.g. a scalar and its wrapper.
 * Reuse a whole-word save only for identical clobber ranges. A staged
 * argument still needs its own home at every call in the range. */
static bool ra_already_saved(const RaCross *saved, const RaCross *s, const IrValue *v) {
    if (!s->reload) return false;
    for (; saved; saved = saved->next) {
        if (!saved->reload || saved->at != s->at || saved->last != s->last) continue;
        for (const IrInst *i = s->at; i != s->last->next; i = i->next)
            for (uint32_t k = 0; k < i->operand_count; ++k)
                if (i->operands[k] == v) return false;
        return true;
    }
    return false;
}

/* Materialize only splits selected by coloring. The fresh reload result
 * writes the same physical register as the live value. A separate id keeps
 * its original definition intact. Spill temporaries participate in normal
 * frame coloring, so mutually exclusive arms can reuse the same bytes. */
static void ra_spill(EmFn *e, EmPlan *plan, RaWork *work, const RaCand *c,
                     uint8_t reg, uint8_t *homes, const RaCross **saved) {
    Arena *a = e->cx->scratch;
    IrValue *v = work->values[c->vid];
    const EmHome h = e->homes[c->vid];
    /* A computed address must be saved as pointer bits even when its
     * pointee is larger than a word. A forwarding move can fold away. */
    IrOp move = v->is_addr ? IR_UNCHECKED_ADDR_CAST_OP : IR_MOVE_VALUE_OP;
    const RaCross *prev = NULL;
    if (saved && !c->is_slot && !v->is_addr && h.size == 8) {
        prev = saved[reg];
        saved[reg] = c->cold;
    }
    for (const RaCross *s = c->cold; s; s = s->next) {
        if (prev && ra_already_saved(prev, s, v)) continue;
        IrValue *save = ra_save(e, plan, work, s->at, c->is_slot ? IR_LOAD_OP : move, v);
        if (c->is_slot) {
            ra_transfer(a, s->last->next, IR_STORE_OP, save, v, 0);
        } else {
            /* A scalar argument which is also live through the call must
             * be read from the save before any argument registers move.
             * All calls in a coalesced run see the same saved bits. */
            for (IrInst *p = s->at; p != s->last->next; p = p->next) {
                if (p->op == IR_APPLY_OP || p->op == IR_BEGIN_APPLY_OP) ra_stage_args(p, v, save);
            }
            if (!s->reload) continue;
            IrValue *reload = ra_transfer(a, s->last->next, move, save, NULL, work->next++);
            e->homes[reload->id] = (EmHome){.kind = EM_HOME_SLOT, .size = h.size, .align = h.align};
            homes[reload->id] = reg;
        }
    }
}

/* For straight-line register argument setup a dying local only needs
 * to avoid earlier destinations. Include every occurrence, even if the
 * same value fills two arguments. Metadata or temporary preparation can
 * itself call out and still needs the normal save. */
static bool ra_last_arg(EmFn *e, const IrInst *i, const IrValue *v, uint32_t *forbid) {
    /* Keep live-ins splittable instead of constraining their hot uses. */
    if (v->block != i->block) return false;
    const IrInst *ref = i->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func || e->plan->fast_tail) return false;
    const AbiCall *c = em_call_plan(e, i);
    if (!c || c->generic_count || c->stack_size || c->is_async || c->may_throw || c->is_c) return false;
    uint32_t written = 0, hazards = 0;
    bool seen = false;
    for (uint32_t j = 0; j < c->arg_count; ++j) {
        const AbiArg *arg = c->args + j;
        if (!abi_scalar_x_arg(arg)) return false;
        if (arg->ir_index == UINT32_MAX) {
            if (arg->kind != ABI_ARG_RESULT_ADDRESS && arg->kind != ABI_ARG_CORO_BUFFER) return false;
        } else {
            if (arg->ir_index + 1 >= i->operand_count) return false;
            if (i->operands[arg->ir_index + 1] == v) {
                hazards |= written;
                seen = true;
            }
        }
        written |= 1u << arg->spots[0].reg;
    }
    if (seen) *forbid |= hazards;
    return seen;
}

/* ---- Full GP Register Allocator ---- */

static bool ra_gp(EmFn *e, EmPlan *plan, uint32_t max_holds, uint32_t *saves_io, RaWork *work) {
    if (!e || !plan || !saves_io || e->frame != EM_SYNC) return false;
    if (plan->dynamic_sp) return false;
    if (e->em && e->em->dbg) return false;
    if (!e->cx || !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE) return false;

    const IrFunc *f = e->f;
    if (!f || !f->blocks.count || f->blocks.count > RA_MAX_BLOCKS ||
        f->block_count > RA_MAX_BLOCKS || f->value_count == 0 || f->value_count > RA_MAX_VALUES)
        return false;

    Arena *a = e->cx->scratch;
    uint32_t nb = f->blocks.count;
    /* Analyze only defined ids. The final home maps also cover the
     * reserved ids which either allocator can consume at a split. */
    uint32_t vc = work ? work->next : f->value_count;

    bool *safe_bb_params = ONE_NEW_N(a, bool, f->block_count);
    for (uint32_t b = 1; b < f->block_count; ++b) safe_bb_params[b] = true;
    uint32_t *bb_idx = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t b = 0; b < f->block_count; ++b) bb_idx[b] = UINT32_MAX;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= f->block_count) return false;
        bb_idx[bb->id] = b;
    }

    /* Check whether the function is strictly call-free (no direct/indirect/runtime calls),
     * whether it may throw, and whether any callee or ABI convention uses x20 / x21. */
    bool pure_leaf = (plan->base == 29) && !(e->abi && e->abi->may_throw);
    bool any_throw = (e->abi && e->abi->may_throw);
    bool x20_fixed_reserved = (plan->base != 29) || abi_uses_reg(e->abi, 20);
    bool uses_x20 = x20_fixed_reserved;
    bool x21_fixed_reserved = (plan->base != 29) || any_throw || abi_uses_reg(e->abi, 21);
    bool uses_x21 = x21_fixed_reserved;
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (pure_leaf && !is_no_call_inst(e, i, false)) pure_leaf = false;
            if (i->op == IR_EXTRACT_EXECUTOR_OP) uses_x20 = true;
            if (i->op == IR_TRY_APPLY_OP || i->op == IR_THROW_OP ||
                i->op == IR_ALLOC_ERROR_BOX_OP || i->op == IR_DEALLOC_ERROR_BOX_OP) {
                any_throw = true;
                uses_x21 = true;
            }
            if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                if (i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i)) continue;
                const AbiCall *c = em_call_plan(e, i);
                if (!c || c->is_async || c->resume) {
                    any_throw = true;
                    uses_x20 = true;
                    uses_x21 = true;
                } else {
                    if (c->may_throw) {
                        any_throw = true;
                        uses_x21 = true;
                    }
                    if (abi_uses_reg(c, 20)) uses_x20 = true;
                    if (abi_uses_reg(c, 21)) uses_x21 = true;
                }
            }
        }
    }

    uint32_t reserved = 0;
    if (x20_fixed_reserved) reserved |= 1u << 20;
    /* Only globally reserve x21 when the function itself may throw or uses x21 in its ABI;
     * otherwise allow non-x21-crossing candidates to use x21 (paired with x22 for free). */
    if (x21_fixed_reserved) reserved |= 1u << 21;
    if (e->abi && (e->abi->may_throw || abi_uses_reg(e->abi, 21))) reserved |= 1u << 22;
    uint32_t holds_left = max_holds;
    if ((*saves_io & 0x00180000u) && holds_left > 0 && !(reserved & (1u << 19))) {
        reserved |= 1u << 19;
        holds_left--;
    }
    if (*saves_io & (1u << 22)) reserved |= 1u << 22;
    for (unsigned r = 23; r <= 28; ++r) {
        unsigned pair_lo = (r & 1u) ? r : (r - 1u);
        if (!((*saves_io >> pair_lo) & 3u)) continue;
        if (holds_left == 0) break;
        if (!(reserved & (1u << r))) {
            reserved |= 1u << r;
            holds_left--;
        }
    }
    uint32_t hold_saves = *saves_io;

    /* Caller-saved pool (x2..x8) is zero-save and unlocked for any candidate
     * whose live range does not cross a call/clobbering instruction, even when
     * cold blocks contain calls. x0 cannot be returned by em_reg_of (0 = mem). */
    bool use_caller = pure_leaf && e->abi && e->abi->generic_count == 0 && !any_throw;
    if (use_caller) {
        for (uint32_t aj = 0; aj < e->abi->arg_count; ++aj) {
            const AbiArg *a0 = &e->abi->args[aj];
            if (a0->ir_index == UINT32_MAX && a0->kind != ABI_ARG_RESULT_ADDRESS) {
                use_caller = false;
                break;
            }
        }
    }
    uint32_t caller_mask = 0;
    uint8_t caller_regs[8];
    uint32_t caller_count = 0;
    if (plan->base == 29 && e->abi) {
        static const uint8_t cpref[] = {2, 3, 4, 5, 6, 7, 8};
        for (size_t k = 0; k < sizeof(cpref); ++k) {
            uint8_t r = cpref[k];
            if (r == 8 && e->abi->results.indirect) continue;
            caller_regs[caller_count++] = r;
            caller_mask |= 1u << r;
        }
    }

    uint8_t callee_regs[10];
    uint32_t callee_count = 0;
    uint32_t callee_mask = 0;
    uint32_t base_saves = *saves_io;
    if ((base_saves & (1u << 20)) && !(reserved & (1u << 19))) { callee_regs[callee_count++] = 19; callee_mask |= 1u << 19; }
    if ((base_saves & (1u << 20)) && !(reserved & (1u << 20))) { callee_regs[callee_count++] = 20; callee_mask |= 1u << 20; }
    if ((base_saves & (1u << 21)) && !(reserved & (1u << 21))) { callee_regs[callee_count++] = 21; callee_mask |= 1u << 21; }
    if ((base_saves & (1u << 21)) && !(reserved & (1u << 22))) { callee_regs[callee_count++] = 22; callee_mask |= 1u << 22; }
    static const uint8_t pref[] = {23, 24, 25, 26, 27, 28, 19, 22, 20, 21};
    for (size_t k = 0; k < sizeof(pref); ++k) {
        uint8_t r = pref[k];
        if ((reserved & (1u << r)) || (callee_mask & (1u << r))) continue;
        callee_regs[callee_count++] = r;
        callee_mask |= 1u << r;
    }
    uint32_t all_avail_mask = caller_mask | callee_mask;
    if (!all_avail_mask) {
        return false;
    }

    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *term = f->blocks.items[b]->last;
        if (!term || !term->at.succs) continue;
        bool safe_t = is_safe_edge_term(term->op);
        const AbiCall *tc = (term->op == IR_TRY_APPLY_OP) ? em_call_plan(e, term) : NULL;
        for (uint32_t s = 0; s < term->at.succ_count; ++s) {
            const IrSucc *sc = &term->at.succs[s];
            const IrBlock *to = sc->block;
            if (!to || to->id >= f->block_count) continue;
            if (term->op == IR_TRY_APPLY_OP) {
                /* Match em_call.c's exact register-homed fast path for single scalar ABI_X edges. */
                bool edge_ok = false;
                if (tc && !tc->is_c && !tc->is_async && !tc->resume && tc->may_throw &&
                    term->at.succ_count == 2 && s < 2 && sc->count == 0 && to->params.count == 1) {
                    const IrValue *dst = to->params.items[0];
                    const AbiResults *er = (s == 0) ? &tc->results : &tc->error;
                    if (dst && !dst->is_addr && dst->id < vc &&
                        er->count == 1 && !er->indirect && er->piece_count == 1 &&
                        er->spots && er->spots->where == ABI_X &&
                        er->pieces && er->pieces->size <= 8 &&
                        !er->pieces->sign_extend && er->pieces->bits != 1 &&
                        e->homes[dst->id].size == er->pieces->size) {
                        edge_ok = true;
                    }
                }
                if (!edge_ok) safe_bb_params[to->id] = false;
                continue;
            }
            if (!safe_t || (term->op == IR_SWITCH_ENUM_OP && to->params.count != sc->count))
                safe_bb_params[to->id] = false;
        }
    }

    /* Map static begin_access chains back to candidate scalar alloc_stack roots. */
    bool *slot_elig = ONE_NEW_N(a, bool, vc);
    int32_t *slot_root = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t i = 0; i < vc; ++i) slot_root[i] = -1;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                const IrValue *s = i->results[0];
                if (is_scalar_alloc_stack(e, s)) {
                    slot_elig[s->id] = true;
                    slot_root[s->id] = (int32_t)s->id;
                }
            }
        }
    }
    for (int pass = 0; pass < 4; ++pass) {
        bool ch = false;
        for (uint32_t b = 0; b < nb; ++b) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    const IrValue *src = i->operands[0], *dst = i->results[0];
                    if (src && dst && src->id < vc && dst->id < vc &&
                        slot_root[src->id] >= 0 && slot_root[dst->id] < 0) {
                        slot_root[dst->id] = slot_root[src->id];
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *op = i->operands[k];
                uint32_t root = root_slot_of(op, slot_root, vc);
                if (root == UINT32_MAX || !slot_elig[root]) continue;
                bool ok = false;
                if (i->op == IR_LOAD_OP && k == 0 && i->result_count == 1) ok = true;
                else if (i->op == IR_STORE_OP && k == 1 && i->operand_count >= 2 && i->operands[0] != op) ok = true;
                else if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) && k == 0 &&
                         i->result_count == 1 && slot_root[i->results[0]->id] == (int32_t)root) ok = true;
                else if (i->op == IR_END_ACCESS_OP && k == 0 && op->id != root) ok = true;
                else if (i->op == IR_DEALLOC_STACK_OP && k == 0 && op->id == root) ok = true;
                else if (i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) ok = true;
                if (!ok) slot_elig[root] = false;
            }
        }
    }

    /* Screen candidate scalar SSA values and non-escaping folded pointer values. */
    bool *eligible = ONE_NEW_N(a, bool, vc);
    bool *addr_elig = ONE_NEW_N(a, bool, vc);
    uint32_t *address_args = NULL;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            const IrValue *v = bb->params.items[j];
            if (is_scalar_val(e, v) && is_allowed_def(e, v, safe_bb_params))
                eligible[v->id] = true;
            else if (work && !b && v->is_addr && v != f->self_from &&
                     v->uses && e->homes[v->id].kind == EM_HOME_SLOT &&
                     e->homes[v->id].size == 8 && is_allowed_def(e, v, safe_bb_params))
                eligible[v->id] = addr_elig[v->id] = true;
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *v = i->results[j];
                if (!v) continue;
                if (is_borrowed_word(e, v) || (is_scalar_val(e, v) && is_allowed_def(e, v, safe_bb_params))) {
                    eligible[v->id] = true;
                } else if (v->is_addr && v->id < vc && v->uses > 0 &&
                           e->homes[v->id].kind == EM_HOME_SLOT && e->homes[v->id].size == 8 &&
                           (i->op == IR_POINTER_TO_ADDRESS_OP || i->op == IR_INDEX_ADDR_OP ||
                            (i->op == IR_TAKE_ENUM_DATA_ADDR_OP && is_no_call_inst(e, i, false)) ||
                            i->op == IR_REF_TAIL_ADDR_OP || i->op == IR_REF_ELEMENT_ADDR_OP ||
                            i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP ||
                            (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                             slot_root[v->id] < 0)) &&
                           !em_addr_is_dead_after_fold(e, v)) {
                    if (i->op == IR_POINTER_TO_ADDRESS_OP &&
                        (i->operand_count != 1 || i->operands[0]->is_addr ||
                         i->operands[0]->id >= vc || e->homes[i->operands[0]->id].size != 8))
                        continue;
                    addr_elig[v->id] = true;
                    eligible[v->id] = true;
                }
            }
        }
    }
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (!v || v->id >= vc || !eligible[v->id]) continue;
                if (addr_elig[v->id]) {
                    bool ok = false;
                    if ((i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) && k == 0) ok = true;
                    else if (i->op == IR_STORE_OP && k == 1 && i->operand_count >= 2 &&
                             i->operands[0] != v && is_no_call_inst(e, i, false)) ok = true;
                    else if (i->op == IR_INDEX_ADDR_OP && k == 0 && i->operand_count == 2) ok = true;
                    else if ((i->op == IR_IS_UNIQUE_OP || i->op == IR_ADDRESS_TO_POINTER_OP) &&
                             k == 0 && i->operand_count == 1) ok = true;
                    else if ((i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_TUPLE_ELEMENT_ADDR_OP) &&
                             k == 0 && i->result_count == 1) ok = true;
                    else if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                             k == 0 && i->result_count == 1) ok = true;
                    else if (i->op == IR_END_ACCESS_OP && k == 0 && v->def &&
                             v->def->op == IR_BEGIN_ACCESS_OP && !(v->def->at.flags & IR_F_DYNAMIC)) ok = true;
                    else if (i->op == IR_END_BORROW_OP || i->op == IR_END_LIFETIME_OP ||
                             i->op == IR_FIX_LIFETIME_OP || i->op == IR_DEBUG_VALUE_OP) ok = true;
                    else if (work && !v->def && i->op == IR_APPLY_OP && k && v->uses > 1 &&
                             !em_can_fold_literal_apply(e, i)) {
                        if (!address_args) address_args = ONE_NEW_N(a, uint32_t, vc);
                        ++address_args[v->id];
                        ok = true;
                    }
                    if (!ok) { eligible[v->id] = false; addr_elig[v->id] = false; }
                    continue;
                }
                if (!is_allowed_use(e, i, v)) { eligible[v->id] = false; continue; }
                if (i->op == IR_POINTER_TO_ADDRESS_OP && v->def &&
                    v->def->op == IR_INDEX_RAW_POINTER_OP &&
                    v->def->block == i->block && v->uses == 1) {
                    if (!i->result_count || !i->results[0] || !addr_elig[i->results[0]->id])
                        eligible[v->id] = false;
                }
            }
        }
    }
    if (!em_ok(e)) return false;

    uint32_t *weights = work ? work->weights : ONE_NEW_N(a, uint32_t, nb);
    if (!work) compute_loop_weights(a, f, nb, bb_idx, weights);

    uint32_t *val_score = ONE_NEW_N(a, uint32_t, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        uint32_t w = weights[b];
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            const IrValue *v = bb->params.items[j];
            if (eligible[v->id]) {
                uint32_t add = (b > 0 && w >= 10) ? w * 3 : w;
                if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
            }
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (ra_marker(i->op)) continue;
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *v = i->results[j];
                if (v && eligible[v->id]) {
                    bool is_cheap = false;
                    uint32_t add = w;
                    if (w >= 10 && is_pure_remat_int_val(e, v, &is_cheap))
                        add = is_cheap ? 1u : (w > 4u ? w / 4u : 1u);
                    if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
                }
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (v && v->id < vc && eligible[v->id]) {
                    uint32_t add = w;
                    if (w >= 10 && v->def) {
                        bool is_cheap = false;
                        if (is_pure_remat_int_val(e, v, &is_cheap)) {
                            add = is_cheap ? 1u : (w > 4u ? w / 4u : 1u);
                        } else if (addr_elig[v->id] && v->def->block &&
                                   v->def->block->id < f->block_count &&
                                   bb_idx[v->def->block->id] < nb &&
                                   weights[bb_idx[v->def->block->id]] < w) {
                            add = w * 3u;
                        }
                    }
                    if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
                }
            }
            if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && slot_elig[root]) {
                    uint32_t add = w * 4;
                    if (val_score[root] <= UINT32_MAX - add) val_score[root] += add;
                }
            } else if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && slot_elig[root]) {
                    uint32_t add = w * 4;
                    if (val_score[root] <= UINT32_MAX - add) val_score[root] += add;
                }
            }
        }
    }

    int32_t *vid_to_cid = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t i = 0; i < vc; ++i) vid_to_cid[i] = -1;
    RaCand *cands = ONE_NEW_N(a, RaCand, vc < RA_MAX_CANDS ? vc : RA_MAX_CANDS);
    uint32_t nc = 0;
    for (uint32_t vid = 0; vid < vc; ++vid) {
        bool is_slot = slot_elig[vid];
        if ((!eligible[vid] && !is_slot) || !val_score[vid]) continue;
        int sc = (int)(val_score[vid] > INT32_MAX ? INT32_MAX : val_score[vid]);
        if (nc < RA_MAX_CANDS) {
            vid_to_cid[vid] = (int32_t)nc;
            cands[nc].vid = vid;
            cands[nc].score = sc;
            cands[nc].is_slot = is_slot;
            nc++;
        } else {
            uint32_t worst = 0;
            for (uint32_t j = 1; j < nc; ++j)
                if (cands[j].score < cands[worst].score) worst = j;
            if (sc > cands[worst].score) {
                vid_to_cid[cands[worst].vid] = -1;
                vid_to_cid[vid] = (int32_t)worst;
                cands[worst].vid = vid;
                cands[worst].score = sc;
                cands[worst].is_slot = is_slot;
            }
        }
    }
    if (!nc) {
        return false;
    }

    /* Record incoming ABI register preferences and em_prologue clobber constraints
     * so caller-saved entry params stay in-place or in x2..x8 without overwriting
     * a later-read incoming/hidden argument, even when cold blocks call or throw. */
    bool caller_entry_ok = e->abi && e->abi->generic_count == 0;
    if (caller_entry_ok) {
        const IrBlock *entry = f->blocks.items[0];
        for (uint32_t aj = 0; aj < e->abi->arg_count; ++aj) {
            const AbiArg *arg = &e->abi->args[aj];
            if (arg->ir_index == UINT32_MAX || arg->ir_index >= entry->params.count) continue;
            const IrValue *pv = entry->params.items[arg->ir_index];
            if (!pv || pv->id >= vc) continue;
            int32_t cid = vid_to_cid[pv->id];
            if (cid < 0) continue;
            if (abi_scalar_x_arg(arg) && (caller_mask & (1u << arg->spots[0].reg)))
                cands[cid].pref_reg = arg->spots[0].reg;
            uint32_t later_mask = 0;
            for (uint32_t aj2 = aj + 1; aj2 < e->abi->arg_count; ++aj2) {
                const AbiArg *a2 = &e->abi->args[aj2];
                for (uint32_t k = 0; k < a2->count; ++k) {
                    if (a2->spots[k].where != ABI_X) continue;
                    uint8_t r2 = a2->spots[k].reg;
                    if (r2 < 31) later_mask |= 1u << r2;
                    if (a2->pieces[k].cls == ABI_PAIR && r2 + 1u < 31) later_mask |= 1u << (r2 + 1u);
                }
            }
            cands[cid].caller_forbid = later_mask & caller_mask;
        }
    }

    /* Collect loop-weighted copy-affinity hints. */
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        uint32_t w = weights[b];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_BEGIN_BORROW_OP ||
                 i->op == IR_MARK_DEPENDENCE_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP ||
                 i->op == IR_COPY_VALUE_OP || i->op == IR_STRUCT_OP ||
                 i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP ||
                 i->op == IR_POINTER_TO_ADDRESS_OP ||
                 (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_BRIDGE_BITS)) &&
                i->operand_count == 1 && i->result_count == 1) {
                int32_t ca = vid_to_cid[i->operands[0]->id], cb = vid_to_cid[i->results[0]->id];
                if (ca >= 0 && cb >= 0) add_copy_w(cands, (uint32_t)ca, (uint32_t)cb, w);
            }
            bool comm = false;
            if (is_coalesce_builtin(i, &comm)) {
                bool is_addr_shl = false;
                if (ir_find_builtin(i->at.text) == IR_BI_SHL && i->operand_count == 2 &&
                    i->operands[1]->def && i->operands[1]->def->op == IR_INTEGER_LITERAL_OP) {
                    StrView sv = i->operands[1]->def->at.text;
                    if (sv.ptr && sv.len == 1 && sv.ptr[0] >= '1' && sv.ptr[0] <= '3') {
                        /* Avoid coalescing shl #1/#2/#3 in-place when feeding index_raw_pointer
                         * so scaled [base, idx, lsl #1/#2/#3] loads/stores can keep idx live. */
                        for (const IrInst *it = i->next; it; it = it->next) {
                            if (it->op == IR_INDEX_RAW_POINTER_OP && it->operand_count == 2 &&
                                it->operands[1] == i->results[0]) {
                                is_addr_shl = true;
                                break;
                            }
                        }
                    }
                }
                if (!is_addr_shl) {
                    int32_t cr = vid_to_cid[i->results[0]->id];
                    int32_t c0 = vid_to_cid[i->operands[0]->id];
                    if (cr >= 0 && c0 >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)c0, w);
                    if (comm && cr >= 0) {
                        int32_t c1 = vid_to_cid[i->operands[1]->id];
                        if (c1 >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)c1, w);
                    }
                }
            }
            if (i->op == IR_LOAD_OP && i->operand_count >= 1 && i->result_count == 1) {
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    int32_t cr = vid_to_cid[root];
                    int32_t cv = vid_to_cid[i->results[0]->id];
                    if (cv >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cv, w * 4);
                    if (i->next && (i->next->op == IR_STRUCT_EXTRACT_OP || i->next->op == IR_STRUCT_OP) &&
                        i->next->operand_count == 1 && i->next->result_count == 1 &&
                        i->next->operands[0] == i->results[0]) {
                        int32_t ce = vid_to_cid[i->next->results[0]->id];
                        if (ce >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)ce, w * 4);
                    }
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    int32_t cr = vid_to_cid[root];
                    const IrValue *sv = i->operands[0];
                    int32_t cv = vid_to_cid[sv->id];
                    if (cv >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cv, w * 4);
                    if (sv->def && (sv->def->op == IR_STRUCT_OP || sv->def->op == IR_STRUCT_EXTRACT_OP) &&
                        sv->def->operand_count == 1 && sv->def->operands[0]->id < vc) {
                        int32_t cw = vid_to_cid[sv->def->operands[0]->id];
                        if (cw >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cw, w * 4);
                    }
                }
            }
            if (is_safe_edge_term(i->op) && i->at.succs) {
                for (uint32_t s = 0; s < i->at.succ_count; ++s) {
                    const IrSucc *sc = &i->at.succs[s];
                    const IrBlock *to = sc->block;
                    if (!to) continue;
                    uint32_t ew = w;
                    if (to->id < f->block_count && bb_idx[to->id] < nb && weights[bb_idx[to->id]] > ew)
                        ew = weights[bb_idx[to->id]];
                    uint32_t first = to->params.count - sc->count;
                    for (uint32_t k = 0; k < sc->count; ++k) {
                        int32_t cs = vid_to_cid[i->operands[sc->first + k]->id];
                        int32_t cd = vid_to_cid[to->params.items[first + k]->id];
                        if (cs >= 0 && cd >= 0) add_copy_w(cands, (uint32_t)cs, (uint32_t)cd, ew);
                    }
                }
            }
        }
    }

    /* Iterative backward liveness over SSA + slot candidates. */
    BitMat live_in = bm_new(a, nb, nc);
    BitMat live_out = bm_new(a, nb, nc);
    uint32_t words = live_in.words;
    uint64_t *sl = ONE_NEW_N(a, uint64_t, words);
    uint64_t *cur = ONE_NEW_N(a, uint64_t, words);
    bool converged = false;
    for (uint32_t iter = 0; iter < 64; ++iter) {
        bool ch = false;
        for (int32_t b = (int32_t)nb - 1; b >= 0; --b) {
            const IrBlock *bb = f->blocks.items[b];
            uint64_t *out = bm_row(&live_out, (uint32_t)b);
            bs_zero(out, words);
            const IrInst *term = bb->last;
            if (term && term->at.succs) {
                for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                    const IrBlock *to = term->at.succs[s].block;
                    if (!to || to->id >= f->block_count) continue;
                    uint32_t ti = bb_idx[to->id];
                    if (ti >= nb) continue;
                    bs_copy(sl, bm_crow(&live_in, ti), words);
                    for (uint32_t p = 0; p < to->params.count; ++p) {
                        int32_t pc = vid_to_cid[to->params.items[p]->id];
                        if (pc >= 0) bs_clr(sl, (uint32_t)pc);
                    }
                    bs_or(out, sl, words);
                }
            }
            bs_copy(cur, out, words);
            for (const IrInst *i = bb->last; i; i = i->prev) {
                if (ra_marker(i->op)) continue;
                if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                    uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                    if (root != UINT32_MAX && vid_to_cid[root] >= 0)
                        bs_clr(cur, (uint32_t)vid_to_cid[root]);
                    else
                        mark_folded_addr_live(e, i->operands[1], vid_to_cid, cands, vc, cur,
                                              false, false, false, NULL, NULL, NULL, 0);
                    const IrValue *sv = i->operands[0];
                    if (sv && sv->id < vc && vid_to_cid[sv->id] >= 0)
                        bs_set(cur, (uint32_t)vid_to_cid[sv->id]);
                    continue;
                }
                if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                    for (uint32_t j = 0; j < i->result_count; ++j) {
                        const IrValue *r = i->results[j];
                        if (r && r->id < vc && vid_to_cid[r->id] >= 0)
                            bs_clr(cur, (uint32_t)vid_to_cid[r->id]);
                    }
                    uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                    if (root != UINT32_MAX && vid_to_cid[root] >= 0)
                        bs_set(cur, (uint32_t)vid_to_cid[root]);
                    else
                        mark_folded_addr_live(e, i->operands[0], vid_to_cid, cands, vc, cur,
                                              false, false, false, NULL, NULL, NULL, 0);
                    continue;
                }
                for (uint32_t j = 0; j < i->result_count; ++j) {
                    const IrValue *r = i->results[j];
                    if (r && r->id < vc && vid_to_cid[r->id] >= 0)
                        bs_clr(cur, (uint32_t)vid_to_cid[r->id]);
                }
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    const IrValue *op = i->operands[k];
                    if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot)
                        bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
            for (uint32_t p = 0; p < bb->params.count; ++p) {
                int32_t pc = vid_to_cid[bb->params.items[p]->id];
                if (pc >= 0) bs_clr(cur, (uint32_t)pc);
            }
            uint64_t *in_r = bm_row(&live_in, (uint32_t)b);
            if (!bs_eq(cur, in_r, words)) { bs_copy(in_r, cur, words); ch = true; }
        }
        if (!ch) { converged = true; break; }
    }
    if (!converged) {
        return false;
    }

    bool *disq_slot = ONE_NEW_N(a, bool, nc);
    const uint64_t *in0 = bm_crow(&live_in, 0);
    for (uint32_t cid = 0; cid < nc; ++cid) {
        if (cands[cid].is_slot && bs_get(in0, cid))
            disq_slot[cid] = true;
    }

    /* Populate value lookup table before interference construction for copy-coalesce checks. */
    IrValue **val_by_id = ONE_NEW_N(a, IrValue *, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (uint32_t p = 0; p < bb->params.count; ++p)
            if (bb->params.items[p]->id < vc) val_by_id[bb->params.items[p]->id] = bb->params.items[p];
        for (const IrInst *i = bb->first; i; i = i->next)
            for (uint32_t j = 0; j < i->result_count; ++j)
                if (i->results[j] && i->results[j]->id < vc) val_by_id[i->results[j]->id] = i->results[j];
    }

    /* Build interference graph and per-candidate call-crossing / x20 / x21-clobber masks. */
    BitMat interf = bm_new(a, nc, nc);
    bool *crosses_call = ONE_NEW_N(a, bool, nc);
    bool *crosses_x20 = ONE_NEW_N(a, bool, nc);
    bool *crosses_x21 = ONE_NEW_N(a, bool, nc);
    if (x20_fixed_reserved) {
        for (uint32_t cid = 0; cid < nc; ++cid) crosses_x20[cid] = true;
    }
    if (x21_fixed_reserved) {
        for (uint32_t cid = 0; cid < nc; ++cid) crosses_x21[cid] = true;
    }
    if (!caller_entry_ok) {
        const IrBlock *entry = f->blocks.items[0];
        for (uint32_t j = 0; j < entry->params.count; ++j) {
            const IrValue *pv = entry->params.items[j];
            if (pv && pv->id < vc && vid_to_cid[pv->id] >= 0)
                crosses_call[vid_to_cid[pv->id]] = true;
        }
    }
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        bs_copy(cur, bm_crow(&live_out, b), words);
        for (IrInst *i = bb->last; i; i = i->prev) {
            if (ra_marker(i->op)) continue;
            bool is_clobber = !is_no_call_inst(e, i, false);
            bool is_x20_clob = false;
            bool is_x21_clob = false;
            if (uses_x20 && !x20_fixed_reserved) {
                if (i->op == IR_EXTRACT_EXECUTOR_OP) {
                    is_x20_clob = true;
                } else if (i->op == IR_APPLY_OP || i->op == IR_TRY_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                    if (!(i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i))) {
                        const AbiCall *cc = em_call_plan(e, i);
                        if (!cc || cc->is_async || cc->resume || abi_uses_reg(cc, 20))
                            is_x20_clob = true;
                    }
                }
            }
            if (uses_x21 && !x21_fixed_reserved) {
                if (i->op == IR_TRY_APPLY_OP || i->op == IR_THROW_OP ||
                    i->op == IR_ALLOC_ERROR_BOX_OP || i->op == IR_DEALLOC_ERROR_BOX_OP) {
                    is_x21_clob = true;
                } else if (i->op == IR_APPLY_OP || i->op == IR_BEGIN_APPLY_OP) {
                    if (!(i->op == IR_APPLY_OP && em_can_fold_literal_apply(e, i))) {
                        const AbiCall *cc = em_call_plan(e, i);
                        if (!cc || cc->is_async || cc->resume || cc->may_throw || abi_uses_reg(cc, 21))
                            is_x21_clob = true;
                    }
                }
            }
            if (i == bb->last && i->at.succs) {
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    const IrValue *op = i->operands[k];
                    if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot)
                        bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    uint32_t rc = (uint32_t)vid_to_cid[root];
                    uint64_t *ir = bm_row(&interf, rc);
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                            bits &= bits - 1;
                        }
                    }
                    bs_clr(cur, rc);
                }
                if (is_clobber || is_x20_clob || is_x21_clob) {
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (is_clobber) ra_cross(a, work, &cands[oc], &crosses_call[oc], i, weights[b], true);
                            if (is_x20_clob) crosses_x20[oc] = true;
                            if (is_x21_clob) crosses_x21[oc] = true;
                            bits &= bits - 1;
                        }
                    }
                }
                if (root == UINT32_MAX) {
                    mark_folded_addr_live(e, i->operands[1], vid_to_cid, cands, vc, cur,
                                          is_clobber, is_x20_clob, is_x21_clob,
                                          crosses_call, crosses_x20, crosses_x21, 0);
                }
                const IrValue *sv = i->operands[0];
                if (sv && sv->id < vc && vid_to_cid[sv->id] >= 0) {
                    if (is_clobber) crosses_call[vid_to_cid[sv->id]] = true;
                    if (is_x20_clob) crosses_x20[vid_to_cid[sv->id]] = true;
                    if (is_x21_clob) crosses_x21[vid_to_cid[sv->id]] = true;
                    bs_set(cur, (uint32_t)vid_to_cid[sv->id]);
                }
                continue;
            }
            if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                uint32_t lroot = root_slot_of(i->operands[0], slot_root, vc);
                int32_t lroot_cid = (lroot != UINT32_MAX && vid_to_cid[lroot] >= 0) ? vid_to_cid[lroot] : -1;
                for (uint32_t j = 0; j < i->result_count; ++j) {
                    const IrValue *r = i->results[j];
                    if (!r || r->id >= vc || vid_to_cid[r->id] < 0) continue;
                    uint32_t rc = (uint32_t)vid_to_cid[r->id];
                    int32_t skip_cid = (lroot_cid >= 0 && val_by_id[lroot] &&
                                        same_scalar_rep(e, r, val_by_id[lroot]))
                                           ? lroot_cid
                                           : -1;
                    uint64_t *ir = bm_row(&interf, rc);
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (oc != rc && (int32_t)oc != skip_cid) {
                                bs_set(ir, oc);
                                bs_set(bm_row(&interf, oc), rc);
                            }
                            bits &= bits - 1;
                        }
                    }
                    bs_clr(cur, rc);
                }
                if (is_clobber || is_x20_clob || is_x21_clob) {
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (is_clobber) ra_cross(a, work, &cands[oc], &crosses_call[oc], i, weights[b], true);
                            if (is_x20_clob) crosses_x20[oc] = true;
                            if (is_x21_clob) crosses_x21[oc] = true;
                            bits &= bits - 1;
                        }
                    }
                }
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    if (is_clobber) crosses_call[vid_to_cid[root]] = true;
                    if (is_x20_clob) crosses_x20[vid_to_cid[root]] = true;
                    if (is_x21_clob) crosses_x21[vid_to_cid[root]] = true;
                    bs_set(cur, (uint32_t)vid_to_cid[root]);
                } else {
                    mark_folded_addr_live(e, i->operands[0], vid_to_cid, cands, vc, cur,
                                          is_clobber, is_x20_clob, is_x21_clob,
                                          crosses_call, crosses_x20, crosses_x21, 0);
                }
                continue;
            }
            if (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == IR_BI_SHL &&
                i->operand_count == 2 && i->result_count == 1 &&
                i->operands[1]->def && i->operands[1]->def->op == IR_INTEGER_LITERAL_OP) {
                StrView sv = i->operands[1]->def->at.text;
                if (sv.ptr && sv.len == 1 && sv.ptr[0] >= '1' && sv.ptr[0] <= '3') {
                    int32_t cr = vid_to_cid[i->results[0]->id];
                    int32_t c0 = vid_to_cid[i->operands[0]->id];
                    if (cr >= 0 && c0 >= 0 && cr != c0) {
                        for (const IrInst *it = i->next; it; it = it->next) {
                            if (it->op == IR_INDEX_RAW_POINTER_OP && it->operand_count == 2 &&
                                it->operands[1] == i->results[0]) {
                                bs_set(bm_row(&interf, (uint32_t)cr), (uint32_t)c0);
                                bs_set(bm_row(&interf, (uint32_t)c0), (uint32_t)cr);
                                break;
                            }
                        }
                    }
                }
            }
            int32_t copy_skip_cid = -1;
            if ((i->op == IR_MOVE_VALUE_OP || i->op == IR_COPY_VALUE_OP ||
                 i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP ||
                 i->op == IR_MARK_DEPENDENCE_OP || i->op == IR_STRUCT_OP ||
                 i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP) &&
                i->operand_count == 1 && i->result_count == 1 &&
                i->operands[0] && i->operands[0]->id < vc &&
                i->results[0] && i->results[0]->id < vc &&
                vid_to_cid[i->operands[0]->id] >= 0 &&
                !cands[vid_to_cid[i->operands[0]->id]].is_slot &&
                same_scalar_rep(e, i->results[0], i->operands[0])) {
                copy_skip_cid = vid_to_cid[i->operands[0]->id];
            }
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *r = i->results[j];
                if (!r || r->id >= vc || vid_to_cid[r->id] < 0) continue;
                uint32_t rc = (uint32_t)vid_to_cid[r->id];
                uint64_t *ir = bm_row(&interf, rc);
                for (uint32_t w = 0; w < words; ++w) {
                    uint64_t bits = cur[w];
                    while (bits) {
                        uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                        if (oc != rc && (int32_t)oc != copy_skip_cid) {
                            bs_set(ir, oc);
                            bs_set(bm_row(&interf, oc), rc);
                        }
                        bits &= bits - 1;
                    }
                }
                for (uint32_t j2 = j + 1; j2 < i->result_count; ++j2) {
                    const IrValue *r2 = i->results[j2];
                    if (r2 && r2->id < vc && vid_to_cid[r2->id] >= 0) {
                        uint32_t rc2 = (uint32_t)vid_to_cid[r2->id];
                        if (rc2 != rc) { bs_set(ir, rc2); bs_set(bm_row(&interf, rc2), rc); }
                    }
                }
                bs_clr(cur, rc);
            }
            if (is_clobber || is_x20_clob || is_x21_clob) {
                for (uint32_t w = 0; w < words; ++w) {
                    uint64_t bits = cur[w];
                    while (bits) {
                        uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                        if (is_clobber) ra_cross(a, work, &cands[oc], &crosses_call[oc], i, weights[b], true);
                        if (is_x20_clob) crosses_x20[oc] = true;
                        if (is_x21_clob) crosses_x21[oc] = true;
                        bits &= bits - 1;
                    }
                }
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *op = i->operands[k];
                if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot) {
                    /* Uniqueness reads its address before calling. Live-through
                     * operands were already accounted for above. */
                    if (is_clobber && i->op != IR_IS_UNIQUE_OP) {
                        uint32_t cid = (uint32_t)vid_to_cid[op->id];
                        RaCand *c = &cands[cid];
                        if (!k || (i->op != IR_APPLY_OP && i->op != IR_BEGIN_APPLY_OP) ||
                            (op->own != IR_NONE && op->own != IR_GUARANTEED))
                            crosses_call[cid] = true;
                        else if (!crosses_call[cid] && (!c->cold || c->cold->at != i) &&
                                 !ra_last_arg(e, i, op, &c->caller_forbid))
                            ra_cross(a, work, c, &crosses_call[cid], i, weights[b], false);
                    }
                    if (is_x20_clob) crosses_x20[vid_to_cid[op->id]] = true;
                    if (is_x21_clob) crosses_x21[vid_to_cid[op->id]] = true;
                    bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
        }
        for (uint32_t p = 0; p < bb->params.count; ++p) {
            int32_t pc = vid_to_cid[bb->params.items[p]->id];
            if (pc < 0) continue;
            uint64_t *ir = bm_row(&interf, (uint32_t)pc);
            for (uint32_t w = 0; w < words; ++w) {
                uint64_t bits = cur[w];
                while (bits) {
                    uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                    if (oc != (uint32_t)pc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), (uint32_t)pc); }
                    bits &= bits - 1;
                }
            }
            for (uint32_t p2 = p + 1; p2 < bb->params.count; ++p2) {
                int32_t pc2 = vid_to_cid[bb->params.items[p2]->id];
                if (pc2 >= 0 && pc2 != pc) { bs_set(ir, (uint32_t)pc2); bs_set(bm_row(&interf, (uint32_t)pc2), (uint32_t)pc); }
            }
            bs_clr(cur, (uint32_t)pc);
        }
    }

    /* A promoted variable can occupy a preserved register through many
     * otherwise independent loops. Discount its score as the number of
     * competing live ranges grows. Short local promotions keep priority. */
    if (work) {
        for (uint32_t cid = 0; cid < nc; ++cid) {
            RaCand *c = &cands[cid];
            if (!c->is_slot || (!crosses_call[cid] && !c->cold)) continue;
            const uint64_t *ir = bm_crow(&interf, cid);
            uint32_t degree = 0;
            for (uint32_t w = 0; w < words; ++w) degree += (uint32_t)__builtin_popcountll(ir[w]);
            c->score = (int)((uint64_t)c->score * 64 / (64 + degree));
        }
    }
    uint32_t *order = ONE_NEW_N(a, uint32_t, nc);
    for (uint32_t i = 0; i < nc; ++i) order[i] = i;
    for (uint32_t i = 1; i < nc; ++i) {
        uint32_t key = order[i];
        int ks = cands[key].score;
        uint32_t j = i;
        while (j > 0 && cands[order[j - 1]].score < ks) { order[j] = order[j - 1]; --j; }
        order[j] = key;
    }

    bool has_loop = false;
    for (uint32_t b = 0; b < nb; ++b) if (weights[b] >= 10) { has_loop = true; break; }
    bool any_crosses_call = false;
    if (has_loop) {
        for (uint32_t cid = 0; cid < nc; ++cid) {
            if (!disq_slot[cid] && (crosses_call[cid] || cands[cid].cold)) { any_crosses_call = true; break; }
        }
    }
    bool two_phase = has_loop && any_crosses_call;
    if (!has_loop && !use_caller) {
        uint32_t top_score = (uint32_t)cands[order[0]].score;
        bool has_zero_save = false;
        if (caller_mask) {
            for (uint32_t oi = 0; oi < nc; ++oi) {
                uint32_t cid = order[oi];
                if (!disq_slot[cid] && !crosses_call[cid] && cands[cid].score >= 2) {
                    has_zero_save = true;
                    break;
                }
            }
        }
        if (top_score < 5 && !(base_saves & (1u << 20)) && !has_zero_save) {
        return false;
        }
    }

    uint8_t *assigned = ONE_NEW_N(a, uint8_t, nc);
    uint32_t used_mask = 0;
    uint32_t assigned_count = 0;
    uint32_t new_saves = hold_saves;

    /* Across several independent cold edges, one or two references in
     * a nested loop can outrank a live range that has no split option.
     * For these sparse ranges a preserved register only buys the cost
     * of the cold saves. Keep the full loop score for caller registers. */
    const uint32_t *preserved = order;
    if (two_phase && work && caller_mask) {
        uint32_t *rank = NULL, *price = NULL;
        for (uint32_t oi = nc; oi--;) {
            uint32_t cid = order[oi];
            const RaCand *c = &cands[cid];
            if (crosses_call[cid] || c->cold_count < 2 || c->cold_cost != 2 * c->cold_count ||
                c->cold_count > work->remaining || work->values[c->vid]->uses > c->cold_cost ||
                c->cold_cost >= (uint32_t)c->score) continue;
            if (!rank) {
                rank = ONE_NEW_N(a, uint32_t, nc);
                price = ONE_NEW_N(a, uint32_t, nc);
                memcpy(rank, order, nc * sizeof *rank);
                for (uint32_t j = 0; j < nc; ++j) price[j] = (uint32_t)cands[j].score;
                preserved = rank;
            }
            price[cid] = c->cold_cost;
            uint32_t j = oi;
            while (j + 1 < nc && price[rank[j + 1]] > price[cid]) {
                rank[j] = rank[j + 1];
                ++j;
            }
            rank[j] = cid;
        }
    }
    for (int phase = 0; phase < (two_phase ? 2 : 1); ++phase) {
        for (uint32_t oi = 0; oi < nc; ++oi) {
            uint32_t cid = phase ? order[oi] : preserved[oi];
            if (disq_slot[cid] || assigned[cid]) continue;
            uint32_t staged = address_args ? address_args[cands[cid].vid] : 0;
            if (staged && staged > work->remaining) continue;
            bool split = cands[cid].cold && !crosses_call[cid] &&
                         cands[cid].cold_count <= work->remaining - staged;
            uint32_t cmask = (crosses_call[cid] || (cands[cid].cold && !split)) ? 0u : caller_mask;
            /* When !caller_entry_ok, never place entry parameters into caller-saved regs
             * so em_prologue cannot clobber a later-read incoming/hidden/generic ABI arg. */
            if (!caller_entry_ok && cmask) {
                const IrBlock *entry = f->blocks.items[0];
                for (uint32_t pj = 0; pj < entry->params.count; ++pj) {
                    if (entry->params.items[pj] && entry->params.items[pj]->id == cands[cid].vid) {
                        cmask = 0u;
                        break;
                    }
                }
            }
            /* Give hot state first use of preserved registers. Cold-only
             * values compete with short temporaries in the second round.
             * A hot value with cheap split points gets a second chance. */
            uint32_t vid = cands[cid].vid;
            bool cold_only = work && vid < work->first && !work->peak[vid];
            if (two_phase && phase == 0 && (cold_only || (cmask && !split))) continue;
            if (two_phase && phase == 1 && !cold_only && !cmask) continue;
            if (!has_loop && !use_caller && cands[cid].score < 3 && (!cmask || cands[cid].score < 2)) continue;
            if (!has_loop && use_caller && cands[cid].score < 2) continue;
            uint32_t forbid = cands[cid].caller_forbid;
            if (crosses_x20[cid]) forbid |= 1u << 20;
            if (crosses_x21[cid]) forbid |= 1u << 21;
            const uint64_t *ir = bm_crow(&interf, cid);
            for (uint32_t w = 0; w < words; ++w) {
                uint64_t bits = ir[w];
                while (bits) {
                    uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                    if (assigned[oc]) forbid |= 1u << assigned[oc];
                    bits &= bits - 1;
                }
            }
            uint32_t amask = cmask | callee_mask;
            uint8_t pick = 0;
            if (!has_loop) {
                /* Non-loop: prefer zero-save caller-saved x2..x8 first
                 * so small helper functions avoid prologue/epilogue stp/ldp saves. */
                if (cands[cid].pref_reg && !(forbid & (1u << cands[cid].pref_reg)) &&
                    (cmask & (1u << cands[cid].pref_reg))) {
                    pick = cands[cid].pref_reg;
                }
                if (!pick && cmask)
                    pick = pick_copy_color(&cands[cid], assigned, forbid, cmask);
                if (!pick)
                    pick = pick_copy_color(&cands[cid], assigned, forbid, amask);
                if (!pick && cmask) {
                    for (uint32_t k = 0; k < caller_count; ++k) {
                        uint8_t r = caller_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (forbid & (1u << r)) continue;
                        uint32_t pair_lo = (r & 1u) ? r : (uint32_t)(r - 1);
                        if ((new_saves >> pair_lo) & 3u) { pick = r; break; }
                    }
                }
                if (!pick && cands[cid].score >= 5) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
            } else if (!two_phase) {
                /* Call-free loop function: allocate callee-saved pool first
                 * (tracked in reg_homes_mask and saves), then overflow into x2..x8. */
                pick = pick_copy_color(&cands[cid], assigned, forbid, callee_mask);
                if (!pick && cmask)
                    pick = pick_copy_color(&cands[cid], assigned, forbid, cmask);
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (forbid & (1u << r)) continue;
                        uint32_t pair_lo = (r & 1u) ? r : (uint32_t)(r - 1);
                        if ((new_saves >> pair_lo) & 3u) { pick = r; break; }
                    }
                }
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
                if (!pick && cands[cid].pref_reg && !(forbid & (1u << cands[cid].pref_reg)) &&
                    (cmask & (1u << cands[cid].pref_reg))) {
                    pick = cands[cid].pref_reg;
                }
                if (!pick && cmask) {
                    for (uint32_t k = 0; k < caller_count; ++k) {
                        uint8_t r = caller_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
            } else if (phase == 0 || !cmask) {
                /* First round or pinned: callee-saved pool only. */
                pick = pick_copy_color(&cands[cid], assigned, forbid, callee_mask);
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (forbid & (1u << r)) continue;
                        uint32_t pair_lo = (r & 1u) ? r : (uint32_t)(r - 1);
                        if ((new_saves >> pair_lo) & 3u) { pick = r; break; }
                    }
                }
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
            } else {
                /* Phase 1 (non-call-crossing): prefer zero-save x2..x8 (or copy-color
                 * into an already-saved callee-saved reg), then overflow to callee-saved. */
                if (cands[cid].pref_reg && !(forbid & (1u << cands[cid].pref_reg)) &&
                    (cmask & (1u << cands[cid].pref_reg))) {
                    pick = cands[cid].pref_reg;
                }
                if (!pick)
                    pick = pick_copy_color(&cands[cid], assigned, forbid, cmask);
                if (!pick)
                    pick = pick_copy_color(&cands[cid], assigned, forbid, callee_mask & new_saves);
                if (!pick) {
                    for (uint32_t k = 0; k < caller_count; ++k) {
                        uint8_t r = caller_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (forbid & (1u << r)) continue;
                        uint32_t pair_lo = (r & 1u) ? r : (uint32_t)(r - 1);
                        if ((new_saves >> pair_lo) & 3u) { pick = r; break; }
                    }
                }
                if (!pick) {
                    for (uint32_t k = 0; k < callee_count; ++k) {
                        uint8_t r = callee_regs[k];
                        if (!(forbid & (1u << r))) { pick = r; break; }
                    }
                }
            }
            if (pick) {
                if (staged) work->remaining -= staged;
                if (split && (caller_mask & (1u << pick))) work->remaining -= cands[cid].cold_count;
                assigned[cid] = pick;
                used_mask |= 1u << pick;
                if (pick >= 19 && pick <= 28) new_saves |= 1u << pick;
                assigned_count++;
            }
        }
    }

    if (!assigned_count) {
        return false;
    }

    uint8_t *reg_homes = ONE_NEW_N(a, uint8_t, f->value_count);
    uint8_t *slot_regs = ONE_NEW_N(a, uint8_t, f->value_count);
    bool any_reg = false, any_slot = false;
    for (uint32_t cid = 0; cid < nc; ++cid) {
        if (!assigned[cid]) continue;
        if (cands[cid].is_slot) { slot_regs[cands[cid].vid] = assigned[cid]; any_slot = true; }
        else { reg_homes[cands[cid].vid] = assigned[cid]; any_reg = true; }
    }

    /* Post-coloring alias-free register sharing. */
    uint32_t *bb_pred_count = ONE_NEW_N(a, uint32_t, nb);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *term = f->blocks.items[b]->last;
        if (!term || !term->at.succs) continue;
        for (uint32_t s = 0; s < term->at.succ_count; ++s) {
            const IrBlock *to = term->at.succs[s].block;
            if (to && to->id < f->block_count && bb_idx[to->id] < nb)
                bb_pred_count[bb_idx[to->id]]++;
        }
    }
    for (int pass = 0; pass < 3; ++pass) {
        bool shared_any = false;
        for (uint32_t b = 0; b < nb; ++b) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->result_count != 1) continue;
                const IrValue *v = i->results[0];
                if (!v || v->id >= vc || !eligible[v->id] || v->is_addr) continue;
                if (vid_to_cid[v->id] >= 0 && cands[vid_to_cid[v->id]].cold) continue;
                uint8_t src_r = 0;
                uint32_t watch_slot = UINT32_MAX;
                const IrValue *src_v = NULL;
                if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                    uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                    if (root != UINT32_MAX && slot_regs[root] && same_scalar_rep(e, v, val_by_id[root])) {
                        src_r = slot_regs[root];
                        watch_slot = root;
                    }
                } else if ((i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
                            i->op == IR_TUPLE_EXTRACT_OP ||
                            i->op == IR_MOVE_VALUE_OP || i->op == IR_COPY_VALUE_OP ||
                            i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP ||
                            i->op == IR_MARK_DEPENDENCE_OP) && i->operand_count == 1) {
                    src_v = i->operands[0];
                    if (src_v && src_v->id < vc && reg_homes[src_v->id] && same_scalar_rep(e, v, src_v)) {
                        src_r = reg_homes[src_v->id];
                    }
                }
                if (!src_r || reg_homes[v->id] == src_r) continue;
                const IrInst *last_use = NULL;
                uint32_t seen_uses = 0;
                bool ok = true;
                for (const IrInst *it = i->next; it; it = it->next) {
                    bool uses_v = false;
                    for (uint32_t k = 0; k < it->operand_count; ++k) {
                        if (it->operands[k] == v) { uses_v = true; seen_uses++; }
                    }
                    if (uses_v) last_use = it;
                }
                bool is_caller_r = (caller_mask & (1u << src_r)) != 0;
                bool is_x20_r = (src_r == 20 && uses_x20);
                bool is_x21_r = (src_r == 21 && uses_x21);
                if (!last_use || seen_uses != v->uses) {
                    ok = false;
                } else {
                    for (const IrInst *it = i->next; it && it != last_use->next; it = it->next) {
                        if (is_caller_r && !is_no_call_inst(e, it, false)) {
                            ok = false;
                            break;
                        }
                        if (is_x20_r) {
                            if (it->op == IR_EXTRACT_EXECUTOR_OP) {
                                ok = false;
                                break;
                            }
                            if (it->op == IR_APPLY_OP || it->op == IR_TRY_APPLY_OP || it->op == IR_BEGIN_APPLY_OP) {
                                if (!(it->op == IR_APPLY_OP && em_can_fold_literal_apply(e, it))) {
                                    const AbiCall *cc = em_call_plan(e, it);
                                    if (!cc || cc->is_async || cc->resume || abi_uses_reg(cc, 20)) {
                                        ok = false;
                                        break;
                                    }
                                }
                            }
                        }
                        if (is_x21_r) {
                            if (it->op == IR_TRY_APPLY_OP || it->op == IR_THROW_OP ||
                                it->op == IR_ALLOC_ERROR_BOX_OP || it->op == IR_DEALLOC_ERROR_BOX_OP) {
                                ok = false;
                                break;
                            }
                            if (it->op == IR_APPLY_OP || it->op == IR_BEGIN_APPLY_OP) {
                                if (!(it->op == IR_APPLY_OP && em_can_fold_literal_apply(e, it))) {
                                    const AbiCall *cc = em_call_plan(e, it);
                                    if (!cc || cc->is_async || cc->resume || cc->may_throw || abi_uses_reg(cc, 21)) {
                                        ok = false;
                                        break;
                                    }
                                }
                            }
                        }
                        if (watch_slot != UINT32_MAX && it != last_use &&
                            it->op == IR_STORE_OP && it->operand_count >= 2 &&
                            root_slot_of(it->operands[1], slot_root, vc) == watch_slot) {
                            ok = false;
                            break;
                        }
                        if (it->op == IR_STORE_OP && it->operand_count >= 2) {
                            uint32_t root = root_slot_of(it->operands[1], slot_root, vc);
                            if (root != UINT32_MAX && slot_regs[root] == src_r &&
                                (it != last_use || root != watch_slot)) {
                                ok = false;
                                break;
                            }
                        }
                        for (uint32_t j = 0; j < it->result_count; ++j) {
                            const IrValue *r = it->results[j];
                            if (r && r->id < vc && reg_homes[r->id] == src_r &&
                                (it != last_use || r != v)) {
                                ok = false;
                                break;
                            }
                        }
                        if (!ok) break;
                    }
                }
                if (ok) {
                    reg_homes[v->id] = src_r;
                    any_reg = true;
                    shared_any = true;
                    continue;
                }
                if (!src_v || watch_slot != UINT32_MAX) continue;
                const IrBlock *cur_b = bb;
                const IrInst *cur_start = i->next;
                uint32_t found_uses = 0;
                bool chain_ok = true;
                for (int hop = 0; hop < 3 && cur_b && chain_ok; ++hop) {
                    for (const IrInst *it = cur_start; it; it = it->next) {
                        if (is_caller_r && !is_no_call_inst(e, it, false)) {
                            chain_ok = false;
                            break;
                        }
                        if (is_x20_r) {
                            if (it->op == IR_EXTRACT_EXECUTOR_OP) {
                                chain_ok = false;
                                break;
                            }
                            if (it->op == IR_APPLY_OP || it->op == IR_TRY_APPLY_OP || it->op == IR_BEGIN_APPLY_OP) {
                                if (!(it->op == IR_APPLY_OP && em_can_fold_literal_apply(e, it))) {
                                    const AbiCall *cc = em_call_plan(e, it);
                                    if (!cc || cc->is_async || cc->resume || abi_uses_reg(cc, 20)) {
                                        chain_ok = false;
                                        break;
                                    }
                                }
                            }
                        }
                        if (is_x21_r) {
                            if (it->op == IR_TRY_APPLY_OP || it->op == IR_THROW_OP ||
                                it->op == IR_ALLOC_ERROR_BOX_OP || it->op == IR_DEALLOC_ERROR_BOX_OP) {
                                chain_ok = false;
                                break;
                            }
                            if (it->op == IR_APPLY_OP || it->op == IR_BEGIN_APPLY_OP) {
                                if (!(it->op == IR_APPLY_OP && em_can_fold_literal_apply(e, it))) {
                                    const AbiCall *cc = em_call_plan(e, it);
                                    if (!cc || cc->is_async || cc->resume || cc->may_throw || abi_uses_reg(cc, 21)) {
                                        chain_ok = false;
                                        break;
                                    }
                                }
                            }
                        }
                        bool uses_v = false;
                        for (uint32_t k = 0; k < it->operand_count; ++k) {
                            if (it->operands[k] == v) { uses_v = true; found_uses++; }
                        }
                        if (found_uses == v->uses && uses_v) break;
                        if (it->op == IR_STORE_OP && it->operand_count >= 2) {
                            uint32_t root = root_slot_of(it->operands[1], slot_root, vc);
                            if (root != UINT32_MAX && slot_regs[root] == src_r) {
                                chain_ok = false;
                                break;
                            }
                        }
                        for (uint32_t j = 0; j < it->result_count; ++j) {
                            const IrValue *r = it->results[j];
                            if (r && r->id < vc && reg_homes[r->id] == src_r) {
                                chain_ok = false;
                                break;
                            }
                        }
                        if (!chain_ok) break;
                    }
                    if (!chain_ok || found_uses == v->uses) break;
                    const IrInst *term = cur_b->last;
                    if (!term || term->at.succ_count == 0) { chain_ok = false; break; }
                    if (term->op == IR_BR_OP && term->at.succ_count == 1) {
                        const IrBlock *nx = term->at.succs[0].block;
                        if (!nx || nx == bb || nx->id >= f->block_count ||
                            bb_idx[nx->id] >= nb || bb_pred_count[bb_idx[nx->id]] != 1) {
                            chain_ok = false;
                            break;
                        }
                        for (uint32_t p = 0; p < nx->params.count; ++p) {
                            const IrValue *pv = nx->params.items[p];
                            if (pv && pv->id < vc && reg_homes[pv->id] == src_r) {
                                chain_ok = false;
                                break;
                            }
                        }
                        if (!chain_ok) break;
                        cur_b = nx;
                        cur_start = nx->first;
                    } else if (term->op == IR_COND_BR_OP && term->at.succ_count == 2) {
                        const IrBlock *target_b = NULL;
                        for (uint32_t s = 0; s < 2; ++s) {
                            const IrBlock *sb = term->at.succs[s].block;
                            if (!sb) continue;
                            for (const IrInst *it = sb->first; it; it = it->next) {
                                for (uint32_t k = 0; k < it->operand_count; ++k) {
                                    if (it->operands[k] == v) { target_b = sb; break; }
                                }
                                if (target_b == sb) break;
                            }
                        }
                        if (!target_b || target_b == bb || target_b->id >= f->block_count ||
                            bb_idx[target_b->id] >= nb || bb_pred_count[bb_idx[target_b->id]] != 1) {
                            chain_ok = false;
                            break;
                        }
                        for (uint32_t p = 0; p < target_b->params.count; ++p) {
                            const IrValue *pv = target_b->params.items[p];
                            if (pv && pv->id < vc && reg_homes[pv->id] == src_r) {
                                chain_ok = false;
                                break;
                            }
                        }
                        if (!chain_ok) break;
                        cur_b = target_b;
                        cur_start = target_b->first;
                    } else {
                        chain_ok = false;
                    }
                }
                if (chain_ok && found_uses == v->uses) {
                    reg_homes[v->id] = src_r;
                    any_reg = true;
                    shared_any = true;
                }
            }
        }
        if (!shared_any) break;
    }

    const RaCross *saved[32] = {0};
    for (uint32_t cid = 0; cid < nc; ++cid) {
        uint8_t r = assigned[cid];
        if (cands[cid].cold && (caller_mask & (1u << r)))
            ra_spill(e, plan, work, &cands[cid], r, reg_homes, saved);
    }
    /* Calls read address arguments from memory. Only stage a pointer
     * selected for a register, and reuse a cold save if one was inserted
     * above. Projections in the hot path keep using the register. */
    if (address_args && any_reg) {
        for (uint32_t b = 0; b < nb; ++b) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op != IR_APPLY_OP) continue;
                for (uint32_t k = 1; k < i->operand_count; ++k) {
                    IrValue *v = i->operands[k];
                    if (v->id >= vc || !address_args[v->id] || !reg_homes[v->id]) continue;
                    IrValue *save = ra_save(e, plan, work, i, IR_UNCHECKED_ADDR_CAST_OP, v);
                    ra_stage_args(i, v, save);
                }
            }
        }
    }
    if (any_slot) plan->slot_regs = slot_regs;
    if (any_reg) {
        plan->reg_homes = reg_homes;
        bool demoted_any = false;
        while (check_addr_fold_regs(e, reg_homes)) demoted_any = true;
        if (demoted_any) {
            any_reg = false;
            for (uint32_t vid = 0; vid < vc; ++vid) {
                if (reg_homes[vid]) { any_reg = true; break; }
            }
            if (!any_reg) plan->reg_homes = NULL;
        }
    }
    plan->reg_homes_mask = used_mask & 0x1ff80000u;
    *saves_io = new_saves;

    return any_reg || any_slot || (new_saves != hold_saves);
}

/* ---- Full FP Register Allocator (d3..d7, d16..d31 + d8..d15) ---- */

static bool is_fp_arith_bi(const IrInst *i) {
    if (!i || i->op != IR_BUILTIN_OP || i->result_count != 1) return false;
    IrBuiltin id = ir_find_builtin(i->at.text);
    return id == IR_BI_FADD || id == IR_BI_FSUB || id == IR_BI_FMUL || id == IR_BI_FDIV ||
           id == IR_BI_FNEG || id == IR_BI_FP_ABS || id == IR_BI_FP_SQRT || id == IR_BI_FP_FMA ||
           id == IR_BI_FP_MAXNUM || id == IR_BI_FP_MINNUM;
}

static bool is_fp_def_bi(const IrInst *i) {
    if (!i || i->op != IR_BUILTIN_OP || i->result_count != 1) return false;
    if (is_fp_arith_bi(i)) return true;
    IrBuiltin id = ir_find_builtin(i->at.text);
    return id == IR_BI_SI_TO_FP || id == IR_BI_UI_TO_FP ||
           id == IR_BI_FPEXT || id == IR_BI_FPTRUNC;
}

static bool is_fp_use_bi(const IrInst *i) {
    if (!i || i->op != IR_BUILTIN_OP) return false;
    if (is_fp_arith_bi(i)) return true;
    IrBuiltin id = ir_find_builtin(i->at.text);
    return id == IR_BI_FCMP || id == IR_BI_FP_TO_SI || id == IR_BI_FP_TO_UI ||
           id == IR_BI_FPEXT || id == IR_BI_FPTRUNC;
}

static bool is_allowed_fp_def(EmFn *e, const IrValue *v) {
    if (!v->def) return false;
    const IrInst *i = v->def;
    switch (i->op) {
    case IR_FLOAT_LITERAL_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_fp_def_bi(i);
    case IR_STRUCT_OP:
        return i->operand_count == 1 && is_scalar_fp_val(e, v);
    case IR_STRUCT_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1) return false;
        const IrValue *src = i->operands[0];
        if (!src || src->is_addr || src->id >= e->f->value_count ||
            e->homes[src->id].kind != EM_HOME_SLOT)
            return false;
        uint32_t off = 0;
        if (!tl_field_offset(e->cx, src->ty, i->at.decl, 0, e->f->generics, &off)) return false;
        if (off == 0) return true;
        return !is_scalar_fp_val(e, src) && !is_scalar_val(e, src);
    }
    case IR_TUPLE_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1) return false;
        const IrValue *src = i->operands[0];
        if (!src || src->is_addr || src->id >= e->f->value_count ||
            e->homes[src->id].kind != EM_HOME_SLOT)
            return false;
        uint32_t off = 0;
        if (!tl_field_offset(e->cx, src->ty, NULL, i->at.index, e->f->generics, &off)) return false;
        if (off == 0) return true;
        return !is_scalar_fp_val(e, src) && !is_scalar_val(e, src);
    }
    case IR_MOVE_VALUE_OP: case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP:
        return true;
    case IR_LOAD_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0;
    case IR_APPLY_OP:
        return em_can_fold_literal_apply(e, i);
    default:
        return false;
    }
}

static bool is_allowed_fp_use(EmFn *e, const IrInst *i, const IrValue *v) {
    switch (i->op) {
    case IR_BUILTIN_OP:
        return is_fp_use_bi(i);
    case IR_STRUCT_OP:
    case IR_TUPLE_OP: {
        if (i->result_count != 1 || !i->results[0] || i->results[0]->id >= e->f->value_count)
            return false;
        const IrValue *res = i->results[0];
        if (is_scalar_fp_val(e, res)) return i->op == IR_STRUCT_OP && i->operand_count == 1;
        return e->homes[res->id].kind == EM_HOME_SLOT && !is_scalar_val(e, res) &&
               is_scalar_fp_val(e, v);
    }
    case IR_STRUCT_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1) return false;
        uint32_t off = 0;
        return tl_field_offset(e->cx, v->ty, i->at.decl, 0, e->f->generics, &off) && off == 0;
    }
    case IR_TUPLE_EXTRACT_OP: {
        if (i->operand_count != 1 || i->result_count != 1) return false;
        uint32_t off = 0;
        return tl_field_offset(e->cx, v->ty, NULL, i->at.index, e->f->generics, &off) && off == 0;
    }
    case IR_STORE_OP:
        return (i->at.flags & IR_F_TRIVIAL) != 0 && i->operand_count >= 2 &&
               i->operands[0] == v && i->operands[1] != v;
    case IR_MOVE_VALUE_OP: case IR_COPY_VALUE_OP: case IR_BEGIN_BORROW_OP:
    case IR_UNCHECKED_OWNERSHIP_OP: case IR_MARK_DEPENDENCE_OP: case IR_END_BORROW_OP:
    case IR_DEBUG_VALUE_OP: case IR_FIX_LIFETIME_OP:
        return true;
    case IR_APPLY_OP:
        return em_can_fold_literal_apply(e, i);
    case IR_DESTROY_VALUE_OP: case IR_END_LIFETIME_OP:
        return is_trivial_val_ty(e, v);
    case IR_BR_OP: case IR_COND_BR_OP: case IR_SWITCH_VALUE_OP: case IR_SWITCH_ENUM_OP:
        return true;
    default:
        return false;
    }
}

static bool ra_fp(EmFn *e, EmPlan *plan, uint32_t *fp_saves_out, RaWork *work) {
    if (!e || !plan || !fp_saves_out || e->frame != EM_SYNC) return false;
    if (plan->dynamic_sp) return false;
    if (e->em && e->em->dbg) return false;
    if (!e->cx || !e->cx->options || e->cx->options->optimize == ONE_LEVEL_NONE) return false;
    const IrFunc *f = e->f;
    if (!f || !f->blocks.count || f->blocks.count > RA_MAX_BLOCKS ||
        f->block_count > RA_MAX_BLOCKS || !f->value_count || f->value_count > RA_MAX_VALUES)
        return false;

    uint32_t nb = f->blocks.count, vc = work ? work->next : f->value_count;
    bool any_fp_op = false;
    bool fp_no_call = !(e->abi && e->abi->may_throw);
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (!any_fp_op && is_fp_arith_bi(i)) any_fp_op = true;
            if (fp_no_call && !is_no_call_inst(e, i, true)) fp_no_call = false;
        }
    }
    if (!any_fp_op) return false;

    Arena *a = e->cx->scratch;
    uint32_t *bb_idx = ONE_NEW_N(a, uint32_t, f->block_count);
    for (uint32_t b = 0; b < f->block_count; ++b) bb_idx[b] = UINT32_MAX;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= f->block_count) return false;
        bb_idx[bb->id] = b;
    }

    /* Zero-save caller-saved FP pool (d3..d7, d16..d31) unlocked per-candidate
     * whenever the value's live range does not cross a call/clobbering instruction,
     * even when cold fallback blocks contain calls. */
    uint8_t caller_fp[21];
    uint32_t caller_fp_count = 0;
    uint32_t caller_fp_mask = 0;
    {
        static const uint8_t cfp[] = {3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21,
                                      22, 23, 24, 25, 26, 27, 28, 29, 30, 31};
        for (size_t k = 0; k < sizeof(cfp); ++k) {
            caller_fp[caller_fp_count++] = cfp[k];
            caller_fp_mask |= 1u << cfp[k];
        }
    }
    (void)fp_no_call;
    uint32_t callee_fp_mask = 0xff00u; /* d8..d15 */

    bool *slot_elig = ONE_NEW_N(a, bool, vc);
    int32_t *slot_root = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t i = 0; i < vc; ++i) slot_root[i] = -1;
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 &&
                is_scalar_fp_alloc_stack(e, i->results[0])) {
                slot_elig[i->results[0]->id] = true;
                slot_root[i->results[0]->id] = (int32_t)i->results[0]->id;
            }
        }
    }
    for (int pass = 0; pass < 4; ++pass) {
        bool ch = false;
        for (uint32_t b = 0; b < nb; ++b) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    i->operand_count == 1 && i->result_count == 1) {
                    const IrValue *src = i->operands[0], *dst = i->results[0];
                    if (src && dst && src->id < vc && dst->id < vc &&
                        slot_root[src->id] >= 0 && slot_root[dst->id] < 0) {
                        slot_root[dst->id] = slot_root[src->id];
                        ch = true;
                    }
                }
            }
        }
        if (!ch) break;
    }
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *op = i->operands[k];
                uint32_t root = root_slot_of(op, slot_root, vc);
                if (root == UINT32_MAX || !slot_elig[root]) continue;
                bool ok = (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL) && k == 0 && i->result_count == 1) ||
                          (i->op == IR_STORE_OP && (i->at.flags & IR_F_TRIVIAL) && k == 1 && i->operand_count >= 2 && i->operands[0] != op) ||
                          (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) && k == 0 && i->result_count == 1 && slot_root[i->results[0]->id] == (int32_t)root) ||
                          (i->op == IR_END_ACCESS_OP && k == 0 && op->id != root) ||
                          (i->op == IR_DEALLOC_STACK_OP && k == 0 && op->id == root) ||
                          (i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP);
                if (!ok) slot_elig[root] = false;
            }
        }
    }

    bool *safe_bb_params = ONE_NEW_N(a, bool, f->block_count);
    for (uint32_t b = 1; b < f->block_count; ++b) safe_bb_params[b] = true;
    for (uint32_t b = 0; b < nb; ++b) {
        const IrInst *term = f->blocks.items[b]->last;
        if (!term || !term->at.succs) continue;
        bool safe_t = is_safe_edge_term(term->op);
        const AbiCall *tc = (term->op == IR_TRY_APPLY_OP) ? em_call_plan(e, term) : NULL;
        for (uint32_t s = 0; s < term->at.succ_count; ++s) {
            const IrSucc *sc = &term->at.succs[s];
            const IrBlock *to = sc->block;
            if (!to || to->id >= f->block_count) continue;
            if (term->op == IR_TRY_APPLY_OP) {
                /* Match em_call.c's exact register-homed fast path for single scalar ABI_X edges. */
                bool edge_ok = false;
                if (tc && !tc->is_c && !tc->is_async && !tc->resume && tc->may_throw &&
                    term->at.succ_count == 2 && s < 2 && sc->count == 0 && to->params.count == 1) {
                    const IrValue *dst = to->params.items[0];
                    const AbiResults *er = (s == 0) ? &tc->results : &tc->error;
                    if (dst && !dst->is_addr && dst->id < vc &&
                        er->count == 1 && !er->indirect && er->piece_count == 1 &&
                        er->spots && er->spots->where == ABI_X &&
                        er->pieces && er->pieces->size <= 8 &&
                        !er->pieces->sign_extend && er->pieces->bits != 1 &&
                        e->homes[dst->id].size == er->pieces->size) {
                        edge_ok = true;
                    }
                }
                if (!edge_ok) safe_bb_params[to->id] = false;
                continue;
            }
            if (!safe_t || (term->op == IR_SWITCH_ENUM_OP && to->params.count != sc->count))
                safe_bb_params[to->id] = false;
        }
    }

    bool *eligible = ONE_NEW_N(a, bool, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        if (b > 0 && safe_bb_params[bb->id]) {
            for (uint32_t j = 0; j < bb->params.count; ++j) {
                const IrValue *v = bb->params.items[j];
                if (v && is_scalar_fp_val(e, v))
                    eligible[v->id] = true;
            }
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *v = i->results[j];
                if (v && is_scalar_fp_val(e, v) && is_allowed_fp_def(e, v))
                    eligible[v->id] = true;
            }
        }
    }
    /* Floating arguments are normally read from memory. A cold call
     * can use the split's save as its argument home, even when it is
     * the last use. Only allow a register if every such use is staged. */
    bool *stage = ONE_NEW_N(a, bool, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (!v || v->id >= vc || !eligible[v->id] || is_allowed_fp_use(e, i, v)) continue;
                if (work && i->op == IR_APPLY_OP && k && k < ir_own_operands(i) &&
                    v->own == IR_NONE && v->id < work->first && work->peak[v->id] > work->weights[b])
                    stage[v->id] = true;
                else eligible[v->id] = false;
            }
        }
    }

    uint32_t *weights = work ? work->weights : ONE_NEW_N(a, uint32_t, nb);
    if (!work) compute_loop_weights(a, f, nb, bb_idx, weights);
    uint32_t *val_score = ONE_NEW_N(a, uint32_t, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        uint32_t w = weights[b];
        for (uint32_t j = 0; j < bb->params.count; ++j) {
            const IrValue *v = bb->params.items[j];
            if (v && eligible[v->id]) {
                uint32_t add = (b > 0 && w >= 10) ? w * 3 : w;
                if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
            }
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *v = i->results[j];
                if (v && eligible[v->id]) {
                    bool is_cheap = false;
                    uint32_t add = w;
                    if (w >= 10 && is_pure_remat_fp_val(e, v, &is_cheap))
                        add = is_cheap ? 1u : (w > 4u ? w / 4u : 1u);
                    if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
                }
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *v = i->operands[k];
                if (v && v->id < vc && eligible[v->id]) {
                    bool is_cheap = false;
                    uint32_t add = w;
                    if (w >= 10 && is_pure_remat_fp_val(e, v, &is_cheap))
                        add = is_cheap ? 1u : (w > 4u ? w / 4u : 1u);
                    if (val_score[v->id] <= UINT32_MAX - add) val_score[v->id] += add;
                }
            }
            if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && slot_elig[root] && val_score[root] <= UINT32_MAX - w * 4) val_score[root] += w * 4;
            } else if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && slot_elig[root] && val_score[root] <= UINT32_MAX - w * 4) val_score[root] += w * 4;
            }
        }
    }

    int32_t *vid_to_cid = ONE_NEW_N(a, int32_t, vc);
    for (uint32_t i = 0; i < vc; ++i) vid_to_cid[i] = -1;
    RaCand *cands = ONE_NEW_N(a, RaCand, vc < RA_MAX_CANDS ? vc : RA_MAX_CANDS);
    uint32_t nc = 0;
    for (uint32_t vid = 0; vid < vc; ++vid) {
        bool is_slot = slot_elig[vid];
        if ((!eligible[vid] && !is_slot) || !val_score[vid]) continue;
        int sc = (int)(val_score[vid] > INT32_MAX ? INT32_MAX : val_score[vid]);
        if (nc < RA_MAX_CANDS) {
            vid_to_cid[vid] = (int32_t)nc;
            cands[nc] = (RaCand){.vid = vid, .score = sc, .is_slot = is_slot};
            nc++;
        } else {
            uint32_t worst = 0;
            for (uint32_t j = 1; j < nc; ++j)
                if (cands[j].score < cands[worst].score) worst = j;
            if (sc > cands[worst].score) {
                vid_to_cid[cands[worst].vid] = -1;
                vid_to_cid[vid] = (int32_t)worst;
                cands[worst] = (RaCand){.vid = vid, .score = sc, .is_slot = is_slot};
            }
        }
    }
    if (!nc) return false;

    for (uint32_t b = 0; b < nb; ++b) {
        uint32_t w = weights[b];
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if ((i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
                 i->op == IR_TUPLE_EXTRACT_OP ||
                 i->op == IR_MOVE_VALUE_OP || i->op == IR_COPY_VALUE_OP ||
                 i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                i->operand_count == 1 && i->result_count == 1) {
                int32_t ca = vid_to_cid[i->operands[0]->id], cb = vid_to_cid[i->results[0]->id];
                if (ca >= 0 && cb >= 0) add_copy_w(cands, (uint32_t)ca, (uint32_t)cb, w * 4);
            }
            /* ARM64 scalar FP ops are 3-address, so do not force dst == src
             * and let copy/wrapper/slot coalescing drive register choice. */
            if (i->op == IR_LOAD_OP && i->operand_count >= 1 && i->result_count == 1) {
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    int32_t cr = vid_to_cid[root];
                    int32_t cv = vid_to_cid[i->results[0]->id];
                    if (cv >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cv, w * 4);
                    if (i->next && (i->next->op == IR_STRUCT_EXTRACT_OP || i->next->op == IR_STRUCT_OP) &&
                        i->next->operand_count == 1 && i->next->result_count == 1 &&
                        i->next->operands[0] == i->results[0]) {
                        int32_t ce = vid_to_cid[i->next->results[0]->id];
                        if (ce >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)ce, w * 4);
                    }
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    int32_t cr = vid_to_cid[root];
                    const IrValue *sv = i->operands[0];
                    int32_t cv = vid_to_cid[sv->id];
                    if (cv >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cv, w * 4);
                    if (sv->def && (sv->def->op == IR_STRUCT_OP || sv->def->op == IR_STRUCT_EXTRACT_OP) &&
                        sv->def->operand_count == 1 && sv->def->operands[0]->id < vc) {
                        int32_t cw = vid_to_cid[sv->def->operands[0]->id];
                        if (cw >= 0) add_copy_w(cands, (uint32_t)cr, (uint32_t)cw, w * 4);
                    }
                }
            }
            if (is_safe_edge_term(i->op) && i->at.succs) {
                for (uint32_t s = 0; s < i->at.succ_count; ++s) {
                    const IrSucc *sc = &i->at.succs[s];
                    const IrBlock *to = sc->block;
                    if (!to) continue;
                    uint32_t ew = w;
                    if (to->id < f->block_count && bb_idx[to->id] < nb && weights[bb_idx[to->id]] > ew)
                        ew = weights[bb_idx[to->id]];
                    uint32_t first = to->params.count - sc->count;
                    for (uint32_t k = 0; k < sc->count; ++k) {
                        int32_t cs = vid_to_cid[i->operands[sc->first + k]->id];
                        int32_t cd = vid_to_cid[to->params.items[first + k]->id];
                        if (cs >= 0 && cd >= 0) add_copy_w(cands, (uint32_t)cs, (uint32_t)cd, ew);
                    }
                }
            }
        }
    }

    BitMat live_in = bm_new(a, nb, nc);
    BitMat live_out = bm_new(a, nb, nc);
    uint32_t words = live_in.words;
    uint64_t *sl = ONE_NEW_N(a, uint64_t, words);
    uint64_t *cur = ONE_NEW_N(a, uint64_t, words);
    bool converged = false;
    for (uint32_t iter = 0; iter < 64; ++iter) {
        bool ch = false;
        for (int32_t b = (int32_t)nb - 1; b >= 0; --b) {
            const IrBlock *bb = f->blocks.items[b];
            uint64_t *out = bm_row(&live_out, (uint32_t)b);
            bs_zero(out, words);
            const IrInst *term = bb->last;
            if (term && term->at.succs) {
                for (uint32_t s = 0; s < term->at.succ_count; ++s) {
                    const IrBlock *to = term->at.succs[s].block;
                    if (!to || to->id >= f->block_count) continue;
                    uint32_t ti = bb_idx[to->id];
                    if (ti >= nb) continue;
                    bs_copy(sl, bm_crow(&live_in, ti), words);
                    for (uint32_t p = 0; p < to->params.count; ++p) {
                        int32_t pc = vid_to_cid[to->params.items[p]->id];
                        if (pc >= 0) bs_clr(sl, (uint32_t)pc);
                    }
                    bs_or(out, sl, words);
                }
            }
            bs_copy(cur, out, words);
            for (const IrInst *i = bb->last; i; i = i->prev) {
                if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                    uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                    if (root != UINT32_MAX && vid_to_cid[root] >= 0) bs_clr(cur, (uint32_t)vid_to_cid[root]);
                    if (i->operands[0]->id < vc && vid_to_cid[i->operands[0]->id] >= 0) bs_set(cur, (uint32_t)vid_to_cid[i->operands[0]->id]);
                    continue;
                }
                if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                    for (uint32_t j = 0; j < i->result_count; ++j)
                        if (i->results[j]->id < vc && vid_to_cid[i->results[j]->id] >= 0) bs_clr(cur, (uint32_t)vid_to_cid[i->results[j]->id]);
                    uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                    if (root != UINT32_MAX && vid_to_cid[root] >= 0) bs_set(cur, (uint32_t)vid_to_cid[root]);
                    continue;
                }
                for (uint32_t j = 0; j < i->result_count; ++j)
                    if (i->results[j]->id < vc && vid_to_cid[i->results[j]->id] >= 0) bs_clr(cur, (uint32_t)vid_to_cid[i->results[j]->id]);
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    const IrValue *op = i->operands[k];
                    if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot)
                        bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
            for (uint32_t p = 0; p < bb->params.count; ++p) {
                int32_t pc = vid_to_cid[bb->params.items[p]->id];
                if (pc >= 0) bs_clr(cur, (uint32_t)pc);
            }
            uint64_t *in_r = bm_row(&live_in, (uint32_t)b);
            if (!bs_eq(cur, in_r, words)) { bs_copy(in_r, cur, words); ch = true; }
        }
        if (!ch) { converged = true; break; }
    }
    if (!converged) return false;

    BitMat interf = bm_new(a, nc, nc);
    bool *fp_crosses_call = ONE_NEW_N(a, bool, nc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        bs_copy(cur, bm_crow(&live_out, b), words);
        for (IrInst *i = bb->last; i; i = i->prev) {
            bool is_clobber = !is_no_call_inst(e, i, true);
            if (i == bb->last && i->at.succs) {
                for (uint32_t k = 0; k < i->operand_count; ++k) {
                    const IrValue *op = i->operands[k];
                    if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot)
                        bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
            if (i->op == IR_STORE_OP && i->operand_count >= 2) {
                uint32_t root = root_slot_of(i->operands[1], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    uint32_t rc = (uint32_t)vid_to_cid[root];
                    uint64_t *ir = bm_row(&interf, rc);
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                            bits &= bits - 1;
                        }
                    }
                    bs_clr(cur, rc);
                }
                if (is_clobber) {
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            ra_cross(a, work, &cands[oc], &fp_crosses_call[oc], i, weights[b], true);
                            bits &= bits - 1;
                        }
                    }
                }
                if (i->operands[0]->id < vc && vid_to_cid[i->operands[0]->id] >= 0) {
                    if (is_clobber) fp_crosses_call[vid_to_cid[i->operands[0]->id]] = true;
                    bs_set(cur, (uint32_t)vid_to_cid[i->operands[0]->id]);
                }
                continue;
            }
            if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                for (uint32_t j = 0; j < i->result_count; ++j) {
                    const IrValue *r = i->results[j];
                    if (!r || r->id >= vc || vid_to_cid[r->id] < 0) continue;
                    uint32_t rc = (uint32_t)vid_to_cid[r->id];
                    uint64_t *ir = bm_row(&interf, rc);
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                            bits &= bits - 1;
                        }
                    }
                    bs_clr(cur, rc);
                }
                if (is_clobber) {
                    for (uint32_t w = 0; w < words; ++w) {
                        uint64_t bits = cur[w];
                        while (bits) {
                            uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                            ra_cross(a, work, &cands[oc], &fp_crosses_call[oc], i, weights[b], true);
                            bits &= bits - 1;
                        }
                    }
                }
                uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                if (root != UINT32_MAX && vid_to_cid[root] >= 0) {
                    if (is_clobber) fp_crosses_call[vid_to_cid[root]] = true;
                    bs_set(cur, (uint32_t)vid_to_cid[root]);
                }
                continue;
            }
            for (uint32_t j = 0; j < i->result_count; ++j) {
                const IrValue *r = i->results[j];
                if (!r || r->id >= vc || vid_to_cid[r->id] < 0) continue;
                uint32_t rc = (uint32_t)vid_to_cid[r->id];
                uint64_t *ir = bm_row(&interf, rc);
                for (uint32_t w = 0; w < words; ++w) {
                    uint64_t bits = cur[w];
                    while (bits) {
                        uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                        if (oc != rc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), rc); }
                        bits &= bits - 1;
                    }
                }
                bs_clr(cur, rc);
            }
            if (is_clobber) {
                for (uint32_t w = 0; w < words; ++w) {
                    uint64_t bits = cur[w];
                    while (bits) {
                        uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                        ra_cross(a, work, &cands[oc], &fp_crosses_call[oc], i, weights[b], true);
                        bits &= bits - 1;
                    }
                }
            }
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                const IrValue *op = i->operands[k];
                if (op && op->id < vc && vid_to_cid[op->id] >= 0 && !cands[vid_to_cid[op->id]].is_slot) {
                    if (is_clobber) {
                        uint32_t cid = (uint32_t)vid_to_cid[op->id];
                        const RaCross *site = cands[cid].cold;
                        if (!stage[op->id] || i->op != IR_APPLY_OP) fp_crosses_call[cid] = true;
                        else if (!site || site->at != i)
                            ra_cross(a, work, &cands[cid], &fp_crosses_call[cid], i, weights[b], false);
                    }
                    bs_set(cur, (uint32_t)vid_to_cid[op->id]);
                }
            }
        }
        for (uint32_t p = 0; p < bb->params.count; ++p) {
            int32_t pc = vid_to_cid[bb->params.items[p]->id];
            if (pc < 0) continue;
            uint64_t *ir = bm_row(&interf, (uint32_t)pc);
            for (uint32_t w = 0; w < words; ++w) {
                uint64_t bits = cur[w];
                while (bits) {
                    uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                    if (oc != (uint32_t)pc) { bs_set(ir, oc); bs_set(bm_row(&interf, oc), (uint32_t)pc); }
                    bits &= bits - 1;
                }
            }
            for (uint32_t p2 = p + 1; p2 < bb->params.count; ++p2) {
                int32_t pc2 = vid_to_cid[bb->params.items[p2]->id];
                if (pc2 >= 0 && pc2 != pc) {
                    bs_set(ir, (uint32_t)pc2);
                    bs_set(bm_row(&interf, (uint32_t)pc2), (uint32_t)pc);
                }
            }
            bs_clr(cur, (uint32_t)pc);
        }
    }

    uint32_t *order = ONE_NEW_N(a, uint32_t, nc);
    for (uint32_t i = 0; i < nc; ++i) order[i] = i;
    for (uint32_t i = 1; i < nc; ++i) {
        uint32_t key = order[i];
        int ks = cands[key].score;
        uint32_t j = i;
        while (j > 0 && cands[order[j - 1]].score < ks) { order[j] = order[j - 1]; --j; }
        order[j] = key;
    }

    uint8_t *assigned = ONE_NEW_N(a, uint8_t, nc);
    uint32_t fp_saves = 0, assigned_count = 0;
    const uint64_t *in0 = bm_crow(&live_in, 0);
    for (uint32_t oi = 0; oi < nc; ++oi) {
        uint32_t cid = order[oi];
        if (cands[cid].is_slot && bs_get(in0, cid)) continue;
        bool split = cands[cid].cold && !fp_crosses_call[cid] && cands[cid].cold_count <= work->remaining;
        bool needs_save = stage[cands[cid].vid];
        if (needs_save && !split) continue;
        uint32_t cmask = (fp_crosses_call[cid] || (cands[cid].cold && !split)) ? 0u : caller_fp_mask;
        if (cands[cid].score < (cmask ? 2 : 3)) continue;
        uint32_t forbid = needs_save ? callee_fp_mask : 0;
        const uint64_t *ir = bm_crow(&interf, cid);
        for (uint32_t w = 0; w < words; ++w) {
            uint64_t bits = ir[w];
            while (bits) {
                uint32_t oc = (w << 6) + (uint32_t)__builtin_ctzll(bits);
                if (assigned[oc]) forbid |= 1u << assigned[oc];
                bits &= bits - 1;
            }
        }
        uint8_t pick = 0;
        if (split && (callee_fp_mask & ~forbid)) {
            pick = pick_copy_color(&cands[cid], assigned, forbid, callee_fp_mask);
            if (!pick) pick = (uint8_t)__builtin_ctz(callee_fp_mask & ~forbid);
        }
        if (!pick && cmask) {
            pick = pick_copy_color(&cands[cid], assigned, forbid, cmask);
            if (!pick) {
                for (uint32_t k = 0; k < caller_fp_count; ++k) {
                    uint8_t r = caller_fp[k];
                    if (!(forbid & (1u << r))) { pick = r; break; }
                }
            }
        }
        if (!pick)
            pick = pick_copy_color(&cands[cid], assigned, forbid, callee_fp_mask);
        if (!pick) {
            for (uint8_t r = 8; r <= 15; ++r) {
                if (!(forbid & (1u << r))) { pick = r; break; }
            }
        }
        if (pick) {
            if (split && (caller_fp_mask & (1u << pick))) work->remaining -= cands[cid].cold_count;
            assigned[cid] = pick;
            if (pick >= 8 && pick <= 15) fp_saves |= 1u << pick;
            assigned_count++;
        }
    }
    if (!assigned_count) return false;

    uint8_t *fp_reg_homes = ONE_NEW_N(a, uint8_t, f->value_count);
    uint8_t *fp_slot_regs = ONE_NEW_N(a, uint8_t, f->value_count);
    bool any_reg = false, any_slot = false;
    for (uint32_t cid = 0; cid < nc; ++cid) {
        if (!assigned[cid]) continue;
        if (cands[cid].is_slot) { fp_slot_regs[cands[cid].vid] = assigned[cid]; any_slot = true; }
        else { fp_reg_homes[cands[cid].vid] = assigned[cid]; any_reg = true; }
    }

    /* Post-coloring alias-free register sharing for FP values. */
    IrValue **val_by_id = ONE_NEW_N(a, IrValue *, vc);
    for (uint32_t b = 0; b < nb; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (const IrInst *i = bb->first; i; i = i->next)
            for (uint32_t j = 0; j < i->result_count; ++j)
                if (i->results[j] && i->results[j]->id < vc) val_by_id[i->results[j]->id] = i->results[j];
    }
    for (int pass = 0; pass < 3; ++pass) {
        bool shared_any = false;
        for (uint32_t b = 0; b < nb; ++b) {
            const IrBlock *bb = f->blocks.items[b];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->result_count != 1) continue;
                const IrValue *v = i->results[0];
                if (!v || v->id >= vc || !eligible[v->id] || stage[v->id]) continue;
                if (vid_to_cid[v->id] >= 0 && cands[vid_to_cid[v->id]].cold) continue;
                uint8_t src_r = 0;
                uint32_t watch_slot = UINT32_MAX;
                if (i->op == IR_LOAD_OP && i->operand_count >= 1) {
                    uint32_t root = root_slot_of(i->operands[0], slot_root, vc);
                    if (root != UINT32_MAX && fp_slot_regs[root] && val_by_id[root] &&
                        e->homes[v->id].size == e->homes[root].size) {
                        src_r = fp_slot_regs[root];
                        watch_slot = root;
                    }
                } else if ((i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
                            i->op == IR_TUPLE_EXTRACT_OP ||
                            i->op == IR_MOVE_VALUE_OP || i->op == IR_COPY_VALUE_OP ||
                            i->op == IR_BEGIN_BORROW_OP || i->op == IR_UNCHECKED_OWNERSHIP_OP) &&
                           i->operand_count == 1) {
                    const IrValue *sv = i->operands[0];
                    if (sv && sv->id < vc && fp_reg_homes[sv->id] &&
                        e->homes[v->id].size == e->homes[sv->id].size) {
                        src_r = fp_reg_homes[sv->id];
                    }
                }
                if (!src_r || fp_reg_homes[v->id] == src_r) continue;
                const IrInst *last_use = NULL;
                uint32_t seen_uses = 0;
                bool ok = true;
                for (const IrInst *it = i->next; it; it = it->next) {
                    bool uses_v = false;
                    for (uint32_t k = 0; k < it->operand_count; ++k) {
                        if (it->operands[k] == v) { uses_v = true; seen_uses++; }
                    }
                    if (uses_v) last_use = it;
                }
                if (!last_use || seen_uses != v->uses) continue;
                bool is_caller_fp = (caller_fp_mask & (1u << src_r)) != 0;
                for (const IrInst *it = i->next; it && it != last_use->next; it = it->next) {
                    if (is_caller_fp && !is_no_call_inst(e, it, true)) {
                        ok = false; break;
                    }
                    if (watch_slot != UINT32_MAX && it != last_use &&
                        it->op == IR_STORE_OP && it->operand_count >= 2 &&
                        root_slot_of(it->operands[1], slot_root, vc) == watch_slot) {
                        ok = false; break;
                    }
                    if (it->op == IR_STORE_OP && it->operand_count >= 2) {
                        uint32_t root = root_slot_of(it->operands[1], slot_root, vc);
                        if (root != UINT32_MAX && fp_slot_regs[root] == src_r &&
                            (it != last_use || root != watch_slot)) {
                            ok = false; break;
                        }
                    }
                    for (uint32_t j = 0; j < it->result_count; ++j) {
                        const IrValue *r = it->results[j];
                        if (r && r->id < vc && fp_reg_homes[r->id] == src_r &&
                            (it != last_use || r != v)) {
                            ok = false; break;
                        }
                    }
                    if (!ok) break;
                }
                if (ok) {
                    fp_reg_homes[v->id] = src_r;
                    any_reg = true;
                    shared_any = true;
                }
            }
        }
        if (!shared_any) break;
    }

    for (uint32_t cid = 0; cid < nc; ++cid) {
        uint8_t r = assigned[cid];
        if (cands[cid].cold && (caller_fp_mask & (1u << r)))
            ra_spill(e, plan, work, &cands[cid], r, fp_reg_homes, NULL);
    }
    if (any_reg) plan->fp_reg_homes = fp_reg_homes;
    if (any_slot) plan->fp_slot_regs = fp_slot_regs;
    *fp_saves_out = fp_saves;
    return any_reg || any_slot;
}

bool em_regalloc_plan(EmFn *e, EmPlan *p, uint32_t max_holds, uint32_t *saves) {
    return ra_gp(e, p, max_holds, saves, NULL);
}

bool em_fp_regalloc_plan(EmFn *e, EmPlan *p, uint32_t *saves) {
    return ra_fp(e, p, saves, NULL);
}

/* Some loops exhaust the preserved integer registers but leave the
 * other register bank idle. Color only private, single-block save and
 * restore pairs, after both allocators finish. A call argument still
 * needs a real memory home. Amortize each new preserved pair over several
 * crossings, even if its second register is unused. */
static void ra_save_in_fp(EmFn *e, EmPlan *p, uint32_t first, uint32_t end, uint32_t *fp) {
    uint32_t avail = 0xff00u & ~*fp;
    if (!avail || !p->reg_homes || end - first < 6) return;
    typedef struct { IrInst *reload; uint32_t reg; } Save;
    Save *saves = ONE_NEW_N(e->cx->scratch, Save, end - first);
    uint32_t count[16] = {0};
    for (uint32_t b = 0; b < e->f->blocks.count; ++b) {
        uint32_t free_regs = avail;
        for (IrInst *i = e->f->blocks.items[b]->last; i; i = i->prev) {
            if (i->op != IR_MOVE_VALUE_OP || i->operand_count != 1 || i->result_count != 1) continue;
            uint32_t id = i->results[0]->id;
            if (id < first || id >= end) continue;
            if (saves[id - first].reload) {
                free_regs |= 1u << saves[id - first].reg;
                continue;
            }
            const IrValue *v = i->operands[0];
            if (!free_regs || !p->reg_homes[id] || v->id < first || v->id >= end ||
                v->uses != 1 || v->block != i->block || !v->def || v->def->op != IR_MOVE_VALUE_OP ||
                v->def->operand_count != 1 || v->def->operands[0]->own != IR_NONE ||
                p->reg_homes[v->def->operands[0]->id] != p->reg_homes[id] ||
                !is_scalar_val(e, v)) continue;
            uint32_t r = (uint32_t)__builtin_ctz(free_regs);
            free_regs &= free_regs - 1;
            saves[v->id - first] = (Save){i, r};
            count[r]++;
        }
    }
    for (uint32_t id = first; id < end; ++id) {
        Save save = saves[id - first];
        if (!save.reload || count[save.reg] < 3) continue;
        if (!p->fp_reg_homes) p->fp_reg_homes = ONE_NEW_N(e->cx->scratch, uint8_t, e->f->value_count);
        p->fp_reg_homes[id] = (uint8_t)save.reg;
        *fp |= 1u << save.reg;
        save.reload->op = save.reload->operands[0]->def->op = IR_COPY_VALUE_OP;
    }
}

void em_regalloc_allocate(EmFn *e, EmPlan *p, uint32_t holds, uint32_t *gp, uint32_t *fp, RaWork *work);
void em_regalloc_allocate(EmFn *e, EmPlan *p, uint32_t holds, uint32_t *gp, uint32_t *fp, RaWork *work) {
    if (work && p->frame_bytes >= EM_BUFFER - RA_MAX_SPLITS * 16u) work->remaining = 0;
    uint32_t first = work ? work->next : 0;
    ra_gp(e, p, holds, gp, work);
    uint32_t end = work ? work->next : 0;
    ra_fp(e, p, fp, work);
    if (work) ra_save_in_fp(e, p, first, end, fp);
    if (work) e->f->value_count = work->next;
}
