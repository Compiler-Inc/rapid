/*
 * em_builtin.c: the instruction `builtin`: finds the row of builtins.def and calls its handler. Also what the handlers
 * share, and the rows that belong nowhere else.
 */
#include "em_builtin.h"
#include "em_regcache.h"
#include "em_regalloc.h"

typedef bool Handler(EmFn *e, const IrInst *i);
static Handler *const handlers[IR_BI_COUNT] = {
#define ONE_BUILTIN(ID, name, operands, results, who, flags) [IR_BI_##ID] = em_builtin_##ID,
#include "builtins.def"
#undef ONE_BUILTIN
};

/* As many operands as the row says; em_builtin.h has no other check of the count. */
static bool operands_fit(const IrBuiltinInfo *row, const IrInst *i) {
    return strlen(row->operands) == i->operand_count;
}

/* A complete register worth of lanes at a time. The size field for integer
 * arithmetic counts log2(bytes), while floating point uses a single bit.
 * Most operations use v0 and v1 with a result in v0. Only an explicit
 * fused multiply-add consumes and updates the accumulator in v2. */
static uint32_t vector_arithmetic(IrBuiltin id, BiType t) {
    uint32_t q = t.size == 8 ? 0 : 1u << 30;
    if (t.fp) {
        if (t.bits != 32 && t.bits != 64) return 0;
        uint32_t fmt = q | (t.bits == 64 ? 1u << 22 : 0);
        switch (id) {
        case IR_BI_FADD:      return fmt | 0x0e21d400u;
        case IR_BI_FSUB:      return fmt | 0x0ea1d400u;
        case IR_BI_FMUL:      return fmt | 0x2e21dc00u;
        case IR_BI_FDIV:      return fmt | 0x2e21fc00u;
        case IR_BI_FNEG:      return fmt | 0x2ea0f800u;
        case IR_BI_FP_ABS:    return fmt | 0x0ea0f800u;
        case IR_BI_FP_SQRT:   return fmt | 0x2ea1f800u;
        case IR_BI_FP_CEIL:   return fmt | 0x0ea18800u;
        case IR_BI_FP_FLOOR:  return fmt | 0x0e219800u;
        case IR_BI_FP_TRUNC:  return fmt | 0x0ea19800u;
        case IR_BI_FP_ROUND:  return fmt | 0x2e218800u;
        case IR_BI_FP_RINT:   return fmt | 0x2e219800u;
        case IR_BI_FP_NEARBYINT: return fmt | 0x2ea19800u;
        case IR_BI_FP_FMA:    return fmt | 0x0e21cc02u;
        case IR_BI_FP_MAXNUM: return fmt | 0x0e21c400u;
        case IR_BI_FP_MINNUM: return fmt | 0x0ea1c400u;
        default: return 0;
        }
    }
    uint32_t fmt = q | (uint32_t)__builtin_ctz(t.lane_size) << 22;
    switch (id) {
    case IR_BI_BSWAP:
        switch (t.bits) {
        case 16: return q | 0x0e201800u;
        case 32: return q | 0x2e200800u;
        case 64: return q | 0x0e200800u;
        default: return 0;
        }
    case IR_BI_CTPOP: return q | 0x0e205800u;
    case IR_BI_CTLZ: case IR_BI_CTTZ: return t.bits <= 32 ? fmt | 0x2e204800u : 0;
    case IR_BI_SHL: case IR_BI_LSHR: return fmt | 0x2e214400u;
    case IR_BI_ASHR: return fmt | 0x0e214400u;
    case IR_BI_ADD: return fmt | 0x0e218400u;
    case IR_BI_SUB: return fmt | 0x2e218400u;
    case IR_BI_MUL: return t.bits == 64 ? 0 : fmt | 0x0e219c00u;
    case IR_BI_AND: return q | 0x0e211c00u;
    case IR_BI_OR:  return q | 0x0ea11c00u;
    case IR_BI_XOR: return q | 0x2e211c00u;
    default: return 0;
    }
}

/* At most three integer width changes and one floating conversion.
 * Extend the exact integer before converting it, or truncate after a
 * single conversion. There is no intermediate floating rounding. */
static unsigned vector_conversion(IrBuiltin id, BiType a, BiType r, uint32_t ops[4]) {
    if (a.lanes != r.lanes) return 0;
    if (a.fp && r.fp) {
        if (id == IR_BI_FPEXT && a.bits == 32 && r.bits == 64) ops[0] = 0x0e617800u;
        else if (id == IR_BI_FPTRUNC && a.bits == 64 && r.bits == 32) ops[0] = 0x0e616800u;
        else return 0;
        return 1;
    }
    bool narrow = a.bits > r.bits;
    bool zero = id == IR_BI_ZEXT || id == IR_BI_ZEXT_OR || id == IR_BI_UI_TO_FP;
    uint32_t convert = 0;
    if (a.fp || r.fp) {
        BiType fp = a.fp ? a : r;
        if ((fp.bits != 32 && fp.bits != 64) || (a.fp ? a.bits < r.bits : narrow)) return 0;
        uint32_t fmt = (fp.size == 8 ? 0 : 1u << 30) | (fp.bits == 64 ? 1u << 22 : 0);
        if (a.fp && id == IR_BI_FP_TO_SI) convert = fmt | 0x0ea1b800u;
        else if (a.fp && id == IR_BI_FP_TO_UI) convert = fmt | 0x2ea1b800u;
        else if (r.fp && id == IR_BI_SI_TO_FP) convert = fmt | 0x0e21d800u;
        else if (r.fp && id == IR_BI_UI_TO_FP) convert = fmt | 0x2e21d800u;
        else return 0;
    } else if (narrow) {
        if (id != IR_BI_TRUNC && id != IR_BI_TRUNC_OR) return 0;
    } else if (id != IR_BI_SEXT && id != IR_BI_SEXT_OR &&
               id != IR_BI_ZEXT && id != IR_BI_ZEXT_OR) return 0;

    unsigned n = 0;
    if (a.fp) ops[n++] = convert;
    for (uint32_t w = a.lane_size; w > r.lane_size; w /= 2)
        ops[n++] = 0x0e212800u | (uint32_t)__builtin_ctz(w / 2) << 22;
    for (uint32_t w = a.lane_size; w < r.lane_size; w *= 2)
        ops[n++] = 0x0f00a400u | (8 * w) << 16 | (uint32_t)zero << 29;
    if (r.fp) ops[n++] = convert;
    return n;
}

