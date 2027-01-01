/*
 * pm.h: pure-C23 ARM64 machine-code & encoder formal verification harness.
 *
 * Proves and cross-checks one/em_*.c's emitted ARM64 machine code against:
 *   1. An independent ARM64 decoder and bit-vector semantics (arm.c, written from Arm manual pseudocode).
 *   2. Symbolic block-cut IR-vs-machine equivalence with self-checked simplifications (term.c, check.c),
 *      exhaustively proved over the full input space for <=16 free bits and corner+randomized verified
 *      for wider bitwidths (zero external solver required).
 *   3. Exact calling-convention, frame-layout, stack-alignment, callee-saved register, and memory-safety
 *      invariants (no x18 writes, no below-sp access, no caller-frame writes, no overlapping live homes).
 *   4. Planted wrong-optimization refusal (right.ir vs wrong.ir, 19/19 refused).
 *   5. Single-bit machine-code mutation testing (every bit of every word flipped; every surviving
 *      mutation verified behavior-preserving).
 *   6. Real ARM64 CPU hardware cross-check of every distinct emitted instruction word against arm.c (cpu.c).
 */
#ifndef PROOF_MACHINE_PM_H
#define PROOF_MACHINE_PM_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

__extension__ typedef unsigned __int128 pm_u128;
__extension__ typedef __int128 pm_s128;

/* ---- Bit-vector terms (term.c) ---- */

typedef enum {
    PM_K, PM_VAR, PM_ADD, PM_SUB, PM_MUL, PM_UDIV, PM_SDIV, PM_UREM, PM_SREM,
    PM_AND, PM_OR, PM_XOR, PM_SHL, PM_LSHR, PM_ASHR, PM_NOT, PM_CAT, PM_CUT,
    PM_ZEXT, PM_SEXT, PM_EQ, PM_ULT, PM_SLT, PM_ITE, PM_UMULO
} PmOp;

typedef struct {
    PmOp op;
    int w, a, b, c;
    pm_u128 k;
} PmTerm;

typedef struct {
    int raw, simple;
} PmRule;

extern PmTerm *pm_T;
extern int pm_nT;
extern char (*pm_names)[24];
extern int pm_nvars;
extern PmRule *pm_rules;
extern int pm_nrules;

void pm_term_reset(void);
void pm_term_free(void);

pm_u128 pm_ones(int w);
pm_s128 pm_sgn(pm_u128 v, int w);
pm_u128 pm_apply(PmOp op, int w, int wa, pm_u128 a, pm_u128 b, pm_u128 c, pm_u128 k);

int pm_raw(PmOp op, int w, int a, int b, int c, pm_u128 k);
int pm_mk(PmOp op, int w, int a, int b, int c, pm_u128 k);
int pm_num(pm_u128 v, int w);
int pm_var(int w, const char *fmt, ...);

bool pm_isk(int t);
bool pm_isv(int t, pm_u128 v);
int pm_bin(PmOp op, int a, int b);
int pm_rel(PmOp op, int a, int b);
int pm_not(int a);
int pm_ite(int c, int a, int b);
int pm_cut(int a, int lo, int w);
int pm_cat(int a, int b);
int pm_zext(int a, int w);
int pm_sext(int a, int w);
int pm_and(int a, int b);
int pm_or(int a, int b);

void pm_evaluate(const pm_u128 *vars, pm_u128 *out);

/* Deterministic PRNG & corner-case value generator */
void pm_rng_seed(uint64_t seed);
uint64_t pm_rnd(void);
pm_u128 pm_pick(void);
pm_u128 pm_pick_width(int w, int round);

/* Solver-free proof verdicts for a single duty or simplifier rule */
typedef enum {
    PM_VERDICT_SYM = 0,         /* syntactically reduced to tautology */
    PM_VERDICT_EXHAUSTIVE,      /* proved over all 2^k inputs (k <= 16) */
    PM_VERDICT_BOUNDED,         /* verified across corner + randomized valuations */
    PM_VERDICT_REFUTED          /* concrete counterexample found */
} PmVerdict;

typedef struct {
    long sym;
    long exhaustive;
    long bounded;
    long refuted;
    long rules_exhaustive;
    long rules_bounded;
    long rules_refuted;
} PmProofStats;

PmVerdict pm_prove_duty(int assume, int goal, int rounds);
bool pm_verify_rules(int rounds, PmProofStats *stats);

/* ---- Independent ARM64 semantics (arm.c) ---- */

enum {
    PM_BELOW = 1 << 14,
    PM_ABOVE = 1 << 12
};

typedef struct {
    int x[31], sp, n, z, c, v;
    int d[32];
    int mem[PM_BELOW + PM_ABOVE];
    int low;
} PmArmState;

