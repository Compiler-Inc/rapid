/*
 * ir_dom.c: Lengauer-Tarjan dominator & post-dominator trees, dominance
 * frontiers, iterated dominance frontiers, LCA, and CFG verification.
 */
#include "ir_dom.h"

#include <string.h>

static uint32_t blk_succ_count(const IrBlock *b) {
    return (b && b->last) ? b->last->at.succ_count : 0u;
}

static IrBlock *blk_succ(const IrBlock *b, uint32_t i) {
    return b->last->at.succs[i].block;
}

static bool is_pdom_exit(const IrBlock *b, IrPdomMode mode) {
    if (!b || !b->last || b->last->at.succ_count != 0) return false;
    switch (mode) {
    case IR_PDOM_ALL_EXITS:
        return true;
    case IR_PDOM_NORMAL_EXITS:
        return b->last->op != IR_UNREACHABLE_OP;
    case IR_PDOM_RETURN_EXITS:
        return b->last->op == IR_RETURN_OP;
    }
    return false;
}

/* Dense graph representation for Lengauer-Tarjan (node 0 = root; real blocks
 * occupy indices 1..node_count-1 when using a virtual root, or 0..node_count-1
 * with entry at 0). Keeping a uniform CSR graph allows forward & post-dom to
 * share the exact same solver and frontier builder. */
typedef struct LtGraph {
    uint32_t n;            /* total vertices including optional virtual root */
    uint32_t vroot;        /* index of root vertex */
    bool has_vroot;        /* true for post-dom virtual exit */
    uint32_t *succ_off;
    uint32_t *succ_cnt;
    uint32_t *succs;
    uint32_t *pred_off;
    uint32_t *pred_cnt;
    uint32_t *preds;
    IrBlock **node_block;  /* NULL for virtual root */
} LtGraph;

static void graph_build_csr(LtGraph *g, Arena *arena, uint32_t edge_cap,
                            const uint32_t *src, const uint32_t *dst, uint32_t edge_count) {
    g->succ_cnt = ONE_NEW_N(arena, uint32_t, g->n);
    g->pred_cnt = ONE_NEW_N(arena, uint32_t, g->n);
    for (uint32_t e = 0; e < edge_count; e++) {
        g->succ_cnt[src[e]]++;
        g->pred_cnt[dst[e]]++;
    }
    g->succ_off = ONE_NEW_N(arena, uint32_t, g->n);
    g->pred_off = ONE_NEW_N(arena, uint32_t, g->n);
    uint32_t so = 0, po = 0;
    for (uint32_t u = 0; u < g->n; u++) {
        g->succ_off[u] = so;
        so += g->succ_cnt[u];
        g->pred_off[u] = po;
        po += g->pred_cnt[u];
    }
    g->succs = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    g->preds = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    uint32_t *sc = ONE_NEW_N(arena, uint32_t, g->n);
    uint32_t *pc = ONE_NEW_N(arena, uint32_t, g->n);
    for (uint32_t e = 0; e < edge_count; e++) {
        uint32_t u = src[e], v = dst[e];
        g->succs[g->succ_off[u] + sc[u]++] = v;
        g->preds[g->pred_off[v] + pc[v]++] = u;
    }
}

static bool build_forward_graph(const IrFunc *f, Arena *arena, LtGraph *g, uint32_t *id_to_node) {
    memset(g, 0, sizeof(*g));
    if (!f || !f->blocks.count) return false;
    uint32_t bcap = f->block_count;
    for (uint32_t i = 0; i < bcap; i++) id_to_node[i] = UINT32_MAX;
    uint32_t n = 0;
    g->node_block = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= bcap) continue;
        id_to_node[bb->id] = n;
        g->node_block[n++] = bb;
    }
    if (!n) return false;
    g->n = n;
    g->vroot = 0;
    g->has_vroot = false;

    uint32_t edge_cap = 0;
    for (uint32_t u = 0; u < n; u++) edge_cap += blk_succ_count(g->node_block[u]);
    uint32_t *src = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    uint32_t *dst = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    uint32_t ec = 0;
    for (uint32_t u = 0; u < n; u++) {
        const IrBlock *bb = g->node_block[u];
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            const IrBlock *to = blk_succ(bb, s);
            if (!to || to->id >= bcap || id_to_node[to->id] == UINT32_MAX) continue;
            src[ec] = u;
            dst[ec] = id_to_node[to->id];
            ec++;
        }
    }
    graph_build_csr(g, arena, edge_cap, src, dst, ec);
    return true;
}