static bool byte_lanes(const IrValue *v, BiType *t) {
    return !v->is_addr && ty_is(v->ty, TY_BUILTIN) && bi_shape(v->ty->as.builtin, t) &&
           t->lanes > 1 && t->bits == t->lane_size * 8;
}

static bool full_lanes(const IrValue *v, BiType *t) {
    return byte_lanes(v, t) && t->size >= 8 && t->size % 8 == 0;
}

/* A comparison followed by a widening of its bits already wants a full
 * mask per lane. Keep those lanes intact instead of first packing them
 * into a scalar and then extracting each bit again. */
static bool vector_mask(EmFn *e, const IrInst *i, IrBuiltin id) {
    const IrInst *ext = i->next;
    if (!e->state || e->frame != EM_SYNC || e->em->debug || e->em->dbg ||
        i->result_count != 1 || i->results[0]->uses != 1 || !ext || ext->op != IR_BUILTIN_OP ||
        ext->operand_count != 1 || ext->operands[0] != i->results[0] || ext->result_count != 1)
        return false;
    IrBuiltin cast = ir_find_builtin(ext->at.text);
    bool zero = cast == IR_BI_ZEXT || cast == IR_BI_ZEXT_OR;
    if (!zero && cast != IR_BI_SEXT && cast != IR_BI_SEXT_OR) return false;
    BiType t, mask, r;
    const Ty *bits = i->results[0]->ty;
    if (!full_lanes(i->operands[0], &t) || i->operands[1]->ty != i->operands[0]->ty ||
        i->operands[1]->is_addr || t.lanes > 64 || t.fp != (id == IR_BI_FCMP) ||
        (t.fp && t.bits != 32 && t.bits != 64) || (t.size > 8 && t.size % 16) ||
        !ty_is(bits, TY_BUILTIN) || !bi_shape(bits->as.builtin, &mask) || mask.bits != 1 ||
        mask.lanes != t.lanes || mask.fp || !full_lanes(ext->results[0], &r) ||
        r.fp || r.lanes != t.lanes || r.bits != t.bits) return false;
    /* The comparison is the last user of an input in many cases. A
     * reused slot may coincide exactly, but must not overwrite a later
     * group which has yet to be read. */
    if (t.size > 16) {
        const EmHome *out = &e->homes[ext->results[0]->id];
        for (unsigned k = 0; k < 2; ++k) {
            const EmHome *in = &e->homes[i->operands[k]->id];
            if (in->kind != EM_HOME_SLOT || out->kind != EM_HOME_SLOT ||
                (out->offset != in->offset && (out->offset < in->offset ?
                    in->offset - out->offset : out->offset - in->offset) < t.size)) return false;
        }
    }
    enum { EQ, GT, GE, HI, HS, ORDERED, DISTINCT };
    static const struct Compare { const char *name; uint8_t op; bool swap, invert; } integers[] = {
        {"eq", EQ, false, false}, {"ne", EQ, false, true},
        {"sgt", GT, false, false}, {"slt", GT, true, false},
        {"sge", GE, false, false}, {"sle", GE, true, false},
        {"ugt", HI, false, false}, {"ult", HI, true, false},
        {"uge", HS, false, false}, {"ule", HS, true, false},
    }, floats[] = {
        {"oeq", EQ, false, false}, {"une", EQ, false, true},
        {"ogt", GT, false, false}, {"olt", GT, true, false},
        {"oge", GE, false, false}, {"ole", GE, true, false},
        {"ult", GE, false, true}, {"ugt", GE, true, true},
        {"ule", GT, false, true}, {"uge", GT, true, true},
        {"ord", ORDERED, false, false}, {"uno", ORDERED, false, true},
        {"one", DISTINCT, false, false}, {"ueq", DISTINCT, false, true},
    };
    Bi b = bi_open(e, i);
    StrView rest = bi_rest(&b, t.fp ? "fcmp_" : "cmp_"), pred = bi_word(&rest);
    const struct Compare *predicates = t.fp ? floats : integers;
    unsigned p = 0, end = t.fp ? sizeof floats / sizeof *floats : sizeof integers / sizeof *integers;
    while (p < end && !sv_eq_cstr(pred, predicates[p].name)) ++p;
    if (p == end) return false;
    unsigned op = predicates[p].op;
    uint32_t step = t.size == 8 ? 8 : 16, q = step == 8 ? 0 : 1u << 30;
    uint32_t fmt = q | (uint32_t)__builtin_ctz(t.lane_size) << 22;
    uint32_t fp = q | (t.bits == 64 ? 1u << 22 : 0);
    for (uint32_t offset = 0; offset < t.size; offset += step) {
        for (unsigned k = 0; k < 2; ++k) {
            EmMem at = bi_at(&b, i->operands[k ^ predicates[p].swap], offset);
            em_regcache_materialize_range(e, at, step);
            em_load_fp(e, k, at, step);
        }
        if (!t.fp) {
            static const uint32_t code[] = {0x2e218c00u, 0x0e213400u, 0x0e213c00u, 0x2e213400u, 0x2e213c00u};
            a_put(&b, fmt | code[op]);
        } else if (op == EQ) {
            a_put(&b, fp | 0x0e21e400u);                 /* fcmeq */
        } else {
            /* A quiet maximum propagates NaNs. Equality with that maximum
             * tests >= without signalling on a quiet NaN. Equality of the
             * maximum with itself tests orderedness. Clear ties for > or
             * ordered inequality, including the two signs of zero. */
            bool strict = op == GT || op == DISTINCT;
            a_put(&b, fp | 0x0e21f402u);                /* fmax v2, v0, v1 */
            if (strict) a_put(&b, fp | 0x0e21e401u);    /* fcmeq v1, v0, v1 */
            a_put(&b, fp | (op >= ORDERED ? 0x0e22e440u : 0x0e22e400u));
            if (strict) a_put(&b, q | 0x0e611c00u);     /* bic */
        }
        if (predicates[p].invert) a_put(&b, q | 0x2e205800u);
        if (zero) a_put(&b, fmt | 0x2e20b800u);         /* negate -1 to 1 */
        em_store_fp(e, 0, bi_at(&b, ext->results[0], offset), step);
    }
    e->state->fused_through = ext;
    return true;
}

