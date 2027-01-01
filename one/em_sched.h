/*
 * em_sched.h: post-emission ARM64 peephole, if-conversion, hot/cold block
 * placement, and latency-aware basic-block scheduling interface.
 */
#ifndef RAPIDC_ONE_EM_SCHED_H
#define RAPIDC_ONE_EM_SCHED_H

#include "em_internal.h"

enum {
    EM_JUMP_B = 0,
    EM_JUMP_BCOND = 1,
    EM_JUMP_CB = 2,
    EM_JUMP_TB = 3
};

typedef struct EmLabelTarget {
    uint32_t pc;
    bool placed;
} EmLabelTarget;

typedef struct EmJumpEntry {
    uint32_t at;
    uint32_t label;
    uint8_t kind;
} EmJumpEntry;

/*
 * Optimize a completed synchronous function body emitted in text starting at
 * the earliest placed label PC, before final branch displacement patching.
 *
 * Passes (in order):
 *   1. Peephole & branch fusion:
 *      - and #1 / #(1<<k) + cbz/cbnz -> tbz/tbnz #k
 *      - cmp r, #0 + b.eq/b.ne -> cbz/cbnz r (when NZCV is dead)
 *      - general non-adjacent cmp + cset r, cond + ... + tbz/tbnz/cbz/cbnz -> b.cc
 *        (and delete dead cset when overwritten before use on both paths)
 *      - short-circuit cmp + cset + cmp + cset + and/orr + branch -> cmp + ccmp + b.cc
 *      - fold tbz/tbnz skip + b target -> b.cc when target fits 19-bit range
 *   2. General if-conversion:
 *      - pure 2-arm diamonds & 1-arm triangles -> csel / csinc / csinv / csneg
 *   3. Hot/cold block placement & 16B loop-header alignment:
 *      - keeps entry block first, keeps hot loops contiguous, pushes cold/trap
 *        blocks out of line to function end, updates all jumps & relocations
 *   4. Post-RA latency-aware list scheduling within basic blocks:
 *      - respects RAW/WAR/WAW, NZCV, memory aliasing, and hard barriers
 */
bool em_sched_optimize(EmFn *e,
                       EmLabelTarget *targets, uint32_t target_count,
                       EmJumpEntry *jumps, uint32_t *jump_count);

#endif /* RAPIDC_ONE_EM_SCHED_H */