static bool build_reverse_graph(const IrFunc *f, Arena *arena, IrPdomMode mode,
                                LtGraph *g, uint32_t *id_to_node,
                                IrBlock ***exits_out, uint32_t *exit_count_out) {
    memset(g, 0, sizeof(*g));
    *exits_out = NULL;
    *exit_count_out = 0;
    if (!f || !f->blocks.count) return false;
    uint32_t bcap = f->block_count;
    for (uint32_t i = 0; i < bcap; i++) id_to_node[i] = UINT32_MAX;

    g->node_block = ONE_NEW_N(arena, IrBlock *, f->blocks.count + 1u);
    uint32_t vroot = 0;
    g->node_block[vroot] = NULL;
    uint32_t n = 1;
    uint32_t exit_count = 0;
    IrBlock **exits = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= bcap) continue;
        id_to_node[bb->id] = n;
        g->node_block[n++] = bb;
        if (is_pdom_exit(bb, mode)) exits[exit_count++] = bb;
    }
    g->n = n;
    g->vroot = vroot;
    g->has_vroot = true;
    *exits_out = exits;
    *exit_count_out = exit_count;

    uint32_t edge_cap = exit_count;
    for (uint32_t u = 1; u < n; u++) edge_cap += blk_succ_count(g->node_block[u]);
    uint32_t *src = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    uint32_t *dst = ONE_NEW_N(arena, uint32_t, edge_cap ? edge_cap : 1u);
    uint32_t ec = 0;
    /* Virtual EXIT -> real exit block */
    for (uint32_t k = 0; k < exit_count; k++) {
        src[ec] = vroot;
        dst[ec] = id_to_node[exits[k]->id];
        ec++;
    }
    /* Reversed CFG edges: to -> from */
    for (uint32_t u = 1; u < n; u++) {
        const IrBlock *bb = g->node_block[u];
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            const IrBlock *to = blk_succ(bb, s);
            if (!to || to->id >= bcap || id_to_node[to->id] == UINT32_MAX) continue;
            src[ec] = id_to_node[to->id];
            dst[ec] = u;
            ec++;
        }
    }
    graph_build_csr(g, arena, edge_cap, src, dst, ec);
    return true;
}

typedef struct LtState {
    uint32_t *node_of;     /* DFS index (1..count) -> graph node */
    uint32_t *dfnum;       /* graph node -> DFS index (0 = unreached) */
    uint32_t *parent;
    uint32_t *semi;
    uint32_t *idom;
    uint32_t *ancestor;
    uint32_t *label;
    uint32_t *bucket;
    uint32_t *bucket_next;
    uint32_t *path;
    uint32_t *rpo_nodes;   /* DFS post-order reversed (0..count-1) */
    uint32_t count;
} LtState;

static void lt_dfs(const LtGraph *g, LtState *st, Arena *arena) {
    uint32_t cap = g->n + 1u;
    uint32_t *stack = ONE_NEW_N(arena, uint32_t, cap);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, cap);
    uint32_t depth = 0, rpo_pos = g->n;
    uint32_t *rpo_tmp = ONE_NEW_N(arena, uint32_t, g->n);

    st->node_of[++st->count] = g->vroot;
    st->dfnum[g->vroot] = st->count;
    stack[depth++] = st->count;
    next[st->count] = 0;

    while (depth) {
        uint32_t v = stack[depth - 1];
        uint32_t gn = st->node_of[v];
        if (next[v] == g->succ_cnt[gn]) {
            rpo_tmp[--rpo_pos] = gn;
            depth--;
            continue;
        }
        uint32_t to = g->succs[g->succ_off[gn] + next[v]++];
        if (st->dfnum[to]) continue;
        st->node_of[++st->count] = to;
        st->dfnum[to] = st->count;
        st->parent[st->count] = v;
        next[st->count] = 0;
        stack[depth++] = st->count;
    }

    st->rpo_nodes = rpo_tmp + rpo_pos;
}

