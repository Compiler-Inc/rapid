/*
 * ir_loop.c: natural loop detection, nesting tree construction, preheader
 * insertion, dedicated-exit formation, and LCSSA builder.
 */
#include "ir_loop.h"

#include <string.h>

static uint32_t blk_succ_count(const IrBlock *b) {
    return (b && b->last) ? b->last->at.succ_count : 0u;
}

static IrBlock *blk_succ(const IrBlock *b, uint32_t i) {
    return b->last->at.succs[i].block;
}

/* Terminators whose successor edges carry only explicit forwarded arguments
 * matching the target block's parameters (no implicit terminator params). */
static bool is_safe_edge_term(IrOp op) {
    return op == IR_BR_OP || op == IR_COND_BR_OP ||
           op == IR_SWITCH_VALUE_OP || op == IR_SWITCH_ENUM_ADDR_OP;
}

static bool params_safe_to_forward(const IrBlock *bb) {
    for (uint32_t k = 0; k < bb->params.count; k++) {
        if (bb->params.items[k]->own == IR_UNOWNED) return false;
    }
    return true;
}

/* Build CSR predecessor lists over reachable blocks directly from terminators. */
typedef struct CfgPreds {
    uint32_t bcap;
    uint32_t *off;
    uint32_t *cnt;
    IrBlock **items;
} CfgPreds;

static CfgPreds build_cfg_preds(const IrFunc *f, const IrDomTree *dom, Arena *arena) {
    CfgPreds cp = {.bcap = f->block_count};
    uint32_t n = cp.bcap ? cp.bcap : 1u;
    cp.cnt = ONE_NEW_N(arena, uint32_t, n);
    cp.off = ONE_NEW_N(arena, uint32_t, n);
    for (uint32_t i = 0; i < dom->rpo_count; i++) {
        const IrBlock *bb = dom->rpo[i];
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            const IrBlock *to = blk_succ(bb, s);
            if (ir_dom_reached(dom, to)) cp.cnt[to->id]++;
        }
    }
    uint32_t total = 0;
    for (uint32_t id = 0; id < cp.bcap; id++) {
        cp.off[id] = total;
        total += cp.cnt[id];
    }
    cp.items = ONE_NEW_N(arena, IrBlock *, total ? total : 1u);
    uint32_t *cur = ONE_NEW_N(arena, uint32_t, n);
    for (uint32_t i = 0; i < dom->rpo_count; i++) {
        IrBlock *bb = dom->rpo[i];
        uint32_t sc = blk_succ_count(bb);
        for (uint32_t s = 0; s < sc; s++) {
            const IrBlock *to = blk_succ(bb, s);
            if (ir_dom_reached(dom, to)) cp.items[cp.off[to->id] + cur[to->id]++] = bb;
        }
    }
    return cp;
}

