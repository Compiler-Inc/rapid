/*
 * em_pack.c: parameter packs in machine code.
 *
 * A pack of values is an array of addresses. A pack of metadata or of witness tables is an array of pointers; the lowest bit
 * of the pointer to such an array tells whether it lies on the heap, so it is cleared before use. A call gets the number of
 * elements first, once for all packs of one shape.
 *
 * Arrays for one instruction are made below the stack pointer, in a region:
 *     sp                outgoing arguments, as everywhere
 *     sp + outgoing     the stack pointer before, the number of elements, the next free element, the round of a loop
 *     ... + 32          the elements
 * It ends below the stack pointer before, so what waits there stays.
 * Regions are closed in the opposite order. Nothing in between moves the stack pointer for good.
 */
#include "em_internal.h"

/* Proposed for em_internal.h (REVIEW_BUILDERS.md, P44). */
bool em_pack_length(EmFn *e, int reg, const Ty *pack);
bool em_pack_argument(EmFn *e, int reg, const AbiArg *a, uint32_t *opened);
void em_pack_close(EmFn *e, uint32_t count);
EmMem em_pack_above(EmFn *e, uint32_t count);
bool em_pack_tuple_metadata(EmFn *e, const Ty *tuple, uint32_t request);

enum { SP = 31, ARRAY = 32, OLD_SP = 0, COUNT = 8, NEXT = 16, ROUND = 24 };
enum { EQ = 0, HS = 2 };
enum { TUPLE_OFFSETS = 32 };         /* of element 0 in tuple metadata; 16 bytes to the next */

static bool refuse(EmFn *e, OneWhy why, const char *what) {
    return one_refuse(e->cx, ONE_EMIT, why, ONE_CAP_PACKS, e->state->inst ? e->state->inst->loc : e->f->loc, "%s", what);
}

/* ---- Instructions ---- */

static uint32_t rd(int r) { return (uint32_t)r; }
static uint32_t rn(int r) { return (uint32_t)r << 5; }
static uint32_t rm(int r) { return (uint32_t)r << 16; }

static void add(EmFn *e, int to, int a, int b, uint32_t shift) { em_word(e, 0x8B000000u | rm(b) | shift << 10 | rn(a) | rd(to)); }
static void compare(EmFn *e, int a, int b) { em_word(e, 0xEB00001Fu | rm(b) | rn(a)); }
static void load_index(EmFn *e, int to, int base, int index) { em_word(e, 0xF8607800u | rm(index) | rn(base) | rd(to)); }
static void store_index(EmFn *e, int from, int base, int index) { em_word(e, 0xF8207800u | rm(index) | rn(base) | rd(from)); }
static void clear_bit(EmFn *e, int reg) { em_word(e, 0x927FF800u | rn(reg) | rd(reg)); }
static void move(EmFn *e, int to, int from) { if (to != from) em_word(e, 0xAA0003E0u | rm(from) | rd(to)); }

/* ---- Shapes ----
 * Packs of one shape have one length. The signature says which, and the plan of the call has the length of one of them. */

static uint32_t root(uint32_t *up, uint32_t i) {
    while (up[i] != i) i = up[i] = up[up[i]];
    return i;
}

static uint32_t number_of(const GenSig *sig, const Ty *param) {
    uint32_t n = param->as.param.index;
    for (uint32_t d = 0; d < param->as.param.depth && d < sig->depth_count; d++) n += sig->depth_counts[d];
    return n;
}

static bool is_pack_of(const GenSig *sig, const Ty *t) {
    return ty_is(t, TY_PARAM) && t->as.param.is_pack && number_of(sig, t) < sig->param_count;
}

/* All packs with the shape of `pack`, itself included. */
typedef struct Packs { const Ty **items; uint32_t count; } Packs;