static uint32_t lt_eval(LtState *st, uint32_t v) {
    if (!st->ancestor[v]) return st->label[v];
    uint32_t len = 0;
    for (uint32_t u = v; st->ancestor[st->ancestor[u]]; u = st->ancestor[u]) {
        st->path[len++] = u;
    }
    while (len--) {
        uint32_t u = st->path[len];
        uint32_t up = st->ancestor[u];
        if (st->semi[st->label[up]] < st->semi[st->label[u]]) {
            st->label[u] = st->label[up];
        }
        st->ancestor[u] = st->ancestor[up];
    }
    return st->label[v];
}

static void lt_solve(const LtGraph *g, LtState *st) {
    for (uint32_t v = 1; v <= st->count; v++) {
        st->semi[v] = v;
        st->label[v] = v;
    }
    for (uint32_t w = st->count; w > 1; w--) {
        uint32_t node = st->node_of[w];
        uint32_t poff = g->pred_off[node], pcnt = g->pred_cnt[node];
        for (uint32_t p = 0; p < pcnt; p++) {
            uint32_t v = st->dfnum[g->preds[poff + p]];
            if (!v) continue;
            uint32_t s = st->semi[lt_eval(st, v)];
            if (s < st->semi[w]) st->semi[w] = s;
        }
        st->bucket_next[w] = st->bucket[st->semi[w]];
        st->bucket[st->semi[w]] = w;
        uint32_t up = st->parent[w];
        st->ancestor[w] = up;
        for (uint32_t v = st->bucket[up]; v; v = st->bucket_next[v]) {
            uint32_t u = lt_eval(st, v);
            st->idom[v] = (st->semi[u] < st->semi[v]) ? u : up;
        }
        st->bucket[up] = 0;
    }
    for (uint32_t w = 2; w <= st->count; w++) {
        if (st->idom[w] != st->semi[w]) {
            st->idom[w] = st->idom[st->idom[w]];
        }
    }
}

