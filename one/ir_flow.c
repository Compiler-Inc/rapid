/*
 * ir_flow.c: order of blocks, predecessors and dominance, and the small questions about operands and calls that the
 * verifier and the initialization pass share.
 */
#include "ir_pass.h"
#include "one_abi.h"

/* ---- Pointer map ---- */

static uint32_t hash_pointer(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= UINT64_C(0xff51afd7ed558ccd);
    return (uint32_t)(x ^ (x >> 32));
}

static uint32_t map_slot(const IrMap *map, const void *key) {
    uint32_t mask = map->cap - 1, at = hash_pointer(key) & mask;
    while (map->keys[at] && map->keys[at] != key) at = (at + 1) & mask;
    return at;
}

uint32_t id_map_get(const IrMap *map, const void *key) {
    if (!map->cap) return ID_MAP_NONE;
    uint32_t at = map_slot(map, key);
    return map->keys[at] ? map->values[at] : ID_MAP_NONE;
}

static void map_grow(IrMap *map) {
    IrMap old = *map;
    map->cap = old.cap ? old.cap * 2 : 16;
    map->keys = ONE_NEW_N(map->arena, const void *, map->cap);
    map->values = ONE_NEW_N(map->arena, uint32_t, map->cap);
    for (uint32_t i = 0; i < old.cap; i++) {
        if (!old.keys[i]) continue;
        uint32_t at = map_slot(map, old.keys[i]);
        map->keys[at] = old.keys[i];
        map->values[at] = old.values[i];
    }
}

void id_map_put(IrMap *map, const void *key, uint32_t value) {
    if ((map->count + 1) * 2 > map->cap) map_grow(map);
    uint32_t at = map_slot(map, key);
    if (!map->keys[at]) {
        map->keys[at] = key;
        map->count++;
    }
    map->values[at] = value;
}

/* ---- Letters ---- */

static uint32_t fixed_letters(const char *p) {
    uint32_t n = 0;
    for (; *p; p++) n += *p != '*' && *p != '?';
    return n;
}

char ir_letter(const char *p, uint32_t i, uint32_t n) {
    if (!p[0]) return 0;
    if (p[1] == '*' && !p[2]) return i < n ? p[0] : 0;
    uint32_t at = 0;
    while (*p) {
        char c = *p++;
        uint32_t end = at + 1;
        if (*p == '*') {
            uint32_t rest = fixed_letters(++p);
            end = n > rest ? n - rest : 0;
            if (end < at) end = at;
        } else if (*p == '?') {
            p++;
        }
        if (i < end) return c;
        at = end;
    }
    return 0;
}

bool ir_letters_fit(const char *p, uint32_t n) {
    uint32_t least = 0, most = 0;
    bool open = false;
    while (*p) {
        p++;
        if (*p == '*') { open = true; p++; }
        else if (*p == '?') { most++; p++; }
        else { least++; most++; }
    }
    return n >= least && (open || n <= most);
}

/* ---- Calls ---- */

/* `stated`: the signature of a variadic C function with one parameter for each extra argument. */
static bool extends(const IrSig *sig, const IrSig *stated) {
    if (!sig->foreign || !sig->foreign->variadic || stated->rep != sig->rep || stated->generics) return false;
    if (stated->param_count < sig->param_count || stated->result_count != sig->result_count) return false;
    for (uint32_t p = 0; p < sig->param_count; p++)
        if (stated->params[p].ty != sig->params[p].ty || stated->params[p].conv != sig->params[p].conv) return false;
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (stated->results[r].ty != sig->results[r].ty || stated->results[r].conv != sig->results[r].conv) return false;
    return true;
}

const IrSig *ir_call_sig(OneCx *cx, const IrInst *i, const GenSig *in) {
    const Ty *callee = i->operand_count ? i->operands[0]->ty : NULL;
    if (!ty_is(callee, TY_LFUNC)) return NULL;
    const IrSig *sig = callee->as.lfunc;
    if (i->op == IR_APPLY_OP && i->at.sig) return extends(sig, i->at.sig) ? i->at.sig : NULL;
    if (!sig->generics) return i->at.subs ? NULL : sig;
    if (!i->at.subs || i->at.subs->sig != sig->generics) return NULL;
    return ir_sig_subst(cx, sig, i->at.subs, in);
}