static bool detect_irreducible(const IrDomTree *dom) {
    /* Tarjan SCC check: if an SCC with >= 2 vertices has >= 2 distinct entry
     * targets from outside the SCC, the CFG is irreducible. */
    uint32_t n = dom->rpo_count;
    if (n < 2) return false;
    Arena *arena = dom->arena;
    uint32_t bcap = dom->block_count;
    uint32_t *idx = ONE_NEW_N(arena, uint32_t, bcap);
    uint32_t *low = ONE_NEW_N(arena, uint32_t, bcap);
    bool *on_stack = ONE_NEW_N(arena, bool, bcap);
    uint32_t *scc_id = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t i = 0; i < bcap; i++) scc_id[i] = UINT32_MAX;

    IrBlock **tstack = ONE_NEW_N(arena, IrBlock *, n);
    IrBlock **dstack = ONE_NEW_N(arena, IrBlock *, n);
    uint32_t *dnext = ONE_NEW_N(arena, uint32_t, n);
    uint32_t ttop = 0, dtop = 0, timer = 1, scc_cnt = 0;

    IrBlock *entry = dom->rpo[0];
    idx[entry->id] = low[entry->id] = timer++;
    tstack[ttop++] = entry;
    on_stack[entry->id] = true;
    dstack[dtop] = entry;
    dnext[dtop] = 0;
    dtop++;

    while (dtop) {
        IrBlock *u = dstack[dtop - 1];
        uint32_t sc = blk_succ_count(u);
        if (dnext[dtop - 1] < sc) {
            IrBlock *v = blk_succ(u, dnext[dtop - 1]++);
            if (!ir_dom_reached(dom, v)) continue;
            if (!idx[v->id]) {
                idx[v->id] = low[v->id] = timer++;
                tstack[ttop++] = v;
                on_stack[v->id] = true;
                dstack[dtop] = v;
                dnext[dtop] = 0;
                dtop++;
            } else if (on_stack[v->id] && idx[v->id] < low[u->id]) {
                low[u->id] = idx[v->id];
            }
            continue;
        }
        dtop--;
        if (dtop) {
            IrBlock *p = dstack[dtop - 1];
            if (low[u->id] < low[p->id]) low[p->id] = low[u->id];
        }
        if (low[u->id] == idx[u->id]) {
            uint32_t sid = scc_cnt++;
            while (ttop) {
                IrBlock *w = tstack[--ttop];
                on_stack[w->id] = false;
                scc_id[w->id] = sid;
                if (w == u) break;
            }
        }
    }

    /* Record first entry block seen for each SCC; a second distinct entry means irreducible. */
    IrBlock **scc_entry = ONE_NEW_N(arena, IrBlock *, scc_cnt ? scc_cnt : 1u);
    uint32_t *scc_size = ONE_NEW_N(arena, uint32_t, scc_cnt ? scc_cnt : 1u);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sid = scc_id[dom->rpo[i]->id];
        if (sid < scc_cnt) scc_size[sid]++;
    }
    for (uint32_t i = 0; i < n; i++) {
        const IrBlock *u = dom->rpo[i];
        uint32_t su = scc_id[u->id];
        uint32_t sc = blk_succ_count(u);
        for (uint32_t s = 0; s < sc; s++) {
            IrBlock *v = blk_succ(u, s);
            if (!ir_dom_reached(dom, v)) continue;
            uint32_t sv = scc_id[v->id];
            if (sv == su || scc_size[sv] < 2) continue;
            if (!scc_entry[sv]) {
                scc_entry[sv] = v;
            } else if (scc_entry[sv] != v) {
                return true;
            }
        }
    }
    return false;
}

static IrBlock *find_existing_preheader(const IrLoop *loop, const CfgPreds *cp) {
    IrBlock *hdr = loop->header;
    uint32_t poff = cp->off[hdr->id], pcnt = cp->cnt[hdr->id];
    IrBlock *cand = NULL;
    for (uint32_t p = 0; p < pcnt; p++) {
        IrBlock *pb = cp->items[poff + p];
        if (ir_loop_contains(loop, pb)) continue;
        if (cand && cand != pb) return NULL;
        cand = pb;
    }
    if (!cand || !cand->last) return NULL;
    if (cand->last->op != IR_BR_OP || cand->last->at.succ_count != 1) return NULL;
    if (cand->last->at.succs[0].block != hdr) return NULL;
    return cand;
}

