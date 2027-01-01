/*
 * ir_init_flow.c: what a piece of memory holds on every path, for the initialization pass.
 *
 * A function with many variables has many blocks that have nothing to do with most of them. So the state is worked out only
 * where a variable is touched and where paths with different states can meet, which are the dominance frontiers of the
 * blocks that change it. Everywhere else it is that of the nearest such block above in the dominator tree.
 */
#include "ir_pass.h"

#include <stdlib.h>

/* ---- What an event does to the state ---- */

static void fill(const InMem *mem, uint32_t node, uint8_t *state, uint8_t with) {
    const InNode *n = &mem->nodes.items[node];
    for (uint32_t e = n->first; e < n->first + n->count; e++) state[e] = with;
}

static void fill_all(const InMem *mem, uint8_t *state, uint8_t with) {
    for (uint32_t e = 0; e < mem->elements; e++) state[e] = with;
}

static void fill_accessor(const InMem *mem, const InEvent *e, uint8_t *state) {
    for (uint32_t i = 0; i < e->storage->initializes.count; i++) {
        uint32_t node = id_map_get(&mem->fields, e->storage->initializes.items[i]);
        if (node != ID_MAP_NONE) fill(mem, node, state, IN_SET);
    }
}

void in_effect(const InMem *mem, const InEvent *e, uint8_t *state) {
    switch (e->kind) {
    case IN_START:
        fill_all(mem, state, IN_UNSET);
        if (!mem->self_is_object) return;
        fill(mem, mem->super_node, state, IN_SET);
        fill(mem, mem->ref_node, state, IN_SET);
        return;
    case IN_READ: case IN_WHOLE: case IN_ISOLATION: case IN_SELF_CALL: case IN_GONE: return;
    case IN_TAKE: case IN_TAKE_SELF: case IN_DESTROY: case IN_DESTROY_BOX: fill(mem, e->node, state, IN_UNSET); return;
    case IN_DESTROY_SELF: fill_all(mem, state, IN_UNSET); return;
    case IN_ACCESSOR: fill_accessor(mem, e, state); return;
    case IN_LENT: case IN_INIT: case IN_ASSIGN: if (!e->aside) fill(mem, e->node, state, IN_SET); return;
    case IN_FIRST_SELF:
        fill(mem, mem->ref_node, state, IN_SET);
        if (mem->kind == IR_UNINIT_ROOT_SELF) fill(mem, mem->super_node, state, IN_SET);
        return;
    case IN_GIVEN_SELF: fill_all(mem, state, IN_SET); return;      /* a property that was not set has been reported at the call */
    }
}

/* ---- Dominance ---- */

static bool reached(const IrDom *d, const IrBlock *b) { return d->size[b->id] != 0; }

static bool below(const IrDom *d, const IrBlock *top, const IrBlock *b) { return top != b && reached(d, b) && ir_dominates(d, top, b); }

void in_solver(InSolve *s, In *in) {
    uint32_t n = in->f->block_count + 1;
    *s = (InSolve){.in = in};
    ir_preds(in->f);
    s->dom = ir_dom(in->f, in->arena);
    s->part_of = ONE_NEW_N(in->arena, uint32_t, n);
    s->stamp = ONE_NEW_N(in->arena, uint32_t, n);
    s->fronts = ir_fronts(in->f, s->dom, in->arena);
}

/* ---- The blocks that matter for one mark ---- */

static uint32_t add_part(InSolve *s, IrBlock *b) {
    if (s->stamp[b->id] == s->now) return s->part_of[b->id];
    s->stamp[b->id] = s->now;
    s->part_of[b->id] = s->parts.count;
    *ONE_PUSH(s->in->arena, &s->parts) = (InPart){.block = b};
    return s->parts.count - 1;
}

static bool changes(const InEvent *e) { return e->kind != IN_READ && e->kind != IN_WHOLE && e->kind != IN_ISOLATION && e->kind != IN_SELF_CALL && e->kind != IN_GONE; }

static void add_event_parts(InSolve *s, const InMem *mem) {
    const IrBlock *top = mem->mark->block;
    s->sparse = reached(s->dom, top);
    add_part(s, mem->mark->block);
    s->parts.items[0].is_def = true;
    for (uint32_t e = 0; e < mem->events.count; e++) {
        const InEvent *ev = &mem->events.items[e];
        uint32_t at = add_part(s, ev->inst->block);      /* first: the list may move */
        InPart *p = &s->parts.items[at];
        if (!p->count) p->first = e;
        p->count++;
        p->is_def |= changes(ev);
        if (p->block != top && reached(s->dom, p->block) && !below(s->dom, top, p->block)) s->sparse = false;
    }
}

