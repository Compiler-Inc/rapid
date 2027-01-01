/*
 * ir_dom.h: shared dominator and post-dominator trees, dominance frontiers,
 * iterated dominance frontiers, RPO ordering, and LCA queries.
 *
 * Pure read-only analysis over the CFG encoded in block terminators: safe to
 * run even when IrBlock.preds is stale. Trees remain valid until blocks or
 * terminator edges of the function change.
 */
#ifndef RAPIDC_ONE_IR_DOM_H
#define RAPIDC_ONE_IR_DOM_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Exit-block selection policy for post-dominator trees. */
typedef enum IrPdomMode {
    IR_PDOM_ALL_EXITS    = 0, /* every 0-successor block: return, throw, unwind, unreachable */
    IR_PDOM_NORMAL_EXITS = 1, /* return, throw, unwind (excludes unreachable) */
    IR_PDOM_RETURN_EXITS = 2, /* return blocks only */
} IrPdomMode;

/* Dominance (or post-dominance) frontier list for a single block. */
typedef struct IrDomFrontier {
    IrBlock *const *blocks;
    uint32_t count;
} IrDomFrontier;

/* Dominator or post-dominator tree computed via Lengauer-Tarjan. */
typedef struct IrDomTree {
    const IrFunc *func;
    Arena *arena;
    bool is_post;
    uint32_t block_count;      /* capacity = func->block_count at build time */
    uint32_t reached_count;    /* number of real blocks contained in the tree */

    /* Arrays indexed by IrBlock.id (< block_count): */
    IrBlock **block_by_id;
    IrBlock **idom;            /* immediate (post-)dominator; NULL for root(s) & unreached */
    uint32_t *depth;           /* entry = 0; post-dom exit children = 1; 0 if unreached */
    uint32_t *tin;             /* preorder entry timestamp in the tree */
    uint32_t *tsize;           /* subtree size (0 => unreached in tree) */

    /* Tree children in CSR layout indexed by IrBlock.id: */
    uint32_t *child_off;
    uint32_t *child_cnt;
    IrBlock **children;

    /* (Post-)dominance frontiers in CSR layout indexed by IrBlock.id: */
    uint32_t *df_off;
    uint32_t *df_cnt;
    IrBlock **df_blocks;
    bool df_built;

    /* Reverse post-order of reachable blocks (forward: from entry; post: reverse CFG): */
    IrBlock **rpo;
    uint32_t *rpo_index;       /* UINT32_MAX if unreached */
    uint32_t rpo_count;

    /* Exit blocks feeding the virtual exit root (post-dom trees only): */
    uint32_t exit_count;
    IrBlock **exits;
} IrDomTree;

/* Build forward dominator tree using Lengauer-Tarjan, O((V + E) alpha(V)). */
IrDomTree *ir_dom_build(const IrFunc *f, Arena *arena);

/* Build post-dominator tree using Lengauer-Tarjan over the reversed CFG. */
IrDomTree *ir_pdom_build(const IrFunc *f, Arena *arena, IrPdomMode mode);

/* Compute (post-)dominance frontiers lazily; idempotent. */
void ir_dom_compute_frontiers(IrDomTree *dt);

/* Core O(1) queries (unreached blocks return false / NULL / 0): */
bool ir_dom_reached(const IrDomTree *dt, const IrBlock *b);
bool ir_dom_dominates(const IrDomTree *dt, const IrBlock *a, const IrBlock *b);
bool ir_dom_strictly_dominates(const IrDomTree *dt, const IrBlock *a, const IrBlock *b);
IrBlock *ir_dom_idom(const IrDomTree *dt, const IrBlock *b);
uint32_t ir_dom_depth(const IrDomTree *dt, const IrBlock *b);

/* Lowest common ancestor in the (post-)dominator tree; NULL if none / disjoint. */
IrBlock *ir_dom_lca(const IrDomTree *dt, IrBlock *a, IrBlock *b);
IrBlock *ir_dom_lca_many(const IrDomTree *dt, IrBlock *const *blocks, uint32_t count);

/* Instruction / value dominance (forward dom trees only). */
bool ir_dom_inst_dominates(const IrDomTree *dt, const IrInst *a, const IrInst *b);
bool ir_dom_val_dominates_inst(const IrDomTree *dt, const IrValue *v, const IrInst *inst);

/* Tree children and frontier accessors: */
IrBlock *const *ir_dom_children(const IrDomTree *dt, const IrBlock *b, uint32_t *count_out);
IrDomFrontier ir_dom_frontier(IrDomTree *dt, const IrBlock *b);

/* Cytron iterated (post-)dominance frontier for a set of blocks. */
IrBlock *const *ir_dom_iterated_frontier(IrDomTree *dt, IrBlock *const *defs, uint32_t def_count,
                                         Arena *arena, uint32_t *count_out);

/* Does CFG edge (from -> to) dominate block b? (Forward dom trees only.) */
bool ir_dom_edge_dominates(const IrDomTree *dt, const IrBlock *from, const IrBlock *to,
                           const IrBlock *b);

/* Cross-checks the tree against the iterative fixed-point definition (for tests). */
bool ir_dom_verify(IrDomTree *dt);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_DOM_H */