static IrDomTree *dom_tree_from_graph(const IrFunc *f, Arena *arena, bool is_post,
                                      const LtGraph *g, IrBlock **exits, uint32_t exit_count) {
    uint32_t bcap = f->block_count;
    IrDomTree *dt = ONE_NEW(arena, IrDomTree);
    dt->func = f;
    dt->arena = arena;
    dt->is_post = is_post;
    dt->block_count = bcap;
    dt->exits = exits;
    dt->exit_count = exit_count;

    uint32_t arr_n = bcap ? bcap : 1u;
    dt->block_by_id = ONE_NEW_N(arena, IrBlock *, arr_n);
    dt->idom = ONE_NEW_N(arena, IrBlock *, arr_n);
    dt->depth = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->tin = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->tsize = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->child_off = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->child_cnt = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->df_off = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->df_cnt = ONE_NEW_N(arena, uint32_t, arr_n);
    dt->rpo_index = ONE_NEW_N(arena, uint32_t, arr_n);
    for (uint32_t i = 0; i < arr_n; i++) dt->rpo_index[i] = UINT32_MAX;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb && bb->id < bcap) dt->block_by_id[bb->id] = bb;
    }

    if (!g->n) return dt;

    uint32_t sn = g->n + 1u;
    LtState st = {0};
    st.node_of = ONE_NEW_N(arena, uint32_t, sn);
    st.dfnum = ONE_NEW_N(arena, uint32_t, g->n);
    st.parent = ONE_NEW_N(arena, uint32_t, sn);
    st.semi = ONE_NEW_N(arena, uint32_t, sn);
    st.idom = ONE_NEW_N(arena, uint32_t, sn);
    st.ancestor = ONE_NEW_N(arena, uint32_t, sn);
    st.label = ONE_NEW_N(arena, uint32_t, sn);
    st.bucket = ONE_NEW_N(arena, uint32_t, sn);
    st.bucket_next = ONE_NEW_N(arena, uint32_t, sn);
    st.path = ONE_NEW_N(arena, uint32_t, sn);

    lt_dfs(g, &st, arena);
    lt_solve(g, &st);

    /* Compute subtree sizes and preorder intervals over DFS indices 1..st.count. */
    uint32_t *size = ONE_NEW_N(arena, uint32_t, sn);
    uint32_t *first = ONE_NEW_N(arena, uint32_t, sn);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, sn);
    uint32_t *dep = ONE_NEW_N(arena, uint32_t, sn);

    for (uint32_t w = st.count; w >= 1; w--) {
        size[w]++;
        if (w > 1) size[st.idom[w]] += size[w];
    }
    first[1] = 0;
    next[1] = 1;
    dep[1] = 0;
    for (uint32_t w = 2; w <= st.count; w++) {
        uint32_t p = st.idom[w];
        first[w] = next[p];
        next[p] += size[w];
        next[w] = first[w] + 1;
        dep[w] = dep[p] + 1;
    }

    /* Populate IrDomTree arrays for real blocks. */
    uint32_t reached_real = 0;
    for (uint32_t w = 1; w <= st.count; w++) {
        IrBlock *bb = g->node_block[st.node_of[w]];
        if (!bb) continue; /* virtual root */
        reached_real++;
        dt->tin[bb->id] = first[w];
        dt->tsize[bb->id] = size[w];
        dt->depth[bb->id] = dep[w];
        if (w > 1) {
            IrBlock *pbb = g->node_block[st.node_of[st.idom[w]]];
            dt->idom[bb->id] = pbb; /* NULL if immediate post-dom is virtual EXIT */
        } else {
            dt->idom[bb->id] = NULL;
        }
    }
    dt->reached_count = reached_real;

    /* Populate children CSR arrays. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= bcap || !dt->tsize[bb->id]) continue;
        IrBlock *p = dt->idom[bb->id];
        if (p) dt->child_cnt[p->id]++;
    }
    uint32_t off = 0;
    for (uint32_t id = 0; id < bcap; id++) {
        dt->child_off[id] = off;
        off += dt->child_cnt[id];
    }
    dt->children = ONE_NEW_N(arena, IrBlock *, off ? off : 1u);
    uint32_t *cur = ONE_NEW_N(arena, uint32_t, arr_n);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (!bb || bb->id >= bcap || !dt->tsize[bb->id]) continue;
        IrBlock *p = dt->idom[bb->id];
        if (p) dt->children[dt->child_off[p->id] + cur[p->id]++] = bb;
    }

    /* Populate RPO of real blocks. */
    dt->rpo = ONE_NEW_N(arena, IrBlock *, reached_real ? reached_real : 1u);
    uint32_t rc = 0;
    for (uint32_t i = 0; i < st.count; i++) {
        IrBlock *bb = g->node_block[st.rpo_nodes[i]];
        if (!bb) continue;
        dt->rpo_index[bb->id] = rc;
        dt->rpo[rc++] = bb;
    }
    dt->rpo_count = rc;
    return dt;
}

IrDomTree *ir_dom_build(const IrFunc *f, Arena *arena) {
    if (!f || !f->blocks.count) {
        IrDomTree *empty = ONE_NEW(arena, IrDomTree);
        empty->func = f;
        empty->arena = arena;
        return empty;
    }
    uint32_t bcap = f->block_count;
    uint32_t *id_to_node = ONE_NEW_N(arena, uint32_t, bcap ? bcap : 1u);
    LtGraph g;
    build_forward_graph(f, arena, &g, id_to_node);
    return dom_tree_from_graph(f, arena, false, &g, NULL, 0);
}

IrDomTree *ir_pdom_build(const IrFunc *f, Arena *arena, IrPdomMode mode) {
    if (!f || !f->blocks.count) {
        IrDomTree *empty = ONE_NEW(arena, IrDomTree);
        empty->func = f;
        empty->arena = arena;
        empty->is_post = true;
        return empty;
    }
    uint32_t bcap = f->block_count;
    uint32_t *id_to_node = ONE_NEW_N(arena, uint32_t, bcap ? bcap : 1u);
    LtGraph g;
    IrBlock **exits = NULL;
    uint32_t exit_count = 0;
    build_reverse_graph(f, arena, mode, &g, id_to_node, &exits, &exit_count);
    return dom_tree_from_graph(f, arena, true, &g, exits, exit_count);
}