/* The successors of a block with events on an edge see different states. */
static void add_edge_parts(InSolve *s, const InMem *mem) {
    for (uint32_t e = 0; e < mem->events.count; e++) {
        const InEvent *ev = &mem->events.items[e];
        for (uint32_t k = 0; ev->on_edge && k < ev->inst->at.succ_count; k++) {
            IrBlock *to = ev->inst->at.succs[k].block;
            if (!below(s->dom, mem->mark->block, to)) continue;
            uint32_t n = add_part(s, to);
            s->parts.items[n].is_def = s->parts.items[n].by_edge = true;
        }
    }
}

static void add_joins(InSolve *s, const InMem *mem) {
    for (uint32_t n = 0; n < s->parts.count; n++) s->parts.items[n].waiting = s->parts.items[n].is_def;
    for (uint32_t n = 0; n < s->parts.count; n++) if (s->parts.items[n].is_def) *ONE_PUSH(s->in->arena, &s->queue) = n;
    for (uint32_t at = 0; at < s->queue.count; at++) {
        const IrBlock *from = s->parts.items[s->queue.items[at]].block;
        for (uint32_t k = s->fronts.of[from->id]; k; k = s->fronts.items.items[k].next) {
            IrBlock *b = s->fronts.items.items[k].block;
            if (!below(s->dom, mem->mark->block, b)) continue;
            uint32_t n = add_part(s, b);
            InPart *p = &s->parts.items[n];
            p->by_edge = true;
            if (p->is_def) continue;
            p->is_def = true;
            *ONE_PUSH(s->in->arena, &s->queue) = n;
        }
    }
    s->queue.count = 0;
    for (uint32_t n = 0; n < s->parts.count; n++) s->parts.items[n].waiting = false;
}

/* If something happens where the mark is not above, all blocks from which an event can be reached. */
static void add_all_ways(InSolve *s) {
    for (uint32_t p = 1; p < s->parts.count; p++) {
        const IrBlock *b = s->parts.items[p].block;
        for (uint32_t n = 0; n < b->preds.count; n++) add_part(s, b->preds.items[n]);
    }
}

/* ---- Where the state of a part comes from ---- */

typedef enum AskKind { ASK_ABOVE = 0, ASK_PART, ASK_END } AskKind;     /* in this order at the same block */
typedef struct Ask { uint32_t place; AskKind kind; uint32_t part, end; } Ask;
typedef struct Pair { uint32_t from; InLink link; } Pair;
typedef struct Links { ONE_VEC(Ask) asks; ONE_VEC(Pair) pairs; } Links;

static int by_place(const void *a, const void *b) {
    const Ask *x = a, *y = b;
    return x->place != y->place ? (x->place < y->place ? -1 : 1) : (int)x->kind - (int)y->kind;
}

static void ask(InSolve *s, Links *l, uint32_t n) {
    const InPart *p = &s->parts.items[n];
    Arena *arena = s->in->arena;
    uint32_t place = s->dom->first[p->block->id], end = place + s->dom->size[p->block->id];
    *ONE_PUSH(arena, &l->asks) = (Ask){place, ASK_PART, n, end};
    if (!n) return;                                               /* the mark starts anew */
    if (!p->by_edge) { *ONE_PUSH(arena, &l->asks) = (Ask){place, ASK_ABOVE, n, end}; return; }
    for (uint32_t k = 0; k < p->block->preds.count; k++) {
        const IrBlock *from = p->block->preds.items[k];
        if (!reached(s->dom, from) || (k && p->block->preds.items[k - 1] == from)) continue;      /* several edges stand together */
        if (s->stamp[from->id] != s->now) { *ONE_PUSH(arena, &l->asks) = (Ask){s->dom->first[from->id], ASK_END, n, 0}; continue; }
        const IrInst *last = from->last;
        for (uint32_t e = 0; e < last->at.succ_count; e++)
            if (last->at.succs[e].block == p->block) *ONE_PUSH(arena, &l->pairs) = (Pair){s->part_of[from->id], {n, e == 0}};
    }
}