static void populate_loop_exits_and_flags(IrLoop *nl, const CfgPreds *cp,
                                          const IrDomTree *dom, Arena *arena) {
    uint32_t bcap = nl->block_count;
    bool *seen_exit = ONE_NEW_N(arena, bool, bcap ? bcap : 1u);
    nl->is_single_entry = true;
    nl->has_dedicated_exits = true;

    for (uint32_t i = 0; i < nl->blocks.count; i++) {
        IrBlock *bb = nl->blocks.items[i];
        /* Single-entry check: no non-header body block has an outside reachable pred. */
        if (bb != nl->header) {
            uint32_t poff = cp->off[bb->id], pcnt = cp->cnt[bb->id];
            for (uint32_t p = 0; p < pcnt; p++) {
                if (!ir_loop_contains(nl, cp->items[poff + p])) {
                    nl->is_single_entry = false;
                    break;
                }
            }
        }
        /* Exiting blocks, exit blocks, exit edges. */
        uint32_t sc = blk_succ_count(bb);
        bool is_exiting = false;
        for (uint32_t s = 0; s < sc; s++) {
            IrBlock *to = blk_succ(bb, s);
            if (!ir_dom_reached(dom, to) || ir_loop_contains(nl, to)) continue;
            is_exiting = true;
            *ONE_PUSH(arena, &nl->exit_edges) = (IrLoopEdge){.from = bb, .to = to};
            if (!seen_exit[to->id]) {
                seen_exit[to->id] = true;
                *ONE_PUSH(arena, &nl->exit_blocks) = to;
            }
        }
        if (is_exiting) *ONE_PUSH(arena, &nl->exiting_blocks) = bb;
    }

    for (uint32_t i = 0; i < nl->exit_blocks.count; i++) {
        const IrBlock *eb = nl->exit_blocks.items[i];
        uint32_t poff = cp->off[eb->id], pcnt = cp->cnt[eb->id];
        for (uint32_t p = 0; p < pcnt; p++) {
            if (!ir_loop_contains(nl, cp->items[poff + p])) {
                nl->has_dedicated_exits = false;
                break;
            }
        }
        if (!nl->has_dedicated_exits) break;
    }

    nl->preheader = find_existing_preheader(nl, cp);

    bool hdr_exiting = false;
    for (uint32_t i = 0; i < nl->exiting_blocks.count; i++) {
        if (nl->exiting_blocks.items[i] == nl->header) { hdr_exiting = true; break; }
    }
    bool latch_exiting = false;
    if (nl->latches.count == 1) {
        IrBlock *lat = nl->latches.items[0];
        for (uint32_t i = 0; i < nl->exiting_blocks.count; i++) {
            if (nl->exiting_blocks.items[i] == lat) { latch_exiting = true; break; }
        }
    }
    nl->is_rotated = !hdr_exiting && latch_exiting;
}

static void collect_postorder(IrLoop *l, Arena *arena, IrLoopInfo *info) {
    for (uint32_t i = 0; i < l->children.count; i++) {
        collect_postorder(l->children.items[i], arena, info);
    }
    *ONE_PUSH(arena, &info->postorder) = l;
}

static void collect_preorder(IrLoop *l, Arena *arena, IrLoopInfo *info) {
    *ONE_PUSH(arena, &info->preorder) = l;
    for (uint32_t i = 0; i < l->children.count; i++) {
        collect_preorder(l->children.items[i], arena, info);
    }
}