void ir_dom_compute_frontiers(IrDomTree *dt) {
    if (!dt || dt->df_built || !dt->func || !dt->block_count) return;
    dt->df_built = true;
    const IrFunc *f = dt->func;
    Arena *arena = dt->arena;
    uint32_t bcap = dt->block_count;

    /* For each reachable block y, walk each reachable CFG predecessor p (or
     * successor p for post-dominators) up the idom chain stopping before idom(y).
     * Deduplicate per y with a stamp array. */
    typedef struct DfPair { uint32_t from_id; IrBlock *y; } DfPair;
    ONE_VEC(DfPair) pairs = {0};
    uint32_t *stamp = ONE_NEW_N(arena, uint32_t, bcap);
    uint32_t now = 0;

    if (!dt->is_post) {
        /* Build reverse CFG edges (predecessors) from terminators. */
        uint32_t *pcnt = ONE_NEW_N(arena, uint32_t, bcap);
        for (uint32_t i = 0; i < dt->rpo_count; i++) {
            const IrBlock *bb = dt->rpo[i];
            uint32_t sc = blk_succ_count(bb);
            for (uint32_t s = 0; s < sc; s++) {
                const IrBlock *to = blk_succ(bb, s);
                if (to && to->id < bcap && dt->tsize[to->id]) pcnt[to->id]++;
            }
        }
        uint32_t *poff = ONE_NEW_N(arena, uint32_t, bcap);
        uint32_t total = 0;
        for (uint32_t id = 0; id < bcap; id++) { poff[id] = total; total += pcnt[id]; }
        IrBlock **preds = ONE_NEW_N(arena, IrBlock *, total ? total : 1u);
        uint32_t *pcur = ONE_NEW_N(arena, uint32_t, bcap);
        for (uint32_t i = 0; i < dt->rpo_count; i++) {
            IrBlock *bb = dt->rpo[i];
            uint32_t sc = blk_succ_count(bb);
            for (uint32_t s = 0; s < sc; s++) {
                const IrBlock *to = blk_succ(bb, s);
                if (to && to->id < bcap && dt->tsize[to->id]) {
                    preds[poff[to->id] + pcur[to->id]++] = bb;
                }
            }
        }
        for (uint32_t i = 0; i < dt->rpo_count; i++) {
            IrBlock *y = dt->rpo[i];
            if (pcnt[y->id] < 2) continue;
            IrBlock *stop = dt->idom[y->id];
            now++;
            for (uint32_t p = 0; p < pcnt[y->id]; p++) {
                IrBlock *runner = preds[poff[y->id] + p];
                while (runner && runner != stop) {
                    if (stamp[runner->id] == now) break;
                    stamp[runner->id] = now;
                    *ONE_PUSH(arena, &pairs) = (DfPair){runner->id, y};
                    runner = dt->idom[runner->id];
                }
            }
        }
    } else {
        /* Post-dominance frontier: for each block y, look at y's forward CFG
         * successors. If y has >= 2 distinct reachable successors (or a successor
         * in the reverse CFG), walk from each reachable successor up the pdom
         * tree stopping before pdom(y). (In the reverse CFG, forward succs of y
         * are reverse preds of y; y itself is the join point!) */
        for (uint32_t i = 0; i < f->blocks.count; i++) {
            IrBlock *y = f->blocks.items[i];
            if (!y || y->id >= bcap || !dt->tsize[y->id]) continue;
            uint32_t sc = blk_succ_count(y);
            if (sc < 2) continue;
            IrBlock *stop = dt->idom[y->id];
            now++;
            for (uint32_t s = 0; s < sc; s++) {
                IrBlock *runner = blk_succ(y, s);
                if (!runner || runner->id >= bcap || !dt->tsize[runner->id]) continue;
                while (runner && runner != stop) {
                    if (stamp[runner->id] == now) break;
                    stamp[runner->id] = now;
                    *ONE_PUSH(arena, &pairs) = (DfPair){runner->id, y};
                    runner = dt->idom[runner->id];
                }
            }
        }
    }

    for (uint32_t k = 0; k < pairs.count; k++) dt->df_cnt[pairs.items[k].from_id]++;
    uint32_t off = 0;
    for (uint32_t id = 0; id < bcap; id++) {
        dt->df_off[id] = off;
        off += dt->df_cnt[id];
    }
    dt->df_blocks = ONE_NEW_N(arena, IrBlock *, off ? off : 1u);
    uint32_t *cur = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t k = 0; k < pairs.count; k++) {
        uint32_t fid = pairs.items[k].from_id;
        dt->df_blocks[dt->df_off[fid] + cur[fid]++] = pairs.items[k].y;
    }
}

