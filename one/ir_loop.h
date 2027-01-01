/*
 * ir_loop.h: shared natural loop analysis, loop nesting tree, preheader
 * insertion, dedicated-exit formation, and LCSSA builder.
 *
 * Replaces ad-hoc loop finders duplicated across optimization passes.
 * Read-only analysis uses IrDomTree and reads the CFG directly from block
 * terminators. Structural transforms (preheader, dedicated exits, LCSSA)
 * preserve ir_verify_func invariants including IrValue.uses and IrSucc layout.
 */
#ifndef RAPIDC_ONE_IR_LOOP_H
#define RAPIDC_ONE_IR_LOOP_H

#include "ir_dom.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IrLoopEdge {
    IrBlock *from;
    IrBlock *to;
} IrLoopEdge;

typedef struct IrLoop IrLoop;

struct IrLoop {
    uint32_t id;                /* dense index in IrLoopInfo.loops */
    uint32_t depth;             /* 1 for outermost loop, +1 per nesting level */
    IrBlock *header;            /* unique dominating entry block */
    IrBlock *preheader;         /* unique outside br-only pred to header, or NULL */
    IrLoop *parent;             /* enclosing loop, or NULL if top-level */

    ONE_VEC(IrLoop *) children;
    ONE_VEC(IrBlock *) blocks;  /* body blocks, header first */
    ONE_VEC(IrBlock *) latches; /* unique blocks with edge to header */
    ONE_VEC(IrLoopEdge) backedges;
    ONE_VEC(IrBlock *) exiting_blocks; /* blocks inside loop with succ outside */
    ONE_VEC(IrBlock *) exit_blocks;    /* unique blocks outside loop with pred inside */
    ONE_VEC(IrLoopEdge) exit_edges;

    bool *in_loop;              /* indexed by IrBlock.id (< block_count) */
    uint32_t block_count;       /* capacity of in_loop */

    bool is_single_entry;       /* no non-header body block has an outside pred */
    bool has_dedicated_exits;   /* every exit block has all reachable preds in loop */
    bool is_rotated;            /* header is not exiting, and single latch is exiting */
};

typedef struct IrLoopInfo {
    const IrFunc *func;
    const IrDomTree *dom;
    Arena *arena;
    uint32_t block_count;
    bool has_irreducible_cycles;

    ONE_VEC(IrLoop *) loops;       /* in discovery/header order */
    ONE_VEC(IrLoop *) top_loops;   /* outermost loops (parent == NULL) */
    ONE_VEC(IrLoop *) postorder;   /* innermost-first order for bottom-up transforms */
    ONE_VEC(IrLoop *) preorder;    /* outermost-first order */

    IrLoop **loop_of_block;        /* innermost loop containing block id, or NULL */
} IrLoopInfo;

/* Build natural loop info and nesting tree for `f`.
 * Uses `dom` if non-NULL (must be a forward IrDomTree for `f`), else builds one. */
IrLoopInfo *ir_loop_build(const IrFunc *f, const IrDomTree *dom, Arena *arena);

/* Membership & query helpers: */
bool ir_loop_contains(const IrLoop *loop, const IrBlock *b);
bool ir_loop_contains_loop(const IrLoop *outer, const IrLoop *inner);
bool ir_loop_is_invariant_val(const IrLoop *loop, const IrValue *v);
IrLoop *ir_loop_of(const IrLoopInfo *info, const IrBlock *b);
uint32_t ir_loop_depth_of(const IrLoopInfo *info, const IrBlock *b);
IrBlock *ir_loop_single_latch(const IrLoop *loop);
IrBlock *ir_loop_single_exit(const IrLoop *loop);

/* Structural transforms (call ir_preds + rebuild IrDomTree/IrLoopInfo after batch edits): */

/* Return existing preheader or insert one between all outside predecessors and
 * loop->header. Returns NULL if any outside edge cannot be redirected safely
 * (e.g., terminator with implicit successor params or IR_UNOWNED header param). */
IrBlock *ir_loop_insert_preheader(IrFunc *f, IrLoop *loop, Arena *arena);

/* Ensure every exit block of `loop` has predecessors only from inside `loop`
 * by inserting trampoline blocks for inside-loop exiting edges where safe.
 * Returns the number of exit blocks split. */
uint32_t ir_loop_form_dedicated_exits(IrFunc *f, IrLoop *loop, Arena *arena);

/* Convert loop-defined trivial/scalar values (`!is_addr && own == IR_NONE`) that
 * are used outside `loop` into LCSSA form by inserting block parameters at exit
 * blocks (and IDF merge blocks for multi-exit reconvergent uses).
 * Returns true if any IR was modified. */
bool ir_loop_build_lcssa(IrFunc *f, IrDomTree *dom, IrLoop *loop, Arena *arena);

/* Run LCSSA across all loops in `info` in innermost-first order. */
bool ir_loop_build_lcssa_all(IrFunc *f, IrLoopInfo *info, Arena *arena);

/* Verify the LCSSA invariant for trivial/scalar values defined inside `loop`:
 * no such value defined in `loop` is directly used inside a reachable block outside `loop`. */
bool ir_loop_verify_lcssa(const IrFunc *f, const IrDomTree *dom, const IrLoop *loop);

/* Verify structural invariants of IrLoopInfo against the CFG and dom tree (for tests). */
bool ir_loop_verify(const IrLoopInfo *info);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_LOOP_H */