typedef enum {
    PM_S_NEXT = 0,
    PM_S_JUMP,
    PM_S_COND,
    PM_S_CALL,
    PM_S_RET,
    PM_S_BRK,
    PM_S_INDIR_JUMP,
    PM_S_ERROR
} PmStepKind;

typedef struct {
    PmStepKind kind;
    int cond;
    int reg;
    int64_t delta;
    char why[160];
} PmStep;

extern int pm_E;

bool pm_stack_offset(int t, int64_t *o);
int pm_arm_load(PmArmState *s, int64_t o, int bytes);
void pm_arm_store(PmArmState *s, int64_t o, int bytes, int t);
PmStep pm_arm_step(PmArmState *s, uint32_t word);

/* ---- Captured IR + emitted ARM64 function (emit_bridge.c / check.c) ---- */

enum {
    PM_MAXV = 4096,
    PM_MAXB = 512,
    PM_MAXI = 8192,
    PM_MAXE = 4,
    PM_MAXARG = 16
};

typedef struct {
    int elems;
    int bits[PM_MAXE];
    int home;
    int size;
    bool addr;
    bool opaque;
    int def_seen;
} PmValue;

typedef struct {
    int block;
    int count;
    int args[PM_MAXARG];
    int kind; /* 0 = -, 1 = case, 2 = default */
    unsigned long long number;
} PmSucc;

typedef struct {
    char op[48];
    char text[96];
    char func[256];
    int index;
    int nres;
    int res[PM_MAXARG];
    int nops;
    int ops[PM_MAXARG];
    int nsucc;
    PmSucc *succ;
} PmInst;

typedef struct {
    int id;
    int pc;
    int nparams;
    int params[PM_MAXARG];
    int first;
    int count;
} PmBlock;

typedef struct {
    char name[256];
    int nparams, nresults;
    PmValue params[PM_MAXARG];
    PmValue results[PM_MAXARG];
    PmValue v[PM_MAXV];
    int nv;
    PmBlock b[PM_MAXB];
    int nb;
    PmInst in[PM_MAXI];
    int ni;
    uint32_t *code;
    char (*to)[128];
    int ncode;
} PmFunc;

typedef struct {
    PmFunc **funcs;
    int count;
    int cap;
} PmSuite;

void pm_func_free(PmFunc *f);
void pm_suite_free(PmSuite *s);

/* Emit an IR file through real one/em_*.c and assert byte+relocation fidelity against em_function(). */
bool pm_emit_ir_file(const char *path, PmSuite *out, int *out_refused);
bool pm_emit_ir_text(const char *ir_text, PmSuite *out, int *out_refused);

/* Direct encoder invariants for one/em_a64.c, em_const.c, em_branch.c, em_frame.c. */
bool pm_check_direct_encoders(int *out_checks);

/* Wall 2 emitter invariants & planted-bug negative tests (wall2.c). */
bool pm_check_wall2_invariants(int *out_checks, int *out_planted_refused, int *out_planted_total);

/* ---- Symbolic + concrete verifier (check.c) ---- */

typedef struct {
    bool ok;
    bool structural_ok;
    int duties;
    int paths;
    char trouble[512];
    PmProofStats stats;
} PmCheckResult;

PmCheckResult pm_verify_func(const PmFunc *f, int rounds, bool verify_rules);
void pm_check_free(void);

/* End-to-end concrete IR vs ARM64 execution check (handles arbitrary loop/block differences). */
bool pm_diff_exec_func(const PmFunc *ir_f, const PmFunc *code_f, int rounds, bool small_inputs,
                       char *why, size_t why_cap);

/* Single-bit mutation testing on a verified function. */
typedef struct {
    int tried;
    int rejected_walk;
    int rejected_proof;
    int surviving_noop;
    int surviving_diff;
} PmMutateStats;

bool pm_mutate_func(const PmFunc *f, PmMutateStats *stats);

/* ---- Real ARM64 CPU hardware cross-check (cpu.c) ---- */

typedef struct {
    int total_words;
    int distinct_words;
    int ran;
    long runs;
    int diffs;
    int skipped;
    bool hardware_available;
} PmCpuStats;

struct EmModule;
bool pm_check_vectors(struct EmModule *em, int *checks);
bool pm_check_backend(int *checks);
/* 1 on success, 0 on failure, -1 on hosts without native execution. */
int pm_cpu_call(const uint32_t *code, size_t words, const uint64_t args[8]);
bool pm_cpu_verify_words(const uint32_t *words, int count, int rounds_per_word, PmCpuStats *stats);
bool pm_cpu_twin_check(const PmFunc *f, int word_idx, uint32_t new_word, int rounds, bool small_inputs,
                       char *why, size_t why_cap);

#endif /* PROOF_MACHINE_PM_H */