const IrSlotTy *ir_arg_slot(const IrSig *sig, uint32_t n) {
    uint32_t first = ir_sig_first_param(sig);
    if (n >= first) return n - first < sig->param_count ? &sig->params[n - first] : NULL;
    for (uint32_t r = 0; r < sig->result_count; r++)
        if (ir_conv_is_addr(sig->results[r].conv) && n-- == 0) return &sig->results[r];
    return sig->error;
}

const IrSlotTy *ir_capture_slot(const IrSig *sig, uint32_t n, uint32_t count) {
    return count <= sig->param_count && n < count ? &sig->params[sig->param_count - count + n] : NULL;
}

const IrSlotTy *ir_capture_operand(OneCx *cx, const IrInst *i, uint32_t n, const GenSig *in) {
    uint32_t first = ir_first_capture(i);
    const IrSig *sig = n >= first && n < i->operand_count ? ir_call_sig(cx, i, in) : NULL;
    return sig ? ir_capture_slot(sig, n - first, i->operand_count - first) : NULL;
}

/* Initialization and move checking track an enum or an array as a whole. A projected part may be
 * read or replaced, but its lifetime cannot begin or end separately. */
bool ir_fills_or_empties(OneCx *cx, const IrInst *i, uint32_t n, const GenSig *in) {
    switch (i->op) {
    case IR_STORE_OP: case IR_STORE_REF_OP: return (i->at.flags & IR_F_INIT) != 0;
    case IR_LOAD_OP: case IR_LOAD_REF_OP: return (i->at.flags & IR_F_TAKE) != 0;
    case IR_COPY_ADDR_OP: return (i->at.flags & (n ? IR_F_INIT : IR_F_TAKE)) != 0;
    case IR_DESTROY_ADDR_OP: case IR_INJECT_ENUM_ADDR_OP: case IR_INIT_ENUM_DATA_ADDR_OP: case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_INIT_EXISTENTIAL_ADDR_OP: case IR_DEINIT_EXISTENTIAL_ADDR_OP: case IR_UNCONDITIONAL_CAST_OP:
    case IR_GET_CONTINUATION_OP:
        return true;
    case IR_START_ASYNC_LET_OP: return n == 1;
    case IR_ASSIGN_OR_INIT_OP: return n == 0;
    case IR_APPLY_OP: case IR_TRY_APPLY_OP: case IR_BEGIN_APPLY_OP: {
        const IrSig *sig = ir_call_sig(cx, i, in);
        const IrSlotTy *slot = sig && n ? ir_arg_slot(sig, n - 1) : NULL;
        return !slot || sig->error == slot || slot->conv == IR_INDIRECT_IN || slot->conv == IR_INDIRECT_OUT ||
               slot->conv == IR_PACK_OWNED || slot->conv == IR_PACK_OUT;
    }
    case IR_CHECKED_CAST_ADDR_BR_OP: return n == 1 || i->at.number != IR_CAST_COPY;
    case IR_PARTIAL_APPLY_OP: return ir_takes_capture(i, ir_capture_operand(cx, i, n, in));
    default: return false;
    }
}

/* ---- Edges and order ---- */

static uint32_t succ_count(const IrBlock *b) { return b->last ? b->last->at.succ_count : 0; }
static IrBlock *succ(const IrBlock *b, uint32_t i) { return b->last->at.succs[i].block; }

void ir_preds(IrFunc *f) {
    Arena *arena = f->module->cx->arena;
    for (uint32_t i = 0; i < f->blocks.count; i++) f->blocks.items[i]->preds.count = 0;
    for (uint32_t i = 0; i < f->blocks.count; i++) {
        IrBlock *b = f->blocks.items[i];
        for (uint32_t s = 0; s < succ_count(b); s++) *ONE_PUSH(arena, &succ(b, s)->preds) = b;
    }
}

