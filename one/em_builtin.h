/*
 * em_builtin.h: what the em_builtin*.c files share: the shape of Builtin types, access to one lane of a value, and the
 * few instructions that they need. For these files only.
 *
 * How a value of a Builtin type lies in its home:
 *   IntN         1, 2, 4, 8 or 16 bytes. The bits above N are zero. Whoever writes a home keeps it so; every handler here
 *                relies on it
 *   FPIEEE16/32/64, RawPointer, Word: their own bytes
 *   VecNxT       the lanes one after the other. VecNxInt1: one bit for each lane, packed, lane 0 lowest
 *   IntLiteral   the address of its words, then the flags: bit 0 negative, from bit 8 the number of significant bits
 */
#ifndef RAPIDC_ONE_EM_BUILTIN_H
#define RAPIDC_ONE_EM_BUILTIN_H

#include "em.h"

typedef struct BiType {
    bool fp, pointer, literal;
    uint32_t bits;                   /* of a lane */
    uint32_t lanes;
    uint32_t lane_size;              /* bytes; 0 for the packed lanes of VecNxInt1 */
    uint32_t size;                   /* of the whole value */
} BiType;

typedef struct Bi {
    EmFn *e;
    const IrInst *i;
    MeBuilder *me;
    int text;
} Bi;

Bi bi_open(EmFn *e, const IrInst *i);
bool bi_shape(StrView name, BiType *out);                       /* false: not a type with bits that we know */
/* The shape of an operand and of a result; a result that is a tuple counts by its elements. They refuse and return
 * false if there is no such value or its type is not known. */
bool bi_operand(const Bi *b, uint32_t index, BiType *out);
bool bi_result(const Bi *b, uint32_t elem, BiType *out);
bool bi_operands_same(const Bi *b, uint32_t count, BiType *out);     /* the first `count` operands have one type */
static inline bool bi_same(BiType a, BiType b) {
    return a.fp == b.fp && a.literal == b.literal && a.bits == b.bits && a.lanes == b.lanes;
}
bool bi_unsupported(const Bi *b);                               /* refuses this width or shape */
bool bi_wrong(const Bi *b);                                     /* refuses IR that cannot be */

/* The middle of the name: what is left without `stem` in front; empty if it does not start so. */
StrView bi_rest(const Bi *b, const char *stem);
/* Cuts off and returns the part before the next '_'. */
StrView bi_word(StrView *rest);

EmMem bi_at(const Bi *b, const IrValue *v, uint32_t offset);
/* A lane of at most 64 bits, extended to the whole register. Of a wider integer: its low 64 bits. */
void bi_get(const Bi *b, int reg, const IrValue *v, BiType t, uint32_t lane, bool is_signed);
/* Returns the callee-saved home register directly if no extension is needed, else loads into fallback and returns fallback. */
int bi_get_reg(const Bi *b, int fallback, const IrValue *v, BiType t, bool is_signed);
/* Returns the callee-saved home register directly if it is a 64-bit scalar result, else returns fallback. */
int bi_set_reg(const Bi *b, int fallback, BiType t);
/* Stores the low t.bits of the register, `offset` bytes into the only result. */
void bi_set(const Bi *b, int reg, BiType t, uint32_t lane, uint32_t offset);
void bi_get_pair(const Bi *b, int low, int high, uint32_t operand);              /* Int128 */
void bi_set_pair(const Bi *b, int low, int high);
void bi_get_fp(const Bi *b, int reg, const IrValue *v, BiType t, uint32_t lane);
void bi_set_fp(const Bi *b, int reg, BiType t, uint32_t lane);
bool bi_copy(const Bi *b, uint32_t operand);                    /* the result is this operand, bit for bit */
bool bi_done(const Bi *b);

/* ---- Instructions. Registers of 64 bits unless the name says w; 31 is the zero register. ---- */

static inline void a_put(const Bi *b, uint32_t word) { me_emit_u32(b->me, b->text, word); }
static inline uint32_t a_rd(int d, int n) { return (uint32_t)n << 5 | (uint32_t)d; }
static inline void a_rrr(const Bi *b, uint32_t op, int d, int n, int m) { a_put(b, op | (uint32_t)m << 16 | a_rd(d, n)); }