static bool shape_of(EmFn *e, const Ty *pack, Packs *out) {
    const GenSig *sig = e->f->generics;
    *out = (Packs){0};
    if (!sig || !is_pack_of(sig, pack)) return refuse(e, ONE_WHY_UNKNOWN, "the shape of a pack that is no parameter");
    uint32_t *up = ONE_NEW_N(e->cx->scratch, uint32_t, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++) up[i] = i;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_SAME_SHAPE) continue;
        if (!is_pack_of(sig, r->subject) || !is_pack_of(sig, r->type)) {
            return refuse(e, ONE_WHY_UNKNOWN, "a shape of something else");
        }
        up[root(up, number_of(sig, r->subject))] = root(up, number_of(sig, r->type));
    }
    const uint32_t wanted = root(up, number_of(sig, pack));
    out->items = ONE_NEW_N(e->cx->scratch, const Ty *, sig->param_count);
    for (uint32_t d = 0, p = 0; d < sig->depth_count; d++) {
        for (uint32_t i = 0; i < sig->depth_counts[d]; i++, p++) {
            if (sig->params[p].is_pack && root(up, p) == wanted) out->items[out->count++] = ty_param(e->cx, d, i, true);
        }
    }
    return true;
}

/* ---- Lengths ---- */

/* `reg` = the number of elements of a parameter pack. No other register changes, except x16 and x17. */
static bool param_length(EmFn *e, int reg, const Ty *pack) {
    Packs same;
    bool found = false;
    if (!shape_of(e, pack, &same)) return false;
    for (uint32_t i = 0; i < same.count && !found; i++) {
        if (!em_lookup_generic(e, reg, ABI_ARG_PACK_LENGTH, same.items[i], NULL, &found)) return false;
    }
    return found || refuse(e, ONE_WHY_UNKNOWN, "the length of a parameter pack is not known here");
}

static uint32_t count_of(const Ty *t) { return ty_is(t, TY_PACK) ? t->as.pack.count : ty_is(t, TY_TUPLE) ? t->as.tuple.count : 0; }
static const Ty *part(const Ty *t, uint32_t i) { return ty_is(t, TY_PACK) ? t->as.pack.elems[i] : t->as.tuple.elems[i].type; }

static bool expands(const Ty *t) {
    for (uint32_t i = 0, n = count_of(t); i < n; i++) if (ty_is(part(t, i), TY_PACK_EXPANSION)) return true;
    return false;
}

/* `reg` = the number of elements of a pack or tuple with its expansions spread. Uses one more register, x11 or x12. */
bool em_pack_length(EmFn *e, int reg, const Ty *whole) {
    const int more = reg == 11 ? 12 : 11;
    uint32_t known = 0;
    bool any = false;
    for (uint32_t i = 0, n = count_of(whole); i < n; i++) {
        const Ty *t = part(whole, i);
        if (!ty_is(t, TY_PACK_EXPANSION)) { known++; continue; }
        const Ty *pack = t->as.repeat_pack ? t->as.repeat_pack : ty_first_pack(t->as.inner);
        if (!pack) return refuse(e, ONE_WHY_UNKNOWN, "an expansion without a parameter pack");
        if (!param_length(e, any ? more : reg, pack)) return false;
        if (any) add(e, reg, reg, more, 0);
        any = true;
    }
    if (!any) em_const(e, reg, known);
    else if (known) {
        em_const(e, more, known);
        add(e, reg, reg, more, 0);
    }
    return em_ok(e);
}

/* ---- Regions ---- */

typedef struct AsyncHead {
    const OneCx *cx;
    const EmModule *em;
    const IrFunc *f;
    AfFunc *async;
    uint32_t offset;
    uint32_t depth;
} AsyncHead;

static _Thread_local AsyncHead async_head;

static bool async_head_matches(const EmFn *e) {
    return async_head.cx == e->cx && async_head.em == e->em && async_head.f == e->f && async_head.async == e->state->async;
}

static EmMem async_head_mem(EmFn *e, bool create) {
    if (!async_head_matches(e)) {
        if (!create) {
            refuse(e, ONE_WHY_BUG, "closing a parameter pack region that was never opened");
            return (EmMem){0};
        }
        AfFunc *f = em_async_frame(e);
        if (!f) return (EmMem){0};
        const AfMem slot = af_slot(f, 8, 8);
        async_head = (AsyncHead){.cx = e->cx, .em = e->em, .f = e->f, .async = f, .offset = slot.off, .depth = 0};
    }
    return (EmMem){22, async_head.offset};
}

