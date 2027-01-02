/*
 * tv.h: pure-C23 Alive2-style IR Translation Validator for one/ir_opt.c.
 *
 * Compares IR_before and IR_after using two independent layers:
 *   1. tv_sym.c  - hash-consed symbolic expression DAG with algebraic simplifier,
 *                  path-sensitive symbolic execution, ordered effect trace comparison,
 *                  and corner+PRNG bit-vector counterexample checking.
 *   2. tv_exec.c - concrete multi-seed differential IR evaluator with full structured
 *                  memory, reference counting, last-release ordering, trap/throw tracking,
 *                  and leak / double-free / use-after-free detection.
 */
#ifndef PROOF_IR_OPT_TV_H
#define PROOF_IR_OPT_TV_H

#include "../P08/world.h"
#include "ir_opt.h"

#include <stdint.h>
#include <stdbool.h>

/* ---- Effect trace events ---- */

typedef enum TvEvKind {
    TV_EV_CALL = 1,       /* observable apply / try_apply call + exact args */
    TV_EV_WRITE,          /* store / copy_addr write to (alloc_id, field_path) */
    TV_EV_TRAP,           /* cond_fail, int_trap, div/rem-by-zero, overflow */
    TV_EV_TRAP_CHECK,     /* symbolic division/rem potential trap guard (sdiv/udiv/srem/urem) */
    TV_EV_FREE,           /* refcount reached 0: exact last-release ordering */
    TV_EV_THROW,          /* throw terminator + error value/id */
    TV_EV_RETURN,         /* return terminator + exact return values */
    TV_EV_UNREACHABLE,    /* reached unreachable terminator */
    TV_EV_LEAK,           /* live owned object / unfreed alloc remaining at exit */
    TV_EV_DOUBLE_FREE,    /* destroying an already-freed / zero-refcount object */
    TV_EV_USE_AFTER_FREE, /* reading / borrowing / using a freed object or dead memory */
    TV_EV_READ_UNINIT,    /* reading uninitialized memory slot */
    TV_EV_TIMEOUT         /* bounded step limit reached (prefix compared) */
} TvEvKind;

/* Maximum inline args / values stored per event */
enum { TV_MAX_ARGS = 8, TV_MAX_PATH = 8, TV_MAX_WHY = 240 };

typedef struct TvAddrKey {
    uint32_t kind;                  /* 0=stack, 1=box, 2=obj, 3=param, 4=global */
    uint32_t base_id;               /* sequential alloc/object/param id */
    uint32_t path_len;
    uint32_t path[TV_MAX_PATH];     /* field/tuple indices */
} TvAddrKey;

/* ---- Result structure shared by symbolic and concrete validators ---- */

typedef struct TvResult {
    bool ok;
    char why[TV_MAX_WHY];
    uint32_t paths_checked;
    uint32_t events_checked;
    uint32_t sym_proofs;
    uint32_t bv_checks;
    uint32_t insts_removed;
    uint32_t insts_before;
    uint32_t insts_after;
    bool hit_timeout;
} TvResult;

/* ---- Validation flags ---- */

typedef enum TvFlags {
    TV_F_NONE                 = 0,
    TV_F_IGNORE_LOCAL_WRITES  = 1u << 0, /* ignore TV_EV_WRITE on provably non-escaping alloc_stack slots */
    TV_F_MODEL_STDLIB_INTRINS = 1u << 1, /* model known concrete Swift.Int/UInt/Bool stdlib intrinsic applies */
    TV_F_ALIAS_FIRST_TWO_ADDRS = 1u << 2, /* alias first two address params of matching type to test alias soundness */
    TV_F_TUPLE_BUFFER         = 1u << 3, /* model index_addr within a homogeneous tuple */
    TV_F_OPT_DEFAULT          = TV_F_IGNORE_LOCAL_WRITES | TV_F_MODEL_STDLIB_INTRINS,
} TvFlags;

/* ---- Shared utilities ---- */

uint64_t tv_rng_next(uint64_t *state);
uint32_t tv_count_insts(const IrFunc *f);
const char *tv_ev_name(TvEvKind k);

/* World extensions local to proof_ir_opt (do not modify P08/world.c). */
void tv_set_opt_level(World *w, OneLevel level);
const Ty *tv_swift_value_struct(World *w, const char *name, const Ty *field_ty, const Dcl **field_out);
const Dcl *tv_option_method(World *w, const char *name);
void tv_set_storage(const Dcl *field, DclStorage storage);
const Dcl *tv_dictionary(World *w, const Dcl **lookup, const Dcl **read);
const Ty *tv_ref_record(World *w, const char *name, const Ty *type, const Dcl **member);
const Ty *tv_trivial_pair_struct(World *w, const char *name, const Ty *field_ty,
                                 const Dcl **f0_out, const Dcl **f1_out);
const Ty *tv_buffer_type(World *w, const Ty *elem, const Ty *count);
const Ty *tv_slice_type(World *w, const Ty *base, const Ty *index);
const Ty *tv_trivial_opt_enum(World *w, const char *name, const Ty *payload_ty,
                              const Dcl **some_out, const Dcl **none_out);
const Dcl *tv_swift_method(World *w, const char *name);
const Dcl *tv_swift_proto_method(World *w, const char *proto_name, const char *method_name);
const Ty *tv_swift_range_type(World *w, const char *name, const Ty *bound_ty,
                              const Dcl **lo_out, const Dcl **hi_out);