IrLoopInfo *ir_loop_build(const IrFunc *f, const IrDomTree *dom_in, Arena *arena) {
    IrLoopInfo *info = ONE_NEW(arena, IrLoopInfo);
    info->func = f;
    info->arena = arena;
    if (!f || !f->blocks.count) return info;

    const IrDomTree *dom = (dom_in && !dom_in->is_post && dom_in->func == f)
                               ? dom_in
                               : ir_dom_build(f, arena);
    info->dom = dom;
    uint32_t bcap = f->block_count;
    info->block_count = bcap;
    info->loop_of_block = ONE_NEW_N(arena, IrLoop *, bcap ? bcap : 1u);

    CfgPreds cp = build_cfg_preds(f, dom, arena);
    info->has_irreducible_cycles = detect_irreducible(dom);

    /* Discover natural loops via backedges (tail -> hdr where hdr dominates tail). */
    IrLoop **by_hdr = ONE_NEW_N(arena, IrLoop *, bcap ? bcap : 1u);
    for (uint32_t i = 0; i < dom->rpo_count; i++) {
        IrBlock *tail = dom->rpo[i];
        uint32_t sc = blk_succ_count(tail);
        for (uint32_t s = 0; s < sc; s++) {
            IrBlock *hdr = blk_succ(tail, s);
            if (!ir_dom_reached(dom, hdr) || !ir_dom_dominates(dom, hdr, tail)) continue;

            IrLoop *nl = by_hdr[hdr->id];
            if (!nl) {
                nl = ONE_NEW(arena, IrLoop);
                nl->id = info->loops.count;
                nl->header = hdr;
                nl->block_count = bcap;
                nl->in_loop = ONE_NEW_N(arena, bool, bcap ? bcap : 1u);
                nl->in_loop[hdr->id] = true;
                *ONE_PUSH(arena, &nl->blocks) = hdr;
                by_hdr[hdr->id] = nl;
                *ONE_PUSH(arena, &info->loops) = nl;
            }
            *ONE_PUSH(arena, &nl->backedges) = (IrLoopEdge){.from = tail, .to = hdr};
            bool seen_latch = false;
            for (uint32_t k = 0; k < nl->latches.count; k++) {
                if (nl->latches.items[k] == tail) { seen_latch = true; break; }
            }
            if (!seen_latch) *ONE_PUSH(arena, &nl->latches) = tail;

            /* Reverse-walk predecessors from tail up to hdr to populate body. */
            if (!nl->in_loop[tail->id]) {
                uint32_t qstart = nl->blocks.count;
                nl->in_loop[tail->id] = true;
                *ONE_PUSH(arena, &nl->blocks) = tail;
                for (uint32_t q = qstart; q < nl->blocks.count; q++) {
                    IrBlock *cur = nl->blocks.items[q];
                    if (cur == hdr) continue;
                    uint32_t poff = cp.off[cur->id], pcnt = cp.cnt[cur->id];
                    for (uint32_t p = 0; p < pcnt; p++) {
                        IrBlock *pb = cp.items[poff + p];
                        if (!nl->in_loop[pb->id] && ir_dom_dominates(dom, hdr, pb)) {
                            nl->in_loop[pb->id] = true;
                            *ONE_PUSH(arena, &nl->blocks) = pb;
                        }
                    }
                }
            }
        }
    }

    /* Build nesting tree: parent of L is the smallest enclosing loop whose
     * header strictly dominates L->header and contains L->header. */
    for (uint32_t i = 0; i < info->loops.count; i++) {
        IrLoop *l = info->loops.items[i];
        IrLoop *best = NULL;
        for (uint32_t j = 0; j < info->loops.count; j++) {
            if (i == j) continue;
            IrLoop *cand = info->loops.items[j];
            if (!cand->in_loop[l->header->id]) continue;
            if (!ir_dom_strictly_dominates(dom, cand->header, l->header)) continue;
            if (!best || cand->blocks.count < best->blocks.count) best = cand;
        }
        l->parent = best;
        if (best) *ONE_PUSH(arena, &best->children) = l;
        else *ONE_PUSH(arena, &info->top_loops) = l;
    }

    /* Assign depths, loop_of_block (innermost), exits, and preheader info. */
    for (uint32_t i = 0; i < info->loops.count; i++) {
        IrLoop *l = info->loops.items[i];
        uint32_t d = 1;
        for (IrLoop *p = l->parent; p; p = p->parent) d++;
        l->depth = d;
        populate_loop_exits_and_flags(l, &cp, dom, arena);
    }

    /* Preorder & postorder traversal of nesting forest; assign innermost loop per block. */
    for (uint32_t i = 0; i < info->top_loops.count; i++) {
        collect_preorder(info->top_loops.items[i], arena, info);
        collect_postorder(info->top_loops.items[i], arena, info);
    }
    for (uint32_t i = 0; i < info->preorder.count; i++) {
        IrLoop *l = info->preorder.items[i];
        for (uint32_t b = 0; b < l->blocks.count; b++) {
            info->loop_of_block[l->blocks.items[b]->id] = l;
        }
    }
    return info;
}

bool ir_loop_contains(const IrLoop *loop, const IrBlock *b) {
    return loop && b && b->id < loop->block_count && loop->in_loop && loop->in_loop[b->id];
}

bool ir_loop_contains_loop(const IrLoop *outer, const IrLoop *inner) {
    for (const IrLoop *cur = inner; cur; cur = cur->parent) {
        if (cur == outer) return true;
    }
    return false;
}

bool ir_loop_is_invariant_val(const IrLoop *loop, const IrValue *v) {
    if (!loop || !v) return false;
    const IrBlock *def_bb = v->def ? v->def->block : v->block;
    if (!def_bb) return false;
    return !ir_loop_contains(loop, def_bb);
}

IrLoop *ir_loop_of(const IrLoopInfo *info, const IrBlock *b) {
    if (!info || !b || b->id >= info->block_count || !info->loop_of_block) return NULL;
    return info->loop_of_block[b->id];
}

uint32_t ir_loop_depth_of(const IrLoopInfo *info, const IrBlock *b) {
    const IrLoop *l = ir_loop_of(info, b);
    return l ? l->depth : 0u;
}

IrBlock *ir_loop_single_latch(const IrLoop *loop) {
    return (loop && loop->latches.count == 1) ? loop->latches.items[0] : NULL;
}