/* Bypass chains of single-field wrappers around a vector result. Write
 * the final wrapper or its local destination only for an exact layout.
 * All inputs must remain readable until the last group has been used. */
static const IrValue *vector_destination(EmFn *e, const IrInst *i, uint32_t input_size, uint32_t size,
                                         const IrInst **through) {
    if (!e->state || e->frame != EM_SYNC || !e->plan || e->plan->dynamic_sp ||
        e->plan->fast_tail || e->em->debug || e->em->dbg) return NULL;
    const IrValue *v = i->results[0];
    const IrInst *p = i->next;
    while (p && (p->op == IR_STRUCT_OP || p->op == IR_TUPLE_OP)) {
        if (v->uses != 1 || p->operand_count != 1 || p->operands[0] != v || p->result_count != 1 ||
            p->results[0]->own != IR_NONE) return NULL;
        const Ty *ty = p->results[0]->ty;
        const GenSig *gen = e->f->generics;
        const TlInfo *t = tl_info(e->cx, ty, gen);
        const Ty *const *parts;
        uint32_t n, off;
        if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->is.address_only ||
            t->addressable || t->raw_layout || t->size != size || t->stride != size ||
            !tl_parts(e->cx, ty, gen, &parts, &n) || n != 1 || parts[0] != v->ty ||
            !tl_field_offset(e->cx, ty, NULL, 0, gen, &off) || off) return NULL;
        v = p->results[0];
        p = p->next;
    }
    const IrValue *dst = v;
    const IrInst *last = v->def;
    if (p && p->op == IR_STORE_OP && (p->at.flags & IR_F_TRIVIAL) &&
        v->uses == 1 && p->operands[0] == v && p->operands[1]->def &&
        p->operands[1]->def->op == IR_ALLOC_STACK_OP && p->operands[1]->ty == v->ty &&
        !em_slot_reg_of(e, p->operands[1]) && !em_fp_slot_reg_of(e, p->operands[1])) {
        dst = p->operands[1];
        last = p;
    } else if (v == i->results[0] || !v->uses || em_reg_of(e, v) || em_fp_reg_of(e, v)) {
        return NULL;
    }
    const EmHome *out = &e->homes[dst->id];
    if (out->kind != (dst == v ? EM_HOME_SLOT : EM_HOME_FRAME_ADDR) || out->size != size) return NULL;
    for (uint32_t k = 0; k < i->operand_count; ++k) {
        const EmHome *in = &e->homes[i->operands[k]->id];
        /* The frame may reuse a consumed input for the last wrapper.
         * Groups are loaded before being stored, so equal or smaller
         * groups at the same origin cannot overwrite a later input. */
        if (dst == v && in->kind == EM_HOME_SLOT && in->size == input_size &&
            out->offset == in->offset && size <= input_size) continue;
        if (in->kind != EM_HOME_SLOT || (out->offset <= in->offset ?
            in->offset - out->offset < in->size : out->offset - in->offset < out->size)) return NULL;
    }
    *through = last;
    return dst;
}

static bool packed_binary(IrBuiltin op) {
    switch (op) {
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV:
        return true;
    default: return false;
    }
}

static uint32_t packed_operands(uint32_t op, unsigned lhs, unsigned rhs, unsigned dst) {
    return (op & ~(31u << 16)) | (rhs << 16) | (lhs << 5) | dst;
}

/* Keep successive single-use results in a register. Each group loads
 * its distinct inputs before writing the output. Leave the arithmetic
 * instructions separate to preserve rounding and operand order. */