IrBlock *const *ir_order(IrFunc *f, Arena *arena, uint32_t *count) {
    uint32_t n = f->block_count, depth = 0, left = n;
    *count = 0;
    if (!f->blocks.count) return NULL;
    IrBlock **out = ONE_NEW_N(arena, IrBlock *, n);
    IrBlock **stack = ONE_NEW_N(arena, IrBlock *, n);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, n);
    bool *seen = ONE_NEW_N(arena, bool, n);
    stack[depth++] = f->blocks.items[0];
    seen[f->blocks.items[0]->id] = true;
    next[f->blocks.items[0]->id] = succ_count(f->blocks.items[0]);
    while (depth) {
        IrBlock *b = stack[depth - 1];
        /* Last successor first, so that the first one follows its block in the result. */
        if (next[b->id]) {
            IrBlock *to = succ(b, --next[b->id]);
            if (seen[to->id]) continue;
            seen[to->id] = true;
            next[to->id] = succ_count(to);
            stack[depth++] = to;
        } else {
            out[--left] = b;
            depth--;
        }
    }
    *count = n - left;
    return out + left;
}

const Ty *ir_held_type(OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in) {
    const Ty *t = ty_of_member(cx, base, d, in);
    DclStorage s;
    if (d->kind != DCL_VAR || !ty_known(t) || ty_is(t, TY_REF)) return t;
    if (!dcl_storage(cx, d, &s)) return ty_unknown(cx);
    return s.is_ref ? ty_ref(cx, s.ref, t) : t;
}

/* ---- Dominance: Lengauer and Tarjan with path compression ---- */

typedef struct Dom {
    IrBlock **block;             /* by number in depth-first order, from 1; 0 means none */
    uint32_t *number;            /* by block id */
    uint32_t *parent, *semi, *idom, *ancestor, *label, *bucket, *bucket_next, *path;
    uint32_t count;
} Dom;

static void dom_number(Dom *d, IrFunc *f, Arena *arena) {
    uint32_t depth = 0;
    uint32_t *stack = ONE_NEW_N(arena, uint32_t, f->block_count + 1);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, f->block_count + 1);
    d->block[++d->count] = f->blocks.items[0];
    d->number[f->blocks.items[0]->id] = d->count;
    stack[depth++] = d->count;
    while (depth) {
        uint32_t v = stack[depth - 1];
        if (next[v] == succ_count(d->block[v])) { depth--; continue; }
        IrBlock *to = succ(d->block[v], next[v]++);
        if (d->number[to->id]) continue;
        d->block[++d->count] = to;
        d->number[to->id] = d->count;
        d->parent[d->count] = v;
        stack[depth++] = d->count;
    }
}

/* The vertex with the smallest semidominator on the way up to the root of the forest. */
static uint32_t dom_eval(Dom *d, uint32_t v) {
    if (!d->ancestor[v]) return d->label[v];
    uint32_t n = 0;
    for (uint32_t u = v; d->ancestor[d->ancestor[u]]; u = d->ancestor[u]) d->path[n++] = u;
    while (n--) {
        uint32_t u = d->path[n], up = d->ancestor[u];
        if (d->semi[d->label[up]] < d->semi[d->label[u]]) d->label[u] = d->label[up];
        d->ancestor[u] = d->ancestor[up];
    }
    return d->label[v];
}

static void dom_solve(Dom *d) {
    for (uint32_t v = 1; v <= d->count; v++) d->semi[v] = d->label[v] = v;
    for (uint32_t w = d->count; w > 1; w--) {
        IrBlock *b = d->block[w];
        for (uint32_t p = 0; p < b->preds.count; p++) {
            uint32_t v = d->number[b->preds.items[p]->id];
            if (!v) continue;
            uint32_t s = d->semi[dom_eval(d, v)];
            if (s < d->semi[w]) d->semi[w] = s;
        }
        d->bucket_next[w] = d->bucket[d->semi[w]];
        d->bucket[d->semi[w]] = w;
        uint32_t up = d->ancestor[w] = d->parent[w];
        for (uint32_t v = d->bucket[up]; v; v = d->bucket_next[v]) {
            uint32_t u = dom_eval(d, v);
            d->idom[v] = d->semi[u] < d->semi[v] ? u : up;
        }
        d->bucket[up] = 0;
    }
    for (uint32_t w = 2; w <= d->count; w++)
        if (d->idom[w] != d->semi[w]) d->idom[w] = d->idom[d->idom[w]];
}