static void stp_x(EmFn *e, int r1, int r2, uint32_t off) {
    em_word(e, 0xA90003E0u | (off / 8) << 15 | (uint32_t)r2 << 10 | (uint32_t)r1);
}
static void ldp_x(EmFn *e, int r1, int r2, uint32_t off) {
    em_word(e, 0xA94003E0u | (off / 8) << 15 | (uint32_t)r2 << 10 | (uint32_t)r1);
}
static void stp_q(EmFn *e, int r1, int r2, uint32_t off) {
    em_word(e, 0xAD0003E0u | (off / 16) << 15 | (uint32_t)r2 << 10 | (uint32_t)r1);
}
static void ldp_q(EmFn *e, int r1, int r2, uint32_t off) {
    em_word(e, 0xAD4003E0u | (off / 16) << 15 | (uint32_t)r2 << 10 | (uint32_t)r1);
}

/* In async functions regions live in task-allocated buffers (surviving suspensions), linked via OLD_SP from async_head.
 * Uses x14 for the loaded base so x9-x13 stay free. */
static EmMem region(EmFn *e, uint32_t offset) {
    if (e->frame == EM_ASYNC) {
        const EmMem slot = async_head_mem(e, false);
        if (!slot.base) return (EmMem){0};
        em_load(e, 14, slot, 8);
        return (EmMem){14, offset};
    }
    return (EmMem){SP, (int64_t)e->plan->outgoing_bytes + offset};
}

static bool open_async_region(EmFn *e, uint32_t count, bool dynamic) {
    const EmMem slot = async_head_mem(e, true);
    if (!slot.base) return false;
    if (!dynamic && count > (UINT32_MAX >> 4)) return refuse(e, ONE_WHY_UNSUPPORTED, "a parameter pack of that length");
    em_adjust_sp(e, 32, true);
    stp_x(e, 9, 10, 0);
    stp_x(e, 11, 12, 16);
    if (dynamic) {
        em_word(e, 0x91001520u);                             /* add x0, x9, #5: the record, and one to round */
        em_word(e, 0x927FF800u);                             /* and x0, x0, #~1 */
        em_word(e, 0xD37DF000u);                             /* lsl x0, x0, #3 */
    } else {
        em_const(e, 0, (ARRAY + 8 * count + 15) & ~15u);
    }
    em_runtime(e, "swift_task_alloc");
    ldp_x(e, 11, 12, 16);
    ldp_x(e, 9, 10, 0);
    em_adjust_sp(e, 32, false);
    if (async_head.depth) {
        em_load(e, 13, slot, 8);
        em_store(e, 13, (EmMem){0, OLD_SP}, 8);
    } else {
        em_store(e, 31, (EmMem){0, OLD_SP}, 8);
    }
    if (dynamic) em_store(e, 9, (EmMem){0, COUNT}, 8);
    em_store(e, 0, slot, 8);
    async_head.depth++;
    return em_ok(e);
}

/* Room for `count` elements, or for as many as x9 says if `dynamic`. Keeps x10 to x12. */
static bool open_region(EmFn *e, uint32_t count, bool dynamic) {
    if (e->frame == EM_ASYNC) return open_async_region(e, count, dynamic);
    if (e->frame != EM_SYNC) return refuse(e, ONE_WHY_TODO, "a parameter pack in a function that is suspended");
    const uint32_t outgoing = ((uint32_t)e->plan->outgoing_bytes + 15) & ~15u;
    if (e->state->memo) *ONE_PUSH(e->cx->arena, &e->state->memo->outside) = e->state->memo->depth;
    em_word(e, 0x910003EDu);                                 /* mov x13, sp */
    if (dynamic) {
        em_word(e, 0x9100152Eu);                             /* add x14, x9, #5: the record, and one to round */
        em_word(e, 0x927FF9CEu);                             /* and x14, x14, #~1 */
        em_word(e, 0xCB0E0DAEu);                             /* sub x14, x13, x14, lsl #3 */
        em_word(e, 0x910001DFu);                             /* mov sp, x14 */
        if (outgoing) em_adjust_sp(e, outgoing, true);
    } else {
        if (count > (UINT32_MAX >> 4)) return refuse(e, ONE_WHY_UNSUPPORTED, "a parameter pack of that length");
        em_adjust_sp(e, ((ARRAY + 8 * count + 15) & ~15u) + outgoing, true);
    }
    em_store(e, 13, region(e, OLD_SP), 8);
    if (dynamic) em_store(e, 9, region(e, COUNT), 8);
    return em_ok(e);
}