static bool vector_chain(EmFn *e, const IrInst *first, BiType t) {
    if (!e->state || e->frame != EM_SYNC || !e->plan || e->plan->dynamic_sp ||
        e->plan->fast_tail || e->em->debug || e->em->dbg || first->operand_count != 2 ||
        first->results[0]->uses != 1 || !first->next || first->next->op != IR_BUILTIN_OP ||
        (t.size != 8 && t.size % 16)) return false;
    enum { LIMIT = 4, TEMP = 2 };
    const Ty *ty = first->results[0]->ty;
    const IrValue *inputs[LIMIT + 1], *reload[LIMIT] = {0};
    const IrInst *last = NULL;
    uint32_t ops[LIMIT];
    unsigned n = 0, count = 0, second = 0;
    for (const IrInst *i = first; n < LIMIT && i && i->op == IR_BUILTIN_OP; i = i->next) {
        if (i->operand_count != 2 || i->result_count != 1 || i->results[0]->ty != ty ||
            i->results[0]->is_addr || i->results[0]->own != IR_NONE ||
            i->operands[0]->ty != ty || i->operands[1]->ty != ty ||
            i->operands[0]->is_addr || i->operands[1]->is_addr) break;
        if (last && i->operands[0] != last->results[0] && i->operands[1] != last->results[0]) break;
        IrBuiltin id = ir_find_builtin(i->at.text);
        if (!packed_binary(id) && id != IR_BI_FP_MINNUM && id != IR_BI_FP_MAXNUM) break;
        uint32_t op = vector_arithmetic(id, t);
        if (!op) break;
        unsigned reg[2];
        for (unsigned k = 0; k < 2; ++k) {
            const IrValue *v = i->operands[k];
            if (last && v == last->results[0]) { reg[k] = TEMP; continue; }
            unsigned j = 0;
            while (j < count && inputs[j] != v) ++j;
            if (j == count) inputs[count++] = v;
            /* Only three scratch registers are free. Keep the first
             * input in v0 and reuse v1 for the other input stream. */
            if (j && j != second) {
                reload[n] = v;
                second = j;
            }
            reg[k] = j ? 1 : 0;
        }
        ops[n++] = packed_operands(op, reg[0], reg[1], TEMP);
        last = i;
        if (i->results[0]->uses != 1) break;
    }
    if (n < 2) return false;
    const IrInst *through = last;
    const IrValue *dst = vector_destination(e, last, t.size, t.size, &through);
    if (!dst) dst = last->results[0];
    const EmHome *out = &e->homes[dst->id];
    if (out->size != t.size || (dst == last->results[0] &&
        (out->kind != EM_HOME_SLOT || em_reg_of(e, dst) || em_fp_reg_of(e, dst)))) return false;
    for (unsigned k = 0; k < count; ++k) {
        const EmHome *in = &e->homes[inputs[k]->id];
        if (in->kind != EM_HOME_SLOT || in->size != t.size ||
            em_reg_of(e, inputs[k]) || em_fp_reg_of(e, inputs[k])) return false;
        /* A later wrapper may reuse a slot which died at the first
         * operation. A partial overlap could corrupt the next group. */
        if (t.size > 16 && in->offset != out->offset && (in->offset < out->offset ?
            out->offset - in->offset : in->offset - out->offset) < t.size) return false;
    }
    Bi b = bi_open(e, first);
    uint32_t step = t.size == 8 ? 8 : 16;
    for (unsigned k = 0; k < count; ++k)
        em_regcache_materialize_range(e, bi_at(&b, inputs[k], 0), t.size);
    for (uint32_t j = 0; j < t.size; j += step) {
        em_load_fp(e, 0, bi_at(&b, inputs[0], j), step);
        for (unsigned k = 0; k < n; ++k) {
            if (reload[k]) em_load_fp(e, 1, bi_at(&b, reload[k], j), step);
            a_put(&b, ops[k]);
        }
        em_store_fp(e, TEMP, bi_at(&b, dst, j), step);
    }
    e->state->fused_through = through;
    return true;
}