/* A dominator has the smaller number, so one walk down and one up lay out the tree. */
static void dom_intervals(const Dom *d, IrDom *out, Arena *arena) {
    uint32_t *size = ONE_NEW_N(arena, uint32_t, d->count + 1), *first = ONE_NEW_N(arena, uint32_t, d->count + 1);
    uint32_t *next = ONE_NEW_N(arena, uint32_t, d->count + 1);
    for (uint32_t w = d->count; w; w--) {
        size[w]++;
        if (w > 1) size[d->idom[w]] += size[w];
    }
    for (uint32_t w = 1; w <= d->count; w++) {
        if (w > 1) {
            first[w] = next[d->idom[w]];
            next[d->idom[w]] += size[w];
        }
        next[w] = first[w] + 1;
        out->first[d->block[w]->id] = first[w];
        out->size[d->block[w]->id] = size[w];
    }
}

IrDom *ir_dom(IrFunc *f, Arena *arena) {
    uint32_t n = f->block_count + 1;
    IrDom *out = ONE_NEW(arena, IrDom);
    out->block_count = f->block_count;
    out->first = ONE_NEW_N(arena, uint32_t, n);
    out->size = ONE_NEW_N(arena, uint32_t, n);
    if (!f->blocks.count) return out;
    Dom d = {0};
    d.block = ONE_NEW_N(arena, IrBlock *, n);
    d.number = ONE_NEW_N(arena, uint32_t, n);
    uint32_t **lists[] = {&d.parent, &d.semi, &d.idom, &d.ancestor, &d.label, &d.bucket, &d.bucket_next, &d.path};
    for (size_t i = 0; i < sizeof lists / sizeof *lists; i++) *lists[i] = ONE_NEW_N(arena, uint32_t, n);
    dom_number(&d, f, arena);
    dom_solve(&d);
    dom_intervals(&d, out, arena);
    return out;
}

bool ir_dominates(const IrDom *d, const IrBlock *a, const IrBlock *b) {
    if (b->id >= d->block_count || !d->size[b->id]) return true;      /* nothing gets there */
    if (a->id >= d->block_count || !d->size[a->id]) return false;
    return d->first[b->id] - d->first[a->id] < d->size[a->id];        /* unsigned: also false if b comes first */
}

/* By position in the dominator tree: the position above. */
static uint32_t *dom_parents(const IrFunc *f, const IrDom *d, Arena *arena, IrBlock **at) {
    uint32_t n = f->block_count, depth = 0;
    uint32_t *up = ONE_NEW_N(arena, uint32_t, n + 1), *stack = ONE_NEW_N(arena, uint32_t, n + 1);
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        IrBlock *b = f->blocks.items[k];
        if (d->size[b->id]) at[d->first[b->id]] = b;
    }
    for (uint32_t k = 0; k < n && at[k]; k++) {
        while (depth && k >= stack[depth - 1] + d->size[at[stack[depth - 1]]->id]) depth--;
        up[k] = depth ? stack[depth - 1] : 0;
        stack[depth++] = k;
    }
    return up;
}

/* From each way into a block up to the block above it; whoever has been there for this block has been above as well. */
IrFronts ir_fronts(const IrFunc *f, const IrDom *d, Arena *arena) {
    IrFronts out = {.of = ONE_NEW_N(arena, uint32_t, f->block_count + 1)};
    IrBlock **at = ONE_NEW_N(arena, IrBlock *, f->block_count + 1);
    uint32_t *up = dom_parents(f, d, arena, at), *seen = ONE_NEW_N(arena, uint32_t, f->block_count + 1);
    *ONE_PUSH(arena, &out.items) = (IrFront){0};
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        IrBlock *b = f->blocks.items[k];
        if (!d->size[b->id] || b->preds.count < 2) continue;
        uint32_t place = d->first[b->id], stop = place ? up[place] : UINT32_MAX;
        for (uint32_t p = 0; p < b->preds.count; p++) {
            if (!d->size[b->preds.items[p]->id]) continue;
            for (uint32_t x = d->first[b->preds.items[p]->id]; x != stop && seen[x] != k + 1; x = up[x]) {
                seen[x] = k + 1;
                *ONE_PUSH(arena, &out.items) = (IrFront){b, out.of[at[x]->id]};
                out.of[at[x]->id] = out.items.count - 1;
                if (!x) break;
            }
        }
    }
    return out;
}