/* One walk down the dominator tree, with the parts above in a stack. */
static void answer(InSolve *s, Links *l) {
    uint32_t *stack = ONE_NEW_N(s->in->arena, uint32_t, s->parts.count + 1), depth = 0;
    qsort(l->asks.items, l->asks.count, sizeof *l->asks.items, by_place);
    for (uint32_t k = 0; k < l->asks.count; k++) {
        Ask a = l->asks.items[k];
        while (depth && a.place >= l->asks.items[stack[depth - 1]].end) depth--;
        if (a.kind == ASK_PART) stack[depth++] = k;
        else if (depth) *ONE_PUSH(s->in->arena, &l->pairs) = (Pair){l->asks.items[stack[depth - 1]].part, {a.part, true}};
    }
}

static void link_parts(InSolve *s) {
    Links l = {0};
    Arena *arena = s->in->arena;
    for (uint32_t n = 0; n < s->parts.count; n++) if (reached(s->dom, s->parts.items[n].block)) ask(s, &l, n);
    answer(s, &l);
    uint32_t *first = s->link_first = ONE_NEW_N(arena, uint32_t, s->parts.count + 2);
    s->links = ONE_NEW_N(arena, InLink, l.pairs.count + 1);
    for (uint32_t k = 0; k < l.pairs.count; k++) first[l.pairs.items[k].from + 2]++;
    for (uint32_t n = 2; n < s->parts.count + 2; n++) first[n] += first[n - 1];
    for (uint32_t k = 0; k < l.pairs.count; k++) s->links[first[l.pairs.items[k].from + 1]++] = l.pairs.items[k].link;
}

/* ---- Solving ---- */

static void reach(InSolve *s, const InMem *mem, uint32_t n, const uint8_t *state) {
    InPart *p = &s->parts.items[n];
    if (!n) return;
    bool news = !p->in[mem->elements];
    p->in[mem->elements] = 1;
    for (uint32_t e = 0; e < mem->elements; e++) {
        uint8_t both = p->in[e] | state[e];
        news |= both != p->in[e];
        p->in[e] = both;
    }
    if (!news || p->waiting) return;
    p->waiting = true;
    *ONE_PUSH(s->in->arena, &s->queue) = n;
}

/* To the next parts; `on_edge`: to those behind successor 0. */
static void pass_on(InSolve *s, const InMem *mem, uint32_t n, const uint8_t *state, bool on_edge) {
    if (s->sparse) {
        for (uint32_t k = s->link_first[n]; k < s->link_first[n + 1]; k++)
            if (s->links[k].on_edge == on_edge) reach(s, mem, s->links[k].to, state);
        return;
    }
    const IrInst *last = s->parts.items[n].block->last;
    for (uint32_t k = on_edge ? 0 : 1; k < (on_edge ? 1 : last->at.succ_count) && k < last->at.succ_count; k++) {
        const IrBlock *to = last->at.succs[k].block;
        if (s->stamp[to->id] == s->now) reach(s, mem, s->part_of[to->id], state);
    }
}

static void solve_part(InSolve *s, const InMem *mem, uint32_t n, uint8_t *state) {
    InPart p = s->parts.items[n];
    for (uint32_t e = 0; e < mem->elements; e++) state[e] = p.in[e];
    uint32_t e = p.first;
    for (; in_part_has(mem, &p, e) && !mem->events.items[e].on_edge; e++) in_effect(mem, &mem->events.items[e], state);
    pass_on(s, mem, n, state, false);
    for (; in_part_has(mem, &p, e); e++) in_effect(mem, &mem->events.items[e], state);
    pass_on(s, mem, n, state, true);
}

void in_solve(InSolve *s, const InMem *mem, uint8_t *state) {
    s->now++;
    s->parts.count = s->queue.count = 0;
    add_event_parts(s, mem);
    if (s->sparse) {
        add_edge_parts(s, mem);
        add_joins(s, mem);
        link_parts(s);
    } else {
        add_all_ways(s);
    }
    for (uint32_t p = 0; p < s->parts.count; p++) s->parts.items[p].in = ONE_NEW_N(s->in->arena, uint8_t, mem->elements + 1);
    s->parts.items[0].in[mem->elements] = 1;
    *ONE_PUSH(s->in->arena, &s->queue) = 0;
    for (uint32_t at = 0; at < s->queue.count; at++) {
        s->parts.items[s->queue.items[at]].waiting = false;
        solve_part(s, mem, s->queue.items[at], state);
    }
}