static bool emit_vector(EmFn *e, const IrInst *i, IrBuiltin id) {
    BiType a, r;
    if (i->result_count != 1 || i->operand_count > 3 ||
        !byte_lanes(i->operands[0], &a) || !byte_lanes(i->results[0], &r)) return false;
    bool flagged = id == IR_BI_CTLZ || id == IR_BI_CTTZ;
    for (uint32_t k = 1; k < i->operand_count; ++k) {
        const IrValue *v = i->operands[k];
        if (v->is_addr || (flagged ? v->ty != ty_builtin(e->cx, "Int1") : v->ty != i->operands[0]->ty))
            return false;
    }
    uint32_t ops[4];
    unsigned nops = 1;
    if (bi_same(a, r)) {
        if (a.size < 8 || !(ops[0] = vector_arithmetic(id, a))) return false;
        if (vector_chain(e, i, a)) return true;
    } else {
        if (i->operand_count != 1 || !(nops = vector_conversion(id, a, r, ops))) return false;
    }
    /* Group by the wider side. A short vector can occupy as little as
     * two bytes on the other side, with no access to adjacent lanes. */
    uint32_t size = a.size > r.size ? a.size : r.size;
    if (size > 16 ? size % 16 : size & (size - 1)) return false;
    uint32_t groups = size > 16 ? size / 16 : 1;
    uint32_t src_step = a.size / groups, dst_step = r.size / groups;

    Bi b = bi_open(e, i);
    const IrInst *through = NULL;
    const IrValue *dst = vector_destination(e, i, a.size, r.size, &through);
    if (through) e->state->fused_through = through;
    if (!dst) dst = i->results[0];
    uint32_t q = src_step == 8 ? 0 : 1u << 30;
    bool shift = id == IR_BI_SHL || id == IR_BI_LSHR || id == IR_BI_ASHR;
    uint32_t inputs = flagged ? 1 : i->operand_count;
    if (inputs == 2 && i->operands[0] == i->operands[1]) {
        if (!shift) ops[0] &= ~(1u << 16);   /* use v0 for both inputs */
        inputs = 1;
    }
    if (shift) a_put(&b, q | 0x0f01e7e2u);   /* movi v2, #63 */
    for (uint32_t j = 0; j < groups; j++) {
        for (uint32_t k = 0; k < inputs; k++) {
            EmMem at = bi_at(&b, i->operands[k], j * src_step);
            em_regcache_materialize_range(e, at, src_step);
            em_load_fp(e, (int)k, at, src_step);
        }
        if (shift) {
            /* Match the scalar six-bit shift counts. Only the low byte of
             * each lane is consulted, with negative counts shifting right. */
            a_put(&b, q | 0x0e221c01u | ((inputs - 1) << 5));  /* and v1, counts, v2 */
            if (id != IR_BI_SHL) a_put(&b, q | 0x2e20b821u);  /* neg v1.8b, v1.8b */
        } else if (id == IR_BI_CTTZ) {
            a_put(&b, q | 0x2e605800u);  /* reverse bits within each byte */
            if (a.bits > 8) a_put(&b, vector_arithmetic(IR_BI_BSWAP, a));
        }
        for (unsigned k = 0; k < nops; ++k) a_put(&b, ops[k]);
        if (id == IR_BI_CTPOP) {
            /* Pairwise widening sums stop at each original lane boundary. */
            for (uint32_t s = 0; (1u << s) < a.lane_size; ++s)
                a_put(&b, q | 0x2e202800u | s << 22);
        }
        em_store_fp(e, id == IR_BI_FP_FMA ? 2 : 0, bi_at(&b, dst, j * dst_step), dst_step);
    }
    return true;
}

/* Use the final frame offset for a complete record in local storage.
 * Observing the pointer elsewhere does not change the record's address. */
static bool local_map_mem(EmFn *e, const IrValue *ptr, uint32_t size, EmMem *mem) {
    if (e->frame != EM_SYNC || !e->plan || e->plan->dynamic_sp || e->plan->fast_tail ||
        e->em->debug || e->em->dbg || !ptr->def || ptr->def->op != IR_ADDRESS_TO_POINTER_OP)
        return false;
    const IrValue *v = ptr->def->operands[0];
    uint32_t offset = 0;
    for (unsigned k = 0; k < 8 && v && v->def; ++k) {
        const IrInst *i = v->def;
        if (i->op == IR_ALLOC_STACK_OP && e->homes[v->id].kind == EM_HOME_FRAME_ADDR) {
            uint32_t n = e->homes[v->id].size;
            if (size > n || offset > n - size || em_slot_reg_of(e, v) || em_fp_slot_reg_of(e, v))
                return false;
            *mem = em_at(em_home(e, v), offset);
            return true;
        }
        if (i->op != IR_STRUCT_ELEMENT_ADDR_OP && i->op != IR_TUPLE_ELEMENT_ADDR_OP) return false;
        v = i->operands[0];
        uint32_t field;
        if (!tl_field_offset(e->cx, v->ty, i->at.decl, i->at.index, e->f->generics, &field) ||
            field > UINT32_MAX - offset) return false;
        offset += field;
    }
    return false;
}

/* Map a binary operation over packed records. Each record is read in
 * full groups of lanes, then written to the corresponding destination.
 * A record may be updated in place. The producer excludes partial overlap. */