const Ty *tv_swift_indexing_iter_type(World *w, const Ty *coll_ty);
const Ty *tv_swift_opt_int_type(World *w, const Ty *elem_ty,
                                const Dcl **some_out, const Dcl **none_out);
const Ty *tv_struct_4f64(World *w, const char *name, const Ty *f64_ty, const Dcl *fields_out[4]);

/* Returns true if two functions produce equivalent symbolic traces across bounded paths. */
TvResult tv_check_sym_with(World *w, const IrFunc *before, const IrFunc *after,
                           uint32_t max_paths, uint32_t max_unroll, uint32_t flags);
TvResult tv_check_sym(World *w, const IrFunc *before, const IrFunc *after,
                      uint32_t max_paths, uint32_t max_unroll);

/* Returns true if two functions produce identical concrete traces across multiple seeds. */
TvResult tv_check_exec_with(World *w, const IrFunc *before, const IrFunc *after,
                            uint32_t seeds, uint64_t base_seed, uint32_t flags);
TvResult tv_check_exec(World *w, const IrFunc *before, const IrFunc *after,
                       uint32_t seeds, uint64_t base_seed);

/* Runs both symbolic AND concrete translation validation and combines their verdicts. */
TvResult tv_validate_with(World *w, const IrFunc *before, const IrFunc *after,
                          uint32_t sym_paths, uint32_t exec_seeds, uint64_t base_seed,
                          uint32_t flags);
TvResult tv_validate(World *w, const IrFunc *before, const IrFunc *after,
                     uint32_t sym_paths, uint32_t exec_seeds, uint64_t base_seed);

/* ---- Test suites (cases.c) ---- */

typedef struct TvSuiteStats {
    uint32_t total;
    uint32_t passed;
    uint32_t failed;
    uint32_t transformed;     /* cases where ir_opt_func actually modified the IR */
    uint32_t insts_before;
    uint32_t insts_after;
    uint32_t sym_proofs;
    uint32_t bv_checks;
    uint32_t exec_runs;
    uint32_t idempotent_ok;
} TvSuiteStats;

bool tv_run_handcrafted(TvSuiteStats *stats);
bool tv_run_opt_handcrafted(OneLevel level, TvSuiteStats *stats);
bool tv_run_planted_bugs(uint32_t *rejected_out, uint32_t *total_out);
bool tv_run_opt_planted_bugs(uint32_t *rejected_out, uint32_t *total_out);
bool tv_run_random_suite(uint32_t count, uint64_t seed, TvSuiteStats *stats);
bool tv_run_random_suite_opt(uint32_t count, uint64_t seed, OneLevel level, TvSuiteStats *stats);
bool tv_run_p08_random_suite(uint32_t count, uint64_t seed, TvSuiteStats *stats);
bool tv_run_p08_random_suite_opt(uint32_t count, uint64_t seed, OneLevel level, TvSuiteStats *stats);

typedef struct TvAliasRaStats {
    uint32_t alias_passed;
    uint32_t alias_total;
    uint32_t alias_planted_rejected;
    uint32_t alias_planted_total;
    uint32_t ra_passed;
    uint32_t ra_total;
    uint32_t ra_with_homes;
    uint32_t ra_planted_rejected;
    uint32_t ra_planted_total;
} TvAliasRaStats;

bool tv_run_alias_and_ra_suite(TvAliasRaStats *stats);

typedef struct TvArrayOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvArrayOptStats;

const Ty *tv_swift_array_type(World *w, const Ty *elem_ty,
                              const Dcl **f_buf_out, const Dcl **f_stor_out, const Dcl **f_raw_out);

bool tv_run_array_opt_suite(TvArrayOptStats *stats);
bool tv_run_loop_fp_opt_suite(TvArrayOptStats *stats);
bool tv_run_utf8_opt_suite(TvArrayOptStats *stats);

typedef struct TvArcOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvArcOptStats;

bool tv_run_arc_opt_suite(TvArcOptStats *stats);

typedef struct TvSpecOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvSpecOptStats;

bool tv_run_spec_opt_suite(TvSpecOptStats *stats);
bool tv_run_analyses_suite(uint32_t *passed_out, uint32_t *total_out);
bool tv_check_payloads(void);
bool tv_check_joins(void);
bool tv_check_cursors(void);
bool tv_check_fills(void);
bool tv_check_windows(void);
bool tv_check_byte_bounds(void);
bool tv_run_mem_opt_suite(TvArrayOptStats *stats);
bool tv_run_loop_opt_suite(TvArrayOptStats *stats);

typedef struct TvScalarOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvScalarOptStats;

bool tv_run_scalar_opt_suite(TvScalarOptStats *stats);

typedef struct TvCfgOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvCfgOptStats;

bool tv_run_cfg_opt_suite(TvCfgOptStats *stats);

typedef struct TvIpoOptStats {
    uint32_t hand_passed;
    uint32_t hand_total;
    uint32_t planted_rejected;
    uint32_t planted_total;
} TvIpoOptStats;

bool tv_run_ipo_opt_suite(TvIpoOptStats *stats);

#endif /* PROOF_IR_OPT_TV_H */