IrBlock *ir_loop_single_exit(const IrLoop *loop) {
    return (loop && loop->exit_blocks.count == 1) ? loop->exit_blocks.items[0] : NULL;
}

/* ---- Structural Transforms ---- */

static bool append_edge_arg(IrFunc *f, IrInst *term, uint32_t succ_idx, IrValue *arg) {
    if (!f || !term || succ_idx >= term->at.succ_count || !arg) return false;
    if (!is_safe_edge_term(term->op)) return false;
    Arena *arena = f->module->cx->arena;
    uint32_t old_n = term->operand_count;
    uint32_t insert_at = term->at.succs[succ_idx].first + term->at.succs[succ_idx].count;
    if (insert_at > old_n) return false;

    IrValue **new_ops = ONE_NEW_N(arena, IrValue *, old_n + 1u);
    for (uint32_t i = 0; i < insert_at; i++) new_ops[i] = term->operands[i];
    new_ops[insert_at] = arg;
    for (uint32_t i = insert_at; i < old_n; i++) new_ops[i + 1u] = term->operands[i];

    term->operands = new_ops;
    term->operand_count = old_n + 1u;
    term->at.succs[succ_idx].count++;
    for (uint32_t k = succ_idx + 1u; k < term->at.succ_count; k++) {
        term->at.succs[k].first++;
    }
    arg->uses++;
    return true;
}

IrBlock *ir_loop_insert_preheader(IrFunc *f, IrLoop *loop, Arena *arena) {
    if (!f || !loop || !loop->header) return NULL;
    IrBlock *hdr = loop->header;
    if (hdr == f->blocks.items[0]) return NULL;
    if (loop->preheader) return loop->preheader;
    if (!params_safe_to_forward(hdr)) return NULL;

    /* Find all outside predecessors directly from terminators (safe even if preds stale). */
    IrBlock **outside_preds = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
    uint32_t outside_count = 0;
    bool has_single_br_pred = true;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *pb = f->blocks.items[bi];
        if (!pb || !pb->last || ir_loop_contains(loop, pb)) continue;
        bool targets_hdr = false;
        for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
            if (pb->last->at.succs[s].block == hdr) { targets_hdr = true; break; }
        }
        if (!targets_hdr) continue;
        if (!is_safe_edge_term(pb->last->op)) return NULL;
        if (pb->last->op != IR_BR_OP || pb->last->at.succ_count != 1) has_single_br_pred = false;
        outside_preds[outside_count++] = pb;
    }
    if (outside_count == 0) return NULL;
    if (outside_count == 1 && has_single_br_pred) {
        loop->preheader = outside_preds[0];
        return outside_preds[0];
    }

    SrcLoc loc = hdr->first ? hdr->first->loc : (SrcLoc){0};
    IrB b = {.m = f->module, .f = f, .block = NULL, .loc = loc, .implicit = true};
    IrBlock *ph = irb_block(&b);

    uint32_t np = hdr->params.count;
    IrValue **ph_params = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
    for (uint32_t k = 0; k < np; k++) {
        IrValue *hp = hdr->params.items[k];
        ph_params[k] = irb_param(&b, ph, hp->ty, hp->is_addr, hp->own);
    }

    for (uint32_t i = 0; i < outside_count; i++) {
        IrInst *term = outside_preds[i]->last;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            if (term->at.succs[s].block == hdr) {
                term->at.succs[s].block = ph;
            }
        }
    }

    irb_at(&b, ph);
    irb_br(&b, hdr, ph_params, np);
    ir_preds(f);
    loop->preheader = ph;
    return ph;
}