bool ir_dom_reached(const IrDomTree *dt, const IrBlock *b) {
    return dt && b && b->id < dt->block_count && dt->tsize && dt->tsize[b->id] != 0;
}

bool ir_dom_dominates(const IrDomTree *dt, const IrBlock *a, const IrBlock *b) {
    if (!ir_dom_reached(dt, a) || !ir_dom_reached(dt, b)) return false;
    return (uint32_t)(dt->tin[b->id] - dt->tin[a->id]) < dt->tsize[a->id];
}

bool ir_dom_strictly_dominates(const IrDomTree *dt, const IrBlock *a, const IrBlock *b) {
    return a != b && ir_dom_dominates(dt, a, b);
}

IrBlock *ir_dom_idom(const IrDomTree *dt, const IrBlock *b) {
    if (!ir_dom_reached(dt, b)) return NULL;
    return dt->idom[b->id];
}

uint32_t ir_dom_depth(const IrDomTree *dt, const IrBlock *b) {
    if (!ir_dom_reached(dt, b)) return 0u;
    return dt->depth[b->id];
}

IrBlock *ir_dom_lca(const IrDomTree *dt, IrBlock *a, IrBlock *b) {
    if (!ir_dom_reached(dt, a) || !ir_dom_reached(dt, b)) return NULL;
    if (a == b) return a;
    if (ir_dom_dominates(dt, a, b)) return a;
    if (ir_dom_dominates(dt, b, a)) return b;
    while (dt->depth[a->id] > dt->depth[b->id]) {
        a = dt->idom[a->id];
        if (!a) return NULL;
    }
    while (dt->depth[b->id] > dt->depth[a->id]) {
        b = dt->idom[b->id];
        if (!b) return NULL;
    }
    while (a && b && a != b) {
        a = dt->idom[a->id];
        b = dt->idom[b->id];
    }
    return (a == b) ? a : NULL;
}

IrBlock *ir_dom_lca_many(const IrDomTree *dt, IrBlock *const *blocks, uint32_t count) {
    if (!dt || !blocks || !count) return NULL;
    IrBlock *acc = blocks[0];
    for (uint32_t i = 1; i < count && acc; i++) {
        acc = ir_dom_lca(dt, acc, blocks[i]);
    }
    return acc;
}

bool ir_dom_inst_dominates(const IrDomTree *dt, const IrInst *a, const IrInst *b) {
    if (!dt || dt->is_post || !a || !b || !a->block || !b->block) return false;
    if (a->block != b->block) return ir_dom_dominates(dt, a->block, b->block);
    if (!ir_dom_reached(dt, a->block)) return false;
    for (const IrInst *it = a->next; it; it = it->next) {
        if (it == b) return true;
    }
    return false;
}

bool ir_dom_val_dominates_inst(const IrDomTree *dt, const IrValue *v, const IrInst *inst) {
    if (!dt || dt->is_post || !v || !inst || !inst->block) return false;
    if (v->def) return ir_dom_inst_dominates(dt, v->def, inst);
    return v->block && ir_dom_dominates(dt, v->block, inst->block);
}

IrBlock *const *ir_dom_children(const IrDomTree *dt, const IrBlock *b, uint32_t *count_out) {
    if (count_out) *count_out = 0;
    if (!ir_dom_reached(dt, b)) return NULL;
    if (count_out) *count_out = dt->child_cnt[b->id];
    return dt->children + dt->child_off[b->id];
}

IrDomFrontier ir_dom_frontier(IrDomTree *dt, const IrBlock *b) {
    if (!ir_dom_reached(dt, b)) return (IrDomFrontier){0};
    if (!dt->df_built) ir_dom_compute_frontiers(dt);
    return (IrDomFrontier){
        .blocks = dt->df_blocks + dt->df_off[b->id],
        .count = dt->df_cnt[b->id],
    };
}