/* rd, rn, rm */
#define A_ADD    0x8B000000u
#define A_ADDS   0xAB000000u
#define A_SUB    0xCB000000u
#define A_SUBS   0xEB000000u
#define A_ADC    0x9A000000u
#define A_ADCS   0xBA000000u
#define A_SBCS   0xFA000000u
#define A_SBC    0xDA000000u
#define A_AND    0x8A000000u
#define A_ANDS   0xEA000000u
#define A_ORR    0xAA000000u
#define A_EOR    0xCA000000u
#define A_ORN    0xAA200000u
#define A_SDIV   0x9AC00C00u
#define A_UDIV   0x9AC00800u
#define A_LSLV   0x9AC02000u
#define A_LSRV   0x9AC02400u
#define A_ASRV   0x9AC02800u
#define A_MUL    0x9B007C00u
#define A_SMULH  0x9B407C00u
#define A_UMULH  0x9BC07C00u
enum { A_EQ = 0, A_NE, A_HS, A_LO, A_MI, A_PL, A_VS, A_VC, A_HI, A_LS, A_GE, A_LT, A_GT, A_LE };

/* rd = ra + rn * rm; with `minus` ra - rn * rm */
static inline void a_madd(const Bi *b, bool minus, int d, int n, int m, int a) {
    a_put(b, (minus ? 0x9B008000u : 0x9B000000u) | (uint32_t)m << 16 | (uint32_t)a << 10 | a_rd(d, n));
}
/* `count` bits from bit `from`, extended to 64 */
static inline void a_ubfx(const Bi *b, int d, int n, uint32_t from, uint32_t count) {
    a_put(b, 0xD3400000u | from << 16 | (from + count - 1) << 10 | a_rd(d, n));
}
static inline void a_sbfx(const Bi *b, int d, int n, uint32_t from, uint32_t count) {
    a_put(b, 0x93400000u | from << 16 | (from + count - 1) << 10 | a_rd(d, n));
}
static inline void a_extend(const Bi *b, bool is_signed, int d, int n, uint32_t bits) {
    if (is_signed) a_sbfx(b, d, n, 0, bits);
    else a_ubfx(b, d, n, 0, bits);
}
static inline void a_lsr(const Bi *b, int d, int n, uint32_t by) { a_ubfx(b, d, n, by, 64 - by); }
static inline void a_asr(const Bi *b, int d, int n, uint32_t by) { a_sbfx(b, d, n, by, 64 - by); }
/* rd |= rm << by */
static inline void a_orr_lsl(const Bi *b, int d, int m, uint32_t by) { a_put(b, A_ORR | (uint32_t)m << 16 | by << 10 | a_rd(d, d)); }
static inline void a_mov(const Bi *b, int d, int m) { a_rrr(b, A_ORR, d, 31, m); }
static inline void a_cmp(const Bi *b, int n, int m) { a_rrr(b, A_SUBS, 31, n, m); }
static inline void a_cmp_asr63(const Bi *b, int n, int m) { a_put(b, 0xEB80FC00u | (uint32_t)m << 16 | a_rd(31, n)); }
static inline void a_cmp_imm(const Bi *b, int n, uint32_t imm) { a_put(b, 0xF1000000u | imm << 10 | a_rd(31, n)); }
static inline void a_add_imm(const Bi *b, int d, int n, uint32_t imm) { a_put(b, 0x91000000u | imm << 10 | a_rd(d, n)); }
static inline void a_sub_imm(const Bi *b, int d, int n, uint32_t imm) { a_put(b, 0xD1000000u | imm << 10 | a_rd(d, n)); }
/* If `cond`, compares rn and rm; else the flags become `flags` (N 8, Z 4, C 2, V 1). */
static inline void a_ccmp(const Bi *b, int n, int m, uint32_t flags, uint32_t cond) {
    a_put(b, 0xFA400000u | (uint32_t)m << 16 | cond << 12 | (uint32_t)n << 5 | flags);
}
static inline void a_csel(const Bi *b, int d, int yes, int no, uint32_t cond) {
    a_put(b, 0x9A800000u | (uint32_t)no << 16 | cond << 12 | a_rd(d, yes));
}
static inline void a_cset(const Bi *b, int d, uint32_t cond) { a_put(b, 0x9A9F07E0u | (cond ^ 1) << 12 | (uint32_t)d); }
static inline void a_clz(const Bi *b, int d, int n) { a_put(b, 0xDAC01000u | a_rd(d, n)); }
static inline void a_rbit(const Bi *b, int d, int n) { a_put(b, 0xDAC00000u | a_rd(d, n)); }
static inline void a_rev(const Bi *b, int d, int n) { a_put(b, 0xDAC00C00u | a_rd(d, n)); }

#endif /* RAPIDC_ONE_EM_BUILTIN_H */