uint32_t ir_loop_form_dedicated_exits(IrFunc *f, IrLoop *loop, Arena *arena) {
    if (!f || !loop) return 0u;
    uint32_t split_count = 0;

    for (uint32_t ei = 0; ei < loop->exit_blocks.count; ei++) {
        IrBlock *eb = loop->exit_blocks.items[ei];
        if (!eb || !params_safe_to_forward(eb)) continue;

        /* Check whether eb has any outside predecessor, and whether all inside
         * edges to eb come from safe terminators. */
        bool has_outside = false;
        bool all_inside_safe = true;
        IrBlock **inside_preds = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
        uint32_t inside_count = 0;

        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *pb = f->blocks.items[bi];
            if (!pb || !pb->last) continue;
            bool hits_eb = false;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block == eb) { hits_eb = true; break; }
            }
            if (!hits_eb) continue;
            if (ir_loop_contains(loop, pb)) {
                if (!is_safe_edge_term(pb->last->op)) { all_inside_safe = false; break; }
                inside_preds[inside_count++] = pb;
            } else {
                has_outside = true;
            }
        }

        if (!has_outside || !all_inside_safe || inside_count == 0) continue;

        SrcLoc loc = eb->first ? eb->first->loc : (SrcLoc){0};
        IrB b = {.m = f->module, .f = f, .block = NULL, .loc = loc, .implicit = true};
        IrBlock *tramp = irb_block(&b);
        uint32_t np = eb->params.count;
        IrValue **tparams = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
        for (uint32_t k = 0; k < np; k++) {
            IrValue *ep = eb->params.items[k];
            tparams[k] = irb_param(&b, tramp, ep->ty, ep->is_addr, ep->own);
        }
        for (uint32_t i = 0; i < inside_count; i++) {
            IrInst *term = inside_preds[i]->last;
            for (uint32_t s = 0; s < term->at.succ_count; s++) {
                if (term->at.succs[s].block == eb) {
                    term->at.succs[s].block = tramp;
                }
            }
        }
        irb_at(&b, tramp);
        irb_br(&b, eb, tparams, np);
        loop->exit_blocks.items[ei] = tramp;
        for (uint32_t k = 0; k < loop->exit_edges.count; k++) {
            if (loop->exit_edges.items[k].to == eb) {
                loop->exit_edges.items[k].to = tramp;
            }
        }
        split_count++;
    }

    if (split_count) {
        ir_preds(f);
        loop->has_dedicated_exits = true;
    }
    return split_count;
}

/* ---- LCSSA Builder ---- */

static bool is_lcssa_candidate(const IrValue *v) {
    return v && !v->is_addr && v->own == IR_NONE;
}

static bool has_outside_use(const IrLoop *loop, const IrDomTree *dom, const IrValue *v,
                            const IrFunc *f) {
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!ir_dom_reached(dom, bb) || ir_loop_contains(loop, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] == v) return true;
            }
        }
    }
    return false;
}

/* Find the nearest dominating definition for block `bb` among blocks carrying a
 * replacement value `def_val[block->id]` (walks idom chain). */
static IrValue *nearest_lcssa_def(const IrDomTree *dom, IrBlock *bb, IrValue *const *def_val) {
    for (IrBlock *cur = bb; cur; cur = ir_dom_idom(dom, cur)) {
        if (cur->id < dom->block_count && def_val[cur->id]) return def_val[cur->id];
    }
    return NULL;
}

static bool block_has_all_safe_preds(const IrFunc *f, const IrDomTree *dom, const IrBlock *bb,
                                     const IrBlock *def_bb, bool require_def_dom) {
    uint32_t pcount = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *pb = f->blocks.items[bi];
        if (!ir_dom_reached(dom, pb) || !pb->last) continue;
        for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
            if (pb->last->at.succs[s].block != bb) continue;
            pcount++;
            if (!is_safe_edge_term(pb->last->op)) return false;
            if (require_def_dom && !ir_dom_dominates(dom, def_bb, pb)) return false;
        }
    }
    return pcount > 0;
}