static bool packed_binary_map(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t, p;
    StrView name = bi_rest(&b, "rapid_fp_affine_map_binary_");
    IrBuiltin op = ir_find_builtin(name), next = IR_BI_NONE;
    if (!packed_binary(op)) return bi_wrong(&b);
    bi_word(&name);
    /* A second operation may reuse either input. The letter gives
     * the side of the partial result, the digit the input to reuse. */
    unsigned lhs = 0, rhs = 0;
    bool invert = sv_starts_with_cstr(name, "not_");
    if (invert) {
        if (op != IR_BI_AND && op != IR_BI_OR && op != IR_BI_XOR) return bi_wrong(&b);
        bi_word(&name);
    } else if (!sv_starts_with_cstr(name, "Vec")) {
        StrView form = bi_word(&name);
        if (form.len != 2 || (form.ptr[0] != 'l' && form.ptr[0] != 'r') ||
            (form.ptr[1] != '0' && form.ptr[1] != '1')) return bi_wrong(&b);
        unsigned other = form.ptr[1] - '0';
        lhs = form.ptr[0] == 'l' ? 2 : other;
        rhs = form.ptr[0] == 'r' ? 2 : other;
        next = ir_find_builtin(name);
        if (!packed_binary(next)) return bi_wrong(&b);
        bi_word(&name);
    }
    if (i->result_count || !sv_starts_with_cstr(name, "Vec") || !bi_shape(name, &t) ||
        (t.bits != 8 && t.bits != 16 && t.bits != 32 && t.bits != 64) ||
        t.size < 16 || t.size > 128 || t.size % 16) return bi_wrong(&b);
    for (uint32_t k = 0; k < 3; ++k)
        if (!bi_operand(&b, k, &p) || !p.pointer) return bi_wrong(&b);
    uint32_t instruction = vector_arithmetic(op, t);
    if (!instruction) return bi_wrong(&b);
    uint32_t second = 0;
    if (invert) {
        /* The bit-clear and OR-with-NOT forms complement the right
         * operand directly. For XOR, complement the entire result. */
        if (t.fp) return bi_wrong(&b);
        if (op == IR_BI_XOR) second = 0x6e205800u;
        else instruction |= 0x00400000u;
    } else if (next != IR_BI_NONE) {
        second = vector_arithmetic(next, t);
        if (!second) return bi_wrong(&b);
        instruction = packed_operands(instruction, 0, 1, 2);
        second = packed_operands(second, lhs, rhs, 0);
    }
    for (uint32_t k = 3; k < 5; ++k)
        if (!bi_operand(&b, k, &p) || p.pointer || p.literal || p.fp ||
            p.bits != 64 || p.lanes != 1) return bi_wrong(&b);

    const IrInst *n = i->operands[3]->def;
    bool single = n && n->op == IR_INTEGER_LITERAL_OP && sv_eq_cstr(n->at.text, "1");
    EmMem records[] = {{9, 0}, {10, 0}, {11, 0}};
    for (unsigned k = 0; k < 3; ++k) {
        if (single && local_map_mem(e, i->operands[k], t.size, &records[k])) {
            if (k < 2) em_regcache_materialize_range(e, records[k], t.size);
        } else em_get(e, 9 + k, i->operands[k]);
    }
    int loop = 0, done = 0;
    if (!single) {
        em_get(e, 12, i->operands[3]);
        em_get(e, 13, i->operands[4]);
        loop = em_label(e);
        done = em_label(e);
        a_cmp_imm(&b, 12, 0);
        em_jump_cond(e, A_LE, done);
        em_place(e, loop);
    }
    for (uint32_t off = 0; off < t.size; off += 16) {
        em_load_fp(e, 0, em_at(records[0], off), 16);
        em_load_fp(e, 1, em_at(records[1], off), 16);
        a_put(&b, instruction);
        if (second) a_put(&b, second);
        em_store_fp(e, 0, em_at(records[2], off), 16);
    }
    if (!single) {
        for (int k = 9; k <= 11; ++k) a_rrr(&b, A_ADD, k, k, 13);
        a_sub_imm(&b, 12, 12, 1);
        a_cmp_imm(&b, 12, 0);
        em_jump_cond(e, A_GT, loop);
        em_place(e, done);
    }
    return bi_done(&b);
}

bool em_op_builtin(EmFn *e, const IrInst *i) {
    IrBuiltin id = ir_find_builtin(i->at.text);
    if (id == IR_BI_NONE)
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "a Builtin function without a row in builtins.def");
    const IrBuiltinInfo *row = &ir_builtins[id];
    if (row->operands[0] == '?')
        return em_refuse(e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, i, "the ownership of Builtin.%s is not measured", row->name);
    if (row->who != IR_BI_EMIT)
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "lowering has to replace Builtin.%s", row->name);
    if (!operands_fit(row, i))
        return em_refuse(e, ONE_WHY_BUG, ONE_CAP_BASE, i, "wrong number of operands for Builtin.%s", row->name);
    if (id == IR_BI_FP_AFFINE_MAP && sv_starts_with_cstr(i->at.text, "rapid_fp_affine_map_binary_"))
        return packed_binary_map(e, i);
    if (i->operand_count && ty_is(i->operands[0]->ty, TY_BUILTIN) &&
        sv_starts_with_cstr(i->operands[0]->ty->as.builtin, "Vec") &&
        ((id == IR_BI_CMP || id == IR_BI_FCMP) ? vector_mask(e, i, id) : emit_vector(e, i, id)))
        return em_ok(e) && me_ok(e->em->me);
    return handlers[id](e, i);
}

/* ---- Shapes ---- */

static bool eat(StrView *s, const char *prefix) {
    if (!sv_starts_with_cstr(*s, prefix)) return false;
    uint32_t len = (uint32_t)strlen(prefix);
    *s = sv_make(s->ptr + len, s->len - len);
    return true;
}

static bool eat_number(StrView *s, uint32_t *out) {
    uint32_t n = 0, digits = 0;
    for (; digits < s->len && s->ptr[digits] >= '0' && s->ptr[digits] <= '9'; digits++) {
        if (n > 100000) return false;
        n = n * 10 + (uint32_t)(s->ptr[digits] - '0');
    }
    *s = sv_make(s->ptr + digits, s->len - digits);
    *out = n;
    return n != 0;
}

static uint32_t bytes_of(uint32_t bits) {
    uint32_t size = 1;
    while (size * 8 < bits) size *= 2;
    return size;
}

bool bi_shape(StrView name, BiType *out) {
    *out = (BiType){.bits = 64, .lanes = 1, .lane_size = 8, .size = 8};
    if (sv_eq_cstr(name, "Word")) return true;
    if (sv_eq_cstr(name, "RawPointer")) { out->pointer = true; return true; }
    if (sv_eq_cstr(name, "IntLiteral")) { out->literal = true; out->size = 16; return true; }
    bool vector = eat(&name, "Vec");
    if (vector && !(eat_number(&name, &out->lanes) && eat(&name, "x"))) return false;
    out->fp = eat(&name, "FPIEEE");
    if (!out->fp && !eat(&name, "Int")) return false;
    if (!eat_number(&name, &out->bits) || name.len) return false;
    if (out->fp && out->bits != 16 && out->bits != 32 && out->bits != 64) return false;
    if (out->bits > 128 || (vector && out->bits > 64)) return false;
    bool packed = vector && out->bits == 1;
    out->lane_size = packed ? 0 : bytes_of(out->bits);
    out->size = packed ? bytes_of(out->lanes) : out->lane_size * out->lanes;
    return true;
}