IrBlock *const *ir_dom_iterated_frontier(IrDomTree *dt, IrBlock *const *defs, uint32_t def_count,
                                         Arena *arena, uint32_t *count_out) {
    if (count_out) *count_out = 0;
    if (!dt || !defs || !def_count || !dt->block_count) return NULL;
    if (!dt->df_built) ir_dom_compute_frontiers(dt);

    uint32_t bcap = dt->block_count;
    bool *has_already = ONE_NEW_N(arena, bool, bcap);
    bool *in_work = ONE_NEW_N(arena, bool, bcap);
    IrBlock **work = ONE_NEW_N(arena, IrBlock *, bcap);
    IrBlock **out = ONE_NEW_N(arena, IrBlock *, bcap);
    uint32_t whead = 0, wtail = 0, ocnt = 0;

    for (uint32_t i = 0; i < def_count; i++) {
        IrBlock *b = defs[i];
        if (!ir_dom_reached(dt, b) || in_work[b->id]) continue;
        in_work[b->id] = true;
        work[wtail++] = b;
    }

    while (whead < wtail) {
        IrBlock *x = work[whead++];
        uint32_t off = dt->df_off[x->id], cnt = dt->df_cnt[x->id];
        for (uint32_t k = 0; k < cnt; k++) {
            IrBlock *y = dt->df_blocks[off + k];
            if (!has_already[y->id]) {
                has_already[y->id] = true;
                out[ocnt++] = y;
            }
            if (!in_work[y->id]) {
                in_work[y->id] = true;
                work[wtail++] = y;
            }
        }
    }

    if (count_out) *count_out = ocnt;
    return ocnt ? out : NULL;
}

bool ir_dom_edge_dominates(const IrDomTree *dt, const IrBlock *from, const IrBlock *to,
                           const IrBlock *b) {
    if (!dt || dt->is_post || !from || !to || !b) return false;
    if (from == to) return false;
    if (!ir_dom_reached(dt, from) || !ir_dom_reached(dt, to) || !ir_dom_reached(dt, b)) return false;
    if (!ir_dom_dominates(dt, to, b)) return false;

    /* Confirm edge from -> to exists. */
    bool found_edge = false;
    uint32_t fsc = blk_succ_count(from);
    for (uint32_t s = 0; s < fsc; s++) {
        if (blk_succ(from, s) == to) { found_edge = true; break; }
    }
    if (!found_edge) return false;

    /* Every reachable predecessor p of `to` must be `from` itself or dominated by `to`
     * (a backedge entering `to` only after `to` has already been entered). */
    const IrFunc *f = dt->func;
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        const IrBlock *p = f->blocks.items[i];
        if (!ir_dom_reached(dt, p) || p == from) continue;
        uint32_t sc = blk_succ_count(p);
        for (uint32_t s = 0; s < sc; s++) {
            if (blk_succ(p, s) == to && !ir_dom_dominates(dt, to, p)) return false;
        }
    }
    return true;
}