static bool lcssa_close_value(IrFunc *f, IrDomTree *dom, const IrLoop *loop,
                              IrValue *v, Arena *arena) {
    IrBlock *def_bb = v->def ? v->def->block : v->block;
    if (!def_bb || !ir_dom_reached(dom, def_bb)) return false;
    if (!has_outside_use(loop, dom, v, f)) return false;

    uint32_t bcap = f->block_count;
    /* Collect dedicated exit blocks dominated by def_bb whose predecessors are
     * all inside `loop`, dominated by def_bb, and support appending edge args. */
    IrBlock **close_exits = ONE_NEW_N(arena, IrBlock *, loop->exit_blocks.count ? loop->exit_blocks.count : 1u);
    uint32_t close_cnt = 0;
    for (uint32_t ei = 0; ei < loop->exit_blocks.count; ei++) {
        IrBlock *eb = loop->exit_blocks.items[ei];
        if (!ir_dom_reached(dom, eb)) continue;
        if (!ir_dom_dominates(dom, def_bb, eb)) continue;
        /* Verify dedicated exit and safe predecessors. */
        bool ok = true;
        uint32_t pcnt = 0;
        for (uint32_t bi = 0; bi < f->blocks.count && ok; bi++) {
            const IrBlock *pb = f->blocks.items[bi];
            if (!ir_dom_reached(dom, pb) || !pb->last) continue;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block != eb) continue;
                pcnt++;
                if (!ir_loop_contains(loop, pb) || !is_safe_edge_term(pb->last->op) ||
                    !ir_dom_dominates(dom, def_bb, pb)) {
                    ok = false;
                    break;
                }
            }
        }
        if (!ok || !pcnt) return false; /* Bail conservatively on unsafe exit. */
        close_exits[close_cnt++] = eb;
    }
    if (!close_cnt) return false;

    /* For multi-exit loops, also compute IDF merge blocks so reconvergent uses
     * after multiple exit blocks resolve cleanly via SSA block params. */
    uint32_t idf_cnt = 0;
    IrBlock *const *idf = NULL;
    if (close_cnt > 1) {
        idf = ir_dom_iterated_frontier(dom, close_exits, close_cnt, arena, &idf_cnt);
        for (uint32_t k = 0; k < idf_cnt; k++) {
            IrBlock *mb = idf[k];
            if (ir_loop_contains(loop, mb)) continue;
            if (!block_has_all_safe_preds(f, dom, mb, def_bb, true)) return false;
        }
    }

    IrB b = {.m = f->module, .f = f, .block = NULL, .implicit = true};
    IrValue **def_val = ONE_NEW_N(arena, IrValue *, bcap ? bcap : 1u);
    bool *is_merge = ONE_NEW_N(arena, bool, bcap ? bcap : 1u);
    bool *is_exit = ONE_NEW_N(arena, bool, bcap ? bcap : 1u);

    /* 1. Add LCSSA block params to exit blocks and pass `v` on every entering edge. */
    for (uint32_t i = 0; i < close_cnt; i++) {
        IrBlock *eb = close_exits[i];
        IrValue *p = irb_param(&b, eb, v->ty, false, IR_NONE);
        def_val[eb->id] = p;
        is_exit[eb->id] = true;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *pb = f->blocks.items[bi];
            if (!ir_dom_reached(dom, pb) || !pb->last) continue;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block == eb) {
                    append_edge_arg(f, pb->last, s, v);
                }
            }
        }
    }

    /* 2. Add merge block params at IDF blocks outside the loop. */
    for (uint32_t i = 0; i < idf_cnt; i++) {
        IrBlock *mb = idf[i];
        if (ir_loop_contains(loop, mb) || is_exit[mb->id]) continue;
        IrValue *mp = irb_param(&b, mb, v->ty, false, IR_NONE);
        def_val[mb->id] = mp;
        is_merge[mb->id] = true;
    }

    /* 3. Wire incoming edge args to merge blocks using nearest dominating def. */
    for (uint32_t i = 0; i < idf_cnt; i++) {
        IrBlock *mb = idf[i];
        if (!is_merge[mb->id]) continue;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *pb = f->blocks.items[bi];
            if (!ir_dom_reached(dom, pb) || !pb->last) continue;
            for (uint32_t s = 0; s < pb->last->at.succ_count; s++) {
                if (pb->last->at.succs[s].block != mb) continue;
                IrValue *in_v = nearest_lcssa_def(dom, pb, def_val);
                if (!in_v) in_v = v;
                append_edge_arg(f, pb->last, s, in_v);
            }
        }
    }

    /* 4. Rewrite all outside uses of `v` to nearest dominating LCSSA param. */
    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!ir_dom_reached(dom, bb) || ir_loop_contains(loop, bb)) continue;
        for (IrInst *inst = bb->first; inst; inst = inst->next) {
            for (uint32_t n = 0; n < inst->operand_count; n++) {
                if (inst->operands[n] != v) continue;
                /* Skip edge args already placed on exiting/merge edges above;
                 * for a use in `bb`, the replacement comes from nearest dominating def. */
                IrValue *rep = nearest_lcssa_def(dom, bb, def_val);
                if (!rep) continue;
                inst->operands[n] = rep;
                if (v->uses) v->uses--;
                rep->uses++;
                changed = true;
            }
        }
    }
    return changed || close_cnt > 0;
}