static bool shape_of(const Bi *b, const Ty *t, BiType *out) {
    if (t && t->kind == TY_BUILTIN && bi_shape(t->as.builtin, out)) return true;
    return em_refuse(b->e, ONE_WHY_UNKNOWN, ONE_CAP_BASE, b->i, "a type that this Builtin function has no code for");
}

bool bi_operand(const Bi *b, uint32_t index, BiType *out) {
    if (index >= b->i->operand_count) return bi_wrong(b);
    return shape_of(b, b->i->operands[index]->ty, out);
}

bool bi_operands_same(const Bi *b, uint32_t count, BiType *out) {
    if (!bi_operand(b, 0, out)) return false;
    for (uint32_t k = 1; k < count; k++) {
        BiType t;
        if (!bi_operand(b, k, &t)) return false;
        if (!bi_same(*out, t)) return bi_wrong(b);
    }
    return true;
}

bool bi_result(const Bi *b, uint32_t elem, BiType *out) {
    if (b->i->result_count != 1) return bi_wrong(b);
    const Ty *t = b->i->results[0]->ty;
    if (t && t->kind == TY_TUPLE) {
        if (elem >= t->as.tuple.count) return bi_wrong(b);
        t = t->as.tuple.elems[elem].type;
    } else if (elem) return bi_wrong(b);
    return shape_of(b, t, out);
}

bool bi_unsupported(const Bi *b) {
    return em_refuse(b->e, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, b->i, "a Builtin function for a width that has no code yet");
}

bool bi_wrong(const Bi *b) {
    return em_refuse(b->e, ONE_WHY_BUG, ONE_CAP_BASE, b->i, "operands or result do not fit the Builtin function");
}

/* ---- Names ---- */

StrView bi_rest(const Bi *b, const char *stem) {
    StrView name = b->i->at.text;
    return eat(&name, stem) ? name : sv_empty();
}

StrView bi_word(StrView *rest) {
    uint32_t n = 0;
    while (n < rest->len && rest->ptr[n] != '_') n++;
    StrView word = sv_make(rest->ptr, n);
    uint32_t skip = n < rest->len ? n + 1 : n;
    *rest = sv_make(rest->ptr + skip, rest->len - skip);
    return word;
}

/* ---- Values ---- */

Bi bi_open(EmFn *e, const IrInst *i) {
    MeBuilder *me = e->em->me;
    return (Bi){.e = e, .i = i, .me = me,
                .text = me_sec(me, "__TEXT", "__text", 2, S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)};
}

EmMem bi_at(const Bi *b, const IrValue *v, uint32_t offset) {
    EmMem m = em_home(b->e, v);
    m.offset += offset;
    return m;
}

void bi_get(const Bi *b, int reg, const IrValue *v, BiType t, uint32_t lane, bool is_signed) {
    if (!t.lane_size) {
        em_load(b->e, reg, bi_at(b, v, lane / 8), 1);
        if (is_signed) a_sbfx(b, reg, reg, lane % 8, 1);
        else a_ubfx(b, reg, reg, lane % 8, 1);
        return;
    }
    int rh = (t.lanes == 1 && lane == 0 && t.lane_size <= 8 && !t.fp && !t.literal) ? em_reg_of(b->e, v) : 0;
    if (rh) {
        if (is_signed && t.bits < 64) a_sbfx(b, reg, rh, 0, t.bits);
        else if (reg != rh) a_mov(b, reg, rh);
        return;
    }
    em_load(b->e, reg, bi_at(b, v, lane * t.lane_size), t.lane_size > 8 ? 8 : t.lane_size);
    if (is_signed && t.bits < 64) a_sbfx(b, reg, reg, 0, t.bits);
}

int bi_get_reg(const Bi *b, int fallback, const IrValue *v, BiType t, bool is_signed) {
    if (t.lanes == 1 && t.lane_size && t.lane_size <= 8 && !t.fp && !t.literal) {
        int rh = em_reg_of(b->e, v);
        if (rh && !(is_signed && t.bits < 64)) return rh;
    }
    bi_get(b, fallback, v, t, 0, is_signed);
    return fallback;
}

int bi_set_reg(const Bi *b, int fallback, BiType t) {
    if (t.lanes == 1 && t.lane_size == 8 && t.bits == 64 && !t.fp && !t.literal) {
        int rh = em_reg_of(b->e, b->i->results[0]);
        if (rh) return rh;
    }
    return fallback;
}

void bi_set(const Bi *b, int reg, BiType t, uint32_t lane, uint32_t offset) {
    int rh = (t.lanes == 1 && lane == 0 && offset == 0 && t.lane_size && t.lane_size <= 8 && !t.fp && !t.literal)
        ? em_reg_of(b->e, b->i->results[0]) : 0;
    if (rh) {
        if (t.bits < 64) a_ubfx(b, rh, reg, 0, t.bits);
        else if (rh != reg) a_mov(b, rh, reg);
        return;
    }
    if (t.bits < t.lane_size * 8) a_ubfx(b, reg, reg, 0, t.bits);
    em_store(b->e, reg, bi_at(b, b->i->results[0], offset + lane * t.lane_size), t.lane_size);
}

void bi_get_pair(const Bi *b, int low, int high, uint32_t operand) {
    em_load(b->e, low, bi_at(b, b->i->operands[operand], 0), 8);
    em_load(b->e, high, bi_at(b, b->i->operands[operand], 8), 8);
}