bool ir_dom_verify(IrDomTree *dt) {
    if (!dt || !dt->func) return false;
    const IrFunc *f = dt->func;
    if (!f->blocks.count) return dt->reached_count == 0;
    uint32_t bcap = dt->block_count;
    if (bcap != f->block_count) return false;
    Arena *arena = dt->arena;

    /* Build dense graph of the reachable nodes in dt and solve by iterative bitset
     * intersection: Dom(v) = {v} U intersect_{p in pred(v)} Dom(p). */
    uint32_t nr = dt->reached_count;
    uint32_t gn = dt->is_post ? (nr + 1u) : nr;
    uint32_t words = (gn + 63u) / 64u;
    if (!words) return true;

    uint32_t *id_to_g = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t i = 0; i < bcap; i++) id_to_g[i] = UINT32_MAX;
    uint32_t root_g = 0;
    uint32_t next_g = dt->is_post ? 1u : 0u;
    if (!dt->is_post) {
        IrBlock *entry = f->blocks.items[0];
        if (!ir_dom_reached(dt, entry)) return false;
        id_to_g[entry->id] = next_g++;
    }
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *bb = f->blocks.items[i];
        if (!bb || !ir_dom_reached(dt, bb) || id_to_g[bb->id] != UINT32_MAX) continue;
        id_to_g[bb->id] = next_g++;
    }
    if (next_g != gn) return false;

    /* Build predecessor bitset/list for each vertex in the graph. */
    uint64_t *dom = ONE_NEW_N(arena, uint64_t, gn * words);
    uint64_t *tmp = ONE_NEW_N(arena, uint64_t, words);
    memset(dom, 0xFF, (size_t)gn * words * sizeof(uint64_t));
    /* Clear bits >= gn in tail word. */
    uint64_t tail_mask = (gn % 64u) ? ((UINT64_C(1) << (gn % 64u)) - 1u) : UINT64_MAX;
    for (uint32_t v = 0; v < gn; v++) dom[(size_t)v * words + words - 1] &= tail_mask;
    memset(dom + (size_t)root_g * words, 0, (size_t)words * sizeof(uint64_t));
    dom[(size_t)root_g * words + (root_g / 64u)] = UINT64_C(1) << (root_g % 64u);

    bool *is_exit = ONE_NEW_N(arena, bool, bcap);
    if (dt->is_post) {
        for (uint32_t k = 0; k < dt->exit_count; k++) {
            if (dt->exits[k] && dt->exits[k]->id < bcap) is_exit[dt->exits[k]->id] = true;
        }
    }

    /* Collect edges in the (forward or reversed) graph. */
    uint32_t *pcnt = ONE_NEW_N(arena, uint32_t, gn);
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *bb = f->blocks.items[i];
        if (!bb || id_to_g[bb->id] == UINT32_MAX) continue;
        uint32_t u = id_to_g[bb->id];
        if (dt->is_post && is_exit[bb->id]) {
            pcnt[u]++; /* virtual exit -> bb */
        }
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            IrBlock *to = blk_succ(bb, s);
            if (!to || id_to_g[to->id] == UINT32_MAX) continue;
            uint32_t v = id_to_g[to->id];
            if (!dt->is_post) pcnt[v]++;
            else pcnt[u]++;
        }
    }
    uint32_t *poff = ONE_NEW_N(arena, uint32_t, gn);
    uint32_t tot = 0;
    for (uint32_t v = 0; v < gn; v++) { poff[v] = tot; tot += pcnt[v]; }
    uint32_t *preds = ONE_NEW_N(arena, uint32_t, tot ? tot : 1u);
    uint32_t *pcur = ONE_NEW_N(arena, uint32_t, gn);
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *bb = f->blocks.items[i];
        if (!bb || id_to_g[bb->id] == UINT32_MAX) continue;
        uint32_t u = id_to_g[bb->id];
        if (dt->is_post && is_exit[bb->id]) {
            preds[poff[u] + pcur[u]++] = root_g;
        }
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            IrBlock *to = blk_succ(bb, s);
            if (!to || id_to_g[to->id] == UINT32_MAX) continue;
            uint32_t v = id_to_g[to->id];
            if (!dt->is_post) preds[poff[v] + pcur[v]++] = u;
            else preds[poff[u] + pcur[u]++] = v;
        }
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t v = 0; v < gn; v++) {
            if (v == root_g) continue;
            if (!pcnt[v]) continue;
            uint32_t p0 = preds[poff[v]];
            memcpy(tmp, dom + (size_t)p0 * words, (size_t)words * sizeof(uint64_t));
            for (uint32_t p = 1; p < pcnt[v]; p++) {
                const uint64_t *pv = dom + (size_t)preds[poff[v] + p] * words;
                for (uint32_t w = 0; w < words; w++) tmp[w] &= pv[w];
            }
            tmp[v / 64u] |= UINT64_C(1) << (v % 64u);
            uint64_t *dv = dom + (size_t)v * words;
            for (uint32_t w = 0; w < words; w++) {
                if (dv[w] != tmp[w]) { dv[w] = tmp[w]; changed = true; }
            }
        }
    }

    /* Compare every reachable pair (a, b). */
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *a = f->blocks.items[i];
        if (!a || id_to_g[a->id] == UINT32_MAX) continue;
        uint32_t ga = id_to_g[a->id];
        for (uint32_t j = 0; j < f->blocks.count; j++) {
            IrBlock *b = f->blocks.items[j];
            if (!b || id_to_g[b->id] == UINT32_MAX) continue;
            uint32_t gb = id_to_g[b->id];
            bool expected = ((dom[(size_t)gb * words + (ga / 64u)] >> (ga % 64u)) & 1u) != 0;
            bool actual = ir_dom_dominates(dt, a, b);
            if (expected != actual) return false;
        }
    }
    return true;
}