bool ir_loop_build_lcssa(IrFunc *f, IrDomTree *dom, IrLoop *loop, Arena *arena) {
    if (!f || !dom || !loop) return false;
    bool changed = false;

    /* Snapshot candidate values inside `loop` so new params don't confuse iteration. */
    ONE_VEC(IrValue *) cands = {0};
    for (uint32_t bi = 0; bi < loop->blocks.count; bi++) {
        const IrBlock *bb = loop->blocks.items[bi];
        for (uint32_t p = 0; p < bb->params.count; p++) {
            IrValue *v = bb->params.items[p];
            if (is_lcssa_candidate(v) && v->uses) *ONE_PUSH(arena, &cands) = v;
        }
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t r = 0; r < i->result_count; r++) {
                IrValue *v = i->results[r];
                if (is_lcssa_candidate(v) && v->uses) *ONE_PUSH(arena, &cands) = v;
            }
        }
    }

    for (uint32_t k = 0; k < cands.count; k++) {
        if (lcssa_close_value(f, dom, loop, cands.items[k], arena)) {
            changed = true;
        }
    }
    return changed;
}

bool ir_loop_build_lcssa_all(IrFunc *f, IrLoopInfo *info, Arena *arena) {
    if (!f || !info) return false;
    IrDomTree *dom = ir_dom_build(f, arena);
    bool changed = false;
    for (uint32_t i = 0; i < info->postorder.count; i++) {
        IrLoop *l = info->postorder.items[i];
        if (!l->has_dedicated_exits) {
            if (ir_loop_form_dedicated_exits(f, l, arena)) {
                dom = ir_dom_build(f, arena);
                changed = true;
            }
        }
        if (ir_loop_build_lcssa(f, dom, l, arena)) changed = true;
    }
    return changed;
}

bool ir_loop_verify_lcssa(const IrFunc *f, const IrDomTree *dom, const IrLoop *loop) {
    if (!f || !dom || !loop) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        if (!ir_dom_reached(dom, bb) || ir_loop_contains(loop, bb)) continue;
        for (const IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *v = i->operands[n];
                if (!is_lcssa_candidate(v)) continue;
                const IrBlock *def_bb = v->def ? v->def->block : v->block;
                if (def_bb && ir_loop_contains(loop, def_bb)) return false;
            }
        }
    }
    return true;
}

bool ir_loop_verify(const IrLoopInfo *info) {
    if (!info || !info->func || !info->dom) return false;
    const IrDomTree *dom = info->dom;
    for (uint32_t i = 0; i < info->loops.count; i++) {
        const IrLoop *l = info->loops.items[i];
        if (!l->header || !ir_dom_reached(dom, l->header)) return false;
        if (!ir_loop_contains(l, l->header)) return false;
        if (l->depth == 0) return false;
        /* Every body block must be dominated by header. */
        for (uint32_t b = 0; b < l->blocks.count; b++) {
            const IrBlock *bb = l->blocks.items[b];
            if (!ir_loop_contains(l, bb)) return false;
            if (!ir_dom_dominates(dom, l->header, bb)) return false;
        }
        /* Every backedge must target header and be dominated by header. */
        for (uint32_t e = 0; e < l->backedges.count; e++) {
            if (l->backedges.items[e].to != l->header) return false;
            if (!ir_loop_contains(l, l->backedges.items[e].from)) return false;
            if (!ir_dom_dominates(dom, l->header, l->backedges.items[e].from)) return false;
        }
        /* Nesting depth consistency. */
        if (l->parent) {
            if (l->depth != l->parent->depth + 1u) return false;
            if (!ir_loop_contains(l->parent, l->header)) return false;
            for (uint32_t b = 0; b < l->blocks.count; b++) {
                if (!ir_loop_contains(l->parent, l->blocks.items[b])) return false;
            }
        } else {
            if (l->depth != 1u) return false;
        }
        /* Exit blocks must lie outside the loop. */
        for (uint32_t e = 0; e < l->exit_blocks.count; e++) {
            if (ir_loop_contains(l, l->exit_blocks.items[e])) return false;
        }
    }
    return true;
}