/* Closes the last `count` regions. Uses x9 only in sync frames; in async frames preserves x0-x7 and q0-q7 across dealloc. */
void em_pack_close(EmFn *e, uint32_t count) {
    if (!count) return;
    if (e->frame == EM_ASYNC) {
        const EmMem slot = async_head_mem(e, false);
        if (!slot.base) return;
        em_adjust_sp(e, 192, true);
        for (int i = 0; i < 4; i++) stp_q(e, 2 * i, 2 * i + 1, (uint32_t)(32 * i));
        for (int i = 0; i < 4; i++) stp_x(e, 2 * i, 2 * i + 1, (uint32_t)(128 + 16 * i));
        while (count--) {
            em_load(e, 0, slot, 8);
            em_load(e, 9, (EmMem){0, OLD_SP}, 8);
            em_store(e, 9, slot, 8);
            em_runtime(e, "swift_task_dealloc");
            if (async_head.depth) async_head.depth--;
        }
        for (int i = 0; i < 4; i++) ldp_q(e, 2 * i, 2 * i + 1, (uint32_t)(32 * i));
        for (int i = 0; i < 4; i++) ldp_x(e, 2 * i, 2 * i + 1, (uint32_t)(128 + 16 * i));
        em_adjust_sp(e, 192, false);
        return;
    }
    while (count--) {
        em_load(e, 9, region(e, OLD_SP), 8);
        em_word(e, 0x9100013Fu);                             /* mov sp, x9 */
        EmMemo *memo = e->state->memo;
        if (memo && memo->outside.count) memo->depth = memo->outside.items[--memo->outside.count];
    }
}

EmMem em_pack_above(EmFn *e, uint32_t count) {
    if (e->frame == EM_ASYNC) return (EmMem){SP, 0};
    for (uint32_t i = 0; i < count; i++) {
        EmMem before = region(e, OLD_SP);
        if (i) before.base = 13;
        em_load(e, 13, before, 8);
    }
    return (EmMem){count ? 13 : SP, 0};
}

/* An array that is being filled. */
typedef struct Array {
    uint32_t known;              /* elements so far, as long as no expansion was among them */
    bool counted;                /* behind an expansion: the record has the number */
} Array;

static void put(EmFn *e, Array *a, int reg) {
    if (!a->counted) { em_store(e, reg, region(e, ARRAY + 8 * a->known++), 8); return; }
    const int at = reg == 12 ? 11 : 12;
    em_load(e, at, region(e, NEXT), 8);
    em_lea(e, 13, region(e, ARRAY));
    store_index(e, reg, 13, at);
    em_word(e, 0x91000400u | rn(at) | rd(at));               /* add at, at, #1 */
    em_store(e, at, region(e, NEXT), 8);
}

/* ---- Elements ---- */

/* `reg` = the array of metadata, or of witness tables for `proto`, that the function got for a parameter pack. */
static bool param_array(EmFn *e, int reg, const Ty *pack, const Dcl *proto, bool *found) {
    return em_lookup_generic(e, reg, proto ? ABI_ARG_WITNESS_PACK : ABI_ARG_METADATA_PACK, pack, proto, found);
}

static bool param_element(EmFn *e, int reg, const Ty *pack, const Dcl *proto, int index) {
    bool found;
    if (!param_array(e, reg, pack, proto, &found)) return false;
    if (!found) return refuse(e, ONE_WHY_UNKNOWN, "a parameter pack that the function has not got");
    clear_bit(e, reg);
    load_index(e, reg, reg, index);
    return em_ok(e);
}

static bool states(const GenReq *r, const Ty *pack) {
    return r->kind == GEN_CONFORMS && r->subject == pack && !(r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC));
}