void bi_set_pair(const Bi *b, int low, int high) {
    em_store(b->e, low, bi_at(b, b->i->results[0], 0), 8);
    em_store(b->e, high, bi_at(b, b->i->results[0], 8), 8);
}

void bi_get_fp(const Bi *b, int reg, const IrValue *v, BiType t, uint32_t lane) {
    em_load_fp(b->e, reg, bi_at(b, v, lane * t.lane_size), t.lane_size);
}

void bi_set_fp(const Bi *b, int reg, BiType t, uint32_t lane) {
    em_store_fp(b->e, reg, bi_at(b, b->i->results[0], lane * t.lane_size), t.lane_size);
}

bool bi_copy(const Bi *b, uint32_t operand) {
    BiType from, to;
    if (!bi_operand(b, operand, &from) || !bi_result(b, 0, &to)) return false;
    if (from.size != to.size) return bi_wrong(b);
    const IrValue *src = b->i->operands[operand], *dst = b->i->results[0];
    int sr = em_reg_of(b->e, src), dr = em_reg_of(b->e, dst);
    if (sr && dr) em_regalloc_mov(b->e, dr, sr);
    else if (sr) em_store(b->e, sr, bi_at(b, dst, 0), to.size);
    else if (dr) em_load(b->e, dr, bi_at(b, src, 0), to.size);
    else em_copy_bytes(b->e, bi_at(b, dst, 0), bi_at(b, src, 0), to.size);
    return bi_done(b);
}

bool bi_done(const Bi *b) { return em_ok(b->e) && me_ok(b->me); }

/* ---- Rows that belong nowhere else ---- */

bool em_builtin_FAST_PATH(EmFn *e, const IrInst *i) { (void)i; return em_ok(e); }

bool em_builtin_YIELD_HINT(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    a_put(&b, 0xD503203Fu);          /* yield */
    return bi_done(&b);
}

/* 0: checks for debugging are on, 1: they are not. */
bool em_builtin_ASSERT_CONFIG(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t;
    if (!bi_result(&b, 0, &t)) return false;
    if (t.fp || t.lanes != 1 || t.bits > 64) return bi_wrong(&b);
    em_const(e, 9, e->cx->options->optimize ? 1 : 0);
    bi_set(&b, 9, t, 0, 0);
    return bi_done(&b);
}

bool em_builtin_TRAP(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    a_put(&b, 0xD4200020u);          /* brk #1 */
    return bi_done(&b);
}

/* ---- Errors ---- */

/* The error is in x21, which belongs to the caller unless this function throws too. */
bool em_builtin_WILL_THROW(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    /* Load before decrementing sp so stack-slot offsets stay valid. */
    em_load(e, 9, bi_at(&b, i->operands[0], 0), 8);
    a_put(&b, 0xF81F0FF5u);          /* str x21, [sp, #-16]! */
    a_mov(&b, 21, 9);                /* mov x21, x9 */
    em_runtime(e, "swift_willThrow");
    a_put(&b, 0xF84107F5u);          /* ldr x21, [sp], #16 */
    return bi_done(&b);
}

static bool call_with(EmFn *e, const IrInst *i, const char *function) {
    Bi b = bi_open(e, i);
    em_load(e, 0, bi_at(&b, i->operands[0], 0), 8);
    em_runtime(e, function);
    return bi_done(&b);
}
bool em_builtin_ERROR_IN_MAIN(EmFn *e, const IrInst *i) { return call_with(e, i, "swift_errorInMain"); }

/* ---- Globals ---- */

/* The token is -1 once the function has run, as for the stock compiler. The function ignores what swift_once hands on. */
bool em_builtin_ONCE(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    BiType t;
    if (!bi_operand(&b, 0, &t)) return false;
    if (!t.pointer || i->operands[1]->is_addr) return bi_wrong(&b);
    int over = em_label(e);
    em_load(e, 0, bi_at(&b, i->operands[0], 0), 8);
    a_put(&b, 0xF9400008u);          /* ldr x8, [x0] */
    a_put(&b, 0xB100051Fu);          /* cmn x8, #1 */
    em_jump_cond(e, A_EQ, over);
    em_load(e, 1, bi_at(&b, i->operands[1], 0), 8);
    a_mov(&b, 2, 31);
    em_runtime(e, "swift_once");
    em_place(e, over);
    return bi_done(&b);
}

/* ---- Actors and tasks: what needs no more than a call or a copy ---- */

bool em_builtin_INIT_ACTOR(EmFn *e, const IrInst *i) { return call_with(e, i, "swift_defaultActor_initialize"); }
bool em_builtin_DESTROY_ACTOR(EmFn *e, const IrInst *i) { return call_with(e, i, "swift_defaultActor_destroy"); }

/* The same word under another type. */
static bool copy_word(EmFn *e, const IrInst *i) {
    Bi b = bi_open(e, i);
    if (i->result_count != 1 || i->operands[0]->is_addr || i->results[0]->is_addr) return bi_wrong(&b);
    em_load(e, 9, bi_at(&b, i->operands[0], 0), 8);
    em_store(e, 9, bi_at(&b, i->results[0], 0), 8);
    return bi_done(&b);
}
bool em_builtin_TASK_TO_JOB(EmFn *e, const IrInst *i) { return copy_word(e, i); }
bool em_builtin_COW_READ(EmFn *e, const IrInst *i) { return copy_word(e, i); }

bool em_builtin_PREPARE_INIT(EmFn *e, const IrInst *i) {
    (void)i;
    return em_ok(e);
}