/* Opens the element with the number in x10 of one pack: its metadata, then one table for each requirement on the pack, in the
 * order of the signature. */
static bool bind_one(EmFn *e, const Ty *pack, uint32_t id) {
    const GenSig *sig = e->f->generics;
    uint32_t tables = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) tables += states(&sig->reqs[i], pack);
    if (!open_region(e, 1 + tables, false)) return false;
    Array a = {0};
    if (!param_element(e, 9, pack, NULL, 10)) return false;
    put(e, &a, 9);
    for (uint32_t i = 0; i < sig->req_count; i++) {
        if (!states(&sig->reqs[i], pack)) continue;
        if (!param_element(e, 9, pack, sig->reqs[i].proto, 10)) return false;
        put(e, &a, 9);
    }
    const EmMem base = region(e, 0);
    if (!em_bind_opened(e, ty_pack_element(e->cx, id, pack), em_at(base, ARRAY), em_at(base, ARRAY + 8), tables)) return false;
    em_pack_close(e, 1);
    return em_ok(e);
}

/* Opens the elements of all packs that have the shape of `pack`. The number is where `index` says, which sp does not move. */
static bool bind(EmFn *e, const Ty *pack, uint32_t id, const IrValue *index) {
    Packs same;
    if (!shape_of(e, pack, &same)) return false;
    for (uint32_t i = 0; i < same.count; i++) {
        if (index) em_get(e, 10, index);
        else em_load(e, 10, region(e, ROUND), 8);
        if (!bind_one(e, same.items[i], id)) return false;
    }
    return em_ok(e);
}

/* ---- Arrays ---- */

/* One element, or all that an expansion stands for: metadata, or a witness table if there is a conformance. With a request the
 * metadata need not be complete, see em_metadata_state. */
typedef struct Item { const Ty *type; const Conf *conf; uint32_t request; } Item;

static bool one_item(EmFn *e, Item it) {
    if (it.conf) return em_witness_table(e, 9, it.conf);
    if (!it.request) return em_metadata(e, 9, it.type);
    if (!em_metadata_state(e, it.type, 0xFF)) return false;
    move(e, 9, 0);
    return em_ok(e);
}

/* What the function got for a pack itself: its elements are copied. */
static const Ty *plain_pack(Item it) {
    const Ty *t = it.type;
    if (!ty_is(t, TY_PARAM) || !t->as.param.is_pack) return NULL;
    return !it.conf || (it.conf->kind == CONF_ABSTRACT && it.conf->type == t) ? t : NULL;
}

/* x9 = the item of this round of a loop. Its elements are opened under a number behind those of the function; as the item may
 * have expansions of the same packs in it, `(each T, Row<repeat Wrap<each T>>)`, each depth has a number of its own. */
static bool round_item(EmFn *e, Item it) {
    const Ty *pack = plain_pack(it);
    if (pack) {
        em_load(e, 10, region(e, ROUND), 8);
        return param_element(e, 9, pack, it.conf ? it.conf->proto : NULL, 10);
    }
    const GenSig *sig = e->f->generics;
    const uint32_t id = e->f->opened_count + ty_expansion_depth(it.type);
    const Ty *type = ty_pack_round(e->cx, it.type, id, sig);
    if (!ty_known(type) || (it.conf && ty_conforms(e->cx, type, it.conf->proto, sig, &it.conf) != TY_YES)) {
        return refuse(e, ONE_WHY_UNKNOWN, "the element of an expansion");
    }
    if (!bind(e, ty_first_pack(it.type), id, NULL)) return false;
    it.type = type;
    return one_item(e, it);
}

static bool put_expansion(EmFn *e, Array *a, Item it, const Ty *shape) {
    const Ty *pack = shape ? shape : ty_first_pack(it.type);
    if (!pack) return refuse(e, ONE_WHY_UNKNOWN, "an expansion without a parameter pack");
    if (!a->counted) {
        em_const(e, 9, a->known);
        em_store(e, 9, region(e, NEXT), 8);
        a->counted = true;
    }
    const int again = em_label(e), done = em_label(e);
    em_const(e, 9, 0);
    em_store(e, 9, region(e, ROUND), 8);
    em_place(e, again);
    em_load(e, 10, region(e, ROUND), 8);
    if (!param_length(e, 11, pack)) return false;
    compare(e, 10, 11);
    em_jump_cond(e, HS, done);
    /* A constant pattern uses the pack's length but needs no element metadata. */
    if (!(shape ? one_item(e, it) : round_item(e, it))) return false;
    put(e, a, 9);
    em_load(e, 10, region(e, ROUND), 8);
    em_word(e, 0x9100054Au);                                 /* add x10, x10, #1 */
    em_store(e, 10, region(e, ROUND), 8);
    em_jump(e, again);
    em_place(e, done);
    return em_ok(e);
}

/* The metadata of all elements of a pack or tuple in a new region, or their witness tables if there is a conformance. */
static bool make_array(EmFn *e, const Ty *whole, const Conf *conf, uint32_t request) {
    const bool dynamic = expands(whole);
    Array a = {0};
    if (conf && (conf->kind != CONF_PACK || conf->elem_count != count_of(whole))) {
        return refuse(e, ONE_WHY_BUG, "the conformances do not fit a parameter pack");
    }
    if (dynamic && !em_pack_length(e, 9, whole)) return false;
    if (!open_region(e, count_of(whole), dynamic)) return false;
    for (uint32_t i = 0; i < count_of(whole); i++) {
        const Ty *t = part(whole, i);
        const Item it = {ty_is(t, TY_PACK_EXPANSION) ? t->as.inner : t, conf ? conf->elems[i] : NULL, request};
        if (it.type != t) {
            if (!put_expansion(e, &a, it, t->as.repeat_pack)) return false;
        } else {
            if (!one_item(e, it)) return false;
            put(e, &a, 9);
        }
    }
    return em_ok(e);
}

/* `Pack{repeat each T}` is what the function got for T. */
static bool given_on(EmFn *e, int reg, const Ty *pack, const Conf *conf, bool *done) {
    *done = false;
    if (pack->as.pack.count != 1 || !ty_is(pack->as.pack.elems[0], TY_PACK_EXPANSION)) return true;
    if (conf && (conf->kind != CONF_PACK || conf->elem_count != 1)) return true;
    const Ty *param = plain_pack((Item){pack->as.pack.elems[0]->as.inner, conf ? conf->elems[0] : NULL, 0});
    return !param || param_array(e, reg, param, conf ? conf->proto : NULL, done);
}

/* A hidden argument for a parameter pack. An array for it is in a region, which *opened counts: the caller closes it when
 * the call is over. */
bool em_pack_argument(EmFn *e, int reg, const AbiArg *a, uint32_t *opened) {
    if (!ty_is(a->type, TY_PACK)) return refuse(e, ONE_WHY_BUG, "an argument for a parameter pack that is no pack");
    if (a->kind == ABI_ARG_PACK_LENGTH) return em_pack_length(e, reg, a->type);
    const bool tables = a->kind == ABI_ARG_WITNESS_PACK;
    if (!tables && a->kind != ABI_ARG_METADATA_PACK) return refuse(e, ONE_WHY_BUG, "no argument for a parameter pack");
    if (tables && !a->conf) return refuse(e, ONE_WHY_BUG, "the conformances of a parameter pack are missing");
    bool done;
    if (!given_on(e, reg, a->type, tables ? a->conf : NULL, &done)) return false;
    if (done) return em_ok(e);
    if (!make_array(e, a->type, tables ? a->conf : NULL, 0)) return false;
    ++*opened;
    em_lea(e, reg, region(e, ARRAY));
    return em_ok(e);
}

/* x0 = the metadata of a tuple with expansions, x1 = its state if there is a request. A tuple that turns out to have one
 * element is that element. */
bool em_pack_tuple_metadata(EmFn *e, const Ty *tuple, uint32_t request) {
    if (!ty_is(tuple, TY_TUPLE) || !expands(tuple)) return refuse(e, ONE_WHY_BUG, "no tuple with an expansion");
    for (uint32_t i = 0; i < tuple->as.tuple.count; i++) {
        if (tuple->as.tuple.elems[i].label.len) return refuse(e, ONE_WHY_TODO, "a label in a tuple with an expansion");
    }
    if (!make_array(e, tuple, NULL, request)) return false;
    const int many = em_label(e), done = em_label(e);
    em_load(e, 1, region(e, COUNT), 8);
    em_word(e, 0xF100043Fu);                                 /* cmp x1, #1 */
    em_jump_cond(e, EQ ^ 1, many);
    em_load(e, request ? 1 : 0, region(e, ARRAY), 8);
    if (request) {
        em_const(e, 0, request);
        em_runtime(e, "swift_checkMetadataState");
    }
    em_jump(e, done);
    em_place(e, many);
    em_const(e, 0, request);
    em_lea(e, 2, region(e, ARRAY));
    em_const(e, 3, 0);
    em_const(e, 4, 0);
    em_runtime(e, "swift_getTupleTypeMetadata");
    em_place(e, done);
    em_pack_close(e, 1);
    return em_ok(e);
}

/* ---- Handlers ---- */

bool em_op_pack_length(EmFn *e, const IrInst *i) {
    if (!em_pack_length(e, 9, i->at.ty)) return false;
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

/* The plan gives a pack of known length its room in the frame. */
bool em_op_alloc_pack(EmFn *e, const IrInst *i) {
    const IrValue *pack = i->results[0];
    if (e->homes[pack->id].kind == EM_HOME_FRAME_ADDR) return true;
    if (!em_pack_length(e, 0, pack->ty)) return false;
    em_word(e, 0xD37DF000u | rn(0) | rd(0));                 /* lsl x0, x0, #3 */
    em_word(e, 0x91002000u);                                 /* add x0, x0, #8: never nothing */
    em_runtime(e, "malloc");
    const int there = em_label(e);
    em_jump_zero(e, 0, true, false, there);
    em_word(e, 0xD4200020u);                                 /* brk #1 */
    em_place(e, there);
    em_put(e, 0, pack);
    return em_ok(e);
}

bool em_op_dealloc_pack(EmFn *e, const IrInst *i) {
    const IrValue *pack = i->operands[0];
    if (e->homes[pack->id].kind == EM_HOME_FRAME_ADDR) return true;
    em_get_addr(e, 0, pack);
    em_runtime(e, "free");
    return em_ok(e);
}

bool em_op_pack_element_get(EmFn *e, const IrInst *i) {
    em_get(e, 10, i->operands[0]);
    em_get_addr(e, 11, i->operands[1]);
    load_index(e, 9, 11, 10);
    em_put(e, 9, i->results[0]);
    return em_ok(e);
}

bool em_op_pack_element_set(EmFn *e, const IrInst *i) {
    em_get_addr(e, 9, i->operands[0]);
    em_get(e, 10, i->operands[1]);
    em_get_addr(e, 11, i->operands[2]);
    store_index(e, 9, 11, 10);
    return em_ok(e);
}

/* Tuple metadata has the offsets of the elements. The only element of a tuple lies at its start. */
bool em_op_tuple_pack_element_addr(EmFn *e, const IrInst *i) {
    const Ty *lowered = i->operands[1]->ty, *tuple = tl_layout_type(e->cx, lowered);
    if (!ty_is(tuple, TY_TUPLE) || !expands(tuple)) {
        return refuse(e, ONE_WHY_UNSUPPORTED, "an element of a tuple without an expansion");
    }
    if (!em_metadata(e, 9, tuple) || !em_pack_length(e, 10, tuple)) return false;
    const int only = em_label(e);
    em_get_addr(e, 12, i->operands[1]);
    em_word(e, 0xF100055Fu);                                 /* cmp x10, #1 */
    em_jump_cond(e, EQ, only);
    em_get(e, 10, i->operands[0]);
    add(e, 9, 9, 10, 4);
    em_load(e, 9, (EmMem){9, TUPLE_OFFSETS}, 4);
    add(e, 12, 12, 9, 0);
    em_place(e, only);
    em_put(e, 12, i->results[0]);
    return em_ok(e);
}

bool em_op_open_pack_element(EmFn *e, const IrInst *i) { return bind(e, i->at.ty, i->at.index, i->operands[0]); }
